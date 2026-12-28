#pragma once

#include "Task.h"
#include "WorkStealingQueue.h"
#include "ConditionVariable.h"
#include "Mutex.h"
#include "ReadWriteLock.h"
#include "Atomic.h"
#include <memory>
#include <queue>
#include <random>
#include "Container/Containers.h"
#include "Thread.h"

namespace NorvesLib::Thread
{

    struct JobSystemTestAccess;

    // class Thread;

    /**
     * @brief ジョブシステム
     *
     * スレッドプールと非同期タスク実行を提供するジョブシステム
     */
    class JobSystem
    {
    public:
        // ジョブシステムの実行モード
        enum ExecutionMode
        {
            EXECUTION_SIMPLE,       // 単純なグローバルキュー方式
            EXECUTION_WORK_STEALING // ワークスチーリング方式
        };

        // スレッドプールのサイジングモード
        enum SizingMode
        {
            SIZING_FIXED,  // 固定サイズ
            SIZING_DYNAMIC // 動的サイズ調整
        };

        /**
         * @brief シングルトンインスタンスを取得
         * @return JobSystemのインスタンス
         */
        static JobSystem &Get();

        /** @brief 呼び出したスレッドがジョブシステムのワーカーかを返す。 */
        static bool IsWorkerThread() noexcept;

        /**
         * @brief ジョブシステムを初期化する
         * @param threadCount スレッド数（0の場合はハードウェアスレッド数を使用）
         * @param mode 実行モード（デフォルトはワークスチーリング）
         */
        void Initialize(uint32_t threadCount = 0, ExecutionMode mode = ExecutionMode::EXECUTION_WORK_STEALING);

        /**
         * @brief ジョブシステムをシャットダウンする
         */
        void Shutdown();

        /**
         * @brief タスクをキューに追加する
         * @param task 実行するタスク
         */
        bool SubmitTask(TaskPtr task);

        /**
         * @brief 有限 drain の対象外となる常駐タスクをキューに追加する
         * @param task 実行するタスク
         * @return タスクが受理された場合はtrue
         */
        bool SubmitPersistentTask(TaskPtr task);

        /**
         * @brief 新しいタスクの受理を停止する
         */
        void StopAcceptingTasks();

        /** @brief 初期化済みで、新しいタスクを受け付けているかを返す。 */
        bool IsAcceptingTasks() const;

        /**
         * @brief 現在の有限タスク世代だけが完了するまで待機する
         */
        void DrainAcceptedFiniteTasks();

        /**
         * @brief 複数のタスクをバッチ実行する
         * @param tasks 実行するタスクの配列
         * @param priority バッチタスクの優先度（デフォルトは通常優先度）
         * @return バッチ実行を表すタスク
         */
        TaskPtr SubmitTasks(const Core::Container::VariableArray<TaskPtr> &tasks,
                            TaskPriority priority = TaskPriority::NORMAL);

        /**
         * @brief すべてのタスクが完了するのを待機する
         */
        void WaitForAll();

        /**
         * @brief ParallelFor が各番号に対して呼ぶ関数の型
         */
        using ParallelForFunction = std::function<void(size_t)>;

        /**
         * @brief 0 以上 count 未満の番号それぞれに fn を 1 回ずつ呼び、全部が終わってから返る
         * @param count 番号の個数
         * @param grain 1 回の取り出しで割り当てる番号の個数（0 は 1 として扱う）
         * @param fn 各番号に対して呼ぶ関数（複数のスレッドから同時に呼ばれる）
         *
         * バッチごとに専用のカーソルを持ち、呼び手と補助タスクはこのカーソルからだけ仕事を取る。
         * 他のキューの仕事は手伝わないので、ワーカーが長いタスクで塞がっていても呼び手だけで最後まで進む。
         * 補助タスクは最大でワーカーの数だけ HIGH 優先度で積み、返った後に起きた補助はカーソルが尽きているので fn に触れない。
         * 提出を拒まれた場合（StopAcceptingTasks の後など）は呼び手が全部を行う。
         * fn が例外を投げたら、まだ始めていない番号は呼ばず、走っている分の終わりを待ってから最初の例外を呼び手で投げ直す。
         * ParallelFor の中（fn の中）から呼ばれた場合は、その場で番号の順に直列で実行する。
         * WaitForAll は使わないので、他の仕事の有無に待ちが左右されない。
         */
        void ParallelFor(size_t count, size_t grain, const ParallelForFunction &fn);

        /**
         * @brief タスクキューに存在するタスク数を取得
         * @return 現在のタスク数
         */
        size_t GetQueuedTaskCount() const;

        /**
         * @brief アクティブなワーカースレッド数を取得
         * @return アクティブなスレッド数
         */
        size_t GetActiveThreadCount() const;

        /**
         * @brief 総ワーカースレッド数を取得
         * @return ワーカースレッド数
         */
        size_t GetWorkerThreadCount() const;

        /**
         * @brief ジョブシステムにタスクワーカーを追加する
         * @param thread ワーカースレッドポインタ
         * @note このメソッドはテスト用途やシステムの拡張時に使用します
         */
        void AddWorkerThread(std::unique_ptr<Thread> thread);

        /**
         * @brief 各CPUコアに対してワーカースレッドのアフィニティを設定する
         * @param enableAffinityMasks 有効にするかどうか
         */
        void SetWorkerThreadsAffinity(bool enableAffinityMasks);

        /**
         * @brief ワーカースレッドの統計情報を取得する
         * @return 処理されたタスク数の配列（各スレッドごと）
         */
        Core::Container::VariableArray<size_t> GetWorkerThreadsStats() const;

        /**
         * @brief 現在の実行モードを取得する
         * @return 現在の実行モード
         */
        ExecutionMode GetExecutionMode() const;

        /**
         * @brief 実行モードを設定する（再初期化が必要）
         * @param mode 新しい実行モード
         * @note この設定は次回のInitialize()呼び出し時に反映されます
         */
        void SetExecutionMode(ExecutionMode mode);

        /**
         * @brief スチールされたタスクの総数を取得
         * @return スチールされたタスク数
         */
        size_t GetTotalStolenTasks() const;

        /**
         * @brief 動的サイジングモードを有効/無効にする
         * @param enabled 有効にするかどうか
         * @param minThreads 最小スレッド数（0の場合はハードウェアスレッド数の1/4）
         * @param maxThreads 最大スレッド数（0の場合はハードウェアスレッド数）
         */
        void EnableDynamicSizing(bool enabled, uint32_t minThreads = 0, uint32_t maxThreads = 0);

        /**
         * @brief 現在のサイジングモードを取得する
         * @return サイジングモード
         */
        SizingMode GetSizingMode() const;

        /**
         * @brief ワーカースレッドの数を調整する
         * @param targetThreadCount 目標スレッド数
         * @return 実際に調整された後のスレッド数
         */
        size_t AdjustWorkerThreadCount(size_t targetThreadCount);

    private:
        friend struct JobSystemTestAccess;
        friend struct JobParallelForTestAccess;

        JobSystem();
        ~JobSystem();

        // シングルトンインスタンス用のポインタ
        static JobSystem *s_instance;

        // ワーカースレッドの実行関数
        void WorkerThreadFunction(size_t threadIndex);

        void MonitorThreadFunction();

        // 次のタスクを取得（シンプルモード用）
        TaskPtr GetNextTaskSimple();

        // 次のタスクを取得（ワークスチーリング用）
        TaskPtr GetNextTaskWorkStealing(size_t threadIndex);

        // ワーカー番号の次から全ローカルキューを巡回してタスクを盗む
        TaskPtr StealTask(size_t currentThreadIndex);

        // 現在の負荷に基づいて適切なスレッド数を計算
        size_t CalculateOptimalThreadCount();

        // 新しいスレッドを作成
        void CreateAndStartWorkerThread();

        void MarkQueuedTaskCompleted();

        bool SubmitTaskInternal(TaskPtr task, bool bFiniteTask);

        struct FiniteDrainState
        {
            size_t OutstandingFiniteTasks = 0;
            Mutex Mutex;
            ConditionVariable Condition;
        };

        // submissionごとに別ticketを持ち、失敗した登録の遅い完了が別仕事を減算しない。
        struct FiniteSubmissionTicket
        {
            Core::Container::TSharedPtr<FiniteDrainState> State;
            bool bCompletionObserved = false;
            bool bCounted = false;
        };
        using FiniteTicketPtr = Core::Container::TSharedPtr<FiniteSubmissionTicket>;
        FiniteTicketPtr PrepareFiniteSubmission(const TaskPtr& task);
        static void ArmFiniteSubmission(const FiniteTicketPtr& ticket);

        // 単体試験専用。設定変更はsubmitとの排他をcallerが保証する。
        enum class SubmitPreparationPoint
        {
            BeforeTicket,
            BeforeHandler,
            AfterHandler,
            BeforeGlobalPush,
            BeforeLocalPush
        };
        void ProbeSubmitPreparation(SubmitPreparationPoint point);
        void (*m_submitPreparationHook)(SubmitPreparationPoint, void*) = nullptr;
        void* m_submitPreparationContext = nullptr;
        // queue公開後の列にはthrowing hookを置かない。
        void (*m_submitBeforeArmHook)(void*) noexcept = nullptr;
        void* m_submitBeforeArmContext = nullptr;
        // lifecycle/Drainがresize fence内へ到達したことを観測する非throwing試験通知。
        void (*m_admissionFenceHook)(void*) noexcept = nullptr;
        void* m_admissionFenceContext = nullptr;

        enum class LifecycleState
        {
            Constructed,
            Running,
            ShuttingDown,
            ShutdownComplete
        };

        // ワーカースレッドのプール
        Core::Container::VariableArray<std::unique_ptr<Thread>> m_workerThreads;

        // モニタースレッド（動的サイジング用）
        std::unique_ptr<Thread> m_monitorThread;

        // タスクキュー（優先度付きキュー）- シンプルモード用
        using PriorityTaskQueue = std::priority_queue<TaskPtr, Core::Container::VariableArray<TaskPtr>, TaskPriorityCompare>;
        PriorityTaskQueue m_taskQueue;

        // ワーカースレッド用のローカルキュー - ワークスチーリングモード用
        Core::Container::VariableArray<std::unique_ptr<WorkStealingQueue>> m_localQueues;

        // 実行モード
        Atomic<ExecutionMode> m_executionMode;

        // サイジングモード
        Atomic<SizingMode> m_sizingMode;

        // 最小/最大スレッド数
        Atomic<uint32_t> m_minThreads;
        Atomic<uint32_t> m_maxThreads;

        // スチールされたタスク数
        Atomic<size_t> m_totalStolenTasks;

        // 最後のスレッド調整時刻
        std::chrono::steady_clock::time_point m_lastThreadAdjustment;

        // スレッド調整間隔（秒）
        static constexpr float THREAD_ADJUSTMENT_INTERVAL = 2.0f;

        // ワーカーの稼働率の目標値
        static constexpr float TARGET_WORKER_UTILIZATION = 0.7f;

        // 提出先の選択用。ワーカーミューテックスの中でだけ使う。
        std::mt19937 m_randomGenerator;

        // 同期用オブジェクト
        mutable Mutex m_shutdownMutex;
        mutable Mutex m_resizeMutex;
        mutable Mutex m_queueMutex;
        mutable Mutex m_workerThreadMutex;
        // 入れ子の取得順は resize → workerThread → localQueues → queue → 各キュー。
        // 起床用ロックは最後に取り、保持中はキューやワーカーのロックを取らない。
        ReadWriteLock m_localQueuesLock;
        Mutex m_workerWakeMutex;
        ConditionVariable m_conditionVar;
        Atomic<bool> m_shutdownRequested;
        Atomic<bool> m_monitorActive;
        bool m_bAcceptingTasks;
        LifecycleState m_lifecycleState;
        Core::Container::TSharedPtr<FiniteDrainState> m_currentFiniteDrainState;
        void (*m_finiteDrainWaitHook)(void*);
        void* m_finiteDrainWaitHookContext;

        // ワーカーごとの実行継続境界。dynamic shrink 時に上位 index のワーカーを停止する。
        Atomic<size_t> m_workerThreadLimit;

        // スレッド状態追跡
        Atomic<size_t> m_activeThreads;

        // キュー内のタスク追跡
        Atomic<size_t> m_queuedTaskCount;

        // 実行中の仕事では起こし続けないよう、未着手の仕事だけを待機条件に使う。
        Atomic<size_t> m_pendingTaskCount;

        // プロセッサ使用率の履歴
        static constexpr size_t UTILIZATION_HISTORY_SIZE = 10;
        Core::Container::VariableArray<float> m_utilizationHistory;

        // ワーカースレッド統計情報
        mutable Mutex m_statsMutex;
        // Atomicはコピー不可なのでコンテナに直接格納できないため、ポインタの配列に変更
        Core::Container::VariableArray<std::unique_ptr<Atomic<size_t>>> m_tasksProcessedPerThread;
    };

} // namespace NorvesLib::Thread
