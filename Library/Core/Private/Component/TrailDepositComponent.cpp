// 固定歩の終わりの位置から、地面を続けて移動した区間だけを踏み跡に渡す。
#include "Component/TrailDepositComponent.h"

#include "Ecs/EcsScheduler.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Vegetation/TrailDepositQueue.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(TrailDepositComponent, Component)

    TrailDepositComponent::TrailDepositComponent()
    {
        SetDefaults();
    }

    TrailDepositComponent::TrailDepositComponent(const FieldInitializer* initializer) : Component(initializer)
    {
        SetDefaults();
    }

    TrailDepositComponent::TrailDepositComponent(const IUnknown* sourceObject) : Component(sourceObject)
    {
        SetDefaults();
    }

    void TrailDepositComponent::SetDefaults()
    {
        Weight = 0.02f;
        Width = 0.5f;
        WalkerId = 0;
        GroundOffset = 0.0f;
        GroundTolerance = 0.15f;
        GroundToleranceWithoutCheck = 0.02f;
        TeleportDistance = 3.0f;
    }

    TrailDepositComponent::~TrailDepositComponent()
    {
        Unregister();
    }

    void TrailDepositComponent::Finalize()
    {
        Unregister();
        Component::Finalize();
    }

    void TrailDepositComponent::OnEcsRowAttached()
    {
        const Entity* owner = GetOwner();
        if (m_Gatherer || !Engine::GEngine || !owner || owner->GetWorld() != &Engine::GEngine->GetWorld())
        {
            return;
        }

        auto& vegetation = Engine::GEngine->GetVegetation();
        if (!vegetation.m_TrailDepositGatherer)
        {
            vegetation.m_TrailDepositGatherer = Container::MakeUnique<TrailDepositGatherer>(vegetation.GetTrailDepositQueue());
        }
        vegetation.m_TrailDepositGatherer->Register(*this);
    }

    void TrailDepositComponent::OnEcsRowDetaching()
    {
        Unregister();
    }

    void TrailDepositComponent::Unregister()
    {
        if (m_Gatherer)
        {
            EndSegment();
            m_Gatherer->Unregister(*this);
        }
    }

    void TrailDepositComponent::OnDisabled()
    {
        EndSegment();
    }

    void TrailDepositComponent::OnOwnerDeactivated()
    {
        EndSegment();
    }

    void TrailDepositComponent::SetGroundedCheck(GroundedCheck check)
    {
        m_GroundedCheck = check;
    }

    void TrailDepositComponent::MarkTeleported()
    {
        EndSegment();
    }

    bool TrailDepositComponent::Validate(const Math::Vector3& position)
    {
        const auto nonNegative = [](float value)
        {
            return std::isfinite(value) && value >= 0.0f;
        };
        const bool valid = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
            std::isfinite(Weight.Get()) && Weight > 0.0f &&
            nonNegative(Width) && Width <= Vegetation::TrailMaxSegmentWidthMeters &&
            nonNegative(GroundOffset) && nonNegative(GroundTolerance) &&
            nonNegative(GroundToleranceWithoutCheck) && nonNegative(TeleportDistance);
        if (!valid && !m_bWarnedInvalid)
        {
            NORVES_LOG_WARNING("Vegetation", "踏み跡の位置または設定が不正です（通り手 %llu）", WalkerId.Get());
        }
        m_bWarnedInvalid = !valid;
        return valid;
    }

    bool TrailDepositComponent::IsGrounded(const Entity& owner, const Math::Vector3& position) const
    {
        if (m_GroundedCheck && !m_GroundedCheck(owner))
        {
            return false;
        }

        const float footY = position.y - GroundOffset;
        const float tolerance = m_GroundedCheck ? GroundTolerance.Get() : GroundToleranceWithoutCheck.Get();
        const Math::Vector3 origin(position.x, footY + tolerance, position.z);
        Scene::PhysicsQueryFilter filter;
        filter.IgnoreEntity = owner.GetEntityHandle();
        filter.TriggerPolicy = Scene::EPhysicsQueryTriggerPolicy::Exclude;
        Scene::GroundQueryHit hit;
        auto& engine = *Engine::GEngine;
        if (engine.GetSceneQuery().QueryGround(origin, 2.0f * tolerance, hit, filter) != Scene::EPhysicsSceneQueryResult::Success ||
            !hit.bHit || !(std::abs(footY - hit.Point.y) <= tolerance))
        {
            return false;
        }

        // 踏み跡は地形の平面にしか残せない。高い床から真下の地形へ写さず、地形がない場所では床を地面とする。
        Rendering::Terrain::GroundSample ground;
        return hit.bTerrain || !engine.GetTerrainSystem().SampleGround(position.x, position.z, ground) ||
            !ground.bValid || hit.Point.y - ground.Height <= tolerance;
    }

    void TrailDepositComponent::EndSegment()
    {
        m_bContinuing = false;
    }

    void TrailDepositComponent::Sample()
    {
        const Entity* owner = GetOwner();
        if (!owner || !owner->IsActiveInHierarchy() || !owner->IsTickEnabled() ||
            !IsActive() || !IsTickEnabled() || IsPendingDestroy())
        {
            EndSegment();
            return;
        }

        const auto position = owner->GetWorldTransform().position;
        if (!Validate(position) || !IsGrounded(*owner, position))
        {
            EndSegment();
            return;
        }

        if (m_bContinuing)
        {
            const double dx = static_cast<double>(position.x) - m_PreviousPosition.x;
            const double dy = static_cast<double>(position.y) - m_PreviousPosition.y;
            const double dz = static_cast<double>(position.z) - m_PreviousPosition.z;
            if (dx * dx + dy * dy + dz * dz > static_cast<double>(TeleportDistance) * TeleportDistance)
            {
                EndSegment();
            }
            else if (dx != 0.0 || dz != 0.0)
            {
                m_Gatherer->m_Queue.Add(WalkerId, {m_PreviousPosition.x, m_PreviousPosition.z,
                                                  position.x, position.z, Width, Weight});
            }
        }

        // 瞬間移動した場合も、移動先を次の歩の始点にする。
        m_PreviousPosition = position;
        m_bContinuing = true;
    }

    TrailDepositGatherer::~TrailDepositGatherer()
    {
        DiscardHistory();
        for (auto* component : m_Components)
        {
            component->m_Gatherer = nullptr;
        }
    }

    void TrailDepositGatherer::Register(TrailDepositComponent& component)
    {
        m_Components.push_back(&component);
        component.m_Gatherer = this;
    }

    void TrailDepositGatherer::Unregister(TrailDepositComponent& component)
    {
        auto it = std::find(m_Components.begin(), m_Components.end(), &component);
        if (static_cast<size_t>(it - m_Components.begin()) < m_ReadyCount)
        {
            --m_ReadyCount;
        }
        m_Components.erase(it);
        component.m_Gatherer = nullptr;
    }

    void TrailDepositGatherer::DiscardHistory()
    {
        for (auto* component : m_Components)
        {
            component->EndSegment();
        }
    }

    void TrailDepositGatherer::EnsureFixedEnd()
    {
        // 固定歩の途中で追加された部品は、系がすでにあっても次のフレームから読む。
        m_ReadyCount = m_Components.size();
        if (m_ReadyCount == 0 || !Engine::GEngine)
        {
            return;
        }

        auto& world = Engine::GEngine->GetWorld();
        auto& scheduler = world.GetScheduler();
        constexpr const char* name = "FixedEnd.TrailDeposit";
        if (scheduler.FindSystem(name) != Ecs::kInvalidEcsSystem)
        {
            return;
        }

        Ecs::SystemDesc desc;
        desc.Name = name;
        desc.Stage = scheduler.FindStage("FixedEnd");
        desc.After.push_back(scheduler.FindSystem("FixedEnd.UpdateTransforms"));
        desc.Thread = ThreadPolicy::GameThreadOnly;
        // 系は World と同じ寿命なので、先に破棄される収集役のポインタは持たせない。
        desc.User = &world;
        desc.Run = [](void* user, const Ecs::EcsSystemContext&)
        {
            if (!Engine::GEngine || &Engine::GEngine->GetWorld() != user)
            {
                return;
            }
            const auto& gatherer = Engine::GEngine->GetVegetation().m_TrailDepositGatherer;
            if (gatherer)
            {
                for (size_t i = 0; i < gatherer->m_ReadyCount; ++i)
                {
                    gatherer->m_Components[i]->Sample();
                }
            }
        };
        if (scheduler.RegisterSystem(desc) == Ecs::kInvalidEcsSystem && !m_bWarnedRegistration)
        {
            NORVES_LOG_WARNING("Vegetation", "固定歩の終わりに踏み跡を集める系 %s を登録できません", name);
            m_bWarnedRegistration = true;
        }
    }
}
