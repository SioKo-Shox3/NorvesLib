#include "Thread/JobSystem.h"
#include "Thread/Thread.h"
#include <cassert>
#include <algorithm>
#include <random>
#include <chrono>
#include <thread>
#include <exception>
#include <functional>

namespace NorvesLib::Thread
{

    // シングルトンインスタンスの初期化
    JobSystem *JobSystem::s_instance = nullptr;

    JobSystem &JobSystem::Get()
    {
        if (!s_instance)
        {
            s_instance = new JobSystem();
        }
        return *s_instance;
    }

    JobSystem::JobSystem()
        : m_executionMode(ExecutionMode::EXECUTION_WORK_STEALING),
          m_sizingMode(SizingMode::SIZING_FIXED),
          m_minThreads(0),
          m_maxThreads(0),
          m_totalStolenTasks(0),
          m_shutdownRequested(false),
          m_monitorActive(false),
          m_bAcceptingTasks(true),
          m_lifecycleState(LifecycleState::Constructed),
          m_currentFiniteDrainState(Core::Container::MakeShared<FiniteDrainState>()),
          m_finiteDrainWaitHook(nullptr),
          m_finiteDrainWaitHookContext(nullptr),
          m_workerThreadLimit(0),
          m_activeThreads(0),
          m_queuedTaskCount(0),
          m_pendingTaskCount(0),
          m_lastThreadAdjustment(std::chrono::steady_clock::now()),
          m_randomGenerator(std::random_device()())
    {
        m_utilizationHistory.resize(UTILIZATION_HISTORY_SIZE, 0.0f);
    }

    JobSystem::~JobSystem()
    {
        Shutdown();
    }

    void JobSystem::Initialize(uint32_t threadCount, ExecutionMode mode)
    {
        ScopedLock shutdownLock(m_shutdownMutex);

        if (m_lifecycleState == LifecycleState::Running ||
            m_lifecycleState == LifecycleState::ShuttingDown)
        {
            return;
        }

        ScopedLock resizeLock(m_resizeMutex);

        // 指定がなければハードウェアの最適なスレッド数を取得
        if (threadCount == 0)
        {
            // メインスレッドを除いたスレッド数を使用（最低1）
            unsigned int concurrentThreads = Thread::GetHardwareConcurrency();
            threadCount = std::max(1u, concurrentThreads > 1 ? concurrentThreads - 1 : concurrentThreads);
        }

        {
            ScopedLock workerLock(m_workerThreadMutex);
            ExclusiveLock localQueuesLock(m_localQueuesLock);
            ScopedLock queueLock(m_queueMutex);

            if (m_lifecycleState == LifecycleState::ShutdownComplete)
            {
                m_currentFiniteDrainState = Core::Container::MakeShared<FiniteDrainState>();
                m_bAcceptingTasks = true;
            }
            else if (m_lifecycleState == LifecycleState::Constructed)
            {
                m_bAcceptingTasks = true;
            }

            m_shutdownRequested = false;
            m_lifecycleState = LifecycleState::Running;
            m_executionMode = mode;
            m_workerThreadLimit = threadCount;
            m_localQueues.clear();
        }

        // Initializeごとにワーカーと同じ数だけ統計情報とローカルキューを作り直す
        {
            ScopedLock statsLock(m_statsMutex);
            m_tasksProcessedPerThread.clear();
        }

        // スチールカウンターをリセット
        m_totalStolenTasks = 0;

        // 使用率履歴をクリア
        for (auto &util : m_utilizationHistory)
        {
            util = 0.0f;
        }

        // ワーカースレッドを生成
        for (uint32_t i = 0; i < threadCount; ++i)
        {
            CreateAndStartWorkerThread();
        }

        // 動的サイジングがアクティブであればモニタースレッドを起動
        if (m_sizingMode == SizingMode::SIZING_DYNAMIC)
        {
            m_monitorActive = true;
            m_monitorThread = std::make_unique<Thread>();
            m_monitorThread->SetName("JobSystem Monitor");
            m_monitorThread->Start([this] { MonitorThreadFunction(); });
        }
    }

    void JobSystem::Shutdown()
    {
        Core::Container::VariableArray<TaskPtr> tasksToCancel;

        {
            ScopedLock shutdownLock(m_shutdownMutex);

            if (m_lifecycleState == LifecycleState::ShuttingDown ||
                m_lifecycleState == LifecycleState::ShutdownComplete)
            {
                return;
            }

            {
                ScopedLock resizeLock(m_resizeMutex);
                if (m_admissionFenceHook)
                {
                    m_admissionFenceHook(m_admissionFenceContext);
                }
                ScopedLock workerLock(m_workerThreadMutex);
                ScopedLock queueLock(m_queueMutex);
                m_lifecycleState = LifecycleState::ShuttingDown;
                m_bAcceptingTasks = false;
                m_shutdownRequested = true;
                m_workerThreadLimit = 0;
                ScopedLock wakeLock(m_workerWakeMutex);
                m_conditionVar.NotifyAll();
            }

            m_monitorActive = false;

            // モニタースレッドが終了するのを待つ
            if (m_monitorThread)
            {
                m_monitorThread.reset();
            }

            ScopedLock resizeLock(m_resizeMutex);
            m_workerThreadLimit = 0;

            // 全てのワーカースレッドが終了するのを待つ。
            // Threadの破棄はjoinを行うため、m_workerThreadMutexを解放してから実行する。
            Core::Container::VariableArray<std::unique_ptr<Thread>> workerThreadsToJoin;
            {
                ScopedLock workerLock(m_workerThreadMutex);
                workerThreadsToJoin.swap(m_workerThreads);
            }
            workerThreadsToJoin.clear();

            {
                ScopedLock workerLock(m_workerThreadMutex);
                ExclusiveLock localQueuesLock(m_localQueuesLock);
                ScopedLock queueLock(m_queueMutex);
                while (!m_taskQueue.empty())
                {
                    tasksToCancel.push_back(m_taskQueue.top());
                    m_taskQueue.pop();
                }

                for (const Core::Container::TUniquePtr<WorkStealingQueue>& localQueue : m_localQueues)
                {
                    if (!localQueue)
                    {
                        continue;
                    }

                    while (TaskPtr task = localQueue->Pop())
                    {
                        tasksToCancel.push_back(task);
                    }
                }

                m_queuedTaskCount = 0;
                m_pendingTaskCount = 0;
                m_localQueues.clear();
            }
        }

        for (const TaskPtr& task : tasksToCancel)
        {
            task->Cancel();
        }

        {
            ScopedLock shutdownLock(m_shutdownMutex);
            if (m_lifecycleState == LifecycleState::ShuttingDown)
            {
                m_lifecycleState = LifecycleState::ShutdownComplete;
            }
        }
    }

    bool JobSystem::SubmitTask(TaskPtr task)
    {
        return SubmitTaskInternal(std::move(task), true);
    }

    bool JobSystem::SubmitPersistentTask(TaskPtr task)
    {
        return SubmitTaskInternal(std::move(task), false);
    }

    void JobSystem::ProbeSubmitPreparation(SubmitPreparationPoint point)
    {
        if (m_submitPreparationHook)
        {
            m_submitPreparationHook(point, m_submitPreparationContext);
        }
    }

    JobSystem::FiniteTicketPtr JobSystem::PrepareFiniteSubmission(const TaskPtr& task)
    {
        ProbeSubmitPreparation(SubmitPreparationPoint::BeforeTicket);
        auto ticket = Core::Container::MakeShared<FiniteSubmissionTicket>();
        ticket->State = m_currentFiniteDrainState;
        ProbeSubmitPreparation(SubmitPreparationPoint::BeforeHandler);
        task->OnComplete(
            [ticket](const TaskPtr&)
            {
                bool bNotify = false;
                {
                    ScopedLock lock(ticket->State->Mutex);
                    ticket->bCompletionObserved = true;
                    if (ticket->bCounted)
                    {
                        ticket->bCounted = false;
                        assert(ticket->State->OutstandingFiniteTasks > 0);
                        ticket->State->OutstandingFiniteTasks--;
                        bNotify = ticket->State->OutstandingFiniteTasks == 0;
                    }
                }
                if (bNotify)
                {
                    ticket->State->Condition.NotifyAll();
                }
            });
        ProbeSubmitPreparation(SubmitPreparationPoint::AfterHandler);
        return ticket;
    }

    void JobSystem::ArmFiniteSubmission(const FiniteTicketPtr& ticket)
    {
        if (ticket)
        {
            ScopedLock lock(ticket->State->Mutex);
            // OnCompleteは登録caller上でも同期実行される。先行完了を再計上しない。
            if (!ticket->bCompletionObserved)
            {
                assert(!ticket->bCounted);
                ticket->State->OutstandingFiniteTasks++;
                ticket->bCounted = true;
            }
        }
    }

    bool JobSystem::SubmitTaskInternal(TaskPtr task, bool bFiniteTask)
    {
        if (!task)
        {
            return false;
        }
        // 取得側は提出の門を取らないため、完了待ちの数も公開前に数える。
        // 公開失敗時は自分の分だけ戻し、受理済みの他の仕事には触れない。
        auto enqueue = [this](auto&& push)
        {
            m_pendingTaskCount++;
            m_queuedTaskCount++;
            try
            {
                push();
            }
            catch (...)
            {
                m_pendingTaskCount--;
                m_queuedTaskCount--;
                throw;
            }
        };
        bool bAccepted = false;
        const ExecutionMode mode = m_executionMode.Load();
        if (mode == ExecutionMode::EXECUTION_SIMPLE)
        {
            ScopedLock lock(m_queueMutex);
            if (!m_shutdownRequested && m_bAcceptingTasks)
            {
                auto ticket = bFiniteTask ? PrepareFiniteSubmission(task) : FiniteTicketPtr{};
                ProbeSubmitPreparation(SubmitPreparationPoint::BeforeGlobalPush);
                enqueue([&]() { m_taskQueue.push(task); });
                // push成功以後は確保しない。同gate内でarmしてDrainに計上前の穴を見せない。
                if (m_submitBeforeArmHook)
                {
                    m_submitBeforeArmHook(m_submitBeforeArmContext);
                }
                ArmFiniteSubmission(ticket);
                bAccepted = true;
            }
        }
        else
        {
            ScopedLock lock(m_workerThreadMutex);
            if (!m_shutdownRequested && m_bAcceptingTasks)
            {
                auto ticket = bFiniteTask ? PrepareFiniteSubmission(task) : FiniteTicketPtr{};
                SharedLock localQueuesLock(m_localQueuesLock);
                if (m_localQueues.empty())
                {
                    ScopedLock queueLock(m_queueMutex);
                    ProbeSubmitPreparation(SubmitPreparationPoint::BeforeGlobalPush);
                    enqueue([&]() { m_taskQueue.push(task); });
                }
                else
                {
                    std::uniform_int_distribution<size_t> dist(0, m_localQueues.size() - 1);
                    const size_t queueIndex = dist(m_randomGenerator);
                    if (queueIndex < m_localQueues.size() && m_localQueues[queueIndex])
                    {
                        ProbeSubmitPreparation(SubmitPreparationPoint::BeforeLocalPush);
                        enqueue([&]() { m_localQueues[queueIndex]->Push(task); });
                    }
                    else
                    {
                        ScopedLock queueLock(m_queueMutex);
                        ProbeSubmitPreparation(SubmitPreparationPoint::BeforeGlobalPush);
                        enqueue([&]() { m_taskQueue.push(task); });
                    }
                }
                if (m_submitBeforeArmHook)
                {
                    m_submitBeforeArmHook(m_submitBeforeArmContext);
                }
                ArmFiniteSubmission(ticket);
                bAccepted = true;
            }
        }
        if (!bAccepted)
        {
            // 既存契約通りgate外で取消す。例外時は既存受理分を壊さずcallerへ伝播する。
            task->Cancel();
            return false;
        }
        // 待機側の述語確認と入眠の間を、同じロックでまたいで通知する。
        ScopedLock wakeLock(m_workerWakeMutex);
        m_conditionVar.NotifyOne();
        return true;
    }

    bool JobSystem::IsAcceptingTasks() const
    {
        ScopedLock lock(m_queueMutex);
        return m_bAcceptingTasks && m_lifecycleState == LifecycleState::Running;
    }

    void JobSystem::StopAcceptingTasks()
    {
        ScopedLock resizeLock(m_resizeMutex);
        if (m_admissionFenceHook)
        {
            m_admissionFenceHook(m_admissionFenceContext);
        }
        ScopedLock workerLock(m_workerThreadMutex);
        ScopedLock queueLock(m_queueMutex);
        m_bAcceptingTasks = false;
    }

    void JobSystem::DrainAcceptedFiniteTasks()
    {
        Core::Container::TSharedPtr<FiniteDrainState> finiteDrainState;
        {
            ScopedLock resizeLock(m_resizeMutex);
            if (m_admissionFenceHook)
            {
                m_admissionFenceHook(m_admissionFenceContext);
            }
            ScopedLock workerLock(m_workerThreadMutex);
            ScopedLock queueLock(m_queueMutex);
            finiteDrainState = m_currentFiniteDrainState;
        }

        ScopedLock finiteLock(finiteDrainState->Mutex);
        finiteDrainState->Condition.Wait(finiteDrainState->Mutex, [this, finiteDrainState]()
        {
            if (finiteDrainState->OutstandingFiniteTasks == 0)
            {
                return true;
            }

            if (m_finiteDrainWaitHook)
            {
                m_finiteDrainWaitHook(m_finiteDrainWaitHookContext);
            }

            return false;
        });
    }

    TaskPtr JobSystem::SubmitTasks(const Core::Container::VariableArray<TaskPtr> &tasks, TaskPriority priority)
    {
        // 全てのタスクを一括で登録するバッチタスクを作成
        TaskPtr batchTask = Task::CreateBatch(tasks, priority);

        // 各タスクをキューに追加
        for (const auto &task : tasks)
        {
            if (task)
            {
                SubmitTask(task);
            }
        }

        // バッチタスク自体もキューに追加
        SubmitTask(batchTask);

        return batchTask;
    }

    void JobSystem::WaitForAll()
    {
        while (true)
        {
            // キューが空になり、アクティブなスレッドがなくなるまで待機
            bool allDone = false;

            if (m_executionMode.Load() == ExecutionMode::EXECUTION_SIMPLE)
            {
                // シンプルモード - グローバルキューのみチェック
                ScopedLock lock(m_queueMutex);
                allDone = m_taskQueue.empty() && m_activeThreads == 0 && m_queuedTaskCount == 0;
            }
            else
            {
                // ワークスチーリングモード - 全ローカルキューを確認
                bool anyQueueHasTasks = false;

                {
                    ScopedLock lock(m_queueMutex);
                    anyQueueHasTasks = !m_taskQueue.empty();
                }

                if (!anyQueueHasTasks)
                {
                    SharedLock localQueuesLock(m_localQueuesLock);
                    for (const auto &queue : m_localQueues)
                    {
                        if (queue && !queue->IsEmpty())
                        {
                            anyQueueHasTasks = true;
                            break;
                        }
                    }
                }

                allDone = !anyQueueHasTasks && m_activeThreads == 0 && m_queuedTaskCount == 0;
            }

            if (allDone)
            {
                break;
            }

            // 自身でタスクを処理して待機状態を改善
            TaskPtr task = nullptr;
            if (m_executionMode.Load() == ExecutionMode::EXECUTION_SIMPLE)
            {
                task = GetNextTaskSimple();
            }
            else
            {
                task = GetNextTaskWorkStealing(0); // メインスレッドは0番として扱う
            }

            if (task)
            {
                task->Execute();
                MarkQueuedTaskCompleted();
            }
            else
            {
                // 少し待ってCPUを解放
                std::this_thread::yield();
            }
        }
    }

    namespace
    {
        thread_local bool t_bIsWorkerThread = false;

        // ParallelFor の関数の中で立つ。入れ子の呼び出しをその場の直列実行へ切り替える目印。
        thread_local bool t_bInParallelFor = false;

        struct ParallelForScope
        {
            ParallelForScope() : bPrevious(t_bInParallelFor) { t_bInParallelFor = true; }
            ~ParallelForScope() { t_bInParallelFor = bPrevious; }
            ParallelForScope(const ParallelForScope &) = delete;
            ParallelForScope &operator=(const ParallelForScope &) = delete;

            bool bPrevious;
        };

        // 1 回の ParallelFor が持つ共有の文脈。補助タスクが返った後に起きても、カーソルが尽きていれば Fn に触れない。
        struct ParallelForBatch
        {
            size_t Count = 0;
            size_t Grain = 1;
            const JobSystem::ParallelForFunction *Fn = nullptr; // 呼び手の関数。カーソルが尽きた後は参照しない
            Atomic<size_t> Cursor{0};                           // 次に割り当てる番号（Count を超えない）
            Atomic<size_t> Finished{0};                         // 終わった（または呼ばずに捨てた）番号の数
            Atomic<bool> bFailed{false};
            Mutex Lock;
            ConditionVariable Done;
            std::exception_ptr FirstException;
        };

        // カーソルから区間を取り出す。尽きていれば false。CAS なので Count を超えて進まず、巻き戻りも起きない。
        bool ClaimParallelForRange(ParallelForBatch &batch, size_t &first, size_t &last)
        {
            size_t cursor = batch.Cursor.Load();
            size_t next = 0;
            do
            {
                if (cursor >= batch.Count)
                {
                    return false;
                }
                next = (batch.Count - cursor > batch.Grain) ? cursor + batch.Grain : batch.Count;
            } while (!batch.Cursor.CompareExchangeWeak(cursor, next));
            first = cursor;
            last = next;
            return true;
        }

        // 呼び手と補助タスクが共通で回す。取り出した区間は必ず Finished に数え、最後の 1 回が呼び手を起こす。
        void RunParallelForBatch(ParallelForBatch &batch)
        {
            ParallelForScope scope;
            size_t first = 0;
            size_t last = 0;
            while (ClaimParallelForRange(batch, first, last))
            {
                if (!batch.bFailed.Load())
                {
                    try
                    {
                        for (size_t index = first; index < last; ++index)
                        {
                            (*batch.Fn)(index);
                        }
                    }
                    catch (...)
                    {
                        ScopedLock lock(batch.Lock);
                        if (!batch.FirstException)
                        {
                            batch.FirstException = std::current_exception();
                        }
                        batch.bFailed.Store(true);
                    }
                }

                const size_t claimed = last - first;
                if (batch.Finished.FetchAdd(claimed) + claimed == batch.Count)
                {
                    ScopedLock lock(batch.Lock);
                    batch.Done.NotifyAll();
                }
            }
        }
    } // namespace

    void JobSystem::ParallelFor(size_t count, size_t grain, const ParallelForFunction &fn)
    {
        if (count == 0 || !fn)
        {
            return;
        }
        if (grain == 0)
        {
            grain = 1;
        }
        if (grain > count)
        {
            grain = count;
        }
        const size_t chunkCount = count / grain + ((count % grain) != 0 ? 1 : 0);

        // 入れ子、または区間が 1 つだけなら、補助を出さずにその場で順に実行する。
        if (t_bInParallelFor || chunkCount == 1)
        {
            ParallelForScope scope;
            for (size_t index = 0; index < count; ++index)
            {
                fn(index);
            }
            return;
        }

        auto batch = Core::Container::MakeShared<ParallelForBatch>();
        batch->Count = count;
        batch->Grain = grain;
        batch->Fn = &fn;

        // 補助は最大でワーカーの数。提出を拒まれたら以降は出さず、呼び手が残りを行う。
        // 提出の途中で例外が出ても、受理済みの補助が返った後に関数を呼ばないよう、下の消化と待機は必ず通す。
        const size_t helperCount = std::min(GetWorkerThreadCount(), chunkCount - 1);
        for (size_t helper = 0; helper < helperCount; ++helper)
        {
            try
            {
                const bool bAccepted = SubmitTask(Task::Create([batch]()
                                                               { RunParallelForBatch(*batch); },
                                                               TaskPriority::HIGH));
                if (!bAccepted)
                {
                    break;
                }
            }
            catch (...)
            {
                // 提出の例外もバッチの最初の例外として記録し、未着手の区間は関数を呼ばずに数えだけ進める。
                ScopedLock lock(batch->Lock);
                if (!batch->FirstException)
                {
                    batch->FirstException = std::current_exception();
                }
                batch->bFailed.Store(true);
                break;
            }
        }

        RunParallelForBatch(*batch);

        // 他のスレッドが取った区間の終わりを待つ。他のキューの仕事は待たない。
        {
            ScopedLock lock(batch->Lock);
            batch->Done.Wait(batch->Lock, [&batch]()
                             { return batch->Finished.Load() == batch->Count; });
        }

        if (batch->FirstException)
        {
            std::rethrow_exception(batch->FirstException);
        }
    }

    size_t JobSystem::GetQueuedTaskCount() const
    {
        return m_queuedTaskCount.Load();
    }

    size_t JobSystem::GetActiveThreadCount() const
    {
        return m_activeThreads.Load();
    }

    size_t JobSystem::GetWorkerThreadCount() const
    {
        ScopedLock lock(m_workerThreadMutex);
        return m_workerThreads.size();
    }

    void JobSystem::AddWorkerThread(std::unique_ptr<Thread> thread)
    {
        ScopedLock resizeLock(m_resizeMutex);

        if (!thread || m_shutdownRequested)
        {
            return;
        }

        // 統計カウンター配列とローカルキューを拡張
        size_t newIndex = 0;
        {
            ScopedLock statsLock(m_statsMutex);
            newIndex = m_tasksProcessedPerThread.size();
            m_tasksProcessedPerThread.push_back(std::make_unique<Atomic<size_t>>(0));
        }

        if (m_workerThreadLimit.Load() < newIndex + 1)
        {
            m_workerThreadLimit = newIndex + 1;
        }

        // ワークスチーリングモードの場合はローカルキューも追加
        if (m_executionMode.Load() == ExecutionMode::EXECUTION_WORK_STEALING)
        {
            ScopedLock workerLock(m_workerThreadMutex);
            ExclusiveLock localQueuesLock(m_localQueuesLock);
            if (newIndex >= m_localQueues.size())
            {
                m_localQueues.resize(newIndex + 1);
            }
            m_localQueues[newIndex] = std::make_unique<WorkStealingQueue>();
        }

        // スレッドの実行関数を設定し開始
        thread->Start([this, newIndex]
                      { WorkerThreadFunction(newIndex); });

        // ワーカーリストに追加
        {
            ScopedLock workerLock(m_workerThreadMutex);
            m_workerThreads.push_back(std::move(thread));
        }
    }

    void JobSystem::SetWorkerThreadsAffinity(bool enableAffinityMasks)
    {
        if (!enableAffinityMasks)
        {
            return;
        }

        ScopedLock lock(m_workerThreadMutex);
        const size_t threadCount = m_workerThreads.size();
        if (threadCount == 0)
        {
            return;
        }

        // 各スレッドにCPUコアを割り当て
        unsigned int coreCount = Thread::GetHardwareConcurrency();
        for (size_t i = 0; i < threadCount; ++i)
        {
            // CPUアフィニティを1つのコアに設定
            // メインスレッドを考慮して、ワーカーには1番目以降のコアを使用
            size_t coreIndex = (i + 1) % coreCount;
            AffinityMask mask = 1ULL << coreIndex;

            m_workerThreads[i]->SetAffinity(mask);
        }
    }

    Core::Container::VariableArray<size_t> JobSystem::GetWorkerThreadsStats() const
    {
        ScopedLock lock(m_statsMutex);

        // アトミック型の値を通常の配列にコピー
        Core::Container::VariableArray<size_t> stats;
        stats.reserve(m_tasksProcessedPerThread.size());

        for (const auto &counter : m_tasksProcessedPerThread)
        {
            // unique_ptr経由でAtomicオブジェクトの値を取得
            stats.push_back(counter->Load());
        }

        return stats;
    }

    JobSystem::ExecutionMode JobSystem::GetExecutionMode() const
    {
        return m_executionMode;
    }

    void JobSystem::SetExecutionMode(ExecutionMode mode)
    {
        m_executionMode = mode;
    }

    size_t JobSystem::GetTotalStolenTasks() const
    {
        return m_totalStolenTasks;
    }

    JobSystem::SizingMode JobSystem::GetSizingMode() const
    {
        return m_sizingMode.Load();
    }

    void JobSystem::EnableDynamicSizing(bool enabled, uint32_t minThreads, uint32_t maxThreads)
    {
        ScopedLock shutdownLock(m_shutdownMutex);

        // 現在のモードと同じなら何もしない
        SizingMode newMode = enabled ? SizingMode::SIZING_DYNAMIC : SizingMode::SIZING_FIXED;
        if (newMode == m_sizingMode.Load() &&
            (minThreads == m_minThreads.Load() || minThreads == 0) &&
            (maxThreads == m_maxThreads.Load() || maxThreads == 0))
        {
            return;
        }

        // ハードウェアスレッド数を取得
        unsigned int hardwareConcurrency = Thread::GetHardwareConcurrency();

        // 最小スレッド数（デフォルトはハードウェアスレッド数の1/4、最低1）
        if (minThreads == 0)
        {
            minThreads = std::max(1u, hardwareConcurrency / 4);
        }

        // 最大スレッド数（デフォルトはハードウェアスレッド数）
        if (maxThreads == 0)
        {
            maxThreads = hardwareConcurrency;
        }

        // 最小スレッド数は常に最大スレッド数以下に
        minThreads = std::min(minThreads, maxThreads);

        // 値を設定
        m_minThreads = minThreads;
        m_maxThreads = maxThreads;

        // 前回のモードと新しいモードの切り替え
        SizingMode oldMode = m_sizingMode.Exchange(newMode);

        // SIZING_DYNAMICに切り替える場合は、モニタースレッドを起動
        if (oldMode == SizingMode::SIZING_FIXED && newMode == SizingMode::SIZING_DYNAMIC)
        {
            m_monitorActive = true;
            m_monitorThread = std::make_unique<Thread>();
            m_monitorThread->SetName("JobSystem Monitor");
            m_monitorThread->Start([this] { MonitorThreadFunction(); });
        }
        // FIXEDに切り替える場合は、モニタースレッドを停止
        else if (oldMode == SizingMode::SIZING_DYNAMIC && newMode == SizingMode::SIZING_FIXED)
        {
            m_monitorActive = false;
            if (m_monitorThread)
            {
                m_monitorThread.reset();
            }
        }
    }

    size_t JobSystem::AdjustWorkerThreadCount(size_t targetThreadCount)
    {
        ScopedLock resizeLock(m_resizeMutex);

        if (m_shutdownRequested)
        {
            return 0;
        }

        // 現在のスレッド数
        size_t currentThreadCount = 0;
        {
            ScopedLock workerLock(m_workerThreadMutex);
            currentThreadCount = m_workerThreads.size();
        }

        // 範囲制限（最小・最大スレッド数）
        size_t minThreads = m_minThreads.Load();
        size_t maxThreads = m_maxThreads.Load();
        targetThreadCount = std::max(minThreads, std::min(maxThreads, targetThreadCount));

        // 現在と目標が同じなら何もしない
        if (targetThreadCount == currentThreadCount)
        {
            return currentThreadCount;
        }

        // スレッド数を増やす場合
        if (targetThreadCount > currentThreadCount)
        {
            m_workerThreadLimit = targetThreadCount;
            size_t threadsToAdd = targetThreadCount - currentThreadCount;
            for (size_t i = 0; i < threadsToAdd; ++i)
            {
                CreateAndStartWorkerThread();
            }

            return GetWorkerThreadCount();
        }
        // スレッド数を減らす場合
        else
        {
            Core::Container::VariableArray<std::unique_ptr<Thread>> workerThreadsToJoin;
            {
                ScopedLock workerLock(m_workerThreadMutex);
                ExclusiveLock localQueuesLock(m_localQueuesLock);
                ScopedLock queueLock(m_queueMutex);

                if (m_queuedTaskCount != 0 || m_activeThreads != 0)
                {
                    return currentThreadCount;
                }

                m_workerThreadLimit = targetThreadCount;
                {
                    ScopedLock wakeLock(m_workerWakeMutex);
                    m_conditionVar.NotifyAll();
                }

                while (m_workerThreads.size() > targetThreadCount)
                {
                    workerThreadsToJoin.push_back(std::move(m_workerThreads.back()));
                    m_workerThreads.pop_back();
                }

                if (m_localQueues.size() > targetThreadCount)
                {
                    m_localQueues.resize(targetThreadCount);
                }
            }

            workerThreadsToJoin.clear();

            {
                ScopedLock statsLock(m_statsMutex);
                if (m_tasksProcessedPerThread.size() > targetThreadCount)
                {
                    m_tasksProcessedPerThread.resize(targetThreadCount);
                }
            }

            return GetWorkerThreadCount();
        }
    }

    TaskPtr JobSystem::GetNextTaskSimple()
    {
        TaskPtr task;
        ScopedLock lock(m_queueMutex);

        // キューが空でなければ、タスクを取得
        if (!m_taskQueue.empty())
        {
            task = m_taskQueue.top();
            m_taskQueue.pop();
            m_pendingTaskCount--;
            return task;
        }

        return nullptr;
    }

    TaskPtr JobSystem::GetNextTaskWorkStealing(size_t threadIndex)
    {
        // 配列の寿命だけを共有で守り、取得同士はキューごとのロックで並行に進める。
        {
            SharedLock localQueuesLock(m_localQueuesLock);
            if (threadIndex < m_localQueues.size() && m_localQueues[threadIndex])
            {
                TaskPtr task = m_localQueues[threadIndex]->Pop();
                if (task)
                {
                    m_pendingTaskCount--;
                    return task;
                }
            }
        }

        if (TaskPtr task = GetNextTaskSimple())
        {
            return task;
        }

        return StealTask(threadIndex);
    }

    TaskPtr JobSystem::StealTask(size_t currentThreadIndex)
    {
        SharedLock localQueuesLock(m_localQueuesLock);
        const size_t queueCount = m_localQueues.size();
        if (queueCount <= 1)
        {
            return nullptr;
        }

        // 共有乱数を使わず、次のワーカーから一周して盗み損ねによる空転を防ぐ。
        for (size_t offset = 0; offset < queueCount; ++offset)
        {
            const size_t victimIndex = (currentThreadIndex + 1 + offset) % queueCount;
            if (victimIndex == currentThreadIndex || !m_localQueues[victimIndex])
            {
                continue;
            }

            TaskPtr stolenTask = m_localQueues[victimIndex]->Steal();
            if (stolenTask)
            {
                m_pendingTaskCount--;
                m_totalStolenTasks++;
                return stolenTask;
            }
        }

        return nullptr;
    }

    bool JobSystem::IsWorkerThread() noexcept
    {
        return t_bIsWorkerThread;
    }

    void JobSystem::WorkerThreadFunction(size_t threadIndex)
    {
        t_bIsWorkerThread = true;
        while (!m_shutdownRequested && threadIndex < m_workerThreadLimit.Load())
        {
            // 現在の実行モードによって、タスク取得方法を切り替え
            TaskPtr task = nullptr;
            const ExecutionMode mode = m_executionMode.Load();
            bool noTasks = false;

            if (mode == ExecutionMode::EXECUTION_SIMPLE)
            {
                // シンプルモード - グローバルキューから取得
                task = GetNextTaskSimple();
                noTasks = !task;
            }
            else
            {
                // ワークスチーリングモード - ローカル/グローバル/スチールから取得
                task = GetNextTaskWorkStealing(threadIndex);
                noTasks = !task;
            }

            // タスクがなければ待機
            if (noTasks)
            {
                // 実行中のタスクは未着手数に含めず、他のワーカーを眠らせる。
                ScopedLock wakeLock(m_workerWakeMutex);
                m_conditionVar.Wait(m_workerWakeMutex, [this, threadIndex]()
                {
                    return m_shutdownRequested || threadIndex >= m_workerThreadLimit.Load() ||
                           m_pendingTaskCount.Load() > 0;
                });
                continue;
            }

            // タスクを実行
            m_activeThreads++;
            task->Execute();
            m_activeThreads--;

            // 統計情報を更新（unique_ptr経由でアクセス）
            {
                ScopedLock statsLock(m_statsMutex);
                if (threadIndex < m_tasksProcessedPerThread.size() && m_tasksProcessedPerThread[threadIndex])
                {
                    (*m_tasksProcessedPerThread[threadIndex])++;
                }
            }

            // キュー内のタスク数を減らす
            MarkQueuedTaskCompleted();
        }
    }

    void JobSystem::MonitorThreadFunction()
    {
        // 前回のアクティブスレッド数
        size_t lastActiveThreads = 0;

        // 監視間隔（ミリ秒）
        constexpr auto monitorInterval = std::chrono::milliseconds(500);

        while (m_monitorActive)
        {
            // 現在のタスク数と実行中スレッド数を取得
            size_t queuedTasks = m_queuedTaskCount.Load();
            size_t activeThreads = m_activeThreads.Load();
            size_t workerThreads = GetWorkerThreadCount();

            // ワーカースレッドの使用率を計算
            float utilization = (workerThreads > 0) ? static_cast<float>(activeThreads) / workerThreads : 0.0f;

            // 使用率履歴を更新
            for (size_t i = 0; i < UTILIZATION_HISTORY_SIZE - 1; ++i)
            {
                m_utilizationHistory[i] = m_utilizationHistory[i + 1];
            }
            m_utilizationHistory[UTILIZATION_HISTORY_SIZE - 1] = utilization;

            // 使用率の平均値を計算
            float avgUtilization = 0.0f;
            for (float u : m_utilizationHistory)
            {
                avgUtilization += u;
            }
            avgUtilization /= UTILIZATION_HISTORY_SIZE;

            // 現在時刻
            auto now = std::chrono::steady_clock::now();

            // 定期的にスレッド数を調整（直前の調整から一定時間経過した場合のみ）
            if (std::chrono::duration<float>(now - m_lastThreadAdjustment).count() >= THREAD_ADJUSTMENT_INTERVAL)
            {
                size_t optimalThreadCount = CalculateOptimalThreadCount();

                // スレッド数を調整
                if (optimalThreadCount != workerThreads)
                {
                    AdjustWorkerThreadCount(optimalThreadCount);
                    m_lastThreadAdjustment = now;
                }
            }

            // 監視間隔だけ待機
            std::this_thread::sleep_for(monitorInterval);
        }
    }

    size_t JobSystem::CalculateOptimalThreadCount()
    {
        // 現在の設定
        size_t minThreads = m_minThreads.Load();
        size_t maxThreads = m_maxThreads.Load();
        size_t currentThreads = GetWorkerThreadCount();

        // 現在のタスク数とアクティブスレッド数
        size_t queuedTasks = m_queuedTaskCount.Load();
        size_t activeThreads = m_activeThreads.Load();

        // 直近の使用率平均
        float avgUtilization = 0.0f;
        for (float u : m_utilizationHistory)
        {
            avgUtilization += u;
        }
        avgUtilization /= UTILIZATION_HISTORY_SIZE;

        size_t optimalThreadCount = currentThreads;

        // 使用率が高い場合はスレッドを増やす
        if (avgUtilization > TARGET_WORKER_UTILIZATION && queuedTasks > 0)
        {
            // 使用率に基づいて必要なスレッド数を計算
            // 目標: activeThreads / newThreadCount = TARGET_WORKER_UTILIZATION
            float targetThreads = activeThreads / TARGET_WORKER_UTILIZATION;

            // 積極的に増やす（一度に最大25%増加）
            size_t newThreads = std::min(
                maxThreads,
                currentThreads + std::max(size_t(1), currentThreads / 4));

            optimalThreadCount = newThreads;
        }
        // 使用率が低く、タスクキューも空の場合はスレッドを減らす
        else if (avgUtilization < TARGET_WORKER_UTILIZATION * 0.5f && queuedTasks == 0)
        {
            // 使用率に基づいて必要なスレッド数を計算
            // 目標: activeThreads / newThreadCount = TARGET_WORKER_UTILIZATION * 0.75
            float targetThreads = activeThreads / (TARGET_WORKER_UTILIZATION * 0.75f);

            // 消極的に減らす（一度に最大20%減少）
            size_t newThreads = std::max(
                minThreads,
                currentThreads - std::min(currentThreads / 5, currentThreads - minThreads));

            optimalThreadCount = newThreads;
        }

        // 範囲内に収める
        return std::max(minThreads, std::min(maxThreads, optimalThreadCount));
    }

    void JobSystem::CreateAndStartWorkerThread()
    {
        size_t threadIndex;

        {
            ScopedLock statsLock(m_statsMutex);
            threadIndex = m_tasksProcessedPerThread.size();
            // std::unique_ptrを使ってAtomicオブジェクトを生成
            m_tasksProcessedPerThread.push_back(std::make_unique<Atomic<size_t>>(0));
        }

        if (m_workerThreadLimit.Load() < threadIndex + 1)
        {
            m_workerThreadLimit = threadIndex + 1;
        }

        // ワークスチーリングモードの場合はローカルキューを作成
        if (m_executionMode.Load() == ExecutionMode::EXECUTION_WORK_STEALING)
        {
            ScopedLock workerLock(m_workerThreadMutex);
            ExclusiveLock localQueuesLock(m_localQueuesLock);
            if (threadIndex >= m_localQueues.size())
            {
                m_localQueues.resize(threadIndex + 1);
            }
            m_localQueues[threadIndex] = std::make_unique<WorkStealingQueue>();
        }

        // ワーカースレッドを作成
        auto thread = std::make_unique<Thread>();

        // スレッドに名前を設定
        Core::Container::String name = "JobSystem Worker ";
        name += std::to_string(threadIndex).c_str();
        thread->SetName(name);
        thread->Start([this, threadIndex] { WorkerThreadFunction(threadIndex); });

        // リストに追加
        ScopedLock workerLock(m_workerThreadMutex);
        m_workerThreads.push_back(std::move(thread));
    }

    void JobSystem::MarkQueuedTaskCompleted()
    {
        size_t currentCount = m_queuedTaskCount.Load();
        while (currentCount > 0)
        {
            const size_t nextCount = currentCount - 1;
            if (m_queuedTaskCount.CompareExchangeStrong(currentCount, nextCount))
            {
                return;
            }
        }
    }

} // namespace NorvesLib::Thread
