// AngelScript のコルーチンを開始順に再開し、終了時にスタックと関数の参照を離す。
#include "Scripting/ScriptCoroutine.h"

#include "Container/PointerTypes.h"
#include "Debug/Stats.h"
#include "Logging/LogMacros.h"
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Scripting/ScriptExecutionWatch.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        constexpr asPWORD kCoroutineUserDataType = 0x4E4C4352u;
        constexpr double kWaitToleranceSeconds = 1.0e-6;

        uint64_t OwnerKey(const ScriptBindingHandle& owner)
        {
            return (static_cast<uint64_t>(owner.Generation) << 32) | owner.SlotIndex;
        }

        void ConstructCoroutine(ScriptCoroutineHandle* handle)
        {
            new (handle) ScriptCoroutineHandle{};
        }

        // @ 引数で渡された参照は、例外で登録できなかった場合も離す。
        struct ReleaseFunction
        {
            void operator()(asIScriptFunction* function) const { function->Release(); }
        };

        using FunctionArgument = Container::TUniquePtr<asIScriptFunction, ReleaseFunction>;
    }

    ScriptCoroutineScheduler::~ScriptCoroutineScheduler()
    {
        Shutdown();
    }

    void ScriptCoroutineScheduler::Initialize(asIScriptEngine& engine, ScriptBindingContext& bindingContext,
                                             IScriptCoroutineHost& host)
    {
        Shutdown();
        m_Engine = &engine;
        m_BindingContext = &bindingContext;
        m_Host = &host;
        m_LimitsGeneration = host.GetCoroutineContextLimitsGeneration();
        m_Pool.reserve(kPoolCapacity);
        m_FaultCount = 0;
    }

    void ScriptCoroutineScheduler::Shutdown()
    {
        if (m_Engine == nullptr)
        {
            return;
        }

        // 破棄子からの新規開始と再度の終了処理を防ぐ。
        m_Engine = nullptr;
        if (m_LiveCount != 0)
        {
            NORVES_LOG_WARNING("Scripting", "SCRIPT_COROUTINE_SHUTDOWN count=%u 残っているコルーチンを停止します",
                               m_LiveCount);
            for (uint32_t i = 0; i < m_Records.size(); ++i)
            {
                Stop({i, m_Records[i].Generation});
            }
        }
        ClearCachedContexts();
        m_BindingContext = nullptr;
        m_Host = nullptr;
    }

    bool ScriptCoroutineScheduler::SetMaxCoroutines(uint32_t count)
    {
        if (count == 0)
        {
            return false;
        }
        m_MaxCoroutines = count;
        return true;
    }

    void ScriptCoroutineScheduler::ClearCachedContexts()
    {
        for (auto* context : m_Pool)
        {
            context->Release();
        }
        m_Pool.clear();
        if (m_PredicateContext != nullptr)
        {
            m_PredicateContext->Release();
            m_PredicateContext = nullptr;
        }
    }

    asIScriptContext* ScriptCoroutineScheduler::AcquireContext(bool bPredicate)
    {
        const uint32_t generation = m_Host->GetCoroutineContextLimitsGeneration();
        if (m_LimitsGeneration != generation)
        {
            ClearCachedContexts();
            m_LimitsGeneration = generation;
        }
        if (bPredicate)
        {
            // 評価中に別の述語が呼ばれても、実行中のものは貸し出さない。
            if (m_PredicateContext != nullptr)
            {
                return std::exchange(m_PredicateContext, nullptr);
            }
        }
        else if (!m_Pool.empty())
        {
            auto* context = m_Pool.back();
            m_Pool.pop_back();
            return context;
        }
        return CreateWatchedContext(*m_Engine);
    }

    void ScriptCoroutineScheduler::ReturnContext(asIScriptContext* context, uint32_t limitsGeneration, bool bPredicate)
    {
        if (context->GetState() == asEXECUTION_SUSPENDED)
        {
            context->Abort();
        }
        // 実行中に上限が変わった場合、古いスタックのコンテキストは再利用しない。
        if (context->Unprepare() < 0 || m_Engine == nullptr ||
            limitsGeneration != m_Host->GetCoroutineContextLimitsGeneration())
        {
            context->Release();
        }
        else if (bPredicate && m_PredicateContext == nullptr)
        {
            m_PredicateContext = context;
        }
        else if (!bPredicate && m_Pool.size() < kPoolCapacity)
        {
            m_Pool.push_back(context);
        }
        else
        {
            context->Release();
        }
    }

    ScriptCoroutineHandle ScriptCoroutineScheduler::Start(asIScriptFunction* function)
    {
        const FunctionArgument argument(function);
        auto* caller = asGetActiveContext();
        if (caller == nullptr)
        {
            return {};
        }
        const auto owner = m_BindingContext != nullptr ? m_BindingContext->GetCurrentBinding() : ScriptBindingHandle{};
        if (!owner.IsValid())
        {
            caller->SetException("StartCoroutine は束縛のスクリプトの中からだけ呼べます");
            return {};
        }
        if (function == nullptr)
        {
            caller->SetException("StartCoroutine に関数が指定されていません");
            return {};
        }
        const auto key = OwnerKey(owner);
        const auto found = m_Owners.find(key);
        if (m_Engine == nullptr || m_BindingContext->IsShuttingDown() ||
            (found != m_Owners.end() && found->second.bAborting))
        {
            caller->SetException("終了処理中はコルーチンを開始できません");
            return {};
        }
        if (m_LiveCount >= m_MaxCoroutines)
        {
            NORVES_LOG_WARNING("Scripting", "SCRIPT_COROUTINE_LIMIT max=%u コルーチンの数が上限に達しました",
                               m_MaxCoroutines);
            caller->SetException("コルーチンの数が上限に達しました");
            return {};
        }

        const auto release = [](asIScriptContext* context) { context->Release(); };
        Container::TUniquePtr<asIScriptContext, decltype(release)> context(AcquireContext(false), release);
        if (context == nullptr)
        {
            caller->SetException("コルーチンの実行用コンテキストを作れません");
            return {};
        }
        // 配列の拡張が失敗しても、空き番号とコンテキストを失わないようにする。
        if (m_FirstFree == ~0u)
        {
            m_Records.emplace_back();
            m_FirstFree = static_cast<uint32_t>(m_Records.size() - 1);
        }
        Record& record = m_Records[m_FirstFree];
        const ScriptCoroutineHandle handle{m_FirstFree, record.Generation};
        m_Owners[key].Handles.push_back(handle);
        m_FirstFree = record.NextFree;
        record.Context = context.release();
        record.LimitsGeneration = m_LimitsGeneration;
        function->AddRef();
        record.Function = function;
        record.Owner = owner;
        record.StartRound = m_Round;
        ++m_LiveCount;
        return handle;
    }

    bool ScriptCoroutineScheduler::IsRunning(const ScriptCoroutineHandle& handle) const
    {
        if (handle.Index >= m_Records.size())
        {
            return false;
        }
        const Record& record = m_Records[handle.Index];
        return record.Generation == handle.Generation && record.Context != nullptr && !record.bStopping;
    }

    bool ScriptCoroutineScheduler::Stop(const ScriptCoroutineHandle& other)
    {
        if (!IsRunning(other))
        {
            return false;
        }
        auto* executing = m_Records[other.Index].Executing;
        if (executing != nullptr)
        {
            // 実行中のスタックは Execute が戻るまで片付けられない。
            m_Records[other.Index].bStopping = true;
            executing->Abort();
        }
        else
        {
            ReleaseRecord(other);
        }
        return true;
    }

    void ScriptCoroutineScheduler::AbortOwnedBy(const ScriptBindingHandle& owner)
    {
        const auto key = OwnerKey(owner);
        const auto found = m_Owners.find(key);
        if (found == m_Owners.end() || found->second.bAborting)
        {
            return;
        }
        const auto handles = found->second.Handles;
        found->second.bAborting = true;
        for (const auto& handle : handles)
        {
            Stop(handle);
        }
        // 最後の解放で一覧自体が消える。実行中のものが残っている場合だけ印を戻す。
        if (const auto remaining = m_Owners.find(key); remaining != m_Owners.end())
        {
            remaining->second.bAborting = false;
        }
    }

    void ScriptCoroutineScheduler::ReleaseRecord(ScriptCoroutineHandle handle)
    {
        // 解放中のものは検索から隠す。破棄子で配列が伸びるため、必要な値は先に写す。
        m_Records[handle.Index].bStopping = true;
        const Record finished = m_Records[handle.Index];
        ReturnContext(finished.Context, finished.LimitsGeneration, false);
        if (finished.Predicate != nullptr)
        {
            finished.Predicate->Release();
        }
        finished.Function->Release();

        const auto owner = m_Owners.find(OwnerKey(finished.Owner));
        auto& handles = owner->second.Handles;
        handles.erase(std::find(handles.begin(), handles.end(), handle));
        if (handles.empty())
        {
            m_Owners.erase(owner);
        }

        Record& slot = m_Records[handle.Index];
        slot = {};
        slot.Generation = finished.Generation + 1;
        slot.NextFree = m_FirstFree;
        m_FirstFree = handle.Index;
        --m_LiveCount;
    }

    ScriptCoroutineScheduler::Record* ScriptCoroutineScheduler::CurrentRecord(const char* error)
    {
        auto* context = asGetActiveContext();
        if (context == nullptr)
        {
            return nullptr;
        }
        const auto* handle = static_cast<const ScriptCoroutineHandle*>(context->GetUserData(kCoroutineUserDataType));
        if (handle == nullptr || context->IsNested() || !IsRunning(*handle) ||
            m_Records[handle->Index].Context != context)
        {
            context->SetException(error);
            return nullptr;
        }
        return &m_Records[handle->Index];
    }

    void ScriptCoroutineScheduler::WaitSeconds(float seconds, WaitKind kind, const char* error)
    {
        Record* record = CurrentRecord(error);
        if (record == nullptr)
        {
            return;
        }
        if (!std::isfinite(seconds))
        {
            record->Context->SetException("待ち時間には有限の秒数を指定してください");
            return;
        }
        record->Wait = seconds > 0.0f ? kind : WaitKind::Frames;
        record->SecondsLeft = seconds;
        record->CountLeft = 1;
        record->Context->Suspend();
    }

    void ScriptCoroutineScheduler::Wait(float seconds)
    {
        WaitSeconds(seconds, WaitKind::Seconds, "wait はコルーチンの中でだけ呼べます");
    }

    void ScriptCoroutineScheduler::WaitReal(float seconds)
    {
        WaitSeconds(seconds, WaitKind::RealSeconds, "waitReal はコルーチンの中でだけ呼べます");
    }

    void ScriptCoroutineScheduler::WaitCount(int count, WaitKind kind, const char* error)
    {
        if (Record* record = CurrentRecord(error))
        {
            record->Wait = kind;
            record->CountLeft = count < 1 ? 1 : count;
            record->Context->Suspend();
        }
    }

    void ScriptCoroutineScheduler::WaitFrames(int frames)
    {
        WaitCount(frames, WaitKind::Frames, "waitFrames はコルーチンの中でだけ呼べます");
    }

    void ScriptCoroutineScheduler::WaitFixed(int steps)
    {
        WaitCount(steps, WaitKind::Fixed, "waitFixed はコルーチンの中でだけ呼べます");
    }

    void ScriptCoroutineScheduler::YieldFrame()
    {
        WaitCount(1, WaitKind::Frames, "yield はコルーチンの中でだけ呼べます");
    }

    void ScriptCoroutineScheduler::WaitUntil(asIScriptFunction* condition)
    {
        const FunctionArgument argument(condition);
        Record* record = CurrentRecord("waitUntil はコルーチンの中でだけ呼べます");
        if (record == nullptr)
        {
            return;
        }
        if (condition == nullptr)
        {
            record->Context->SetException("waitUntil に条件が指定されていません");
            return;
        }
        condition->AddRef();
        record->Predicate = condition;
        record->Wait = WaitKind::Predicate;
        record->Context->Suspend();
    }

    void ScriptCoroutineScheduler::Join(const ScriptCoroutineHandle& other)
    {
        Record* record = CurrentRecord("join はコルーチンの中でだけ呼べます");
        if (record == nullptr || !IsRunning(other))
        {
            return;
        }
        if (record == &m_Records[other.Index])
        {
            record->Context->SetException("自分自身は join できません");
            return;
        }
        record->Wait = WaitKind::Join;
        record->JoinTarget = other;
        record->Context->Suspend();
    }

    bool ScriptCoroutineScheduler::HasFixedWaiters(const ScriptBindingHandle& owner) const
    {
        const auto found = m_Owners.find(OwnerKey(owner));
        if (found == m_Owners.end())
        {
            return false;
        }
        for (const auto& handle : found->second.Handles)
        {
            if (IsRunning(handle) && m_Records[handle.Index].Wait == WaitKind::Fixed)
            {
                return true;
            }
        }
        return false;
    }

    void ScriptCoroutineScheduler::ResumeFrame(const ScriptBindingHandle& owner, float deltaSeconds,
                                              float realDeltaSeconds)
    {
        NORVES_STAT_SCOPE_CATEGORY("ScriptCoroutine::ResumeFrame", "Scripting");
        Resume(owner, false, deltaSeconds, realDeltaSeconds);
    }

    void ScriptCoroutineScheduler::ResumeFixed(const ScriptBindingHandle& owner)
    {
        NORVES_STAT_SCOPE_CATEGORY("ScriptCoroutine::ResumeFixed", "Scripting");
        Resume(owner, true, 0.0f, 0.0f);
    }

    void ScriptCoroutineScheduler::Resume(const ScriptBindingHandle& owner, bool bFixed, float deltaSeconds,
                                         float realDeltaSeconds)
    {
        const auto found = m_Owners.find(OwnerKey(owner));
        if (found == m_Owners.end() || found->second.bAborting)
        {
            return;
        }

        // 実行中の追加・停止・同じ番号の再利用が、この回の対象と順序を変えないようにする。
        const uint64_t round = ++m_Round;
        const auto handles = found->second.Handles;
        for (const auto handle : handles)
        {
            if (!IsRunning(handle) || m_Records[handle.Index].StartRound >= round ||
                m_Records[handle.Index].Executing != nullptr)
            {
                continue;
            }
            if (m_Host != nullptr && !m_Host->CanResumeCoroutineOwner(owner))
            {
                break;
            }
            if (!IsReady(handle, bFixed, deltaSeconds, realDeltaSeconds))
            {
                continue;
            }

            // 述語の実行中に持ち主が無効になった場合、解放済みの述語を再評価せず次のフレームを待つ。
            if (m_Records[handle.Index].Wait == WaitKind::Predicate &&
                m_Host != nullptr && !m_Host->CanResumeCoroutineOwner(owner))
            {
                m_Records[handle.Index].Wait = WaitKind::Ready;
                break;
            }

            const bool prepare = m_Records[handle.Index].Wait == WaitKind::Pending;
            const int result = ExecuteWatched(handle, m_Records[handle.Index].Context,
                                              m_Records[handle.Index].Function, prepare, false);
            if (result != asEXECUTION_SUSPENDED || m_Records[handle.Index].bStopping)
            {
                ReleaseRecord(handle);
            }
        }
    }

    bool ScriptCoroutineScheduler::IsReady(ScriptCoroutineHandle handle, bool bFixed, float deltaSeconds,
                                          float realDeltaSeconds)
    {
        Record& record = m_Records[handle.Index];
        if (bFixed)
        {
            return record.Wait == WaitKind::Fixed && --record.CountLeft == 0;
        }
        switch (record.Wait)
        {
        case WaitKind::Pending:
        case WaitKind::Ready:
            return true;
        case WaitKind::Seconds:
        case WaitKind::RealSeconds:
            record.SecondsLeft -= record.Wait == WaitKind::Seconds ? deltaSeconds : realDeltaSeconds;
            return record.SecondsLeft <= kWaitToleranceSeconds;
        case WaitKind::Frames:
            return --record.CountLeft == 0;
        case WaitKind::Fixed:
            return false;
        case WaitKind::Predicate:
            return EvaluatePredicate(handle);
        case WaitKind::Join:
            return !IsRunning(record.JoinTarget);
        }
        return false;
    }

    bool ScriptCoroutineScheduler::EvaluatePredicate(ScriptCoroutineHandle handle)
    {
        auto* context = AcquireContext(true);
        const uint32_t generation = m_LimitsGeneration;
        const int result = ExecuteWatched(handle, context, m_Records[handle.Index].Predicate, true, true);
        const bool ready = result == asEXECUTION_FINISHED && context->GetReturnByte() != 0;
        if (context != nullptr)
        {
            ReturnContext(context, generation, true);
        }
        // 述語のスタックを解放する間に本体が停止・再利用された場合は触らない。
        if (m_Records[handle.Index].Generation != handle.Generation)
        {
            return false;
        }
        if (result != asEXECUTION_FINISHED || m_Records[handle.Index].bStopping)
        {
            ReleaseRecord(handle);
            return false;
        }
        if (!ready)
        {
            return false;
        }

        // 述語の最後の参照を離すと、破棄子が本体を止めることがある。
        auto* predicate = std::exchange(m_Records[handle.Index].Predicate, nullptr);
        predicate->Release();
        return IsRunning(handle);
    }

    int ScriptCoroutineScheduler::ExecuteWatched(ScriptCoroutineHandle handle, asIScriptContext* context,
                                                asIScriptFunction* function, bool bPrepare, bool bPredicate)
    {
        const auto owner = m_Records[handle.Index].Owner;
        m_Records[handle.Index].Executing = context;
        ScriptExecutionWatch watch;
        double elapsed = 0.0;
        int result = asEXECUTION_ERROR;
        if (context != nullptr)
        {
            try
            {
                if (!bPrepare || context->Prepare(function) >= 0)
                {
                    StartExecutionWatch(watch, m_Host->GetCoroutineTimeBudgetMilliseconds());
                    context->SetUserData(&watch, kExecutionWatchUserDataType);
                    if (!bPredicate)
                    {
                        // スタック上の値渡しのハンドルは、実行中にレコード配列が移動しても有効。
                        context->SetUserData(&handle, kCoroutineUserDataType);
                    }
                    {
                        ScriptBindingContext::CurrentBindingScope binding(*m_BindingContext, *context, owner);
                        result = context->Execute();
                    }
                    elapsed = FinishExecutionWatch(watch);
                }
            }
            catch (...)
            {
                result = asEXECUTION_ERROR;
            }
            context->SetUserData(nullptr, kCoroutineUserDataType);
            context->SetUserData(nullptr, kExecutionWatchUserDataType);
        }

        const bool stopped = m_Records[handle.Index].bStopping;
        const bool success = result == asEXECUTION_FINISHED || (result == asEXECUTION_SUSPENDED && !bPredicate) ||
                             (result == asEXECUTION_ABORTED && stopped);
        if (watch.bTimedOut || !success)
        {
            ++m_FaultCount;
            // Unprepare で関数や例外の情報が消える前にログへ写す。
            Container::String path;
            Container::String className;
            if (m_Host != nullptr)
            {
                m_Host->DescribeCoroutineOwner(owner, path, className);
            }
            auto* source = result == asEXECUTION_EXCEPTION ? context->GetExceptionFunction() : function;
            if (source != nullptr && source->GetFuncType() == asFUNC_DELEGATE)
            {
                source = source->GetDelegateFunction();
            }
            const char* name = source != nullptr ? source->GetName() : "";
            if (watch.bTimedOut)
            {
                LogScriptTimeout(path.c_str(), className.c_str(), name, watch, elapsed);
            }
            else if (result == asEXECUTION_EXCEPTION)
            {
                const char* text = context->GetExceptionString();
                NORVES_LOG_WARNING("Scripting",
                                   "SCRIPT_COROUTINE_EXCEPTION path=%s class=%s function=%s line=%d text=%s",
                                   path.c_str(), className.c_str(), name, context->GetExceptionLineNumber(),
                                   text != nullptr ? text : "");
            }
            else
            {
                NORVES_LOG_WARNING("Scripting",
                                   "SCRIPT_COROUTINE_ERROR path=%s class=%s function=%s result=%d 実行に失敗しました",
                                   path.c_str(), className.c_str(), name, result);
            }
            result = asEXECUTION_ERROR;
        }
        m_Records[handle.Index].Executing = nullptr;
        return result;
    }

    bool RegisterScriptCoroutineBindings(IScriptBindingRegistry& registry, ScriptCoroutineScheduler& scheduler)
    {
        // ALLINTS は APP_CLASS と併せて指定する。戻り値は整数 2 個の値型。
        constexpr asDWORD flags = asOBJ_VALUE | asOBJ_POD | asOBJ_APP_CLASS | asOBJ_APP_CLASS_ALLINTS;
        using Scheduler = ScriptCoroutineScheduler;
        const auto global = [&](const char* declaration, const asSFuncPtr& method)
        {
            return registry.RegisterGlobalFunction(declaration, method, asCALL_THISCALL_ASGLOBAL, &scheduler);
        };

        return registry.SetDefaultNamespace("") &&
               registry.RegisterFuncdef("void CoroutineFn()") &&
               registry.RegisterFuncdef("bool Predicate()") &&
               registry.RegisterObjectType("Coroutine", sizeof(ScriptCoroutineHandle), flags) &&
               registry.RegisterObjectBehaviour("Coroutine", asBEHAVE_CONSTRUCT, "void f()",
                                                asFUNCTION(ConstructCoroutine), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("Coroutine", "bool IsRunning() const", asMETHOD(Scheduler, IsRunning),
                                             asCALL_THISCALL_OBJLAST, &scheduler) &&
               global("Coroutine StartCoroutine(CoroutineFn@ fn)", asMETHOD(Scheduler, Start)) &&
               global("void wait(float seconds)", asMETHOD(Scheduler, Wait)) &&
               global("void waitReal(float seconds)", asMETHOD(Scheduler, WaitReal)) &&
               global("void waitFrames(int frames)", asMETHOD(Scheduler, WaitFrames)) &&
               global("void waitFixed(int steps)", asMETHOD(Scheduler, WaitFixed)) &&
               global("void yield()", asMETHOD(Scheduler, YieldFrame)) &&
               global("void waitUntil(Predicate@ condition)", asMETHOD(Scheduler, WaitUntil)) &&
               global("void join(const Coroutine &in other)", asMETHOD(Scheduler, Join)) &&
               global("bool Stop(const Coroutine &in other)", asMETHOD(Scheduler, Stop));
    }
} // 名前空間 NorvesLib::Core::Scripting
