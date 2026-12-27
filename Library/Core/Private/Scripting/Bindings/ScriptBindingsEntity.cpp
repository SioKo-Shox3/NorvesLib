// EntityRef と World・Camera・Anim・Events の名前空間の束縛を登録する。
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"

#include "Component/AnimatorComponent.h"
#include "Component/CameraComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Component/SocketAttachmentComponent.h"
#include "Component/SpringArmComponent.h"
#include "Engine/Engine.h"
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

        Entity* FindCameraEntityByComponentId(Entity& entity, uint64_t componentId)
        {
            if (entity.IsPendingDestroy())
            {
                return nullptr;
            }

            for (auto* inner : entity.GetInners())
            {
                const auto* camera = CastTo<Component::CameraComponent>(inner);
                if (camera && !camera->IsPendingDestroy() && camera->GetComponentId() == componentId)
                {
                    return &entity;
                }
            }

            for (Entity* child : entity.GetChildEntities())
            {
                if (Entity* found = FindCameraEntityByComponentId(*child, componentId))
                {
                    return found;
                }
            }
            return nullptr;
        }

        // 破棄予約の部分木を飛ばして深さ優先でたどり、描画中の主カメラと部品 ID が一致する Entity を返す。
        // 描画側に部品 ID があり、この World に ID が一致する破棄予約されていないカメラが見つからなければ無効な参照を返す。
        // エンジンが無いか部品 ID が 0 のときは、有効かつアクティブで描画順が最小のカメラを選ぶ。
        // 描画順が同じなら、ルートから親を先にたどる深さ優先順で最初の Entity を選ぶ。
        ScriptEntityRef CameraGetMain()
        {
            auto* context = ScriptBindingContext::FromActiveContext();
            const World* world = context ? context->GetWorld() : nullptr;
            if (!world)
            {
                return {};
            }

            auto* engine = Engine::GEngine;
            const uint64_t sourceCameraId = engine == nullptr ? 0 :
                engine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera().SourceCameraId;
            if (sourceCameraId != 0)
            {
                for (Entity* root : world->GetRootEntities())
                {
                    if (Entity* found = FindCameraEntityByComponentId(*root, sourceCameraId))
                    {
                        return context->MakeEntityRef(found);
                    }
                }
                return context->MakeEntityRef(nullptr);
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
            // ハッシュが衝突しても、読み込み時に登録された名前が一致する場合だけ使う。
            const auto id = IdentityPool::Get().GetIdentity(IdentityHash(name.data(), name.size()));
            return id.GetView() == Container::StringView(name.data(), name.size()) ? id : Identity{};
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

        Entity* FindEntityIncludingPendingDestroy(const IUnknown& owner, uint64_t id)
        {
            // デリゲートから外すときは、破棄予約中も World の木にいる Entity をたどる。
            for (auto* inner : owner.GetInners())
            {
                auto* entity = CastTo<Entity>(inner);
                if (entity == nullptr)
                {
                    continue;
                }
                if (entity->GetObjectId() == id)
                {
                    return entity;
                }
                if (Entity* found = FindEntityIncludingPendingDestroy(*entity, id))
                {
                    return found;
                }
            }
            return nullptr;
        }

        template <typename T>
        class TGameplayEventSource : public IScriptEventSource
        {
        public:
            using ComponentType = T;

            void Start(uint64_t id, T&)
            {
                m_SubscriptionId = id;
            }

        protected:
            TGameplayEventSource(IScriptEventSink& sink, const ScriptEntityRef& target, Entity& entity, T& component)
                : m_Sink(sink)
                , m_World(*entity.GetWorld())
                , m_EntityId(entity.GetObjectId())
                , m_Target(target)
                , m_Component(&component)
                , m_ComponentId(component.GetComponentId())
            {
            }

            T* FindComponent(const Entity* entity) const
            {
                if (entity != nullptr)
                {
                    for (auto* inner : entity->GetInners())
                    {
                        auto* component = CastTo<T>(inner);
                        if (component != nullptr && component == m_Component && component->GetComponentId() == m_ComponentId)
                        {
                            return component;
                        }
                    }
                }
                return nullptr;
            }

            IScriptEventSink& m_Sink;
            World& m_World;
            uint64_t m_EntityId;
            const ScriptEntityRef m_Target;
            uint64_t m_SubscriptionId = 0;

        private:
            T* m_Component;
            uint64_t m_ComponentId;
        };

        class AnimEventSource final : public TGameplayEventSource<Component::AnimatorComponent>
        {
        public:
            AnimEventSource(IScriptEventSink& sink, const ScriptEntityRef& target, Entity& entity, ComponentType& animator)
                : TGameplayEventSource(sink, target, entity, animator)
                , m_ListenerSource(Container::MakeShared<AnimEventSource*>(this))
                , m_Listener([source = m_ListenerSource](const Animation::AnimEventInfo& event)
                  {
                      if (auto* listener = *source)
                      {
                          listener->OnAnimationEvent(event);
                      }
                  })
            {
            }

            void Start(uint64_t id, ComponentType& animator)
            {
                TGameplayEventSource::Start(id, animator);
                animator.OnEvent.Add(m_Listener);
            }

            void OnScriptSubscriptionReleased(uint64_t) override
            {
                // Animator はデリゲートを複製して配送するので、配送中の複製からも呼べないようにする。
                *m_ListenerSource = nullptr;
                const auto* entity = FindEntityIncludingPendingDestroy(m_World, m_EntityId);
                if (auto* animator = FindComponent(entity))
                {
                    animator->OnEvent.Remove(m_Listener);
                }
                delete this;
            }

        private:
            void OnAnimationEvent(const Animation::AnimEventInfo& event)
            {
                auto* entity = m_Sink.ResolveEntityRef(&m_Target);
                const auto* animator = FindComponent(entity);
                if (animator == nullptr || animator->IsPendingDestroy())
                {
                    return;
                }

                ScriptEventPayload payload;
                payload.Kind = EScriptEventKind::AnimationEvent;
                payload.Self = entity;
                payload.Name = event.Name;
                payload.Value = event.Value;
                // intValue はアニメーションのイベント種別（0 = Point、1 = Begin、2 = End）。
                payload.IntValue = static_cast<int32_t>(event.Kind);
                m_Sink.EnqueueEvent(m_SubscriptionId, payload);
            }

            Container::TSharedPtr<AnimEventSource*> m_ListenerSource;
            const Delegate<void, const Animation::AnimEventInfo&> m_Listener;
        };

        // 部品で付け外しが成立するたびに通知を受け、遅延配送のキューへ積む。
        class SocketEventSource final : public TGameplayEventSource<Component::SocketAttachmentComponent>
        {
        public:
            SocketEventSource(IScriptEventSink& sink, const ScriptEntityRef& target, Entity& entity,
                              ComponentType& attachment, EScriptEventKind kind)
                : TGameplayEventSource(sink, target, entity, attachment)
                , m_Kind(kind)
                , m_ListenerSource(Container::MakeShared<SocketEventSource*>(this))
                , m_Listener([source = m_ListenerSource](const Component::SocketAttachmentEvent& event)
                  {
                      if (auto* listener = *source)
                      {
                          listener->OnSocketEvent(event);
                      }
                  })
            {
            }

            void Start(uint64_t id, ComponentType& attachment)
            {
                TGameplayEventSource::Start(id, attachment);
                GetNotification(attachment).Add(m_Listener);
            }

            void OnScriptSubscriptionReleased(uint64_t) override
            {
                *m_ListenerSource = nullptr;
                const auto* entity = FindEntityIncludingPendingDestroy(m_World, m_EntityId);
                if (auto* attachment = FindComponent(entity))
                {
                    GetNotification(*attachment).Remove(m_Listener);
                }
                delete this;
            }

        private:
            MulticastDelegate<const Component::SocketAttachmentEvent&>& GetNotification(ComponentType& attachment) const
            {
                return m_Kind == EScriptEventKind::SocketAttached ? attachment.OnAttached : attachment.OnDetached;
            }

            void OnSocketEvent(const Component::SocketAttachmentEvent& event)
            {
                ScriptEventPayload payload;
                payload.Kind = m_Kind;
                payload.Self = m_Sink.ResolveEntityRef(&m_Target);
                payload.Other = FindEventTarget(event.TargetId);
                payload.Name = event.Socket;
                m_Sink.EnqueueEvent(m_SubscriptionId, payload);
            }

            Entity* FindEventTarget(uint64_t targetId) const
            {
                auto* target = m_World.FindEntityByObjectId(targetId);
                // 直接の Finalize では除去通知と行の解除の後も木に残る間がある。
                if (target == nullptr || target->GetEcsEntity().IsNull())
                {
                    return nullptr;
                }
                for (const auto* entity = target; entity != nullptr; entity = entity->GetParentEntity())
                {
                    if (entity->IsPendingDestroy())
                    {
                        return nullptr;
                    }
                }
                return target;
            }

            const EScriptEventKind m_Kind;
            Container::TSharedPtr<SocketEventSource*> m_ListenerSource;
            const Delegate<void, const Component::SocketAttachmentEvent&> m_Listener;
        };

        void ReleaseEventCallback(asIScriptFunction* callback)
        {
            callback->Release();
        }

        template <typename TSource, typename... Args>
        uint64_t SubscribeGameplayEvent(const ScriptEntityRef& target, asIScriptFunction* callback, Args... args)
        {
            // AngelScript から受け取った参照は成否にかかわらず離す。購読側は成功時に参照を持つ。
            const Container::TUniquePtr<asIScriptFunction, decltype(&ReleaseEventCallback)>
                callbackRef(callback, &ReleaseEventCallback);
            auto* sink = IScriptEventSink::FromActiveScript();
            if (sink == nullptr || callback == nullptr)
            {
                return 0;
            }

            auto* entity = sink->ResolveEntityRef(&target);
            using ComponentType = typename TSource::ComponentType;
            auto* component = entity ? entity->GetComponent<ComponentType>() : nullptr;
            if (component == nullptr || component->IsPendingDestroy())
            {
                return 0;
            }

            uint64_t id = 0;
            try
            {
                auto source = Container::MakeUnique<TSource>(*sink, target, *entity, *component, args...);
                id = sink->AddSubscription(callback, source.get());
                if (id != 0)
                {
                    auto* registered = source.release();
                    registered->Start(id, *component);
                }
                return id;
            }
            catch (...)
            {
                if (id != 0)
                {
                    sink->RemoveSubscription(id);
                }
                return 0;
            }
        }

        uint64_t SubscribeAnimEvent(const ScriptEntityRef& target, asIScriptFunction* callback)
        {
            return SubscribeGameplayEvent<AnimEventSource>(target, callback);
        }

        uint64_t SubscribeSocketAttached(const ScriptEntityRef& target, asIScriptFunction* callback)
        {
            return SubscribeGameplayEvent<SocketEventSource>(target, callback, EScriptEventKind::SocketAttached);
        }

        uint64_t SubscribeSocketDetached(const ScriptEntityRef& target, asIScriptFunction* callback)
        {
            return SubscribeGameplayEvent<SocketEventSource>(target, callback, EScriptEventKind::SocketDetached);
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

    bool RegisterScriptGameplayEventBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        const bool bRegistered = registry.SetDefaultNamespace("Events") &&
            registry.RegisterGlobalFunction("uint64 OnAnimEvent(const EntityRef &in target, EventCallback@ callback)",
                                            asFUNCTION(SubscribeAnimEvent), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("uint64 OnSocketAttached(const EntityRef &in target, EventCallback@ callback)",
                                            asFUNCTION(SubscribeSocketAttached), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("uint64 OnSocketDetached(const EntityRef &in target, EventCallback@ callback)",
                                            asFUNCTION(SubscribeSocketDetached), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting
