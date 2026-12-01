#include "Scripting/ScriptRuntime.h"

#include "Component/AnimatorComponent.h"
#include "Component/ScriptComponent.h"
#include "Component/SocketAttachmentComponent.h"
#include "Debug/Stats.h"
#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Scripting/AngelScriptEngineOwner.h"
#include "Scripting/ScriptSourceTracker.h"
#include "Thread/Thread.h"

#include <angelscript.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <new>

namespace NorvesLib::Core
{
    namespace
    {
        struct EntityRef
        {
            void* Runtime;
            uint32_t SlotIndex;
            uint32_t Generation;
        };

        struct EnvironmentRef
        {
            void* Runtime;
        };

        struct ScriptVector3
        {
            float x;
            float y;
            float z;
        };

        ScriptVector3 MakeScriptVector3(const Math::Vector3& vector)
        {
            return ScriptVector3{vector.x, vector.y, vector.z};
        }

        Math::Vector3 MakeMathVector3(const ScriptVector3& vector)
        {
            return Math::Vector3(vector.x, vector.y, vector.z);
        }

        Container::AnsiString MakeModuleName(uint32_t slotIndex, uint32_t generation)
        {
            char text[96]{};
            sprintf_s(text, "NorvesScript_%u_%u", slotIndex, generation);
            return Container::AnsiString(text);
        }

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

        /// 1 回の呼び出しの見張り。直接の実行中、またはエンジンがコンテキストを借りている間に使う
        struct ScriptExecutionWatch
        {
            std::chrono::steady_clock::time_point Start;
            std::chrono::steady_clock::time_point Deadline;
            float TimeBudgetMilliseconds = 0.0f;
            uint32_t LinesUntilClockCheck = 0;
            bool bHasDeadline = false;
            bool bTimedOut = false;
        };

        /// 見張りを置くユーザーデータの種類の番号（AngelScript のアドオンの番号と重ならない値）
        constexpr asPWORD kExecutionWatchUserDataType = 0x4E4C5357u;
        /// 時計を読む間隔（行の数）。期限を越えてから止めるまでに進むのは最大でこの行数
        constexpr uint32_t kLinesPerClockCheck = 8;
        /// 上限の時間の換算で溢れないよう、これより長い上限は 1 日に丸める
        constexpr double kMaxTimeBudgetMilliseconds = 86400000.0;

        void StartExecutionWatch(ScriptExecutionWatch& watch, float timeBudgetMilliseconds)
        {
            watch.Start = std::chrono::steady_clock::now();
            watch.TimeBudgetMilliseconds = timeBudgetMilliseconds;
            watch.LinesUntilClockCheck = 0;
            watch.bTimedOut = false;
            watch.bHasDeadline = timeBudgetMilliseconds > 0.0f;
            if (watch.bHasDeadline)
            {
                const double budget = static_cast<double>(timeBudgetMilliseconds) < kMaxTimeBudgetMilliseconds
                    ? static_cast<double>(timeBudgetMilliseconds)
                    : kMaxTimeBudgetMilliseconds;
                watch.Deadline = watch.Start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                   std::chrono::duration<double, std::milli>(budget));
            }
        }

        double FinishExecutionWatch(ScriptExecutionWatch& watch)
        {
            const auto now = std::chrono::steady_clock::now();
            watch.bTimedOut = watch.bTimedOut || (watch.bHasDeadline && now >= watch.Deadline);
            return std::chrono::duration<double, std::milli>(now - watch.Start).count();
        }

        /// 行のコールバック。期限を過ぎたら印を立てて止める（無限ループで Game を固めない）
        void ScriptLineCallback(asIScriptContext* context, void*)
        {
            if (context == nullptr)
            {
                return;
            }

            auto* watch = static_cast<ScriptExecutionWatch*>(context->GetUserData(kExecutionWatchUserDataType));
            if (watch == nullptr || !watch->bHasDeadline)
            {
                return;
            }
            // 同じコンテキストで基底クラスのデストラクタに進んでも、期限切れなら止める
            if (watch->bTimedOut)
            {
                context->Abort();
                return;
            }
            if (watch->LinesUntilClockCheck > 0)
            {
                --watch->LinesUntilClockCheck;
                return;
            }

            watch->LinesUntilClockCheck = kLinesPerClockCheck - 1;
            if (std::chrono::steady_clock::now() >= watch->Deadline)
            {
                watch->bTimedOut = true;
                context->Abort();
            }
        }

        /// 行のコールバックを付けたコンテキストを作る（束縛ごとの使い回しと、入れ子の一時の呼び出しで使う）
        asIScriptContext* CreateWatchedContext(asIScriptEngine& engine)
        {
            asIScriptContext* context = engine.CreateContext();
            if (context == nullptr)
            {
                return nullptr;
            }
            if (context->SetLineCallback(asFUNCTION(ScriptLineCallback), nullptr, asCALL_CDECL) < 0)
            {
                context->Release();
                return nullptr;
            }
            return context;
        }
    }

    class ScriptRuntime::Impl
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
            Container::AnsiString ModuleName;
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
            Container::AnsiString ModuleName;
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
            m_OwnerThreadId = {};
            m_World = nullptr;
            m_EnvironmentSystem = nullptr;
        }

        EScriptRuntimeResult Cleanup()
        {
            if (m_BindingStorage != nullptr)
            {
                uint32_t liveCount = 0;
                for (const BindingSlot& slot : m_BindingStorage->Slots)
                {
                    if (slot.Component != nullptr)
                    {
                        ++liveCount;
                    }
                }

                m_BindingStorage->FreeSlots.reserve(m_BindingStorage->FreeSlots.size() + liveCount);
                bool bPhysicalCleanupFailed = false;
                for (uint32_t index = 0; index < m_BindingStorage->Slots.size(); ++index)
                {
                    if (m_BindingStorage->Slots[index].Component != nullptr)
                    {
                        const uint32_t generation = m_BindingStorage->Slots[index].Generation;
                        bPhysicalCleanupFailed = !ReleaseSlot(index, true, true) || bPhysicalCleanupFailed;
                        m_SourceTracker.UnregisterBinding(index, generation);
                    }
                }
                m_BindingStorage.reset();
                m_SourceTracker.Reset();

                if (m_bCleanupPending && !m_EngineOwner.Shutdown())
                {
                    SetResult(EScriptRuntimeResult::ExecutionFailed);
                    return EScriptRuntimeResult::ExecutionFailed;
                }

                ClearLifecycleState();
                if (bPhysicalCleanupFailed)
                {
                    SetResult(EScriptRuntimeResult::ExecutionFailed);
                    return EScriptRuntimeResult::ExecutionFailed;
                }
                SetResult(EScriptRuntimeResult::Success);
                return EScriptRuntimeResult::Success;
            }

            if (m_bCleanupPending && !m_EngineOwner.Shutdown())
            {
                SetResult(EScriptRuntimeResult::ExecutionFailed);
                return EScriptRuntimeResult::ExecutionFailed;
            }

            ClearLifecycleState();
            SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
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
                }
            }
            if (asIScriptEngine* engine = m_EngineOwner.GetEngine())
            {
                // 終了が保留になったエンジンから、この実装への参照を外す
                engine->SetContextCallbacks(nullptr, nullptr, nullptr);
            }
        }

        // Tick などで self.GetEnvironment() から Runtime ごとの気象を取得する。
        // 例: void Tick(EntityRef self, float dt) { EnvironmentRef env = self.GetEnvironment(); env.SetRain(0.8, 30.0); }
        // 気象の系が無効の間、Set は false を返す。
        bool RegisterTypes()
        {
            asIScriptEngine* engine = m_EngineOwner.GetEngine();
            if (engine == nullptr)
            {
                return false;
            }

            const int vectorType = engine->RegisterObjectType(
                "Vector3", sizeof(ScriptVector3),
                asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptVector3>());
            const int vectorX = vectorType >= 0
                ? engine->RegisterObjectProperty("Vector3", "float x", asOFFSET(ScriptVector3, x))
                : vectorType;
            const int vectorY = vectorX >= 0
                ? engine->RegisterObjectProperty("Vector3", "float y", asOFFSET(ScriptVector3, y))
                : vectorX;
            const int vectorZ = vectorY >= 0
                ? engine->RegisterObjectProperty("Vector3", "float z", asOFFSET(ScriptVector3, z))
                : vectorY;
            const int environmentType = vectorZ >= 0
                ? engine->RegisterObjectType("EnvironmentRef", sizeof(EnvironmentRef),
                                             asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<EnvironmentRef>())
                : vectorZ;
            const int setRain = environmentType >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "bool SetRain(float, float)",
                                               asFUNCTION(EnvironmentRefSetRain), asCALL_CDECL_OBJLAST)
                : environmentType;
            const int setWind = setRain >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "bool SetWind(float, float, float, float)",
                                               asFUNCTION(EnvironmentRefSetWind), asCALL_CDECL_OBJLAST)
                : setRain;
            const int setCloudCover = setWind >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "bool SetCloudCover(float, float)",
                                               asFUNCTION(EnvironmentRefSetCloudCover), asCALL_CDECL_OBJLAST)
                : setWind;
            const int setFogDensity = setCloudCover >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "bool SetFogDensity(float, float)",
                                               asFUNCTION(EnvironmentRefSetFogDensity), asCALL_CDECL_OBJLAST)
                : setCloudCover;
            const int getRain = setFogDensity >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "float GetRain() const",
                                               asFUNCTION(EnvironmentRefGetRain), asCALL_CDECL_OBJLAST)
                : setFogDensity;
            const int getWetness = getRain >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "float GetWetness() const",
                                               asFUNCTION(EnvironmentRefGetWetness), asCALL_CDECL_OBJLAST)
                : getRain;
            const int getCloudCover = getWetness >= 0
                ? engine->RegisterObjectMethod("EnvironmentRef", "float GetCloudCover() const",
                                               asFUNCTION(EnvironmentRefGetCloudCover), asCALL_CDECL_OBJLAST)
                : getWetness;
            if (getCloudCover < 0)
            {
                NORVES_LOG_ERROR("Scripting", "気象のスクリプト入口を登録できません: code=%d", getCloudCover);
                return false;
            }
            const int entityType = getCloudCover >= 0
                ? engine->RegisterObjectType("EntityRef", sizeof(EntityRef),
                                             asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<EntityRef>())
                : getCloudCover;
            const int getEnvironment = entityType >= 0
                ? engine->RegisterObjectMethod("EntityRef", "EnvironmentRef GetEnvironment() const",
                                               asFUNCTION(EntityRefGetEnvironment), asCALL_CDECL_OBJLAST)
                : entityType;
            if (getEnvironment < 0)
            {
                NORVES_LOG_ERROR("Scripting", "気象のスクリプト入口を登録できません: code=%d", getEnvironment);
                return false;
            }
            const int isValid = getEnvironment >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool IsValid() const", asFUNCTION(EntityRefIsValid), asCALL_CDECL_OBJLAST)
                : getEnvironment;
            const int getPosition = isValid >= 0
                ? engine->RegisterObjectMethod("EntityRef", "Vector3 GetPosition() const", asFUNCTION(EntityRefGetPosition), asCALL_CDECL_OBJLAST)
                : isValid;
            const int setPosition = getPosition >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool SetPosition(const Vector3 &in)",
                                               asFUNCTION(EntityRefSetPosition), asCALL_CDECL_OBJLAST)
                : getPosition;
            const int animFloat = setPosition >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool SetAnimFloatByIndex(uint, float)", asFUNCTION(EntityRefSetAnimFloat), asCALL_CDECL_OBJLAST) : setPosition;
            const int animInt = animFloat >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool SetAnimIntByIndex(uint, int)", asFUNCTION(EntityRefSetAnimInt), asCALL_CDECL_OBJLAST) : animFloat;
            const int animBool = animInt >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool SetAnimBoolByIndex(uint, bool)", asFUNCTION(EntityRefSetAnimBool), asCALL_CDECL_OBJLAST) : animInt;
            const int animTrigger = animBool >= 0
                ? engine->RegisterObjectMethod("EntityRef", "bool SetAnimTriggerByIndex(uint)", asFUNCTION(EntityRefSetAnimTrigger), asCALL_CDECL_OBJLAST) : animBool;
            const int holdProfile =
                animTrigger >= 0
                    ? engine->RegisterObjectMethod("EntityRef", "bool SetHoldProfileByIndex(uint)",
                                                   asFUNCTION(EntityRefSetHoldProfile), asCALL_CDECL_OBJLAST)
                    : animTrigger;
            const int detachHold =
                holdProfile >= 0 ? engine->RegisterObjectMethod("EntityRef", "bool DetachHeldItem()",
                                                                asFUNCTION(EntityRefDetachHold), asCALL_CDECL_OBJLAST)
                                 : holdProfile;
            if (detachHold < 0)
            {
                NORVES_LOG_ERROR("Scripting", "アニメーション・保持のスクリプト入口を登録できません: code=%d",
                                 detachHold);
                return false;
            }
            if (setPosition < 0)
            {
                NORVES_LOG_ERROR("Scripting", "AngelScript type registration failed: Vector3=%d x=%d y=%d z=%d EntityRef=%d IsValid=%d GetPosition=%d SetPosition=%d",
                                 vectorType, vectorX, vectorY, vectorZ, entityType, isValid, getPosition, setPosition);
                return false;
            }
            return true;
        }

        bool ResolveEntityRef(const EntityRef& reference, Entity*& outOwner)
        {
            outOwner = nullptr;
            if (reference.Runtime != this || m_BindingStorage == nullptr ||
                reference.SlotIndex >= m_BindingStorage->Slots.size())
            {
                return false;
            }

            BindingSlot& slot = m_BindingStorage->Slots[reference.SlotIndex];
            Component::ScriptComponent* component = slot.Component;
            if (slot.Generation != reference.Generation || component == nullptr ||
                !component->HasFlag(OF_Initialized) || !component->bBegunPlay || m_World == nullptr)
            {
                return false;
            }
            if (!component->m_BindingHandle.IsValid() ||
                component->m_BindingHandle.SlotIndex != reference.SlotIndex ||
                component->m_BindingHandle.Generation != reference.Generation)
            {
                return false;
            }

            // 破棄予約が立った Component・Entity とその子孫は、解放（同期点）を待たずに取得の対象から外す
            Entity* owner = component->GetOwner();
            if (component->IsPendingDestroy() || owner == nullptr || owner->GetWorld() != m_World)
            {
                return false;
            }
            for (const Entity* current = owner; current != nullptr; current = current->GetParentEntity())
            {
                if (current->IsPendingDestroy())
                {
                    return false;
                }
            }

            for (IUnknown* inner : owner->GetInners())
            {
                if (inner == component)
                {
                    outOwner = owner;
                    return true;
                }
            }
            return false;
        }

        static EnvironmentRef EntityRefGetEnvironment(const EntityRef* reference)
        {
            return EnvironmentRef{reference != nullptr ? reference->Runtime : nullptr};
        }

        static Environment::EnvironmentSystem* ResolveEnvironmentSystem(const EnvironmentRef* reference)
        {
            if (reference == nullptr || reference->Runtime == nullptr)
            {
                return nullptr;
            }
            return static_cast<Impl*>(reference->Runtime)->m_EnvironmentSystem;
        }

        static bool EnvironmentRefSetRain(float intensity, float seconds, const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(intensity) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.RainIntensity = intensity;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::RainIntensity);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        static bool EnvironmentRefSetWind(float directionYawDegrees, float baseSpeed, float gustStrength,
                                          float seconds, const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(directionYawDegrees) ||
                !std::isfinite(baseSpeed) || !std::isfinite(gustStrength) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.WindDirectionYawDegrees = directionYawDegrees;
            target.Values.WindBaseSpeed = baseSpeed;
            target.Values.WindGustStrength = gustStrength;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindDirectionYaw) |
                          Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindBaseSpeed) |
                          Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindGustStrength);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        static bool EnvironmentRefSetCloudCover(float cover, float seconds, const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(cover) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.CloudCover = cover;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::CloudCover);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        static bool EnvironmentRefSetFogDensity(float density, float seconds, const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            if (system == nullptr || !system->IsEnabled() || !std::isfinite(density) || !std::isfinite(seconds))
            {
                return false;
            }

            Environment::EnvironmentTarget target;
            target.Values = system->GetBaseState();
            target.Values.FogDensityAtBaseHeight = density;
            target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::FogDensityAtBaseHeight);
            Environment::SetEnvironmentTargetDuration(target, seconds > 0.0f ? seconds : 0.0f,
                                                       Environment::ETransitionCurve::SmoothStep);
            system->SetTarget(target);
            return true;
        }

        static float EnvironmentRefGetRain(const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().RainIntensity : 0.0f;
        }

        static float EnvironmentRefGetWetness(const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().Wetness : 0.0f;
        }

        static float EnvironmentRefGetCloudCover(const EnvironmentRef* reference)
        {
            Environment::EnvironmentSystem* system = ResolveEnvironmentSystem(reference);
            return system != nullptr ? system->GetState().CloudCover : 0.0f;
        }

        static bool EntityRefIsValid(const EntityRef* reference)
        {
            if (reference == nullptr || reference->Runtime == nullptr)
            {
                return false;
            }

            Entity* owner = nullptr;
            return static_cast<Impl*>(reference->Runtime)->ResolveEntityRef(*reference, owner);
        }

        static ScriptVector3 EntityRefGetPosition(const EntityRef* reference)
        {
            Entity* owner = nullptr;
            if (reference != nullptr && reference->Runtime != nullptr &&
                static_cast<Impl*>(reference->Runtime)->ResolveEntityRef(*reference, owner))
            {
                return MakeScriptVector3(owner->GetPosition());
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("EntityRef is no longer valid");
            }
            return ScriptVector3{};
        }

        static bool EntityRefSetPosition(const ScriptVector3& position, EntityRef* reference)
        {
            Entity* owner = nullptr;
            if (reference != nullptr && reference->Runtime != nullptr &&
                static_cast<Impl*>(reference->Runtime)->ResolveEntityRef(*reference, owner))
            {
                owner->SetPosition(MakeMathVector3(position));
                return true;
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("EntityRef is no longer valid");
            }
            return false;
        }

        static Component::SocketAttachmentComponent* ResolveAttachment(EntityRef* reference)
        {
            Entity* owner = nullptr;
            if (!reference || !reference->Runtime ||
                !static_cast<Impl*>(reference->Runtime)->ResolveEntityRef(*reference, owner))
                return nullptr;
            auto* attachment = owner->GetComponent<Component::SocketAttachmentComponent>();
            return attachment && !attachment->IsPendingDestroy() ? attachment : nullptr;
        }
        static bool EntityRefSetHoldProfile(uint32_t index, EntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            return attachment && attachment->SetProfileByIndex(index);
        }
        static bool EntityRefDetachHold(EntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            if (!attachment)
                return false;
            attachment->Detach();
            return true;
        }
        static Component::AnimatorComponent* ResolveAnimator(EntityRef* reference)
        {
            Entity* owner=nullptr;
            if(!reference||!reference->Runtime||!static_cast<Impl*>(reference->Runtime)->ResolveEntityRef(*reference,owner))return nullptr;
            auto* animator=owner->GetComponent<Component::AnimatorComponent>();
            return animator&&!animator->IsPendingDestroy()?animator:nullptr;
        }
        static bool EntityRefSetAnimFloat(uint32_t index,float value,EntityRef* reference)
        {
            auto* animator=ResolveAnimator(reference);return animator&&animator->SetFloat(index,value);
        }
        static bool EntityRefSetAnimInt(uint32_t index,int32_t value,EntityRef* reference)
        {
            auto* animator=ResolveAnimator(reference);return animator&&animator->SetInt(index,value);
        }
        static bool EntityRefSetAnimBool(uint32_t index,bool value,EntityRef* reference)
        {
            auto* animator=ResolveAnimator(reference);return animator&&animator->SetBool(index,value);
        }
        static bool EntityRefSetAnimTrigger(uint32_t index,EntityRef* reference)
        {
            auto* animator=ResolveAnimator(reference);return animator&&animator->SetTrigger(index);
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

        /// 固定ステップの 1 歩で FixedTick を呼んでよい束縛か。条件は World の順序付きの Tick と同じ
        /// （持ち主の Entity が同じ World・Tick 可・階層で有効、Component が有効・Tick 可・破棄予約なし）。
        /// generationLimit より新しい束縛（この歩の途中で束ねたもの）は次の歩から呼ぶ
        static bool CanDispatchFixedTick(const BindingSlot& slot, const World& world, uint32_t generationLimit)
        {
            const Component::ScriptComponent* component = slot.Component;
            if (component == nullptr || slot.Object == nullptr || slot.FixedTick == nullptr || slot.bFaulted ||
                slot.Generation > generationLimit)
            {
                return false;
            }
            if (!component->bBegunPlay || !component->IsActive() || !component->IsTickEnabled() ||
                component->IsPendingDestroy())
            {
                return false;
            }

            const Entity* owner = component->GetOwner();
            return owner != nullptr && owner->GetWorld() == &world && owner->IsTickEnabled() &&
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
                if (asIScriptContext* context = CreateWatchedContext(*engine))
                {
                    auto& watch = runtime.m_EngineWatches[runtime.m_EngineWatchDepth++];
                    StartExecutionWatch(watch, runtime.m_ExecutionLimits.TimeBudgetMilliseconds);
                    context->SetUserData(&watch, kExecutionWatchUserDataType);
                    return context;
                }
            }

            runtime.m_EngineExecution.bContextUnavailable = true;
            return nullptr;
        }

        static void ReturnEngineContext(asIScriptEngine*, asIScriptContext* context, void* param)
        {
            auto& runtime = *static_cast<Impl*>(param);
            auto& watch = *static_cast<ScriptExecutionWatch*>(context->GetUserData(kExecutionWatchUserDataType));
            const double elapsedMilliseconds = FinishExecutionWatch(watch);
            if (watch.bTimedOut)
            {
                runtime.m_EngineExecution.bTimedOut = true;
                try
                {
                    const asIScriptFunction* function = context->GetFunction();
                    const char* name = function != nullptr ? function->GetName() : nullptr;
                    LogTimeout(runtime.m_EngineExecution.Path, runtime.m_EngineExecution.ClassName,
                               name != nullptr && *name ? name : "EngineContext", watch, elapsedMilliseconds);
                }
                catch (...)
                {
                    // ログの失敗にかかわらずコンテキストは解放する
                }
            }

            context->SetUserData(nullptr, kExecutionWatchUserDataType);
            context->Release();
            // 解放中に別のコンテキストが要求される場合も、この段の見張りを使わせない
            --runtime.m_EngineWatchDepth;
        }

        EScriptRuntimeResult BuildBindingModule(asIScriptModule& module, const char* path, const char* className)
        {
            EngineExecutionScope scope(m_EngineExecution, path, className);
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
                    return CreateWatchedContext(*engine);
                }
                if (slot.ContextLimitsGeneration == m_ExecutionLimitsGeneration)
                {
                    slot.Context->AddRef();
                    return slot.Context;
                }
            }

            asIScriptContext* context = CreateWatchedContext(*engine);
            if (context == nullptr)
            {
                return nullptr;
            }
            if (slot.Context != nullptr)
            {
                slot.Context->Release();
            }
            slot.Context = context;
            slot.ContextLimitsGeneration = m_ExecutionLimitsGeneration;
            context->AddRef();
            return context;
        }

        /// 呼び出しの後に slot を引き直す。スクリプトの中から束縛が増えると Slots の配列が付け替わり得るので、参照を持ち越さない
        BindingSlot* FindSlotAfterCall(uint32_t slotIndex, uint32_t generation)
        {
            if (m_BindingStorage == nullptr || slotIndex >= m_BindingStorage->Slots.size())
            {
                return nullptr;
            }
            BindingSlot& slot = m_BindingStorage->Slots[slotIndex];
            return slot.Generation == generation && slot.Component != nullptr ? &slot : nullptr;
        }

        static void LogTimeout(const char* path, const char* className, const char* functionName,
                               const ScriptExecutionWatch& watch, double elapsedMilliseconds)
        {
            NORVES_LOG_WARNING("Scripting",
                               "SCRIPT_TIMEOUT path=%s class=%s function=%s budget_ms=%.3f elapsed_ms=%.3f",
                               path, className, functionName,
                               static_cast<double>(watch.TimeBudgetMilliseconds), elapsedMilliseconds);
        }

        void LogException(const BindingSlot* slot, const char* functionName, int line, const char* text) const
        {
            const Container::String path = slot != nullptr ? slot->Component->ScriptPath.Get() : Container::String();
            const Container::String className =
                slot != nullptr ? slot->Component->ScriptClassName.Get() : Container::String();
            NORVES_LOG_WARNING("Scripting", "SCRIPT_EXCEPTION path=%s class=%s function=%s line=%d text=%s",
                               path.c_str(), className.c_str(), functionName, line, text != nullptr ? text : "");
        }

        /// slot のスクリプトの関数を 1 回呼ぶ。時間の上限を越えたら止め、失敗したらその束縛だけ fault にする（ほかの束縛は止めない）
        EScriptRuntimeResult Invoke(uint32_t slotIndex, asIScriptFunction* function, float deltaSeconds, bool bHasDeltaArgument)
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
            asIScriptObject* object = slot.Object;
            asIScriptContext* context = nullptr;
            try
            {
                context = AcquireContext(slot);
            }
            catch (...)
            {
                context = nullptr;
            }
            if (context == nullptr)
            {
                slot.bFaulted = true;
                return EScriptRuntimeResult::ExecutionFailed;
            }
            ContextReleaseGuard contextReleaseGuard(context);

            ScriptExecutionWatch watch;
            int executionResult = asEXECUTION_ERROR;
            int exceptionLine = 0;
            Container::AnsiString exceptionText;
            Container::AnsiString functionName;
            double elapsedMilliseconds = 0.0;
            try
            {
                EntityRef ownerReference;
                ownerReference.Runtime = this;
                ownerReference.SlotIndex = slotIndex;
                ownerReference.Generation = generation;
                const bool bPrepared = context->Prepare(function) >= 0;
                const bool bBoundObject = bPrepared && context->SetObject(object) >= 0;
                const bool bBoundOwner = bBoundObject && context->SetArgObject(0, &ownerReference) >= 0;
                const bool bBoundDelta = bBoundOwner && (!bHasDeltaArgument || context->SetArgFloat(1, deltaSeconds) >= 0);
                if (bBoundDelta)
                {
                    StartExecutionWatch(watch, m_ExecutionLimits.TimeBudgetMilliseconds);
                    context->SetUserData(&watch, kExecutionWatchUserDataType);
                    executionResult = context->Execute();
                    elapsedMilliseconds = FinishExecutionWatch(watch);
                    context->SetUserData(nullptr, kExecutionWatchUserDataType);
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
                context->SetUserData(nullptr, kExecutionWatchUserDataType);
                context->Unprepare();
            }
            catch (...)
            {
            }

            if (executionResult == asEXECUTION_FINISHED && !watch.bTimedOut)
            {
                return EScriptRuntimeResult::Success;
            }

            BindingSlot* currentSlot = FindSlotAfterCall(slotIndex, generation);
            try
            {
                if (watch.bTimedOut)
                {
                    const Container::String path =
                        currentSlot != nullptr ? currentSlot->Component->ScriptPath.Get() : Container::String();
                    const Container::String className =
                        currentSlot != nullptr ? currentSlot->Component->ScriptClassName.Get() : Container::String();
                    LogTimeout(path.c_str(), className.c_str(), functionName.c_str(), watch, elapsedMilliseconds);
                }
                else if (executionResult == asEXECUTION_EXCEPTION)
                {
                    LogException(currentSlot, functionName.c_str(), exceptionLine, exceptionText.c_str());
                }
            }
            catch (...)
            {
            }
            if (currentSlot != nullptr)
            {
                currentSlot->bFaulted = true;
            }
            return EScriptRuntimeResult::ExecutionFailed;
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

            {
                BindingSlot& endPlaySlot = m_BindingStorage->Slots[slotIndex];
                if (bInvokeEndPlay && endPlaySlot.Object != nullptr && endPlaySlot.EndPlay != nullptr &&
                    !endPlaySlot.bFaulted && endPlaySlot.Component->bBegunPlay)
                {
                    const uint32_t generation = endPlaySlot.Generation;
                    Invoke(slotIndex, endPlaySlot.EndPlay, 0.0f, false);
                    // EndPlay の中で同じ束縛が先に解放されていれば、ここでは何もしない
                    if (FindSlotAfterCall(slotIndex, generation) == nullptr)
                    {
                        return true;
                    }
                }
            }

            // EndPlay の呼び出しで Slots の配列が付け替わり得るので、ここで引き直す
            BindingSlot& slot = m_BindingStorage->Slots[slotIndex];
            Component::ScriptComponent* component = slot.Component;
            asIScriptObject* object = slot.Object;
            asIScriptContext* context = slot.Context;
            Container::AnsiString moduleName = std::move(slot.ModuleName);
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
            if (bRecycleSlot)
            {
                ReturnAvailableSlot(slotIndex);
            }
            const uint32_t activeBindingCount = m_EngineOwner.GetDiagnostics().ActiveBindingCount;
            m_EngineOwner.SetActiveBindingCount(activeBindingCount > 0 ? activeBindingCount - 1 : 0);

            bool bPhysicalCleanupSucceeded = true;
            if (object != nullptr)
            {
                try
                {
                    object->Release();
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime binding object release failed");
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
            if (!moduleName.empty())
            {
                try
                {
                    asIScriptEngine* engine = m_EngineOwner.GetEngine();
                    if (engine == nullptr || engine->DiscardModule(moduleName.c_str()) < 0)
                    {
                        NORVES_LOG_ERROR("Scripting", "ScriptRuntime binding module discard failed");
                        bPhysicalCleanupSucceeded = false;
                    }
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime binding module discard failed");
                    bPhysicalCleanupSucceeded = false;
                }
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
            if (slot.Object == nullptr)
            {
                return true;
            }

            try
            {
                slot.Object->Release();
                slot.Object = nullptr;
                return true;
            }
            catch (...)
            {
                NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload object release failed");
                slot.Object = nullptr;
                return false;
            }
        }

        bool DiscardReloadModule(BindingSlot& slot) noexcept
        {
            if (slot.ModuleName.empty())
            {
                return true;
            }

            bool bDiscarded = true;
            try
            {
                asIScriptEngine* engine = m_EngineOwner.GetEngine();
                if (engine == nullptr || engine->DiscardModule(slot.ModuleName.c_str()) < 0)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload module discard failed");
                    bDiscarded = false;
                }
            }
            catch (...)
            {
                NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload module discard failed");
                bDiscarded = false;
            }

            slot.Type = nullptr;
            slot.BeginPlay = nullptr;
            slot.Tick = nullptr;
            slot.EndPlay = nullptr;
            slot.FixedTick = nullptr;
            slot.ModuleName.clear();
            return bDiscarded;
        }

        bool ReleaseCompiledCandidate(CompiledBindingCandidate& candidate) noexcept
        {
            if (candidate.bTransferred)
            {
                return true;
            }

            asIScriptObject* object = candidate.Object;
            Container::AnsiString moduleName = std::move(candidate.ModuleName);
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
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload candidate object release failed");
                    bCleanupSucceeded = false;
                }
            }

            if (!moduleName.empty())
            {
                try
                {
                    asIScriptEngine* engine = m_EngineOwner.GetEngine();
                    if (engine == nullptr || engine->DiscardModule(moduleName.c_str()) < 0)
                    {
                        NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload candidate module discard failed");
                        bCleanupSucceeded = false;
                    }
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload candidate module discard failed");
                    bCleanupSucceeded = false;
                }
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
                        NORVES_LOG_ERROR("Scripting", "ScriptRuntime reload candidate cleanup failed");
                        m_bRollbackSucceeded = false;
                    }
                }
                return m_bRollbackSucceeded;
            }

            void Commit()
            {
                m_bCommitted = true;
            }

        private:
            Impl& m_Runtime;
            Container::VariableArray<Container::TUniquePtr<CompiledBindingCandidate>>& m_Candidates;
            bool m_bCommitted = false;
            bool m_bRollbackCompleted = false;
            bool m_bRollbackSucceeded = true;
        };

        EScriptRuntimeResult StageReloadCandidate(
            const Scripting::ScriptSourceChange& change,
            const Scripting::ScriptSourceSnapshot& source,
            uint32_t freshGeneration,
            CompiledBindingCandidate& outCandidate)
        {
            if (m_BindingStorage == nullptr || change.SlotIndex >= m_BindingStorage->Slots.size())
            {
                return EScriptRuntimeResult::BindFailed;
            }

            BindingSlot& liveSlot = m_BindingStorage->Slots[change.SlotIndex];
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
            outCandidate.PreviousGeneration = liveSlot.Generation;
            outCandidate.FreshGeneration = freshGeneration;
            const Container::AnsiString moduleName = MakeModuleName(change.SlotIndex, freshGeneration);
            asIScriptModule* module = engine->GetModule(moduleName.c_str(), asGM_ALWAYS_CREATE);
            if (module == nullptr)
            {
                return EScriptRuntimeResult::ExecutionFailed;
            }
            try
            {
                outCandidate.ModuleName = moduleName;
            }
            catch (...)
            {
                try
                {
                    engine->DiscardModule(moduleName.c_str());
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime candidate module arm cleanup failed");
                }
                throw;
            }

            const int sectionResult = module->AddScriptSection(
                source.LogicalPath.c_str(), source.Bytes.c_str(), source.Bytes.size());
            if (sectionResult < 0)
            {
                return sectionResult == asOUT_OF_MEMORY
                    ? EScriptRuntimeResult::ExecutionFailed
                    : EScriptRuntimeResult::CompileFailed;
            }

            const EScriptRuntimeResult buildResult =
                BuildBindingModule(*module, source.LogicalPath.c_str(), change.ScriptClassName.c_str());
            if (buildResult != EScriptRuntimeResult::Success)
            {
                return buildResult;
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
            outCandidate.TrackerApproval.PreviousGeneration = liveSlot.Generation;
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

            void SetModuleName(const Container::AnsiString& moduleName)
            {
                m_ModuleName = moduleName;
            }

            void SetObject(asIScriptObject* object)
            {
                m_Object = object;
            }

            void MarkSlotInitialized()
            {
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
                        Container::AnsiString moduleName = std::move(m_ModuleName);
                        m_Object = nullptr;
                        if (object != nullptr)
                        {
                            try
                            {
                                object->Release();
                            }
                            catch (...)
                            {
                                NORVES_LOG_ERROR("Scripting", "ScriptRuntime initial candidate object rollback failed");
                            }
                        }
                        if (!moduleName.empty())
                        {
                            try
                            {
                                if (asIScriptEngine* engine = m_Runtime.m_EngineOwner.GetEngine())
                                {
                                    engine->DiscardModule(moduleName.c_str());
                                }
                            }
                            catch (...)
                            {
                                NORVES_LOG_ERROR("Scripting", "ScriptRuntime initial candidate module rollback failed");
                            }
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
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime binding candidate rollback failed");
                }
            }

            Impl& m_Runtime;
            Component::ScriptComponent& m_Component;
            ScriptBindingHandle& m_OutputHandle;
            ScriptBindingHandle m_OutputHandleBefore;
            ScriptBindingHandle m_ComponentHandleBefore;
            Container::AnsiString m_ModuleName;
            asIScriptObject* m_Object = nullptr;
            uint32_t m_SlotIndex = ScriptBindingHandle::InvalidSlotIndex;
            bool m_bSlotReserved = false;
            bool m_bSlotInitialized = false;
            bool m_bCommitted = false;
        };

        Scripting::AngelScriptEngineOwner m_EngineOwner;
        World* m_World = nullptr;
        Environment::EnvironmentSystem* m_EnvironmentSystem = nullptr;
        Container::TUniquePtr<BindingStorage> m_BindingStorage;
        Scripting::ScriptSourceTracker m_SourceTracker;
        Scripting::ScriptSourcePollBatch m_PollBatch;
        Container::VariableArray<Scripting::ScriptSourceBindingView> m_BindingViews;
        /// 実行の上限（初期化の前に設定でき、Shutdown・再初期化をまたいで残る）
        ScriptExecutionLimits m_ExecutionLimits;
        uint32_t m_ExecutionLimitsGeneration = 0;
        /// エンジンが入れ子で借りるコンテキストの見張り。借りた順の逆に返る
        static constexpr uint32_t kMaxEngineWatchDepth = 32;
        ScriptExecutionWatch m_EngineWatches[kMaxEngineWatchDepth];
        uint32_t m_EngineWatchDepth = 0;
        EngineExecutionState m_EngineExecution;
        uint32_t m_LastIssuedBindingGeneration = 0;
        Thread::Thread::ThreadId m_OwnerThreadId;
        bool m_bOwnerThreadCaptured = false;
        bool m_bInitialized = false;
        bool m_bCleanupPending = false;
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
                if (!m_Impl->m_EngineOwner.Shutdown())
                {
                    return EScriptRuntimeResult::ExecutionFailed;
                }
                m_Impl->ClearLifecycleState();
                m_Impl->SetResult(EScriptRuntimeResult::LoadFailed);
                return EScriptRuntimeResult::LoadFailed;
            };

            if (!m_Impl->ApplyStackLimit() ||
                m_Impl->m_EngineOwner.GetEngine()->SetContextCallbacks(
                    Impl::RequestEngineContext, Impl::ReturnEngineContext, m_Impl.get()) < 0 ||
                !m_Impl->RegisterTypes())
            {
                return failInitialization();
            }

            m_Impl->m_SourceTracker.Reset();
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
            m_Impl->m_World = &world;
            m_Impl->m_EnvironmentSystem = environment;
            m_Impl->m_bInitialized = true;
            m_Impl->SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
        }
        catch (...)
        {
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

            if (m_Impl->m_BindingStorage == nullptr)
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
                    m_Impl->m_LastIssuedBindingGeneration + candidateIndex + 1,
                    *candidates.back());
                if (stageResult != EScriptRuntimeResult::Success)
                {
                    if (!transaction.Rollback())
                    {
                        m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
                        return EScriptRuntimeResult::ExecutionFailed;
                    }
                    if (stageResult == EScriptRuntimeResult::LoadFailed ||
                        stageResult == EScriptRuntimeResult::CompileFailed ||
                        stageResult == EScriptRuntimeResult::BindFailed)
                    {
                        m_Impl->m_SourceTracker.RejectBatch(m_Impl->m_PollBatch.Fingerprint);
                    }
                    m_Impl->SetResult(stageResult);
                    return stageResult;
                }

                approvals.push_back(candidates.back()->TrackerApproval);
            }

            if (!m_Impl->m_SourceTracker.CanApproveBatch(
                    Container::Span<const Scripting::ScriptSourceApproval>(approvals.data(), approvals.size())))
            {
                m_Impl->SetResult(EScriptRuntimeResult::ExecutionFailed);
                return EScriptRuntimeResult::ExecutionFailed;
            }

            bool bLifecycleFailed = false;
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                const Impl::BindingSlot& slot = m_Impl->m_BindingStorage->Slots[candidate->SlotIndex];
                const EScriptRuntimeResult lifecycleResult =
                    slot.EndPlay != nullptr && !slot.bFaulted && slot.Component->bBegunPlay
                    ? m_Impl->InvokeReloadLifecycle(candidate->SlotIndex, slot.EndPlay)
                    : EScriptRuntimeResult::Success;
                lifecycleResults.push_back(lifecycleResult);
                bLifecycleFailed = bLifecycleFailed || lifecycleResult != EScriptRuntimeResult::Success;
            }

            bool bRetireFailed = false;
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                bRetireFailed = !m_Impl->ReleaseReloadObject(
                    m_Impl->m_BindingStorage->Slots[candidate->SlotIndex]) || bRetireFailed;
            }
            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                bRetireFailed = !m_Impl->DiscardReloadModule(
                    m_Impl->m_BindingStorage->Slots[candidate->SlotIndex]) || bRetireFailed;
            }

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                Impl::BindingSlot& slot = m_Impl->m_BindingStorage->Slots[candidate->SlotIndex];
                slot.Object = candidate->Object;
                slot.Type = candidate->Type;
                slot.BeginPlay = candidate->BeginPlay;
                slot.Tick = candidate->Tick;
                slot.EndPlay = candidate->EndPlay;
                slot.FixedTick = candidate->FixedTick;
                slot.ModuleName = std::move(candidate->ModuleName);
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
                candidate->ModuleName.clear();
                candidate->bTransferred = true;
            }

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                m_Impl->m_BindingStorage->Slots[candidate->SlotIndex].Component->ScriptPath =
                    std::move(candidate->NormalizedComponentPath);
            }
            m_Impl->m_LastIssuedBindingGeneration += dirtyCount;
            m_Impl->m_SourceTracker.ApproveBatch(
                Container::Span<Scripting::ScriptSourceApproval>(approvals.data(), approvals.size()));
            m_Impl->m_EngineOwner.SetReloadGeneration(
                m_Impl->m_EngineOwner.GetDiagnostics().ReloadGeneration + 1);

            for (const Container::TUniquePtr<Impl::CompiledBindingCandidate>& candidate : candidates)
            {
                const EScriptRuntimeResult lifecycleResult = m_Impl->InvokeReloadLifecycle(
                    candidate->SlotIndex, m_Impl->m_BindingStorage->Slots[candidate->SlotIndex].BeginPlay);
                if (lifecycleResult != EScriptRuntimeResult::Success)
                {
                    // 呼び出しの間に Slots の配列が付け替わり得るので、引き直してから印を立てる
                    m_Impl->m_BindingStorage->Slots[candidate->SlotIndex].bFaulted = true;
                    bLifecycleFailed = true;
                }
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
            NORVES_STAT_SCOPE_CATEGORY("ScriptRuntime::GarbageCollect", "Scripting");
            m_Impl->m_EngineOwner.GetEngine()->GarbageCollect(asGC_ONE_STEP);
            m_Impl->m_EngineOwner.IncrementGcStepCount();
            m_Impl->SetResult(EScriptRuntimeResult::Success);
            return EScriptRuntimeResult::Success;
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
            if (outHandle.IsValid() || component.m_BindingHandle.IsValid())
            {
                return EScriptRuntimeResult::InvalidArgument;
            }
            if (!component.HasFlag(OF_Initialized) || !component.bBegunPlay || component.GetOwner() == nullptr ||
                component.GetOwner()->GetWorld() != m_Impl->m_World || component.GetOwner()->IsPendingDestroy())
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
            const uint32_t nextGeneration = m_Impl->m_LastIssuedBindingGeneration + 1;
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
            Impl::BindingSlot& slot = bindingStorage.Slots[slotIndex];
            const Container::AnsiString moduleName = MakeModuleName(slotIndex, nextGeneration);
            asIScriptEngine* engine = m_Impl->m_EngineOwner.GetEngine();
            asIScriptModule* module = engine != nullptr
                ? engine->GetModule(moduleName.c_str(), asGM_ALWAYS_CREATE)
                : nullptr;
            if (module == nullptr)
            {
                m_Impl->SetResult(EScriptRuntimeResult::CompileFailed);
                return EScriptRuntimeResult::CompileFailed;
            }
            try
            {
                candidate.SetModuleName(moduleName);
            }
            catch (...)
            {
                try
                {
                    engine->DiscardModule(moduleName.c_str());
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("Scripting", "ScriptRuntime initial candidate module arm cleanup failed");
                }
                throw;
            }
            const Container::String className = component.ScriptClassName.Get();
            if (module->AddScriptSection(
                    sourceSnapshot.LogicalPath.c_str(), sourceSnapshot.Bytes.c_str(), sourceSnapshot.Bytes.size()) < 0 ||
                m_Impl->BuildBindingModule(*module, sourceSnapshot.LogicalPath.c_str(), className.c_str()) !=
                    EScriptRuntimeResult::Success)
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
            slot.ModuleName = moduleName;
            slot.Component = &component;
            slot.Object = object;
            slot.Type = type;
            slot.BeginPlay = methods.BeginPlay;
            slot.Tick = methods.Tick;
            slot.EndPlay = methods.EndPlay;
            slot.FixedTick = methods.FixedTick;
            slot.Generation = nextGeneration;
            slot.bFaulted = false;
            candidate.MarkSlotInitialized();
            component.m_BindingHandle.SlotIndex = slotIndex;
            component.m_BindingHandle.Generation = nextGeneration;
            m_Impl->m_EngineOwner.SetActiveBindingCount(m_Impl->m_EngineOwner.GetDiagnostics().ActiveBindingCount + 1);

            const EScriptRuntimeResult beginResult = m_Impl->Invoke(slotIndex, slot.BeginPlay, 0.0f, false);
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
            m_Impl->m_LastIssuedBindingGeneration = nextGeneration;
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

            const EScriptRuntimeResult result = m_Impl->Invoke(handle.SlotIndex, slot->Tick, deltaSeconds, true);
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
            if (slot->FixedTick == nullptr)
            {
                return EScriptRuntimeResult::Success;
            }

            const EScriptRuntimeResult result =
                m_Impl->Invoke(handle.SlotIndex, slot->FixedTick, fixedDeltaSeconds, true);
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
            if (&world != m_Impl->m_World)
            {
                return EScriptRuntimeResult::InvalidArgument;
            }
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
                if (!Impl::CanDispatchFixedTick(slot, world, generationLimit))
                {
                    continue;
                }

                const ScriptBindingHandle handle{slotIndex, slot.Generation};
                bInvoked = true;
                const EScriptRuntimeResult result = FixedTickComponent(handle, fixedDeltaSeconds);
                bFailed = bFailed || result != EScriptRuntimeResult::Success;
            }

            // FixedTick を持つ束縛が無い歩は、最後の結果を変えない（FixedTick を持たないスクリプトは今のまま）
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

    bool ScriptRuntime::IsInitialized() const
    {
        return m_Impl->m_bInitialized;
    }

    const ScriptRuntimeDiagnostics& ScriptRuntime::GetDiagnostics() const
    {
        return m_Impl->m_EngineOwner.GetDiagnostics();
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
