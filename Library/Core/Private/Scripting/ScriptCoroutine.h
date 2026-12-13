// AngelScript のコルーチンを束縛ごとに管理し、フレームと固定ステップで再開する。
#pragma once

#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "Scripting/ScriptRuntime.h"

class asIScriptContext;
class asIScriptEngine;
class asIScriptFunction;

namespace NorvesLib::Core
{
    class IScriptBindingRegistry;
}

namespace NorvesLib::Core::Scripting
{
    class ScriptBindingContext;

    struct ScriptCoroutineHandle
    {
        uint32_t Index = ~0u;
        uint32_t Generation = 0;

        bool operator==(const ScriptCoroutineHandle&) const = default;
    };

    /// 実行中の束縛の情報と、現在の実行制限を提供する。
    class IScriptCoroutineHost
    {
    public:
        virtual ~IScriptCoroutineHost() = default;
        /// 持ち主の束縛が生きていて、Component と Entity が Tick される状態（破棄予約なし・階層で有効・Tick 可）なら true。
        virtual bool CanResumeCoroutineOwner(const ScriptBindingHandle& owner) const noexcept = 0;
        /// 束縛が生きていればログに使うパスとクラス名を返す。
        virtual bool DescribeCoroutineOwner(const ScriptBindingHandle& owner, Container::String& outPath,
                                            Container::String& outClassName) const = 0;
        /// 1 回の再開または述語の評価に使える時間。0 は無制限。
        virtual float GetCoroutineTimeBudgetMilliseconds() const = 0;
        /// スタックの上限を変更するたびに進める。
        virtual uint32_t GetCoroutineContextLimitsGeneration() const = 0;
    };

    /// GameThread 専用。エンジンを解放する前に Shutdown を呼ぶ。
    class ScriptCoroutineScheduler final
    {
    public:
        static constexpr uint32_t kDefaultMaxCoroutines = 256;

        ScriptCoroutineScheduler() = default;
        ~ScriptCoroutineScheduler();
        ScriptCoroutineScheduler(const ScriptCoroutineScheduler&) = delete;
        ScriptCoroutineScheduler& operator=(const ScriptCoroutineScheduler&) = delete;

        void Initialize(asIScriptEngine& engine, ScriptBindingContext& bindingContext, IScriptCoroutineHost& host);
        void Shutdown();
        bool SetMaxCoroutines(uint32_t count);
        uint32_t GetMaxCoroutines() const { return m_MaxCoroutines; }
        void ResumeFrame(const ScriptBindingHandle& owner, float deltaSeconds, float realDeltaSeconds);
        void ResumeFixed(const ScriptBindingHandle& owner);
        bool HasFixedWaiters(const ScriptBindingHandle& owner) const;
        void AbortOwnedBy(const ScriptBindingHandle& owner);
        uint32_t GetLiveCount() const { return m_LiveCount; }
        uint64_t GetFaultCount() const { return m_FaultCount; }

        /// スクリプトから受け取る関数ハンドルは、呼び出し側の参照を含めて引き取る。
        ScriptCoroutineHandle Start(asIScriptFunction* function);
        void Wait(float seconds);
        void WaitReal(float seconds);
        void WaitFrames(int frames);
        void WaitFixed(int steps);
        void YieldFrame();
        void WaitUntil(asIScriptFunction* condition);
        void Join(const ScriptCoroutineHandle& other);
        bool Stop(const ScriptCoroutineHandle& other);
        bool IsRunning(const ScriptCoroutineHandle& handle) const;

    private:
        enum class WaitKind
        {
            Pending,
            Ready,
            Seconds,
            RealSeconds,
            Frames,
            Fixed,
            Predicate,
            Join
        };

        struct Record
        {
            asIScriptContext* Context = nullptr;
            asIScriptFunction* Function = nullptr;
            asIScriptFunction* Predicate = nullptr;
            // 述語の評価中は、本体とは別のコンテキストを止める。
            asIScriptContext* Executing = nullptr;
            ScriptBindingHandle Owner;
            ScriptCoroutineHandle JoinTarget;
            uint64_t StartRound = 0;
            double SecondsLeft = 0.0;
            int CountLeft = 0;
            WaitKind Wait = WaitKind::Pending;
            bool bStopping = false;
            uint32_t LimitsGeneration = 0;
            uint32_t Generation = 1;
            uint32_t NextFree = ~0u;
        };

        struct OwnerList
        {
            Container::VariableArray<ScriptCoroutineHandle> Handles;
            bool bAborting = false;
        };

        Record* CurrentRecord(const char* error);
        void WaitSeconds(float seconds, WaitKind kind, const char* error);
        void WaitCount(int count, WaitKind kind, const char* error);
        void Resume(const ScriptBindingHandle& owner, bool bFixed, float deltaSeconds, float realDeltaSeconds);
        bool IsReady(ScriptCoroutineHandle handle, bool bFixed, float deltaSeconds, float realDeltaSeconds);
        bool EvaluatePredicate(ScriptCoroutineHandle handle);
        int ExecuteWatched(ScriptCoroutineHandle handle, asIScriptContext* context, asIScriptFunction* function,
                           bool bPrepare, bool bPredicate);
        void ReleaseRecord(ScriptCoroutineHandle handle);

        void ClearCachedContexts();
        asIScriptContext* AcquireContext(bool bPredicate);
        void ReturnContext(asIScriptContext* context, uint32_t limitsGeneration, bool bPredicate);

        asIScriptEngine* m_Engine = nullptr;
        ScriptBindingContext* m_BindingContext = nullptr;
        IScriptCoroutineHost* m_Host = nullptr;
        Container::VariableArray<Record> m_Records;
        Container::UnorderedMap<uint64_t, OwnerList> m_Owners;
        uint32_t m_FirstFree = ~0u;
        uint32_t m_MaxCoroutines = kDefaultMaxCoroutines;
        uint32_t m_LiveCount = 0;
        uint64_t m_FaultCount = 0;
        uint64_t m_Round = 0;

        static constexpr uint32_t kPoolCapacity = 32;
        Container::VariableArray<asIScriptContext*> m_Pool;
        asIScriptContext* m_PredicateContext = nullptr;
        uint32_t m_LimitsGeneration = 0;
    };

    bool RegisterScriptCoroutineBindings(IScriptBindingRegistry& registry, ScriptCoroutineScheduler& scheduler);
} // 名前空間 NorvesLib::Core::Scripting
