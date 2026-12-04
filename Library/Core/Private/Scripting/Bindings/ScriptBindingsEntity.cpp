// EntityRef と World・Camera・Anim の名前空間の束縛を登録する。
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"

#include "Component/AnimatorComponent.h"
#include "Component/CameraComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Component/SocketAttachmentComponent.h"
#include "Component/SpringArmComponent.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Text/IdentityPool.h"

#include <cmath>
#include <string>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        Entity* ResolveEntity(const ScriptEntityRef* reference)
        {
            if (reference == nullptr)
            {
                return nullptr;
            }

            ScriptBindingContext* context = ScriptBindingContext::FromPointer(reference->Context);
            return context != nullptr ? context->ResolveEntity(*reference) : nullptr;
        }

        ScriptEnvironmentRef EntityRefGetEnvironment(const ScriptEntityRef* reference)
        {
            return ScriptEnvironmentRef{reference != nullptr ? reference->Context : nullptr};
        }

        bool EntityRefIsValid(const ScriptEntityRef* reference)
        {
            return ResolveEntity(reference) != nullptr;
        }

        ScriptVector3 EntityRefGetPosition(const ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                return MakeScriptVector3(entity->GetPosition());
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("この EntityRef はすでに無効です");
            }
            return ScriptVector3{};
        }

        bool EntityRefSetPosition(const ScriptVector3& position, ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                entity->SetPosition(MakeMathVector3(position));
                return true;
            }

            if (asIScriptContext* context = asGetActiveContext())
            {
                context->SetException("この EntityRef はすでに無効です");
            }
            return false;
        }

        Component::SocketAttachmentComponent* ResolveAttachment(ScriptEntityRef* reference)
        {
            Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return nullptr;
            }

            auto* attachment = entity->GetComponent<Component::SocketAttachmentComponent>();
            return attachment && !attachment->IsPendingDestroy() ? attachment : nullptr;
        }

        bool EntityRefSetHoldProfile(uint32_t index, ScriptEntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            return attachment && attachment->SetProfileByIndex(index);
        }

        bool EntityRefDetachHold(ScriptEntityRef* reference)
        {
            auto* attachment = ResolveAttachment(reference);
            if (!attachment)
            {
                return false;
            }

            attachment->Detach();
            return true;
        }

        template <typename T>
        T* ResolveComponent(const ScriptEntityRef* reference)
        {
            Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return nullptr;
            }

            auto* component = entity->GetComponent<T>();
            return component && !component->IsPendingDestroy() ? component : nullptr;
        }

        Component::AnimatorComponent* ResolveAnimator(const ScriptEntityRef* reference)
        {
            return ResolveComponent<Component::AnimatorComponent>(reference);
        }

        bool EntityRefSetAnimFloat(uint32_t index, float value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetFloat(index, value);
        }

        bool EntityRefSetAnimInt(uint32_t index, int32_t value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetInt(index, value);
        }

        bool EntityRefSetAnimBool(uint32_t index, bool value, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetBool(index, value);
        }

        bool EntityRefSetAnimTrigger(uint32_t index, ScriptEntityRef* reference)
        {
            auto* animator = ResolveAnimator(reference);
            return animator && animator->SetTrigger(index);
        }

        ScriptQuaternion EntityRefGetRotation(const ScriptEntityRef* reference)
        {
            const Entity* entity = ResolveEntity(reference);
            return MakeScriptQuaternion(entity ? entity->GetRotation() : Math::Quaternion::Identity);
        }

        bool EntityRefSetRotation(const ScriptQuaternion& rotation, ScriptEntityRef* reference)
        {
            if (Entity* entity = ResolveEntity(reference))
            {
                entity->SetRotation(MakeMathQuaternion(rotation));
                return true;
            }
            return false;
        }

        std::string EntityRefGetName(const ScriptEntityRef* reference)
        {
            const Entity* entity = ResolveEntity(reference);
            if (entity == nullptr)
            {
                return {};
            }

            const Container::String& name = *entity->getName();
            return std::string(name.c_str(), name.size());
        }

        ScriptEntityRef WorldSpawn(const std::string& path, const ScriptVector3& position,
                                   const ScriptQuaternion& rotation)
        {
            const Container::String scenePath(path);
            auto* context = ScriptBindingContext::FromActiveContext();
            if (context == nullptr)
            {
                return {};
            }

            Entity* entity = context->SpawnSceneFile(scenePath, MakeMathVector3(position), MakeMathQuaternion(rotation));
            return context->MakeEntityRef(entity);
        }

        ScriptEntityRef WorldFind(const std::string& name)
        {
            const Container::String entityName(name);
            auto* context = ScriptBindingContext::FromActiveContext();
            return context ? context->MakeEntityRef(context->FindEntityByName(entityName)) : ScriptEntityRef{};
        }

        bool WorldDestroy(const ScriptEntityRef& reference)
        {
            auto* context = ScriptBindingContext::FromActiveContext();
            Entity* entity = context ? context->ResolveEntity(reference) : nullptr;
            if (entity == nullptr)
            {
                return false;
            }

            entity->MarkForDestroy();
            return true;
        }

        void FindMainCameraInSubtree(Entity& entity, Entity*& main, uint8_t& renderOrder)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }

            for (auto* inner : entity.GetInners())
            {
                const auto* camera = CastTo<Component::CameraComponent>(inner);
                if (camera && !camera->IsPendingDestroy() && camera->IsEnabled() && camera->IsActiveCamera() &&
                    (main == nullptr || camera->GetRenderOrder() < renderOrder))
                {
                    main = &entity;
                    renderOrder = camera->GetRenderOrder();
                }
            }

            for (Entity* child : entity.GetChildEntities())
            {
                FindMainCameraInSubtree(*child, main, renderOrder);
            }
        }

        // 破棄予約の部分木を除き、有効かつアクティブなカメラのうち描画順が最小の Entity を返す。
        // 描画順が同じなら、ルートから親を先にたどる深さ優先順で最初の Entity を選ぶ。
        ScriptEntityRef CameraGetMain()
        {
            auto* context = ScriptBindingContext::FromActiveContext();
            const World* world = context ? context->GetWorld() : nullptr;
            if (!world)
            {
                return {};
            }

            Entity* main = nullptr;
            uint8_t renderOrder = 0;
            for (Entity* root : world->GetRootEntities())
            {
                FindMainCameraInSubtree(*root, main, renderOrder);
            }
            return context->MakeEntityRef(main);
        }

        template <typename T>
        T FiniteOrZero(T value)
        {
            return std::isfinite(value) ? value : T{};
        }

        bool IsFiniteOffset(const ScriptVector3& offset)
        {
            return std::isfinite(offset.x) && std::isfinite(offset.y) && std::isfinite(offset.z);
        }

        float CameraGetFieldOfView(const ScriptEntityRef& reference)
        {
            const auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera ? FiniteOrZero(camera->GetFieldOfView()) : 0.0f;
        }

        bool CameraSetFieldOfView(const ScriptEntityRef& reference, float degrees)
        {
            auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            if (!camera || !std::isfinite(degrees))
            {
                return false;
            }

            camera->SetFieldOfView(degrees);
            return true;
        }

        float CameraGetFocalLength(const ScriptEntityRef& reference)
        {
            const auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera ? FiniteOrZero(camera->GetFocalLengthMm()) : 0.0f;
        }

        bool CameraSetFocalLength(const ScriptEntityRef& reference, float millimeters)
        {
            auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera && camera->SetFocalLengthMm(millimeters);
        }

        float CameraGetFocusDistance(const ScriptEntityRef& reference)
        {
            const auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera ? FiniteOrZero(camera->GetFocusDistance()) : 0.0f;
        }

        bool CameraSetFocusDistance(const ScriptEntityRef& reference, float distance)
        {
            auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera && camera->SetFocusDistance(distance);
        }

        float CameraGetNearPlane(const ScriptEntityRef& reference)
        {
            const auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera ? FiniteOrZero(camera->GetNearPlane()) : 0.0f;
        }

        float CameraGetFarPlane(const ScriptEntityRef& reference)
        {
            const auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            return camera ? FiniteOrZero(camera->GetFarPlane()) : 0.0f;
        }

        bool CameraSetClipPlanes(const ScriptEntityRef& reference, float nearPlane, float farPlane)
        {
            auto* camera = ResolveComponent<Component::CameraComponent>(&reference);
            if (!camera || !std::isfinite(nearPlane) || !std::isfinite(farPlane) ||
                nearPlane <= 0.0f || nearPlane >= farPlane)
            {
                return false;
            }

            camera->SetNearPlane(nearPlane);
            camera->SetFarPlane(farPlane);
            return true;
        }

        float CameraGetArmLength(const ScriptEntityRef& reference)
        {
            const auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            return arm ? FiniteOrZero(arm->GetArmLength()) : 0.0f;
        }

        bool CameraSetArmLength(const ScriptEntityRef& reference, float length)
        {
            auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            if (!arm || !std::isfinite(length))
            {
                return false;
            }

            arm->SetArmLength(length);
            return true;
        }

        ScriptVector3 CameraGetTargetOffset(const ScriptEntityRef& reference)
        {
            const auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            const auto offset = arm ? MakeScriptVector3(arm->GetTargetOffset()) : ScriptVector3{};
            return IsFiniteOffset(offset) ? offset : ScriptVector3{};
        }

        bool CameraSetTargetOffset(const ScriptEntityRef& reference, const ScriptVector3& offset)
        {
            auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            if (!arm || !IsFiniteOffset(offset))
            {
                return false;
            }

            arm->SetTargetOffset(MakeMathVector3(offset));
            return true;
        }

        ScriptEntityRef CameraGetPivot(const ScriptEntityRef& reference)
        {
            const auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            if (!arm)
            {
                return {};
            }

            auto* context = ScriptBindingContext::FromPointer(reference.Context);
            return context->MakeEntityRef(arm->ResolvePivot());
        }

        bool CameraSetPivot(const ScriptEntityRef& reference, const ScriptEntityRef& pivot)
        {
            auto* arm = ResolveComponent<Component::SpringArmComponent>(&reference);
            return arm && arm->SetPivot(ResolveEntity(&pivot));
        }

        Identity FindAnimName(const std::string& name)
        {
            // アニメーショングラフの名前は読み込み時にプールに登録される。
            return IdentityPool::Get().GetIdentity(IdentityHash(name.data(), name.size()));
        }

        bool AnimSetFloat(const ScriptEntityRef& reference, const std::string& name, float value)
        {
            auto* animator = ResolveAnimator(&reference);
            return animator && std::isfinite(value) && animator->SetFloat(animator->FindParam(FindAnimName(name)), value);
        }

        bool AnimSetInt(const ScriptEntityRef& reference, const std::string& name, int32_t value)
        {
            auto* animator = ResolveAnimator(&reference);
            return animator && animator->SetInt(animator->FindParam(FindAnimName(name)), value);
        }

        bool AnimSetBool(const ScriptEntityRef& reference, const std::string& name, bool value)
        {
            auto* animator = ResolveAnimator(&reference);
            return animator && animator->SetBool(animator->FindParam(FindAnimName(name)), value);
        }

        bool AnimSetTrigger(const ScriptEntityRef& reference, const std::string& name)
        {
            auto* animator = ResolveAnimator(&reference);
            return animator && animator->SetTrigger(animator->FindParam(FindAnimName(name)));
        }

        bool AnimRequestState(const ScriptEntityRef& reference, const std::string& machine,
                              const std::string& state, float seconds)
        {
            auto* animator = ResolveAnimator(&reference);
            if (!animator || !std::isfinite(seconds))
            {
                return false;
            }

            const Identity machineName = FindAnimName(machine);
            const Identity stateName = FindAnimName(state);
            return machineName.IsValid() && stateName.IsValid() && animator->RequestState(machineName, stateName, seconds);
        }

        Animation::AnimStateStatus ReadAnimState(const ScriptEntityRef& reference, const std::string& machine)
        {
            const auto* animator = ResolveAnimator(&reference);
            Animation::AnimStateStatus status;
            if (animator && animator->GetState(FindAnimName(machine), status))
            {
                return status;
            }
            return {};
        }

        std::string AnimNameToScriptString(Identity name)
        {
            const auto view = name.GetView();
            return view.empty() ? std::string{} : std::string(view.data(), view.size());
        }

        std::string AnimGetState(const ScriptEntityRef& reference, const std::string& machine)
        {
            return AnimNameToScriptString(ReadAnimState(reference, machine).Current);
        }

        std::string AnimGetNextState(const ScriptEntityRef& reference, const std::string& machine)
        {
            return AnimNameToScriptString(ReadAnimState(reference, machine).Next);
        }

        double AnimGetNormalizedTime(const ScriptEntityRef& reference, const std::string& machine)
        {
            return FiniteOrZero(ReadAnimState(reference, machine).NormalizedTime);
        }

        bool AnimIsTransitioning(const ScriptEntityRef& reference, const std::string& machine)
        {
            return ReadAnimState(reference, machine).bTransitioning;
        }

        bool AnimSetPlaying(const ScriptEntityRef& reference, bool bPlaying)
        {
            auto* mesh = ResolveComponent<Component::SkinnedMeshComponent>(&reference);
            if (!mesh)
            {
                return false;
            }

            mesh->SetPlaying(bPlaying);
            return true;
        }

        bool AnimIsPlaying(const ScriptEntityRef& reference)
        {
            const auto* mesh = ResolveComponent<Component::SkinnedMeshComponent>(&reference);
            return mesh && mesh->IsPlaying();
        }

        bool AnimSetPlaybackRate(const ScriptEntityRef& reference, float rate)
        {
            auto* mesh = ResolveComponent<Component::SkinnedMeshComponent>(&reference);
            if (!mesh || !std::isfinite(rate))
            {
                return false;
            }

            mesh->SetPlaybackRate(rate);
            return true;
        }

        float AnimGetPlaybackRate(const ScriptEntityRef& reference)
        {
            const auto* mesh = ResolveComponent<Component::SkinnedMeshComponent>(&reference);
            return mesh ? FiniteOrZero(mesh->GetPlaybackRate()) : 0.0f;
        }
    }

    bool RegisterScriptEntityBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        const bool bRegisteredEntityRef =
               registry.RegisterObjectType("EntityRef", sizeof(ScriptEntityRef),
                                           asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptEntityRef>()) &&
               registry.RegisterObjectMethod("EntityRef", "EnvironmentRef GetEnvironment() const",
                                             asFUNCTION(EntityRefGetEnvironment), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool IsValid() const",
                                             asFUNCTION(EntityRefIsValid), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "Vector3 GetPosition() const",
                                             asFUNCTION(EntityRefGetPosition), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetPosition(const Vector3 &in)",
                                             asFUNCTION(EntityRefSetPosition), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimFloatByIndex(uint, float)",
                                             asFUNCTION(EntityRefSetAnimFloat), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimIntByIndex(uint, int)",
                                             asFUNCTION(EntityRefSetAnimInt), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimBoolByIndex(uint, bool)",
                                             asFUNCTION(EntityRefSetAnimBool), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetAnimTriggerByIndex(uint)",
                                             asFUNCTION(EntityRefSetAnimTrigger), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetHoldProfileByIndex(uint)",
                                             asFUNCTION(EntityRefSetHoldProfile), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool DetachHeldItem()",
                                             asFUNCTION(EntityRefDetachHold), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "Quaternion GetRotation() const",
                                             asFUNCTION(EntityRefGetRotation), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "bool SetRotation(const Quaternion &in)",
                                             asFUNCTION(EntityRefSetRotation), asCALL_CDECL_OBJLAST) &&
               registry.RegisterObjectMethod("EntityRef", "string GetName() const",
                                             asFUNCTION(EntityRefGetName), asCALL_CDECL_OBJLAST);

        const bool bRegisteredWorld = bRegisteredEntityRef && registry.SetDefaultNamespace("World") &&
            registry.RegisterGlobalFunction("EntityRef Spawn(const string &in path, const Vector3 &in position, const Quaternion &in rotation)",
                                            asFUNCTION(WorldSpawn), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("EntityRef Find(const string &in name)",
                                            asFUNCTION(WorldFind), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool Destroy(const EntityRef &in entity)",
                                            asFUNCTION(WorldDestroy), asCALL_CDECL);

        const bool bRegisteredCamera = bRegisteredWorld && registry.SetDefaultNamespace("Camera") &&
            registry.RegisterGlobalFunction("EntityRef GetMain()",
                                            asFUNCTION(CameraGetMain), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetFieldOfView(const EntityRef &in)",
                                            asFUNCTION(CameraGetFieldOfView), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetFieldOfView(const EntityRef &in, float degrees)",
                                            asFUNCTION(CameraSetFieldOfView), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetFocalLength(const EntityRef &in)",
                                            asFUNCTION(CameraGetFocalLength), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetFocalLength(const EntityRef &in, float millimeters)",
                                            asFUNCTION(CameraSetFocalLength), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetFocusDistance(const EntityRef &in)",
                                            asFUNCTION(CameraGetFocusDistance), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetFocusDistance(const EntityRef &in, float distance)",
                                            asFUNCTION(CameraSetFocusDistance), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetNearPlane(const EntityRef &in)",
                                            asFUNCTION(CameraGetNearPlane), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetFarPlane(const EntityRef &in)",
                                            asFUNCTION(CameraGetFarPlane), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetClipPlanes(const EntityRef &in, float nearPlane, float farPlane)",
                                            asFUNCTION(CameraSetClipPlanes), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetArmLength(const EntityRef &in)",
                                            asFUNCTION(CameraGetArmLength), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetArmLength(const EntityRef &in, float length)",
                                            asFUNCTION(CameraSetArmLength), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("Vector3 GetTargetOffset(const EntityRef &in)",
                                            asFUNCTION(CameraGetTargetOffset), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetTargetOffset(const EntityRef &in, const Vector3 &in)",
                                            asFUNCTION(CameraSetTargetOffset), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("EntityRef GetPivot(const EntityRef &in arm)",
                                            asFUNCTION(CameraGetPivot), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetPivot(const EntityRef &in arm, const EntityRef &in pivot)",
                                            asFUNCTION(CameraSetPivot), asCALL_CDECL);

        const bool bRegisteredAnim = bRegisteredCamera && registry.SetDefaultNamespace("Anim") &&
            registry.RegisterGlobalFunction("bool SetFloat(const EntityRef &in, const string &in name, float value)",
                                            asFUNCTION(AnimSetFloat), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetInt(const EntityRef &in, const string &in name, int value)",
                                            asFUNCTION(AnimSetInt), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetBool(const EntityRef &in, const string &in name, bool value)",
                                            asFUNCTION(AnimSetBool), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetTrigger(const EntityRef &in, const string &in name)",
                                            asFUNCTION(AnimSetTrigger), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool RequestState(const EntityRef &in, const string &in machine, const string &in state, float seconds)",
                                            asFUNCTION(AnimRequestState), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("string GetState(const EntityRef &in, const string &in machine)",
                                            asFUNCTION(AnimGetState), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("string GetNextState(const EntityRef &in, const string &in machine)",
                                            asFUNCTION(AnimGetNextState), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("double GetNormalizedTime(const EntityRef &in, const string &in machine)",
                                            asFUNCTION(AnimGetNormalizedTime), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsTransitioning(const EntityRef &in, const string &in machine)",
                                            asFUNCTION(AnimIsTransitioning), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetPlaying(const EntityRef &in, bool playing)",
                                            asFUNCTION(AnimSetPlaying), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsPlaying(const EntityRef &in)",
                                            asFUNCTION(AnimIsPlaying), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool SetPlaybackRate(const EntityRef &in, float rate)",
                                            asFUNCTION(AnimSetPlaybackRate), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("float GetPlaybackRate(const EntityRef &in)",
                                            asFUNCTION(AnimGetPlaybackRate), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegisteredAnim;
    }
} // namespace NorvesLib::Core::Scripting
