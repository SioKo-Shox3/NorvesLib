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
        // 通知と毎フレームの照合で配列の領域を使い回す。
        Core::Container::VariableArray<Core::EntityHandle> Scratch;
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
        const auto onOverlapChanged = [subscription](const Physics::PhysicsContactEvent&)
        {
            if (subscription->Owner)
            {
                subscription->Owner->SyncOverlaps();
            }
        };
        if (collider->SetTrigger(true) != EPhysicsResult::Success ||
            collider->AddOnOverlapBegin(onOverlapChanged, subscription->Begin) != EPhysicsResult::Success ||
            collider->AddOnOverlapEnd(onOverlapChanged, subscription->End) != EPhysicsResult::Success)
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

    const ColliderComponent* RainShelterVolume::GetActiveCollider() const
    {
        const auto* owner = GetOwner();
        if (!m_Subscription || IsPendingDestroy() || !owner || !owner->IsActiveInHierarchy() || !owner->GetWorld())
        {
            return nullptr;
        }
        const auto* collider = owner->GetComponent<ColliderComponent>();
        if (!collider || collider->IsPendingDestroy() || !collider->IsEnabled() ||
            collider->GetColliderHandle() != m_Subscription->Collider)
        {
            return nullptr;
        }
        return collider;
    }

    void RainShelterVolume::SyncOverlaps()
    {
        const auto* collider = GetActiveCollider();
        if (!collider)
        {
            ClearOverlaps();
            return;
        }

        // 停止中に通知が届かなかった場合も、直前の固定ステップの組に合わせる。
        auto& current = m_Subscription->Scratch;
        collider->GetOverlappingEntities(current);
        for (const auto entity : m_Overlaps)
        {
            if (std::find(current.begin(), current.end(), entity) == current.end())
            {
                RestoreExposure(entity);
            }
        }
        m_Overlaps.swap(current);
        current.clear();
    }

    bool RainShelterVolume::Shelters(Core::EntityHandle entity) const
    {
        return IsEnabled() && GetActiveCollider() &&
               std::find(m_Overlaps.begin(), m_Overlaps.end(), entity) != m_Overlaps.end();
    }

    bool RainShelterVolume::HasOtherShelter(const Core::Entity& root, Core::EntityHandle entity) const
    {
        if (root.IsPendingDestroy())
        {
            return false;
        }
        for (const auto* inner : root.GetInners())
        {
            if (const auto* child = Core::CastTo<Core::Entity>(inner))
            {
                if (HasOtherShelter(*child, entity))
                {
                    return true;
                }
            }
            else if (const auto* volume = Core::CastTo<RainShelterVolume>(inner);
                     volume && volume != this && volume->Shelters(entity))
            {
                return true;
            }
        }
        return false;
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
        for (const auto* root : world->GetRootEntities())
        {
            if (HasOtherShelter(*root, entity))
            {
                return;
            }
        }
        coat->SetRainExposure(1.0f);
    }

    void RainShelterVolume::RestoreAllExposures() const
    {
        for (const auto entity : m_Overlaps)
        {
            RestoreExposure(entity);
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
        SyncOverlaps();
        if (m_Overlaps.empty())
        {
            return;
        }
        const auto* world = GetOwner()->GetWorld();
        for (const auto entity : m_Overlaps)
        {
            if (auto* coat = FindCoat(*world, entity))
            {
                coat->SetRainExposure(0.0f);
            }
        }
    }
}
