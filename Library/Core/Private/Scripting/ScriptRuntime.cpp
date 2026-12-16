#include "Scripting/ScriptRuntime.h"

#include "Component/ScriptComponent.h"
#include "Debug/Stats.h"
#include "Engine/TimeSystem.h"
#include "Input/InputSystem.h"
#include "Logging/LogMacros.h"
#include "Module/IModule.h"
#include "Object/Entity.h"
#include "Scripting/AngelScriptBindingRegistry.h"
#include "Scripting/AngelScriptEngineOwner.h"
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/ScriptCoroutine.h"
#include "Scripting/ScriptExecutionWatch.h"
#include "Scripting/ScriptModuleCache.h"
#include "Scripting/ScriptReloadState.h"
#include "Scripting/ScriptSourceTracker.h"
#include "Thread/Thread.h"

#include <angelscript.h>

#include <cmath>
#include <cstdlib>
#include <new>
#include <utility>

namespace NorvesLib::Core
{
    namespace
    {
        bool HasPublicDefaultConstructor(asITypeInfo* type)
        {
            if (type == nullptr)
            {
                return false;
            }

            for (asUINT index = 0; index < type->GetBehaviourCount(); ++index)
            {
                asEBehaviours behaviour = asBEHAVE_CONSTRUCT;
                asIScriptFunction* function = type->GetBehaviourByIndex(index, &behaviour);
                if (function != nullptr && behaviour == asBEHAVE_CONSTRUCT && !function->IsPrivate() &&
                    function->GetParamCount() == 0)
                {
                    return true;
                }
            }
            return false;
        }

        /// スクリプトのクラスの入口のメソッド。Tick だけ必須で、ほかは無ければ null
        struct ScriptClassMethods
        {
            asIScriptFunction* BeginPlay = nullptr;
            asIScriptFunction* Tick = nullptr;
            asIScriptFunction* EndPlay = nullptr;
            asIScriptFunction* FixedTick = nullptr;
        };

        /// 初回の束縛と再読込の候補で同じ探し方をするための 1 か所。type が null なら全部 null
        ScriptClassMethods ResolveClassMethods(asITypeInfo* type)
        {
            ScriptClassMethods methods;
            if (type == nullptr)
            {
                return methods;
            }

            methods.BeginPlay = type->GetMethodByDecl("void BeginPlay(EntityRef)");
            methods.Tick = type->GetMethodByDecl("void Tick(EntityRef, float)");
            methods.EndPlay = type->GetMethodByDecl("void EndPlay(EntityRef)");
            methods.FixedTick = type->GetMethodByDecl("void FixedTick(EntityRef, float)");
            return methods;
        }
    }

    class ScriptRuntime::Impl final : public Scripting::IScriptCoroutineHost
    {
    public:
        struct BindingSlot
        {
            Component::ScriptComponent* Component = nullptr;
            asIScriptObject* Object = nullptr;
            asITypeInfo* Type = nullptr;
            asIScriptFunction* BeginPlay = nullptr;
            asIScriptFunction* Tick = nullptr;
            asIScriptFunction* EndPlay = nullptr;
            asIScriptFunction* FixedTick = nullptr;
            /// 束縛ごとに使い回すコンテキスト（最初の呼び出しで作り、slot が 1 つ参照を持つ。解放は ReleaseSlot）
            asIScriptContext* Context = nullptr;
            /// コンテキストを作った時点のスタック上限の世代
            uint32_t ContextLimitsGeneration = 0;
            Scripting::ScriptModuleLease ModuleLease;
            uint32_t Generation = 0;
            bool bFaulted = false;
        };

        struct BindingStorage
        {
            Container::VariableArray<BindingSlot> Slots;
            Container::VariableArray<uint32_t> FreeSlots;
        };

        struct CompiledBindingCandidate
        {
            Impl* Runtime = nullptr;
            uint32_t SlotIndex = ScriptBindingHandle::InvalidSlotIndex;
            uint32_t PreviousGeneration = 0;
            uint32_t FreshGeneration = 0;
            asIScriptObject* Object = nullptr;
            asITypeInfo* Type = nullptr;
            asIScriptFunction* BeginPlay = nullptr;
            asIScriptFunction* Tick = nullptr;
            asIScriptFunction* EndPlay = nullptr;
            asIScriptFunction* FixedTick = nullptr;
            Scripting::ScriptModuleLease ModuleLease;
            Container::String NormalizedComponentPath;
            Scripting::ScriptSourceApproval TrackerApproval;
            bool bTransferred = false;
        };

        static void* operator new(size_t size)
        {
            void* memory = std::malloc(size);
            if (memory == nullptr)
            {
                throw std::bad_alloc();
            }
            return memory;
        }

        static void operator delete(void* memory) noexcept
        {
            std::free(memory);
        }

        static void operator delete(void* memory, size_t) noexcept
        {
            std::free(memory);
        }

        void SetResult(EScriptRuntimeResult result)
        {
            m_EngineOwner.SetLastResult(result);
        }

        bool IsOwnerThread() const
        {
            return !m_bOwnerThreadCaptured || m_OwnerThreadId == Thread::Thread::GetCurrentThreadId();
        }

        void CaptureOwnerThread()
        {
            m_OwnerThreadId = Thread::Thread::GetCurrentThreadId();
            m_bOwnerThreadCaptured = true;
        }

        void ClearLifecycleState()
        {
            m_bInitialized = false;
            m_bCleanupPending = false;
            m_bOwnerThreadCaptured = false;
            m_BindingContext.SetWorld(nullptr);
            m_BindingContext.SetServices({});
            m_BindingContext.SetShuttingDown(false);
            m_BindingContext.ResetTime();
        }

        EScriptRuntimeResult Cleanup()
        {
            m_BindingContext.SetShuttingDown(true);
            bool bPhysicalCleanupFailed = false;
            if (m_BindingStorage != nullptr)
            {
                for (uint32_t index = 0; index < m_BindingStorage->Slots.size(); ++index)
                {
                    if (m_BindingStorage->Slots[index].Component != nullptr)
                    {
                        const uint32_t generation = m_BindingStorage->Slots[index].Generation;
                        bPhysicalCleanupFailed = !ReleaseSlot(index, true, false) || bPhysicalCleanupFailed;
                        m_SourceTracker.UnregisterBinding(index, generation);
                    }
                }
                for (uint32_t index = 0; index < m_BindingStorage->Slots.size(); ++index)
                {
                    if (m_BindingStorage->Slots[index].Component != nullptr)
                    {
                        NORVES_LOG_WARNING("Scripting",
                                          "終了処理の走査後に束縛が残っていたため、EndPlay を呼ばずに解放します（番号 %u）",
                                          index);
                        const uint32_t generation = m_BindingStorage->Slots[index].Generation;
                        bPhysicalCleanupFailed = !ReleaseSlot(index, false, false) || bPhysicalCleanupFailed;
                        m_SourceTracker.UnregisterBinding(index, generation);
                    }
                }
                m_BindingStorage.reset();
                m_SourceTracker.Reset();
            }

            m_Coroutines.Shutdown();
            m_BindingContext.RemoveAllSubscriptions();
            m_BindingContext.ClearPendingEvents();
            bPhysicalCleanupFailed = !m_ModuleCache.Shutdown() || bPhysicalCleanupFailed;
            if (m_bCleanupPending && !m_EngineOwner.Shutdown())
            {
                // エンジンを解放できなければ、次の Shutdown まで終了中の印を残す。
                SetResult(EScriptRuntimeResult::ExecutionFailed);
                return EScriptRuntimeResult::ExecutionFailed;
            }

            ClearLifecycleState();
            const EScriptRuntimeResult result = bPhysicalCleanupFailed
                ? EScriptRuntimeResult::ExecutionFailed : EScriptRuntimeResult::Success;
            SetResult(result);
            return result;
        }

        void CleanupForDestruction()
        {
            if (m_bInitialized || m_bCleanupPending)
            {
                try
                {
                    Cleanup();
                }
                catch (...)
                {
                    m_Coroutines.Shutdown();
                    m_ModuleCache.Shutdown();
                    m_BindingContext.RemoveAllSubscriptions();
                    m_BindingContext.ClearPendingEvents();
                }
            }
            if (asIScriptEngine* engine = m_EngineOwner.GetEngine())
            {
                // 終了が保留になったエンジンから、この実装への参照を外す
                engine->SetContextCallbacks(nullptr, nullptr, nullptr);
                m_BindingContext.DetachFromEngine(*engine);
            }
        }

        bool RegisterTypes()
        {
            asIScriptEngine* engine = m_EngineOwner.GetEngine();
            if (engine == nullptr)
            {
                return false;
            }

            m_BindingContext.AttachToEngine(*engine);

            Scripting::AngelScriptBindingRegistry registry(*engine, "Core");
            if (!Scripting::RegisterScriptCoreBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptMathBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptEntityBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptInputBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptQueryBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptEventBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptGameplayEventBindings(registry, m_BindingContext) ||
                !Scripting::RegisterScriptCoroutineBindings(registry, m_Coroutines))
            {
                NORVES_LOG_ERROR("Scripting", "AngelScript の束縛を登録できません（失敗件数: %u）",
                                 registry.GetFailureCount());
                return false;
            }
            return true;
        }

        bool IsValidSlot(const ScriptBindingHandle& handle, BindingSlot*& outSlot)
        {
            outSlot = nullptr;
            if (!handle.IsValid() || m_BindingStorage == nullptr ||
                handle.SlotIndex >= m_BindingStorage->Slots.size())
            {
                return false;
            }

            BindingSlot& slot = m_BindingStorage->Slots[handle.SlotIndex];
            if (slot.Component == nullptr || slot.Object == nullptr || slot.Generation != handle.Generation)
            {
                return false;
            }

            outSlot = &slot;
            return true;
        }

        /// 固定ステップで FixedTick を呼ぶか、待機中のコルーチンを再開する束縛か。条件は World の順序付きの Tick と同じ
        /// （持ち主の Entity が同じ World・Tick 可・階層で有効、Component が有効・Tick 可・破棄予約なし）。
        /// generationLimit より新しい束縛（この歩の途中で束ねたもの）は次の歩から呼ぶ
        bool CanDispatchFixedTick(uint32_t slotIndex, const BindingSlot& slot, const World& world,
                                  uint32_t generationLimit) const
        {
            if (slot.Component == nullptr || slot.Object == nullptr || slot.bFaulted || slot.Generation > generationLimit ||
                (slot.FixedTick == nullptr && !m_Coroutines.HasFixedWaiters({slotIndex, slot.Generation})))
            {
                return false;
            }
            return IsSlotOwnerTickable(slot, &world);
        }

        static bool IsSlotOwnerTickable(const BindingSlot& slot, const World* world)
        {
            const Component::ScriptComponent* component = slot.Component;
            if (!component->bBegunPlay || !component->IsActive() || !component->IsTickEnabled() ||
                component->IsPendingDestroy())
            {
                return false;
            }

            const Entity* owner = component->GetOwner();
            return owner != nullptr && owner->GetWorld() == world && owner->IsTickEnabled() &&
                   !owner->IsPendingDestroy() && owner->IsActiveInHierarchy();
        }

        /// スクリプトのスタックの上限をエンジンへ当てる（深い再帰を例外で止める）
        bool ApplyStackLimit()
        {
            asIScriptEngine* engine = m_EngineOwner.GetEngine();
            return engine != nullptr &&
                   engine->SetEngineProperty(asEP_MAX_STACK_SIZE, m_ExecutionLimits.MaxStackBytes) >= 0 &&
                   engine->SetEngineProperty(asEP_MAX_CALL_STACK_SIZE, m_ExecutionLimits.MaxCallStackDepth) >= 0;
        }

        struct EngineExecutionState
        {
            const char* Path = "";
            const char* ClassName = "";
            bool bTimedOut = false;
            bool bContextUnavailable = false;
        };

        class EngineExecutionScope final
        {
        public:
            EngineExecutionScope(EngineExecutionState& state, const char* path, const char* className)
                : m_State(state)
                , m_PreviousState(state)
            {
                m_State = {path, className};
            }

            ~EngineExecutionScope()
            {
                m_State = m_PreviousState;
            }

        private:
            EngineExecutionState& m_State;
            EngineExecutionState m_PreviousState;
        };

        static asIScriptContext* RequestEngineContext(asIScriptEngine* engine, void* param)
        {
            auto& runtime = *static_cast<Impl*>(param);
            if (runtime.m_EngineWatchDepth < kMaxEngineWatchDepth)
            {
                if (asIScriptContext* context = Scripting::CreateWatchedContext(*engine))
                {
                    auto& watch = runtime.m_EngineWatches[runtime.m_EngineWatchDepth++];
                    Scripting::StartExecutionWatch(watch, runtime.m_ExecutionLimits.TimeBudgetMilliseconds);
                    context->SetUserData(&watch, Scripting::kExecutionWatchUserDataType);
                    return context;
                }
            }

            runtime.m_EngineExecution.bContextUnavailable = true;
            return nullptr;
        }

        static void ReturnEngineContext(asIScriptEngine*, asIScriptContext* context, void* param)
        {
            auto& runtime = *static_cast<Impl*>(param);
            auto& watch = *static_cast<Scripting::ScriptExecutionWatch*>(
                context->GetUserData(Scripting::kExecutionWatchUserDataType));
            const double elapsedMilliseconds = Scripting::FinishExecutionWatch(watch);
            if (watch.bTimedOut)
            {
                runtime.m_EngineExecution.bTimedOut = true;
                try
                {
                    const asIScriptFunction* function = context->GetFunction();
                    const char* name = function != nullptr ? function->GetName() : nullptr;
                    Scripting::LogScriptTimeout(
                        runtime.m_EngineExecution.Path, runtime.m_EngineExecution.ClassName,
                        name != nullptr && *name ? name : "EngineContext", watch, elapsedMilliseconds);
                }
                catch (...)
                {
                    // ログの失敗にかかわらずコンテキストは解放する
                }
            }

            context->SetUserData(nullptr, Scripting::kExecutionWatchUserDataType);
            context->Release();
            // 解放中に別のコンテキストが要求される場合も、この段の見張りを使わせない
            --runtime.m_EngineWatchDepth;
        }

        EScriptRuntimeResult BuildBindingModule(asIScriptModule& module, const char* path, const char* className)
        {
            EngineExecutionScope scope(m_EngineExecution, path, className);
            NORVES_STAT_SCOPE_CATEGORY("ScriptRuntime::BuildModule", "Scripting");
            const int result = module.Build();
            // AngelScript のグローバル初期化は、コンテキストが取れなくても成功を返すことがある
            if (m_EngineExecution.bTimedOut || m_EngineExecution.bContextUnavailable)
            {
                return EScriptRuntimeResult::CompileFailed;
            }
            if (result == asOUT_OF_MEMORY)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
            return result < 0 ? EScriptRuntimeResult::CompileFailed : EScriptRuntimeResult::Success;
        }

        struct BuildingModuleKey
        {
            Container::String LogicalPath;
            Scripting::ScriptContentHash ContentHash = 0;
        };

        class ModuleBuildScope final
        {
        public:
            ModuleBuildScope(
                Container::VariableArray<BuildingModuleKey>& modules, const Scripting::ScriptSourceSnapshot& source)
                : m_Modules(modules)
            {
                m_Modules.push_back({source.LogicalPath, source.ContentHash});
            }

            ~ModuleBuildScope()
            {
                m_Modules.pop_back();
            }

            ModuleBuildScope(const ModuleBuildScope&) = delete;
            ModuleBuildScope& operator=(const ModuleBuildScope&) = delete;

        private:
            Container::VariableArray<BuildingModuleKey>& m_Modules;
        };

        /// 作成直後から参照を呼び手の巻き戻し対象に含め、ビルドに成功したものだけを共有する。
        EScriptRuntimeResult AcquireBindingModule(
            const Scripting::ScriptSourceSnapshot& source, const char* className, Scripting::ScriptModuleLease& outLease)
        {
            for (const BuildingModuleKey& key : m_BuildingModules)
            {
                if (key.ContentHash == source.ContentHash && key.LogicalPath == source.LogicalPath)
                {
                    NORVES_LOG_WARNING("Scripting",
                        "スクリプト「%s」（クラス %s）を束縛できません。大域変数の初期化中に同じスクリプトの束縛が再び要求されました。",
                        source.LogicalPath.c_str(), className);
                    return EScriptRuntimeResult::BindFailed;
                }
            }

            if (m_ModuleCache.TryAcquire(source.LogicalPath, source.ContentHash, outLease))
            {
                return EScriptRuntimeResult::Success;
            }

            asIScriptModule* module = m_ModuleCache.Create(source.LogicalPath, source.ContentHash, outLease);
            if (module == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
            const int sectionResult = module->AddScriptSection(
                source.LogicalPath.c_str(), source.Bytes.c_str(), source.Bytes.size());
            if (sectionResult < 0)
            {
                return sectionResult == asOUT_OF_MEMORY
                    ? EScriptRuntimeResult::ExecutionFailed
                    : EScriptRuntimeResult::CompileFailed;
            }

            {
                ModuleBuildScope scope(m_BuildingModules, source);
                const EScriptRuntimeResult result = BuildBindingModule(*module, source.LogicalPath.c_str(), className);
                if (result != EScriptRuntimeResult::Success)
                {
                    return result;
                }
            }

            // 同じ鍵の再ビルドは冒頭で防いでいる。ここで同じ鍵が既に公開されていれば Publish は失敗する。
            return m_ModuleCache.Publish(outLease)
                ? EScriptRuntimeResult::Success
                : EScriptRuntimeResult::ExecutionFailed;
        }

        bool CreateBindingObject(
            asIScriptEngine& engine, asITypeInfo& type, const char* path, const char* className, asIScriptObject*& outObject)
        {
            EngineExecutionScope scope(m_EngineExecution, path, className);
            outObject = static_cast<asIScriptObject*>(engine.CreateScriptObject(&type));
            return !m_EngineExecution.bTimedOut && !m_EngineExecution.bContextUnavailable;
        }

        class ContextReleaseGuard final
        {
        public:
            explicit ContextReleaseGuard(asIScriptContext* context)
                : m_Context(context)
            {
            }

            ~ContextReleaseGuard()
            {
                if (m_Context != nullptr)
                {
                    m_Context->Release();
                }
            }

        private:
            asIScriptContext* m_Context = nullptr;
        };

        /// slot のコンテキストを借りる。返したコンテキストは呼び手が 1 つ参照を持つ（ContextReleaseGuard で返す）。
        /// 同じ束縛の呼び出しの中から呼ばれた（入れ子）ときは、その呼び出しだけ一時のコンテキストを作る
        asIScriptContext* AcquireContext(BindingSlot& slot)
        {
            asIScriptEngine* engine = m_EngineOwner.GetEngine();
            if (engine == nullptr)
            {
                return nullptr;
            }

            if (slot.Context != nullptr)
            {
                const asEContextState state = slot.Context->GetState();
                if (state == asEXECUTION_ACTIVE || state == asEXECUTION_SUSPENDED)
                {
                    return Scripting::CreateWatchedContext(*engine);
                }
                if (slot.ContextLimitsGeneration == m_ExecutionLimitsGeneration)
                {
                    slot.Context->AddRef();
                    return slot.Context;
                }
            }

            asIScriptContext* context = Scripting::CreateWatchedContext(*engine);
            if (context == nullptr)
            {
                return nullptr;
            }
            ContextReleaseGuard previousContext(slot.Context);
            slot.Context = context;
            slot.ContextLimitsGeneration = m_ExecutionLimitsGeneration;
            context->AddRef();
            return context;
        }

        /// 呼び出しの後に slot を引き直す。スクリプトの中から束縛が増えると Slots の配列が付け替わり得るので、参照を持ち越さない
        BindingSlot* FindSlotAfterCall(uint32_t slotIndex, uint32_t generation) const
        {
            if (m_BindingStorage == nullptr || slotIndex >= m_BindingStorage->Slots.size())
            {
                return nullptr;
            }
            BindingSlot& slot = m_BindingStorage->Slots[slotIndex];
            return slot.Generation == generation && slot.Component != nullptr ? &slot : nullptr;
        }

        bool CanResumeCoroutineOwner(const ScriptBindingHandle& owner) const noexcept override
        {
            try
            {
                const BindingSlot* slot = FindSlotAfterCall(owner.SlotIndex, owner.Generation);
                return slot != nullptr && slot->Object != nullptr && !slot->bFaulted &&
                       IsSlotOwnerTickable(*slot, m_BindingContext.GetWorld());
            }
            catch (...)
            {
                return false;
            }
        }

        bool DescribeCoroutineOwner(const ScriptBindingHandle& owner, Container::String& outPath,
                                    Container::String& outClassName) const override
        {
            const BindingSlot* slot = FindSlotAfterCall(owner.SlotIndex, owner.Generation);
            if (slot == nullptr)
            {
                return false;
            }
            outPath = slot->Component->ScriptPath.Get();
            outClassName = slot->Component->ScriptClassName.Get();
            return true;
        }

        float GetCoroutineTimeBudgetMilliseconds() const override
        {
            return m_ExecutionLimits.TimeBudgetMilliseconds;
        }

        uint32_t GetCoroutineContextLimitsGeneration() const override
        {
            return m_ExecutionLimitsGeneration;
        }

        void LogException(const BindingSlot* slot, const char* functionName, int line, const char* text) const
        {
            const Container::String path = slot != nullptr ? slot->Component->ScriptPath.Get() : Container::String();
            const Container::String className =
                slot != nullptr ? slot->Component->ScriptClassName.Get() : Container::String();
            NORVES_LOG_WARNING("Scripting", "SCRIPT_EXCEPTION path=%s class=%s function=%s line=%d text=%s",
                               path.c_str(), className.c_str(), functionName, line, text != nullptr ? text : "");
        }

        void FaultBinding(uint32_t slotIndex, uint32_t generation)
        {
            if (BindingSlot* slot = FindSlotAfterCall(slotIndex, generation))
            {
                slot->bFaulted = true;
                m_BindingContext.RemoveSubscriptionsOwnedBy(slotIndex);
            }
        }

        /// ライフサイクル関数とイベントのコールバックに同じ時間の上限と故障時の処理を適用する。
        EScriptRuntimeResult Invoke(uint32_t slotIndex, asIScriptFunction* function, float deltaSeconds,
                                    bool bHasDeltaArgument, Scripting::ScriptEventValue* event = nullptr)
        {
            if (function == nullptr)
            {
                return EScriptRuntimeResult::Success;
            }
            if (m_BindingStorage == nullptr || slotIndex >= m_BindingStorage->Slots.size())
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }

            BindingSlot& slot = m_BindingStorage->Slots[slotIndex];
            const uint32_t generation = slot.Generation;
            asIScriptContext* context = nullptr;
            try
            {
                context = AcquireContext(slot);
            }
            catch (...)
            {
                context = nullptr;
            }
            ContextReleaseGuard contextReleaseGuard(context);
            BindingSlot* currentSlot = FindSlotAfterCall(slotIndex, generation);
            if (currentSlot == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
            if (context == nullptr || currentSlot->Object == nullptr)
            {
                FaultBinding(slotIndex, generation);
                return EScriptRuntimeResult::ExecutionFailed;
            }

            Scripting::ScriptExecutionWatch watch;
            Scripting::ScriptEntityRef ownerReference{};
            int executionResult = asEXECUTION_ERROR;
            int exceptionLine = 0;
            Container::AnsiString exceptionText;
            Container::AnsiString functionName;
            double elapsedMilliseconds = 0.0;
            try
            {
                bool bReady = context->Prepare(function) >= 0;
                if (bReady && event != nullptr)
                {
                    bReady = context->SetArgObject(0, event) >= 0;
                }
                else if (bReady)
                {
                    ownerReference = m_BindingContext.MakeEntityRef(currentSlot->Component->GetOwner());
                    bReady = context->SetObject(currentSlot->Object) >= 0 &&
                             context->SetArgObject(0, &ownerReference) >= 0 &&
                             (!bHasDeltaArgument || context->SetArgFloat(1, deltaSeconds) >= 0);
                }
                if (bReady)
                {
                    Scripting::StartExecutionWatch(watch, m_ExecutionLimits.TimeBudgetMilliseconds);
                    context->SetUserData(&watch, Scripting::kExecutionWatchUserDataType);
                    {
                        Scripting::ScriptBindingContext::CurrentBindingScope binding(
                            m_BindingContext, *context, {slotIndex, generation});
                        executionResult = context->Execute();
                    }
                    elapsedMilliseconds = Scripting::FinishExecutionWatch(watch);
                    context->SetUserData(nullptr, Scripting::kExecutionWatchUserDataType);
                }
                if (executionResult != asEXECUTION_FINISHED || watch.bTimedOut)
                {
                    // Unprepare の後は関数が捨てられ得るので、ログに使う名前と例外の中身をここで写す
                    const char* name = function->GetName();
                    functionName = name != nullptr ? name : "";
                }
                if (executionResult == asEXECUTION_EXCEPTION)
                {
                    exceptionLine = context->GetExceptionLineNumber();
                    const char* text = context->GetExceptionString();
                    exceptionText = text != nullptr ? text : "";
                }
            }
            catch (...)
            {
                executionResult = asEXECUTION_ERROR;
            }

            // 関数とオブジェクトの参照を離す（再読込で古いモジュールを捨てられるように）
            try
            {
                context->SetUserData(nullptr, Scripting::kExecutionWatchUserDataType);
                if (context->GetState() == asEXECUTION_SUSPENDED)
                {
                    // 中断した呼び出しを終了し、この呼び出しだけが持つ引数への参照も離す。
                    context->Abort();
                }
                context->Unprepare();
            }
            catch (...)
            {
            }

            if (executionResult == asEXECUTION_FINISHED && !watch.bTimedOut)
            {
                return EScriptRuntimeResult::Success;
            }

            BindingSlot* failedSlot = FindSlotAfterCall(slotIndex, generation);
            try
            {
                if (watch.bTimedOut)
                {
                    const Container::String path =
                        failedSlot != nullptr ? failedSlot->Component->ScriptPath.Get() : Container::String();
                    const Container::String className =
                        failedSlot != nullptr ? failedSlot->Component->ScriptClassName.Get() : Container::String();
                    Scripting::LogScriptTimeout(path.c_str(), className.c_str(), functionName.c_str(), watch,
                                                elapsedMilliseconds);
                }
                else if (executionResult == asEXECUTION_EXCEPTION)
                {
                    LogException(failedSlot, functionName.c_str(), exceptionLine, exceptionText.c_str());
                }
            }
            catch (...)
            {
            }
            FaultBinding(slotIndex, generation);
            return EScriptRuntimeResult::ExecutionFailed;
        }

        // 呼び出し中に Component のハンドルが書き換わっても、呼び出し前の世代だけを再開する。
        EScriptRuntimeResult InvokeTick(ScriptBindingHandle owner, asIScriptFunction* function, float deltaSeconds,
                                        bool bFixed)
        {
            // FixedTick がない場合も Invoke は成功を返す。
            const EScriptRuntimeResult result = Invoke(owner.SlotIndex, function, deltaSeconds, true);
            const BindingSlot* slot = FindSlotAfterCall(owner.SlotIndex, owner.Generation);
            if (result != EScriptRuntimeResult::Success || slot == nullptr || slot->bFaulted)
            {
                return result;
            }

            try
            {
                if (bFixed)
                {
                    m_Coroutines.ResumeFixed(owner);
                }
                else
                {
                    const Engine::TimeSystem* timeSystem = m_BindingContext.GetTimeSystem();
                    const float realDeltaSeconds = timeSystem != nullptr ? timeSystem->GetFrameTimes().Unscaled : deltaSeconds;
                    m_Coroutines.ResumeFrame(owner, deltaSeconds, realDeltaSeconds);
                }
            }
            catch (...)
            {
                // 再開の失敗は Tick・FixedTick の結果や束縛の故障状態に反映しない。
                NORVES_LOG_ERROR("Scripting", "コルーチンを再開できません（束縛番号 %u）", owner.SlotIndex);
            }
            return result;
        }

        void ReturnAvailableSlot(uint32_t slotIndex)
        {
            if (m_BindingStorage != nullptr)
            {
                m_BindingStorage->FreeSlots.push_back(slotIndex);
            }
        }

        bool ReleaseSlot(uint32_t slotIndex, bool bInvokeEndPlay, bool bRecycleSlot = true)
        {
            if (m_BindingStorage->Slots[slotIndex].Component == nullptr)
            {
                return true;
            }

            const uint32_t generation = m_BindingStorage->Slots[slotIndex].Generation;
            {
                BindingSlot& endPlaySlot = m_BindingStorage->Slots[slotIndex];
                if (bInvokeEndPlay && endPlaySlot.Object != nullptr && endPlaySlot.EndPlay != nullptr &&
                    !endPlaySlot.bFaulted && endPlaySlot.Component->bBegunPlay)
                {
                    Invoke(slotIndex, endPlaySlot.EndPlay, 0.0f, false);
                    // EndPlay の中で同じ束縛が先に解放されていれば、ここでは何もしない
                    if (FindSlotAfterCall(slotIndex, generation) == nullptr)
                    {
                        return true;
                    }
                }
            }

            m_Coroutines.AbortOwnedBy({slotIndex, generation});
            // EndPlay や停止時の破棄子で配列が移動したり、同じ束縛が解放されたりする。
            BindingSlot* currentSlot = FindSlotAfterCall(slotIndex, generation);
            if (currentSlot == nullptr)
            {
                return true;
            }
            BindingSlot& slot = *currentSlot;
            Component::ScriptComponent* component = slot.Component;
            asIScriptObject* object = slot.Object;
            asIScriptContext* context = slot.Context;
            Scripting::ScriptModuleLease moduleLease = std::exchange(slot.ModuleLease, {});
            slot.Object = nullptr;
            slot.Type = nullptr;
            slot.BeginPlay = nullptr;
            slot.Tick = nullptr;
            slot.EndPlay = nullptr;
            slot.FixedTick = nullptr;
            slot.Context = nullptr;

            if (component->m_BindingHandle.SlotIndex == slotIndex &&
                component->m_BindingHandle.Generation == slot.Generation)
            {
                component->m_BindingHandle.Reset();
            }
            slot.Component = nullptr;
            slot.bFaulted = false;
            const uint32_t activeBindingCount = m_EngineOwner.GetDiagnostics().ActiveBindingCount;
            m_EngineOwner.SetActiveBindingCount(activeBindingCount > 0 ? activeBindingCount - 1 : 0);
            // 源への通知で別の束縛や購読が変わっても、以後は slot の参照を使わない。
            m_BindingContext.RemoveSubscriptionsOwnedBy(slotIndex);
            if (bRecycleSlot)
            {
                ReturnAvailableSlot(slotIndex);
            }

            bool bPhysicalCleanupSucceeded = true;
            if (object != nullptr)
            {
                try
                {
                    object->Release();
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "束縛のオブジェクトを解放できません");
                    bPhysicalCleanupSucceeded = false;
                }
            }
            if (context != nullptr)
            {
                // 実行中の呼び出し（入れ子の解放）は自分の参照を持っているので、ここでは slot の分だけ返す
                try
                {
                    context->Release();
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime のコンテキストを解放できません");
                    bPhysicalCleanupSucceeded = false;
                }
            }
            if (moduleLease.IsValid() && !m_ModuleCache.Release(moduleLease))
            {
                bPhysicalCleanupSucceeded = false;
            }
            return bPhysicalCleanupSucceeded;
        }

        /// 再読込の EndPlay・BeginPlay を slot のコンテキストで呼ぶ（時間の上限も同じに付く）
        EScriptRuntimeResult InvokeReloadLifecycle(uint32_t slotIndex, asIScriptFunction* function) noexcept
        {
            try
            {
                return Invoke(slotIndex, function, 0.0f, false);
            }
            catch (...)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
        }

        bool ReleaseReloadObject(BindingSlot& slot) noexcept
        {
            asIScriptObject* object = slot.Object;
            if (object == nullptr)
            {
                return true;
            }

            slot.Object = nullptr;
            try
            {
                object->Release();
                return true;
            }
            catch (...)
            {
                NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload object release failed");
                return false;
            }
        }

        bool DiscardReloadModule(BindingSlot& slot) noexcept
        {
            // Invoke で旧関数とオブジェクトの参照を外したコンテキストは再利用する。
            slot.Type = nullptr;
            slot.BeginPlay = nullptr;
            slot.Tick = nullptr;
            slot.EndPlay = nullptr;
            slot.FixedTick = nullptr;

            return !slot.ModuleLease.IsValid() || m_ModuleCache.Release(slot.ModuleLease);
        }

        bool ReleaseCompiledCandidate(CompiledBindingCandidate& candidate) noexcept
        {
            if (candidate.bTransferred)
            {
                return true;
            }

            asIScriptObject* object = candidate.Object;
            candidate.Object = nullptr;
            candidate.Type = nullptr;
            candidate.BeginPlay = nullptr;
            candidate.Tick = nullptr;
            candidate.EndPlay = nullptr;
            candidate.FixedTick = nullptr;

            bool bCleanupSucceeded = true;
            if (object != nullptr)
            {
                try
                {
                    object->Release();
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "再読込の候補のオブジェクトを解放できません");
                    bCleanupSucceeded = false;
                }
            }

            if (candidate.ModuleLease.IsValid() && !m_ModuleCache.Release(candidate.ModuleLease))
            {
                bCleanupSucceeded = false;
            }
            return bCleanupSucceeded;
        }

        class ReloadCandidateTransaction final
        {
        public:
            ReloadCandidateTransaction(
                Impl& runtime,
                Container::VariableArray<Container::TUniquePtr<CompiledBindingCandidate>>& candidates)
                : m_Runtime(runtime)
                , m_Candidates(candidates)
            {
            }

            ~ReloadCandidateTransaction()
            {
                if (!m_bCommitted)
                {
                    Rollback();
                }
            }

            EScriptRuntimeResult StageSources()
            {
                const Scripting::ScriptSourcePollBatch& batch = m_Runtime.m_PollBatch;
                m_SourceLeases.resize(batch.Sources.size());
                for (const Scripting::ScriptSourceChange& change : batch.Changes)
                {
                    Scripting::ScriptModuleLease& lease = m_SourceLeases[change.SourceIndex];
                    if (lease.IsValid())
                    {
                        continue;
                    }

                    const EScriptRuntimeResult result = m_Runtime.AcquireBindingModule(
                        batch.Sources[change.SourceIndex], change.ScriptClassName.c_str(), lease);
                    if (result != EScriptRuntimeResult::Success)
                    {
                        return result;
                    }
                }
                return EScriptRuntimeResult::Success;
            }

            const Scripting::ScriptModuleLease& GetSourceLease(uint32_t sourceIndex) const
            {
                return m_SourceLeases[sourceIndex];
            }

            bool ReleaseSources() noexcept
            {
                bool bSucceeded = true;
                for (Scripting::ScriptModuleLease& lease : m_SourceLeases)
                {
                    if (lease.IsValid() && !m_Runtime.m_ModuleCache.Release(lease))
                    {
                        bSucceeded = false;
                    }
                }
                m_SourceLeases.clear();
                return bSucceeded;
            }

            bool Rollback() noexcept
            {
                if (m_bRollbackCompleted)
                {
                    return m_bRollbackSucceeded;
                }

                m_bRollbackCompleted = true;
                for (const Container::TUniquePtr<CompiledBindingCandidate>& candidate : m_Candidates)
                {
                    if (candidate != nullptr && !m_Runtime.ReleaseCompiledCandidate(*candidate))
                    {
                        NORVES_LOG_ERROR("Scripting", "再読込の候補を解放できません");
                        m_bRollbackSucceeded = false;
                    }
                }
                m_bRollbackSucceeded = ReleaseSources() && m_bRollbackSucceeded;
                return m_bRollbackSucceeded;
            }

            void Commit()
            {
                m_bCommitted = true;
            }

        private:
            Impl& m_Runtime;
            Container::VariableArray<Container::TUniquePtr<CompiledBindingCandidate>>& m_Candidates;
            Container::VariableArray<Scripting::ScriptModuleLease> m_SourceLeases;
            bool m_bCommitted = false;
            bool m_bRollbackCompleted = false;
            bool m_bRollbackSucceeded = true;
        };

        EScriptRuntimeResult StageReloadCandidate(
            const Scripting::ScriptSourceChange& change,
            const Scripting::ScriptSourceSnapshot& source,
            const Scripting::ScriptModuleLease& sourceLease,
            uint32_t freshGeneration,
            CompiledBindingCandidate& outCandidate)
        {
            if (m_BindingStorage == nullptr || change.SlotIndex >= m_BindingStorage->Slots.size())
            {
                return EScriptRuntimeResult::BindFailed;
            }

            const BindingSlot& liveSlot = m_BindingStorage->Slots[change.SlotIndex];
            if (liveSlot.Component == nullptr || liveSlot.Object == nullptr || liveSlot.Generation != change.Generation)
            {
                return EScriptRuntimeResult::BindFailed;
            }

            asIScriptEngine* engine = m_EngineOwner.GetEngine();
            if (engine == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }

            outCandidate.Runtime = this;
            outCandidate.SlotIndex = change.SlotIndex;
            outCandidate.PreviousGeneration = change.Generation;
            outCandidate.FreshGeneration = freshGeneration;
            if (!m_ModuleCache.AddRef(sourceLease, outCandidate.ModuleLease))
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
            asIScriptModule* module = m_ModuleCache.GetModule(outCandidate.ModuleLease);
            if (module == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }

            outCandidate.Type = module->GetTypeInfoByName(change.ScriptClassName.c_str());
            const ScriptClassMethods methods = ResolveClassMethods(outCandidate.Type);
            outCandidate.BeginPlay = methods.BeginPlay;
            outCandidate.Tick = methods.Tick;
            outCandidate.EndPlay = methods.EndPlay;
            outCandidate.FixedTick = methods.FixedTick;
            if (outCandidate.Type == nullptr || outCandidate.Tick == nullptr ||
                !HasPublicDefaultConstructor(outCandidate.Type))
            {
                return EScriptRuntimeResult::BindFailed;
            }

            if (!CreateBindingObject(*engine, *outCandidate.Type, source.LogicalPath.c_str(),
                                     change.ScriptClassName.c_str(), outCandidate.Object))
            {
                return EScriptRuntimeResult::BindFailed;
            }
            if (outCandidate.Object == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }

            outCandidate.NormalizedComponentPath = source.LogicalPath;
            outCandidate.TrackerApproval.SlotIndex = change.SlotIndex;
            outCandidate.TrackerApproval.PreviousGeneration = change.Generation;
            outCandidate.TrackerApproval.Generation = freshGeneration;
            outCandidate.TrackerApproval.ApprovedPropertyPath = source.LogicalPath;
            outCandidate.TrackerApproval.ApprovedClassName = change.ScriptClassName;
            outCandidate.TrackerApproval.ApprovedLogicalPath = source.LogicalPath;
            outCandidate.TrackerApproval.ApprovedContentHash = source.ContentHash;
            return EScriptRuntimeResult::Success;
        }

        class BindingCandidateTransaction final
        {
        public:
            BindingCandidateTransaction(
                Impl& runtime,
                Component::ScriptComponent& component,
                ScriptBindingHandle& outputHandle)
                : m_Runtime(runtime)
                , m_Component(component)
                , m_OutputHandle(outputHandle)
                , m_OutputHandleBefore(outputHandle)
                , m_ComponentHandleBefore(component.m_BindingHandle)
            {
            }

            ~BindingCandidateTransaction()
            {
                if (!m_bCommitted)
                {
                    Rollback();
                }
            }

            void ReserveSlot(uint32_t slotIndex)
            {
                m_SlotIndex = slotIndex;
                m_bSlotReserved = true;
            }

            EScriptRuntimeResult AcquireModule(
                const Scripting::ScriptSourceSnapshot& source, const char* className, asIScriptModule*& outModule)
            {
                const EScriptRuntimeResult result = m_Runtime.AcquireBindingModule(source, className, m_ModuleLease);
                outModule = result == EScriptRuntimeResult::Success
                    ? m_Runtime.m_ModuleCache.GetModule(m_ModuleLease)
                    : nullptr;
                return result;
            }

            void SetObject(asIScriptObject* object)
            {
                m_Object = object;
            }

            void MarkSlotInitialized(BindingSlot& slot)
            {
                slot.ModuleLease = std::exchange(m_ModuleLease, {});
                m_bSlotInitialized = true;
                m_Object = nullptr;
            }

            void Commit()
            {
                m_bCommitted = true;
            }

        private:
            void Rollback() noexcept
            {
                try
                {
                    if (m_bSlotInitialized)
                    {
                        m_Runtime.ReleaseSlot(m_SlotIndex, false);
                    }
                    else
                    {
                        asIScriptObject* object = m_Object;
                        m_Object = nullptr;
                        if (object != nullptr)
                        {
                            try
                            {
                                object->Release();
                            }
                            catch (...)
                            {
                                NORVES_LOG_ERROR("Scripting", "初回の束縛の候補のオブジェクトを解放できません");
                            }
                        }
                        if (m_ModuleLease.IsValid())
                        {
                            m_Runtime.m_ModuleCache.Release(m_ModuleLease);
                        }
                        if (m_bSlotReserved)
                        {
                            m_Runtime.ReturnAvailableSlot(m_SlotIndex);
                        }
                    }

                    m_Component.m_BindingHandle = m_ComponentHandleBefore;
                    m_OutputHandle = m_OutputHandleBefore;
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "束縛の候補を巻き戻せません");
                }
            }

            Impl& m_Runtime;
            Component::ScriptComponent& m_Component;
            ScriptBindingHandle& m_OutputHandle;
            ScriptBindingHandle m_OutputHandleBefore;
            ScriptBindingHandle m_ComponentHandleBefore;
            Scripting::ScriptModuleLease m_ModuleLease;
            asIScriptObject* m_Object = nullptr;
            uint32_t m_SlotIndex = ScriptBindingHandle::InvalidSlotIndex;
            bool m_bSlotReserved = false;
            bool m_bSlotInitialized = false;
            bool m_bCommitted = false;
        };

        Scripting::ScriptBindingContext m_BindingContext;
        Scripting::AngelScriptEngineOwner m_EngineOwner;
        Scripting::ScriptModuleCache m_ModuleCache;
        /// 大域変数の初期化中に同じモジュールを再びビルドしないよう、ビルド中の鍵を保持する。
        Container::VariableArray<BuildingModuleKey> m_BuildingModules;
        Container::TUniquePtr<BindingStorage> m_BindingStorage;
        Scripting::ScriptSourceTracker m_SourceTracker;
        Scripting::ScriptSourcePollBatch m_PollBatch;
        Container::VariableArray<Scripting::ScriptSourceBindingView> m_BindingViews;
        /// 実行の上限（初期化の前に設定でき、Shutdown・再初期化をまたいで残る）
        ScriptExecutionLimits m_ExecutionLimits;
        uint32_t m_ExecutionLimitsGeneration = 0;
        uint32_t m_MaxCoroutines = Scripting::ScriptCoroutineScheduler::kDefaultMaxCoroutines;
        Scripting::ScriptCoroutineScheduler m_Coroutines;
        /// エンジンが入れ子で借りるコンテキストの見張り。借りた順の逆に返る
        static constexpr uint32_t kMaxEngineWatchDepth = 32;
        Scripting::ScriptExecutionWatch m_EngineWatches[kMaxEngineWatchDepth];
        uint32_t m_EngineWatchDepth = 0;
        EngineExecutionState m_EngineExecution;
        uint32_t m_LastIssuedBindingGeneration = 0;
        // 初回の初期化前は作成スレッド、終了後は直近の初期化スレッドで上限を設定する。
        Thread::Thread::ThreadId m_OwnerThreadId = Thread::Thread::GetCurrentThreadId();
        bool m_bOwnerThreadCaptured = false;
        bool m_bInitialized = false;
        bool m_bCleanupPending = false;
        bool m_bDeliveringEvents = false;
#if NORVES_ENABLE_LOGGING
        bool m_bReloadPausedForReplay = false;
#endif
    };

    bool ScriptBindingHandle::IsValid() const
    {
        return SlotIndex != InvalidSlotIndex;
    }

    void ScriptBindingHandle::Reset()
    {
        SlotIndex = InvalidSlotIndex;
        Generation = 0;
    }

    ScriptRuntime::ScriptRuntime()
        : m_Impl(MakeUnique<Impl>())
    {
    }

    ScriptRuntime::~ScriptRuntime()
    {
        m_Impl->CleanupForDestruction();
    }

    EScriptRuntimeResult ScriptRuntime::Initialize(World& world)
    {
        return Initialize(world, nullptr);
    }

    EScriptRuntimeResult ScriptRuntime::Initialize(World& world, Environment::EnvironmentSystem* environment)
    {
        return Initialize(world, ScriptRuntimeServices{.Environment = environment});
    }

    EScriptRuntimeResult ScriptRuntime::Initialize(World& world, const ScriptRuntimeServices& services)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (m_Impl->m_bInitialized || m_Impl->m_bCleanupPending)
            {
                return EScriptRuntimeResult::AlreadyInitialized;
            }
            m_Impl->CaptureOwnerThread();
            m_Impl->m_bCleanupPending = true;

            if (!m_Impl->m_EngineOwner.Initialize())
            {
                const EScriptRuntimeResult ownerResult = m_Impl->m_EngineOwner.GetDiagnostics().LastResult;
                if (!m_Impl->m_EngineOwner.OwnsGlobalAllocator())
                {
                    m_Impl->ClearLifecycleState();
                }
                if (ownerResult == EScriptRuntimeResult::ExecutionFailed)
                {
                    return EScriptRuntimeResult::ExecutionFailed;
                }
                m_Impl->SetResult(EScriptRuntimeResult::LoadFailed);
                return EScriptRuntimeResult::LoadFailed;
            }

            const auto failInitialization = [this]()
            {
                m_Impl->m_Coroutines.Shutdown();
                m_Impl->m_ModuleCache.Shutdown();
                if (!m_Impl->m_EngineOwner.Shutdown())
                {
                    return EScriptRuntimeResult::ExecutionFailed;
                }
                m_Impl->ClearLifecycleState();
                m_Impl->SetResult(EScriptRuntimeResult::LoadFailed);
                return EScriptRuntimeResult::LoadFailed;
            };

            asIScriptEngine* engine = m_Impl->m_EngineOwner.GetEngine();
            m_Impl->m_ModuleCache.Initialize(*engine);
            m_Impl->m_Coroutines.Initialize(*engine, m_Impl->m_BindingContext, *m_Impl);
            if (!m_Impl->m_Coroutines.SetMaxCoroutines(m_Impl->m_MaxCoroutines) ||
                !m_Impl->ApplyStackLimit() ||
                engine->SetContextCallbacks(
                    Impl::RequestEngineContext, Impl::ReturnEngineContext, m_Impl.get()) < 0 ||
                !m_Impl->RegisterTypes())
            {
                return failInitialization();
            }

            m_Impl->m_SourceTracker.Reset();
#if NORVES_ENABLE_LOGGING
            m_Impl->m_bReloadPausedForReplay = false;
#endif
            m_Impl->m_PollBatch.Reset();
            m_Impl->m_BindingViews.clear();
            // 束ねた World の順序付きの系に ScriptComponent の本体を載せる（別の World の ScriptComponent は束ねられないので呼ばない）
            Component::ScriptComponent::RegisterTick(world);
            // 固定ステップの段 FixedTick の系。段の中は登録の順に走り、ここはモジュールの導入（物理の系の登録）より前なので、
            // スクリプトの FixedTick は物理の Physics.CharacterFixed・Physics.FixedStep より先に走る。登録できなければ初期化は失敗する
            if (!Component::ScriptComponent::RegisterFixedTick(world))
            {
                return failInitialization();
            }
            // 段の実行中は系を足せないため、最初の購読が Tick や FixedTick からでも配送できるよう先に登録する。
            if (!Scripting::ScriptBindingContext::EnsureEventDeliverySystem(world))
            {
                return failInitialization();
            }
            m_Impl->m_BindingContext.SetWorld(&world);
            m_Impl->m_BindingContext.SetServices(services);
            m_Impl->m_BindingContext.SetShuttingDown(false);
            m_Impl->m_BindingContext.ResetTime();
            m_Impl->m_bInitialized = true;
            m_Impl->SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
        }
        catch (...)
        {
            m_Impl->m_Coroutines.Shutdown();
            m_Impl->m_ModuleCache.Shutdown();
            if (m_Impl->m_EngineOwner.OwnsGlobalAllocator())
            {
                try
                {
                    m_Impl->Cleanup();
                }
                catch (...)
                {
                }
            }
            else
            {
                m_Impl->ClearLifecycleState();
            }
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::RegisterModuleBindings(Module::IModule& module)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                m_Impl->SetResult(EScriptRuntimeResult::NotInitialized);
                return EScriptRuntimeResult::NotInitialized;
            }

            const char* name = module.GetName();
            if (name == nullptr)
            {
                name = "";
            }
            asIScriptEngine* engine = m_Impl->m_EngineOwner.GetEngine();
            Scripting::AngelScriptBindingRegistry registry(*engine, name);
            module.RegisterScriptBindings(registry);

            const uint32_t failureCount = registry.GetFailureCount();
            if (failureCount > 0)
            {
                NORVES_LOG_ERROR("Scripting", "モジュール「%s」のスクリプト束縛を登録できませんでした（失敗件数 %u）",
                                 name, failureCount);
                m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                return EScriptRuntimeResult::BindFailed;
            }

            m_Impl->SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::Shutdown()
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized && !m_Impl->m_bCleanupPending)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            return m_Impl->Cleanup();
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::BeginFrameMaintenance(float deltaSeconds)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }

            m_Impl->m_BindingContext.BeginFrame(deltaSeconds);

            // 同じ入力を再生したときに結果が変わらないよう、再生中はソースの変更検査と再読込を止める。
            const Input::InputSystem* inputSystem = m_Impl->m_BindingContext.GetInputSystem();
            const bool pauseReload = inputSystem != nullptr && inputSystem->IsLiveInputBlocked();
#if NORVES_ENABLE_LOGGING
            if (pauseReload != m_Impl->m_bReloadPausedForReplay)
            {
                m_Impl->m_bReloadPausedForReplay = pauseReload;
                LOG_INFO(pauseReload ? "入力の再生中はスクリプトの再読込を停止します"
                                     : "入力の再生が終了したのでスクリプトの再読込を再開します");
            }
#endif
            if (pauseReload || m_Impl->m_BindingStorage == nullptr)
            {
                m_Impl->SetResult(EScriptRuntimeResult::Success);
                return EScriptRuntimeResult::Success;
            }

            m_Impl->m_BindingViews.clear();
            uint32_t liveCount = 0;
            for (const Impl::BindingSlot& slot : m_Impl->m_BindingStorage->Slots)
            {
                if (slot.Component != nullptr && slot.Object != nullptr)
                {
                    ++liveCount;
                }
            }
            if (liveCount == 0)
            {
                m_Impl->SetResult(EScriptRuntimeResult::Success);
                return EScriptRuntimeResult::Success;
            }

            m_Impl->m_BindingViews.reserve(liveCount);
            for (uint32_t slotIndex = 0; slotIndex < m_Impl->m_BindingStorage->Slots.size(); ++slotIndex)
            {
                const Impl::BindingSlot& slot = m_Impl->m_BindingStorage->Slots[slotIndex];
                if (slot.Component == nullptr || slot.Object == nullptr)
                {
                    continue;
                }

                Scripting::ScriptSourceBindingView view;
                view.SlotIndex = slotIndex;
                view.Generation = slot.Generation;
                view.ScriptPath = Container::StringView(slot.Component->ScriptPath.Get());
                view.ScriptClassName = Container::StringView(slot.Component->ScriptClassName.Get());
                m_Impl->m_BindingViews.push_back(view);
            }

            const Scripting::EScriptSourcePollResult pollResult = m_Impl->m_SourceTracker.Poll(
                deltaSeconds,
                Container::Span<const Scripting::ScriptSourceBindingView>(
                    m_Impl->m_BindingViews.data(), m_Impl->m_BindingViews.size()),
                m_Impl->m_PollBatch);
            if (pollResult == Scripting::EScriptSourcePollResult::NotDue ||
                pollResult == Scripting::EScriptSourcePollResult::NoChanges)
            {
                m_Impl->SetResult(EScriptRuntimeResult::Success);
                return EScriptRuntimeResult::Success;
            }

            const uint32_t dirtyCount = static_cast<uint32_t>(m_Impl->m_PollBatch.Changes.size());
            for (const Scripting::ScriptSourceChange& change : m_Impl->m_PollBatch.Changes)
            {
                if (change.SourceIndex >= m_Impl->m_PollBatch.Sources.size() ||
                    m_Impl->m_PollBatch.Sources[change.SourceIndex].Result !=
                        Scripting::EScriptSourceReadResult::Success)
                {
                    m_Impl->m_SourceTracker.RejectBatch(m_Impl->m_PollBatch.Fingerprint);
                    m_Impl->SetResult(EScriptRuntimeResult::LoadFailed);
                    return EScriptRuntimeResult::LoadFailed;
                }
            }

            if (dirtyCount > ~uint32_t{0} - m_Impl->m_LastIssuedBindingGeneration ||
                m_Impl->m_EngineOwner.GetDiagnostics().ReloadGeneration == ~uint64_t{0})
            {
                m_Impl->m_SourceTracker.RejectBatch(m_Impl->m_PollBatch.Fingerprint);
                m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                return EScriptRuntimeResult::BindFailed;
            }

            Container::VariableArray<Container::TUniquePtr<Impl::CompiledBindingCandidate>> candidates;
            Container::VariableArray<Scripting::ScriptSourceApproval> approvals;
            Container::VariableArray<EScriptRuntimeResult> lifecycleResults;
            candidates.reserve(dirtyCount);
            approvals.reserve(dirtyCount);
            lifecycleResults.reserve(dirtyCount);
            Impl::ReloadCandidateTransaction transaction(*m_Impl, candidates);
            const auto failStaging = [&](EScriptRuntimeResult result)
            {
                if (!transaction.Rollback())
                {
                    result = EScriptRuntimeResult::ExecutionFailed;
                }
                if (result == EScriptRuntimeResult::LoadFailed ||
                    result == EScriptRuntimeResult::CompileFailed ||
                    result == EScriptRuntimeResult::BindFailed)
                {
                    m_Impl->m_SourceTracker.RejectBatch(m_Impl->m_PollBatch.Fingerprint);
                }
                m_Impl->SetResult(result);
                return result;
            };

            // 候補のコンストラクタからの入れ子の束縛と番号が重ならないよう、候補の全世代を先に確保する。
            const uint32_t firstFreshGeneration = m_Impl->m_LastIssuedBindingGeneration + 1;
            m_Impl->m_LastIssuedBindingGeneration += dirtyCount;

            // 変更のあるソースごとに一度だけモジュールを取得し、各候補はその参照を一つずつ増やす。
            const EScriptRuntimeResult sourceResult = transaction.StageSources();
            if (sourceResult != EScriptRuntimeResult::Success)
            {
                return failStaging(sourceResult);
            }
            for (uint32_t candidateIndex = 0; candidateIndex < dirtyCount; ++candidateIndex)
            {
                const Scripting::ScriptSourceChange& change = m_Impl->m_PollBatch.Changes[candidateIndex];
                const Scripting::ScriptSourceSnapshot& source = m_Impl->m_PollBatch.Sources[change.SourceIndex];
                Container::TUniquePtr<Impl::CompiledBindingCandidate> candidate =
                    Container::MakeUnique<Impl::CompiledBindingCandidate>();
                candidates.push_back(std::move(candidate));
                const EScriptRuntimeResult stageResult = m_Impl->StageReloadCandidate(
                    change,
                    source,
                    transaction.GetSourceLease(change.SourceIndex),
                    firstFreshGeneration + candidateIndex,
                    *candidates.back());
                if (stageResult != EScriptRuntimeResult::Success)
                {
                    return failStaging(stageResult);
                }

                approvals.push_back(candidates.back()->TrackerApproval);
            }

            if (!transaction.ReleaseSources() ||
                !m_Impl->m_SourceTracker.CanApproveBatch(
                    Container::Span<const Scripting::ScriptSourceApproval>(approvals.data(), approvals.size())))
            {
                return failStaging(EScriptRuntimeResult::ExecutionFailed);
            }

            bool bLifecycleFailed = false;
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                const Impl::BindingSlot* slot =
                    m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration);
                const EScriptRuntimeResult lifecycleResult =
                    slot != nullptr && slot->EndPlay != nullptr && !slot->bFaulted && slot->Component->bBegunPlay
                    ? m_Impl->InvokeReloadLifecycle(candidate->SlotIndex, slot->EndPlay)
                    : EScriptRuntimeResult::Success;
                lifecycleResults.push_back(lifecycleResult);
                bLifecycleFailed = bLifecycleFailed || lifecycleResult != EScriptRuntimeResult::Success;
            }

            // 全候補の EndPlay が終わってから、旧オブジェクトを参照するコルーチンを止める。
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                if (m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration) != nullptr)
                {
                    m_Impl->m_Coroutines.AbortOwnedBy({candidate->SlotIndex, candidate->PreviousGeneration});
                }
            }

            // 旧オブジェクトを解放する前に、故障した束縛も含めて新しいオブジェクトに値を引き継ぐ。
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                const Impl::BindingSlot* slot =
                    m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration);
                if (slot == nullptr || slot->Object == nullptr || candidate->Object == nullptr)
                {
                    continue;
                }

#if NORVES_ENABLE_LOGGING
                const Container::String path = slot->Component->ScriptPath.Get();
                const Container::String className = slot->Component->ScriptClassName.Get();
#endif
                [[maybe_unused]] const Scripting::ScriptReloadStateResult state =
                    Scripting::CopyMatchingScriptState(*slot->Object, *candidate->Object);
                NORVES_LOG_INFO("Scripting", "SCRIPT_RELOAD_STATE path=%s class=%s copied=%u type_mismatch=%u",
                                path.c_str(), className.c_str(), state.CopiedCount, state.TypeMismatchCount);
            }

            bool bRetireFailed = false;
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                if (m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration) != nullptr)
                {
                    m_Impl->m_BindingContext.RemoveSubscriptionsOwnedBy(candidate->SlotIndex);
                }
                if (Impl::BindingSlot* slot =
                    m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration))
                {
                    bRetireFailed = !m_Impl->ReleaseReloadObject(*slot) || bRetireFailed;
                }
            }
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                if (Impl::BindingSlot* slot =
                    m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration))
                {
                    bRetireFailed = !m_Impl->DiscardReloadModule(*slot) || bRetireFailed;
                }
            }

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                Impl::BindingSlot* liveSlot =
                    m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->PreviousGeneration);
                if (liveSlot == nullptr)
                {
                    continue;
                }
                Impl::BindingSlot& slot = *liveSlot;
                slot.Object = candidate->Object;
                slot.Type = candidate->Type;
                slot.BeginPlay = candidate->BeginPlay;
                slot.Tick = candidate->Tick;
                slot.EndPlay = candidate->EndPlay;
                slot.FixedTick = candidate->FixedTick;
                slot.ModuleLease = std::exchange(candidate->ModuleLease, {});
                slot.Generation = candidate->FreshGeneration;
                slot.bFaulted = false;
                slot.Component->m_BindingHandle.SlotIndex = candidate->SlotIndex;
                slot.Component->m_BindingHandle.Generation = candidate->FreshGeneration;
                candidate->Object = nullptr;
                candidate->Type = nullptr;
                candidate->BeginPlay = nullptr;
                candidate->Tick = nullptr;
                candidate->EndPlay = nullptr;
                candidate->FixedTick = nullptr;
                candidate->bTransferred = true;
            }

            // EndPlay で解除された束縛の承認は、追跡表からも削除されている
            approvals.clear();
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                if (!candidate->bTransferred)
                {
                    continue;
                }
                m_Impl->m_BindingStorage->Slots[candidate->SlotIndex].Component->ScriptPath =
                    std::move(candidate->NormalizedComponentPath);
                approvals.push_back(std::move(candidate->TrackerApproval));
            }
            m_Impl->m_SourceTracker.ApproveBatch(
                Container::Span<Scripting::ScriptSourceApproval>(approvals.data(), approvals.size()));
            m_Impl->m_EngineOwner.SetReloadGeneration(
                m_Impl->m_EngineOwner.GetDiagnostics().ReloadGeneration + 1);

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                const Impl::BindingSlot* slot = candidate->bTransferred
                    ? m_Impl->FindSlotAfterCall(candidate->SlotIndex, candidate->FreshGeneration)
                    : nullptr;
                if (slot == nullptr)
                {
                    continue;
                }
                const EScriptRuntimeResult lifecycleResult = m_Impl->InvokeReloadLifecycle(
                    candidate->SlotIndex, slot->BeginPlay);
                if (lifecycleResult != EScriptRuntimeResult::Success)
                {
                    m_Impl->FaultBinding(candidate->SlotIndex, candidate->FreshGeneration);
                    bLifecycleFailed = true;
                }
            }

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                bRetireFailed = !m_Impl->ReleaseCompiledCandidate(*candidate) || bRetireFailed;
            }
            transaction.Commit();
            const EScriptRuntimeResult result = bLifecycleFailed || bRetireFailed
                ? EScriptRuntimeResult::ExecutionFailed
                : EScriptRuntimeResult::Success;
            m_Impl->SetResult(result);
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::DeliverPendingEvents()
    {
        if (!m_Impl->IsOwnerThread())
        {
            return EScriptRuntimeResult::WrongThread;
        }
        if (!m_Impl->m_bInitialized)
        {
            return EScriptRuntimeResult::NotInitialized;
        }
        if (m_Impl->m_bDeliveringEvents || m_Impl->m_BindingContext.IsShuttingDown() || asGetActiveContext() != nullptr)
        {
            return EScriptRuntimeResult::Success;
        }

        struct DeliveryScope
        {
            bool& Active;
            ~DeliveryScope() { Active = false; }
        };
        DeliveryScope delivery{m_Impl->m_bDeliveringEvents};
        m_Impl->m_bDeliveringEvents = true;

        try
        {
            m_Impl->m_BindingContext.PollEventSources();
            const auto events = m_Impl->m_BindingContext.TakePendingEvents();

            EScriptRuntimeResult result = EScriptRuntimeResult::Success;
            for (const Scripting::PendingScriptEvent& pending : events)
            {
                const auto* subscription = m_Impl->m_BindingContext.FindSubscription(pending.SubscriptionId);
                if (subscription == nullptr)
                {
                    continue;
                }
                const ScriptBindingHandle owner = subscription->Owner;
                const Impl::BindingSlot* slot = m_Impl->FindSlotAfterCall(owner.SlotIndex, owner.Generation);
                if (slot == nullptr || slot->bFaulted || slot->Object == nullptr)
                {
                    continue;
                }

                Scripting::ScriptEventValue event{
                    static_cast<int32_t>(pending.Kind), pending.Self, pending.Other,
                    Scripting::MakeScriptVector3(pending.Point), Scripting::MakeScriptVector3(pending.Normal),
                    pending.Value, pending.IntValue, std::string(pending.Name.data(), pending.Name.size())};
                // VM が Prepare で関数を保持する。解除や配列の再確保が起きるので実行後は表の参照を使わない。
                if (m_Impl->Invoke(owner.SlotIndex, subscription->Callback, 0.0f, false, &event) !=
                    EScriptRuntimeResult::Success)
                {
                    result = EScriptRuntimeResult::ExecutionFailed;
                }
            }
            if (result != EScriptRuntimeResult::Success)
            {
                m_Impl->SetResult(result);
            }
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::EndFrameMaintenance()
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            const EScriptRuntimeResult deliveryResult = DeliverPendingEvents();
            if (!m_Impl->m_bInitialized)
            {
                return deliveryResult;
            }
            NORVES_STAT_SCOPE_CATEGORY("ScriptRuntime::GarbageCollect", "Scripting");
            m_Impl->m_EngineOwner.GetEngine()->GarbageCollect(asGC_ONE_STEP);
            m_Impl->m_EngineOwner.IncrementGcStepCount();
            m_Impl->SetResult(deliveryResult);
            return deliveryResult;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::BindComponent(
        Component::ScriptComponent& component,
        ScriptBindingHandle& outHandle)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            // 後始末の走査が通過した空き番号に、解放されない束縛が作られるのを防ぐ。
            if (m_Impl->m_BindingContext.IsShuttingDown())
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            if (outHandle.IsValid() || component.m_BindingHandle.IsValid())
            {
                return EScriptRuntimeResult::InvalidArgument;
            }
            if (!component.HasFlag(OF_Initialized) || !component.bBegunPlay || component.GetOwner() == nullptr ||
                component.GetOwner()->GetWorld() != m_Impl->m_BindingContext.GetWorld() || component.GetOwner()->IsPendingDestroy())
            {
                return EScriptRuntimeResult::InvalidArgument;
            }

            Scripting::ScriptSourceSnapshot sourceSnapshot;
            if (m_Impl->m_SourceTracker.ReadSource(
                    Container::StringView(component.ScriptPath.Get()), sourceSnapshot) !=
                Scripting::EScriptSourceReadResult::Success)
            {
                m_Impl->SetResult(EScriptRuntimeResult::LoadFailed);
                return EScriptRuntimeResult::LoadFailed;
            }

            if (m_Impl->m_LastIssuedBindingGeneration == ~uint32_t{0})
            {
                m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                return EScriptRuntimeResult::BindFailed;
            }
            // 入れ子の束縛で進んだ世代番号を元の束縛が書き戻さないよう、スクリプトを呼ぶ前に発行する。
            const uint32_t nextGeneration = m_Impl->m_LastIssuedBindingGeneration + 1;
            m_Impl->m_LastIssuedBindingGeneration = nextGeneration;
            if (m_Impl->m_BindingStorage == nullptr)
            {
                m_Impl->m_BindingStorage = Container::MakeUnique<Impl::BindingStorage>();
            }

            Impl::BindingStorage& bindingStorage = *m_Impl->m_BindingStorage;
            uint32_t slotIndex = 0;
            if (!bindingStorage.FreeSlots.empty())
            {
                slotIndex = bindingStorage.FreeSlots.back();
            }
            else
            {
                if (bindingStorage.Slots.size() == ~uint32_t{0})
                {
                    m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                    return EScriptRuntimeResult::BindFailed;
                }
                slotIndex = static_cast<uint32_t>(bindingStorage.Slots.size());
                bindingStorage.Slots.reserve(bindingStorage.Slots.size() + 1);
            }

            bindingStorage.FreeSlots.reserve(bindingStorage.FreeSlots.size() + 1);
            m_Impl->m_SourceTracker.ReserveBindingCapacity(
                m_Impl->m_EngineOwner.GetDiagnostics().ActiveBindingCount + 1);
            if (!bindingStorage.FreeSlots.empty())
            {
                bindingStorage.FreeSlots.pop_back();
            }
            else
            {
                bindingStorage.Slots.push_back(Impl::BindingSlot());
            }

            Impl::BindingCandidateTransaction candidate(*m_Impl, component, outHandle);
            candidate.ReserveSlot(slotIndex);
            asIScriptEngine* engine = m_Impl->m_EngineOwner.GetEngine();
            const Container::String className = component.ScriptClassName.Get();
            asIScriptModule* module = nullptr;
            const EScriptRuntimeResult acquireResult = candidate.AcquireModule(sourceSnapshot, className.c_str(), module);
            if (acquireResult == EScriptRuntimeResult::BindFailed)
            {
                m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                return EScriptRuntimeResult::BindFailed;
            }
            if (engine == nullptr || module == nullptr)
            {
                m_Impl->SetResult(EScriptRuntimeResult::CompileFailed);
                return EScriptRuntimeResult::CompileFailed;
            }

            asITypeInfo* type = module->GetTypeInfoByName(className.c_str());
            const ScriptClassMethods methods = ResolveClassMethods(type);
            asIScriptObject* object = nullptr;
            const bool bObjectCreationSucceeded = HasPublicDefaultConstructor(type) &&
                m_Impl->CreateBindingObject(
                    *engine, *type, sourceSnapshot.LogicalPath.c_str(), className.c_str(), object);
            candidate.SetObject(object);
            if (!bObjectCreationSucceeded || methods.Tick == nullptr || object == nullptr)
            {
                m_Impl->SetResult(EScriptRuntimeResult::BindFailed);
                return EScriptRuntimeResult::BindFailed;
            }

            const Math::Vector3 ownerPosition = component.GetOwner()->GetPosition();
            Impl::BindingSlot& slot = bindingStorage.Slots[slotIndex];
            slot.Component = &component;
            slot.Object = object;
            slot.Type = type;
            slot.BeginPlay = methods.BeginPlay;
            slot.Tick = methods.Tick;
            slot.EndPlay = methods.EndPlay;
            slot.FixedTick = methods.FixedTick;
            slot.Generation = nextGeneration;
            slot.bFaulted = false;
            candidate.MarkSlotInitialized(slot);
            component.m_BindingHandle.SlotIndex = slotIndex;
            component.m_BindingHandle.Generation = nextGeneration;
            m_Impl->m_EngineOwner.SetActiveBindingCount(m_Impl->m_EngineOwner.GetDiagnostics().ActiveBindingCount + 1);

            const EScriptRuntimeResult beginResult = m_Impl->Invoke(slotIndex, methods.BeginPlay, 0.0f, false);
            const Impl::BindingSlot* currentSlot = m_Impl->FindSlotAfterCall(slotIndex, nextGeneration);
            if (currentSlot == nullptr || currentSlot->Component != &component)
            {
                // BeginPlay 中の束縛解除で解放済みなので、巻き戻しで再び触らない
                candidate.Commit();
                const EScriptRuntimeResult result = beginResult == EScriptRuntimeResult::Success
                    ? EScriptRuntimeResult::BindFailed
                    : beginResult;
                m_Impl->SetResult(result);
                return result;
            }
            if (beginResult != EScriptRuntimeResult::Success)
            {
                component.GetOwner()->SetPosition(ownerPosition);
                m_Impl->SetResult(beginResult);
                return beginResult;
            }

            Scripting::ScriptSourceApproval approval;
            approval.SlotIndex = slotIndex;
            approval.PreviousGeneration = nextGeneration;
            approval.Generation = nextGeneration;
            approval.ApprovedPropertyPath = sourceSnapshot.LogicalPath;
            approval.ApprovedClassName = component.ScriptClassName.Get();
            approval.ApprovedLogicalPath = sourceSnapshot.LogicalPath;
            approval.ApprovedContentHash = sourceSnapshot.ContentHash;
            m_Impl->m_SourceTracker.RegisterBinding(std::move(approval));
            component.ScriptPath = std::move(sourceSnapshot.LogicalPath);
            outHandle = component.m_BindingHandle;
            candidate.Commit();
            m_Impl->SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::UnbindComponent(ScriptBindingHandle& handle)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                handle.Reset();
                return EScriptRuntimeResult::NotInitialized;
            }
            Impl::BindingSlot* slot = nullptr;
            if (!m_Impl->IsValidSlot(handle, slot))
            {
                handle.Reset();
                m_Impl->SetResult(EScriptRuntimeResult::Success);
                return EScriptRuntimeResult::Success;
            }

            const uint32_t slotIndex = handle.SlotIndex;
            const uint32_t generation = slot->Generation;
            m_Impl->m_BindingStorage->FreeSlots.reserve(m_Impl->m_BindingStorage->FreeSlots.size() + 1);
            const bool bPhysicalCleanupSucceeded = m_Impl->ReleaseSlot(slotIndex, true);
            m_Impl->m_SourceTracker.UnregisterBinding(slotIndex, generation);
            handle.Reset();
            const EScriptRuntimeResult result = bPhysicalCleanupSucceeded
                ? EScriptRuntimeResult::Success
                : EScriptRuntimeResult::ExecutionFailed;
            m_Impl->SetResult(result);
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::TickComponent(const ScriptBindingHandle& handle, float deltaSeconds)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            Impl::BindingSlot* slot = nullptr;
            if (!m_Impl->IsValidSlot(handle, slot) || slot->bFaulted)
            {
                return EScriptRuntimeResult::InvalidHandle;
            }

            m_Impl->m_BindingContext.SetFrameDeltaSeconds(deltaSeconds);
            const EScriptRuntimeResult result = m_Impl->InvokeTick(handle, slot->Tick, deltaSeconds, false);
            m_Impl->SetResult(result);
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::FixedTickComponent(const ScriptBindingHandle& handle, float fixedDeltaSeconds)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            Impl::BindingSlot* slot = nullptr;
            if (!m_Impl->IsValidSlot(handle, slot) || slot->bFaulted)
            {
                return EScriptRuntimeResult::InvalidHandle;
            }
            if (slot->FixedTick == nullptr && !m_Impl->m_Coroutines.HasFixedWaiters(handle))
            {
                return EScriptRuntimeResult::Success;
            }

            EScriptRuntimeResult result;
            {
                Scripting::ScriptFixedStepScope fixedStep(m_Impl->m_BindingContext, fixedDeltaSeconds);
                result = m_Impl->InvokeTick(handle, slot->FixedTick, fixedDeltaSeconds, true);
            }
            m_Impl->SetResult(result);
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::DispatchFixedTick(World& world, float fixedDeltaSeconds)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        try
        {
            if (!m_Impl->m_bInitialized)
            {
                return EScriptRuntimeResult::NotInitialized;
            }
            if (&world != m_Impl->m_BindingContext.GetWorld())
            {
                return EScriptRuntimeResult::InvalidArgument;
            }
            // FixedTick を持つ束縛が無い歩でも Time::fixedDt を記録する
            Scripting::ScriptFixedStepScope fixedStep(m_Impl->m_BindingContext, fixedDeltaSeconds);
            if (m_Impl->m_BindingStorage == nullptr)
            {
                return EScriptRuntimeResult::Success;
            }

            NORVES_STAT_SCOPE_CATEGORY("ScriptRuntime::DispatchFixedTick", "Scripting");
            // この歩の途中で増えた束縛は次の歩から呼ぶ。slot は毎回番号で引き直す（スクリプトの中から束縛が増えると配列が付け替わり得る）
            const uint32_t slotCount = static_cast<uint32_t>(m_Impl->m_BindingStorage->Slots.size());
            const uint32_t generationLimit = m_Impl->m_LastIssuedBindingGeneration;
            bool bInvoked = false;
            bool bFailed = false;
            for (uint32_t slotIndex = 0; slotIndex < slotCount; ++slotIndex)
            {
                if (m_Impl->m_BindingStorage == nullptr || slotIndex >= m_Impl->m_BindingStorage->Slots.size())
                {
                    break;
                }

                const Impl::BindingSlot& slot = m_Impl->m_BindingStorage->Slots[slotIndex];
                if (!m_Impl->CanDispatchFixedTick(slotIndex, slot, world, generationLimit))
                {
                    continue;
                }

                const ScriptBindingHandle handle{slotIndex, slot.Generation};
                bInvoked = true;
                const EScriptRuntimeResult result = FixedTickComponent(handle, fixedDeltaSeconds);
                bFailed = bFailed || result != EScriptRuntimeResult::Success;
            }

            // FixedTick も固定ステップ待ちのコルーチンもない歩は、最後の結果を変えない。
            if (!bInvoked)
            {
                return EScriptRuntimeResult::Success;
            }
            const EScriptRuntimeResult result =
                bFailed ? EScriptRuntimeResult::ExecutionFailed : EScriptRuntimeResult::Success;
            m_Impl->SetResult(result);
            return result;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    EScriptRuntimeResult ScriptRuntime::SetExecutionLimits(const ScriptExecutionLimits& limits)
    {
        if (m_Impl->m_bOwnerThreadCaptured && !m_Impl->IsOwnerThread())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        if (!std::isfinite(limits.TimeBudgetMilliseconds) || limits.TimeBudgetMilliseconds < 0.0f ||
            limits.MaxCallStackDepth == 0 || (limits.MaxStackBytes > 0 && limits.MaxStackBytes < 4))
        {
            return EScriptRuntimeResult::InvalidArgument;
        }
        try
        {
            if (limits.MaxCallStackDepth != m_Impl->m_ExecutionLimits.MaxCallStackDepth ||
                limits.MaxStackBytes != m_Impl->m_ExecutionLimits.MaxStackBytes)
            {
                ++m_Impl->m_ExecutionLimitsGeneration;
            }
            m_Impl->m_ExecutionLimits = limits;
            if (m_Impl->m_bInitialized && !m_Impl->ApplyStackLimit())
            {
                m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
                return EScriptRuntimeResult::ExecutionFailed;
            }
            return EScriptRuntimeResult::Success;
        }
        catch (...)
        {
            m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
            return EScriptRuntimeResult::ExecutionFailed;
        }
    }

    const ScriptExecutionLimits& ScriptRuntime::GetExecutionLimits() const
    {
        return m_Impl->m_ExecutionLimits;
    }

    uint32_t ScriptRuntime::GetActiveCoroutineCount() const
    {
        return m_Impl->m_bInitialized ? m_Impl->m_Coroutines.GetLiveCount() : 0;
    }

    EScriptRuntimeResult ScriptRuntime::SetMaxCoroutines(uint32_t count)
    {
        if (m_Impl->m_OwnerThreadId != Thread::Thread::GetCurrentThreadId())
        {
            m_Impl->SetResult(EScriptRuntimeResult::WrongThread);
            return EScriptRuntimeResult::WrongThread;
        }
        if (count == 0 || (m_Impl->m_bInitialized && !m_Impl->m_Coroutines.SetMaxCoroutines(count)))
        {
            return EScriptRuntimeResult::InvalidArgument;
        }
        m_Impl->m_MaxCoroutines = count;
        return EScriptRuntimeResult::Success;
    }

    bool ScriptRuntime::IsInitialized() const
    {
        return m_Impl->m_bInitialized;
    }

    const ScriptRuntimeDiagnostics& ScriptRuntime::GetDiagnostics() const
    {
        return m_Impl->m_EngineOwner.GetDiagnostics();
    }

    uint32_t ScriptRuntime::GetSharedModuleCount() const
    {
        return m_Impl->m_bInitialized ? m_Impl->m_ModuleCache.GetModuleCount() : 0;
    }

    uint64_t ScriptRuntime::GetModuleBuildCount() const
    {
        return m_Impl->m_bInitialized ? m_Impl->m_ModuleCache.GetBuildCount() : 0;
    }

    uint64_t ScriptRuntime::GetModuleShareHitCount() const
    {
        return m_Impl->m_bInitialized ? m_Impl->m_ModuleCache.GetShareHitCount() : 0;
    }

    uint64_t ScriptRuntime::GetLatestDiagnosticSerial() const
    {
        return m_Impl->m_EngineOwner.GetScriptDiagnostics().GetLatestSerial();
    }

    uint32_t ScriptRuntime::GetRecentDiagnosticCount() const
    {
        return m_Impl->m_EngineOwner.GetScriptDiagnostics().GetCount();
    }

    bool ScriptRuntime::GetRecentDiagnostic(uint32_t indexFromNewest, ScriptDiagnostic& outDiagnostic) const
    {
        return m_Impl->m_EngineOwner.GetScriptDiagnostics().GetFromNewest(indexFromNewest, outDiagnostic);
    }
} // namespace NorvesLib::Core
