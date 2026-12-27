// 雨宿りの範囲への出入りを記録し、有効な体積の重なりに応じて毛への雨の当たり方を更新する。
#include "RainShelterVolume.h"

#include "Component/FurCoatComponent.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"

#include <algorithm>

namespace Game::Gameplay
{
    namespace Core = NorvesLib::Core;
    namespace Physics = NorvesLib::Modules::Physics;
    using Core::Component::FurCoatComponent;
    using Core::Scene::ColliderHandle;
    using Physics::ColliderComponent;
    using Physics::EPhysicsResult;

    namespace
    {
        template<typename T, typename Predicate>
        const Core::Entity* FindOwnerInSubtree(const Core::Entity& entity, const Predicate& matches)
        {
            if (entity.IsPendingDestroy())
            {
                return nullptr;
            }
            for (const auto* inner : entity.GetInners())
            {
                if (const auto* child = Core::CastTo<Core::Entity>(inner))
                {
                    if (const auto* found = FindOwnerInSubtree<T>(*child, matches))
                    {
                        return found;
                    }
                }
                else if (const auto* component = Core::CastTo<T>(inner);
                         component && !component->IsPendingDestroy() && matches(*component))
                {
                    return &entity;
                }
            }
            return nullptr;
        }

        template<typename T, typename Predicate>
        const Core::Entity* FindOwner(const Core::World& world, const Predicate& matches)
        {
            for (const auto* root : world.GetRootEntities())
            {
                if (const auto* found = FindOwnerInSubtree<T>(*root, matches))
                {
                    return found;
                }
            }
            return nullptr;
        }

        FurCoatComponent* FindCoat(const Core::World& world, Core::EntityHandle handle)
        {
            auto* entity = world.ResolveEntityHandle(handle);
            auto* coat = entity && !entity->IsPendingDestroy() ? entity->GetComponent<FurCoatComponent>() : nullptr;
            return coat && !coat->IsPendingDestroy() ? coat : nullptr;
        }
    }

    IMPLEMENT_CLASS(RainShelterVolume, Core::Component::Component)

    struct RainShelterVolume::Subscription
    {
        RainShelterVolume* Owner = nullptr;
        ColliderHandle Collider;
        Physics::PhysicsCallbackHandle Begin;
        Physics::PhysicsCallbackHandle End;
    };

    RainShelterVolume::RainShelterVolume()
    {
        SetTickGroup(Core::Component::ETickGroup::PostPhysics);
    }

    RainShelterVolume::RainShelterVolume(const Core::FieldInitializer* initializer)
        : Component(initializer)
    {
        SetTickGroup(Core::Component::ETickGroup::PostPhysics);
    }

    RainShelterVolume::RainShelterVolume(const Core::IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetTickGroup(Core::Component::ETickGroup::PostPhysics);
    }

    RainShelterVolume::~RainShelterVolume()
    {
        Unbind();
    }

    void RainShelterVolume::BeginPlay()
    {
        // World に入る前に AddComponent から呼ばれていても、参加時に登録する。
        Component::BeginPlay();
        auto* owner = GetOwner();
        auto* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        if (!world)
        {
            return;
        }
        if (!world->FindComponentTick(StaticClass()))
        {
            Core::Component::ComponentTickRegistration tick;
            tick.Name = "RainShelterVolume.PostPhysics";
            tick.Run = [](Component& component, float)
            {
                static_cast<RainShelterVolume&>(component).Tick();
            };
            world->RegisterComponentTick(StaticClass(), tick);
        }
        RefreshSubscription();
    }

    void RainShelterVolume::EndPlay()
    {
        Unbind();
        Component::EndPlay();
    }

    void RainShelterVolume::RefreshSubscription()
    {
        auto* owner = GetOwner();
        auto* collider = owner ? owner->GetComponent<ColliderComponent>() : nullptr;
        if (!collider || collider->IsPendingDestroy())
        {
            Unbind();
            return;
        }
        if (m_Subscription && m_Subscription->Collider == collider->GetColliderHandle())
        {
            return;
        }
        Unbind();

        auto subscription = Core::Container::MakeShared<Subscription>();
        subscription->Owner = this;
        subscription->Collider = collider->GetColliderHandle();
        m_Subscription = subscription;
        const auto onBegin = [subscription](const Physics::PhysicsContactEvent& event)
        {
            if (subscription->Owner)
            {
                subscription->Owner->OnOverlapBegin(event.Other);
            }
        };
        const auto onEnd = [subscription](const Physics::PhysicsContactEvent& event)
        {
            if (subscription->Owner)
            {
                subscription->Owner->OnOverlapEnd(event.Other);
            }
        };
        if (collider->SetTrigger(true) != EPhysicsResult::Success ||
            collider->AddOnOverlapBegin(onBegin, subscription->Begin) != EPhysicsResult::Success ||
            collider->AddOnOverlapEnd(onEnd, subscription->End) != EPhysicsResult::Success)
        {
            Unbind();
            if (!m_bWarned)
            {
                NORVES_LOG_WARNING("RainShelterVolume", "雨宿りのトリガーの設定または通知の登録に失敗しました");
                m_bWarned = true;
            }
        }
    }

    void RainShelterVolume::Unbind()
    {
        if (!m_Subscription)
        {
            return;
        }
        // 物理が配送用に複製したコールバックからも、解除後はこの部品に触れないようにする。
        m_Subscription->Owner = nullptr;
        auto* owner = GetOwner();
        auto* collider = owner ? owner->GetComponent<ColliderComponent>() : nullptr;
        if (collider && collider->GetColliderHandle() == m_Subscription->Collider)
        {
            if (m_Subscription->Begin.IsValid())
            {
                collider->RemoveOnOverlapBegin(m_Subscription->Begin);
            }
            if (m_Subscription->End.IsValid())
            {
                collider->RemoveOnOverlapEnd(m_Subscription->End);
            }
        }
        m_Subscription.reset();
        ClearOverlaps();
    }

    const Core::World* RainShelterVolume::GetActiveColliderWorld() const
    {
        const auto* owner = GetOwner();
        const auto* collider = owner ? owner->GetComponent<ColliderComponent>() : nullptr;
        if (!m_Subscription || !collider || collider->IsPendingDestroy() || !collider->IsEnabled() ||
            collider->GetColliderHandle() != m_Subscription->Collider || !owner->IsActiveInHierarchy())
        {
            return nullptr;
        }
        return owner->GetWorld();
    }

    void RainShelterVolume::OnOverlapBegin(ColliderHandle other)
    {
        const auto* world = GetActiveColliderWorld();
        if (!world || IsPendingDestroy())
        {
            return;
        }
        const auto* entity = FindOwner<ColliderComponent>(*world, [other](const ColliderComponent& collider)
        {
            return collider.GetColliderHandle() == other;
        });
        const auto handle = entity ? entity->GetEntityHandle() : Core::EntityHandle{};
        if (!handle.IsValid())
        {
            return;
        }
        for (auto& overlap : m_Overlaps)
        {
            // コライダーを交換した場合、新しい組の開始が古い組の終了より先に届く。
            if (overlap.Entity == handle || overlap.Collider == other)
            {
                overlap = {other, handle};
                return;
            }
        }
        m_Overlaps.push_back({other, handle});
    }

    void RainShelterVolume::OnOverlapEnd(ColliderHandle other)
    {
        // 相手が破棄されていても、開始時のハンドルで一覧から外せる。
        const auto it = std::find_if(m_Overlaps.begin(), m_Overlaps.end(),
                                     [other](const Overlap& overlap) { return overlap.Collider == other; });
        if (it != m_Overlaps.end())
        {
            const auto entity = it->Entity;
            m_Overlaps.erase(it);
            RestoreExposure(entity);
        }
    }

    bool RainShelterVolume::Shelters(Core::EntityHandle entity) const
    {
        return IsEnabled() && GetActiveColliderWorld() &&
               std::any_of(m_Overlaps.begin(), m_Overlaps.end(),
                           [entity](const Overlap& overlap) { return overlap.Entity == entity; });
    }

    void RainShelterVolume::RestoreExposure(Core::EntityHandle entity) const
    {
        const auto* owner = GetOwner();
        const auto* world = owner ? owner->GetWorld() : nullptr;
        auto* coat = world ? FindCoat(*world, entity) : nullptr;
        if (!coat)
        {
            return;
        }
        const auto* other = FindOwner<RainShelterVolume>(*world, [this, entity](const RainShelterVolume& volume)
        {
            return &volume != this && volume.Shelters(entity);
        });
        if (!other)
        {
            coat->SetRainExposure(1.0f);
        }
    }

    void RainShelterVolume::RestoreAllExposures() const
    {
        for (const auto& overlap : m_Overlaps)
        {
            RestoreExposure(overlap.Entity);
        }
    }

    void RainShelterVolume::ClearOverlaps()
    {
        RestoreAllExposures();
        m_Overlaps.clear();
    }

    void RainShelterVolume::OnOwnerDeactivated()
    {
        ClearOverlaps();
    }

    void RainShelterVolume::Tick()
    {
        if (!bBegunPlay)
        {
            return;
        }
        RefreshSubscription();
        if (m_Overlaps.empty())
        {
            return;
        }
        const auto* world = GetActiveColliderWorld();
        if (!world)
        {
            ClearOverlaps();
            return;
        }
        for (const auto& overlap : m_Overlaps)
        {
            if (auto* coat = FindCoat(*world, overlap.Entity))
            {
                coat->SetRainExposure(0.0f);
            }
        }
    }
}
