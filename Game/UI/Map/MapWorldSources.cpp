// ワールドの階層を辿り、追従対象と敵の位置と向きを地図用に変換する。
#include "MapWorldSources.h"

#include "Component/CameraComponent.h"
#include "Component/SpringArmComponent.h"
#include "Gameplay/Camera/FollowCameraComponent.h"
#include "Gameplay/Enemy/EnemyComponent.h"
#include "Math/Transform.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

#include <charconv>
#include <cmath>
#include <limits>

namespace Game::UI::Map
{
    namespace
    {
        namespace Enemy = NorvesLib::Modules::Gameplay::Enemy;
        using NorvesLib::Core::Component::CameraComponent;
        using NorvesLib::Core::Component::SpringArmComponent;
        using NorvesLib::Core::Entity;

        // 親の部品を子より先に調べ、visit が true を返したら探索を打ち切る。
        template <typename T, typename Visitor>
        bool VisitComponents(const Container::VariableArray<Entity*>& entities, const Visitor& visit)
        {
            for (const Entity* entity : entities)
            {
                if (entity->IsPendingDestroy())
                {
                    continue;
                }
                for (const auto* inner : entity->GetInners())
                {
                    const auto* component = NorvesLib::Core::CastTo<T>(inner);
                    if (component && visit(*entity, *component))
                    {
                        return true;
                    }
                }
                if (VisitComponents<T>(entity->GetChildEntities(), visit))
                {
                    return true;
                }
            }
            return false;
        }

        const CameraComponent* FindActiveCameraWithLowestOrder(const Entity& owner)
        {
            const CameraComponent* first = nullptr;
            for (const auto* inner : owner.GetInners())
            {
                const auto* camera = NorvesLib::Core::CastTo<CameraComponent>(inner);
                if (camera && camera->IsActive() && !camera->IsPendingDestroy() && camera->IsActiveCamera()
                    && (!first || camera->GetRenderOrder() < first->GetRenderOrder()))
                {
                    first = camera;
                }
            }
            return first;
        }

        bool ReadMapPose(const Entity& entity, MapPlayerPose& out)
        {
            const auto transform = entity.GetWorldTransform();
            const auto& position = transform.position;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
            {
                return false;
            }

            const auto forward = transform.rotation * NorvesLib::Math::Vector3::UnitZ;
            const double x = forward.x;
            const double z = forward.z;
            constexpr double DegreesPerRadian = 180.0 / 3.14159265358979323846;
            constexpr double MinHorizontalLength = 1.0e-6;
            out.WorldX = position.x;
            out.WorldZ = position.z;
            out.YawDegrees = std::isfinite(x) && std::isfinite(z) && x * x + z * z > MinHorizontalLength * MinHorizontalLength
                ? std::atan2(x, z) * DegreesPerRadian : 0.0;
            return true;
        }

        void AppendOrdinal(Container::String& id, size_t ordinal)
        {
            char digits[std::numeric_limits<size_t>::digits10 + 1];
            const auto number = std::to_chars(digits, digits + sizeof(digits), ordinal);
            id += '#';
            id.append(digits, number.ptr - digits);
        }
    }

    bool FindMapPlayerPose(const NorvesLib::Core::World& world, MapPlayerPose& out)
    {
        const Entity* firstPivot = nullptr;
        const Entity* activePivot = nullptr;
        bool activeIsFollow = false;
        uint8_t activeOrder = 0;
        VisitComponents<SpringArmComponent>(world.GetRootEntities(), [&](const Entity& owner, const SpringArmComponent& arm)
        {
            if (!arm.IsActive() || arm.IsPendingDestroy() || !owner.IsActiveInHierarchy())
            {
                return false;
            }
            const Entity* target = arm.ResolvePivot();
            if (!target)
            {
                return false;
            }
            if (!firstPivot)
            {
                firstPivot = target;
            }
            if (!arm.IsTickEnabled() || !owner.IsTickEnabled())
            {
                return false;
            }
            const auto* camera = FindActiveCameraWithLowestOrder(owner);
            if (!camera)
            {
                return false;
            }

            const bool isFollow = NorvesLib::Core::IsA<Game::Gameplay::FollowCameraComponent>(&arm);
            const auto order = camera->GetRenderOrder();
            if (!activePivot || (isFollow && !activeIsFollow) || (isFollow == activeIsFollow && order < activeOrder))
            {
                activePivot = target;
                activeIsFollow = isFollow;
                activeOrder = order;
            }
            return false;
        });
        const Entity* pivot = activePivot ? activePivot : firstPivot;
        return pivot && ReadMapPose(*pivot, out);
    }

    MapEnemySource::MapEnemySource(const NorvesLib::Core::World* world)
        : m_World(world)
    {
    }

    void MapEnemySource::SetWorld(const NorvesLib::Core::World* world)
    {
        if (m_World == world)
        {
            return;
        }
        m_World = world;
        ResetMarkerIds();
    }

    void MapEnemySource::ResetMarkerIds()
    {
        m_MarkerIdByObjectId.clear();
        m_NextOrdinalByEnemyId.clear();
        m_UsedMarkerIds.clear();
    }

    const char* MapEnemySource::GetSourceName() const
    {
        return SourceName;
    }

    const Container::String& MapEnemySource::GetOrAssignMarkerId(uint64_t objectId, const Container::String& enemyId) const
    {
        auto [it, inserted] = m_MarkerIdByObjectId.try_emplace(objectId);
        auto& id = it->second;
        if (!inserted)
        {
            return id;
        }

        // 初めて見た順に採番する。同じ World で走査順が同じなら、再起動後も同じ個体に同じ ID が付く。
        auto& nextOrdinal = m_NextOrdinalByEnemyId.try_emplace(enemyId, 1).first->second;
        do
        {
            id = "enemy:";
            id += enemyId;
            const size_t ordinal = nextOrdinal++;
            if (ordinal > 1)
            {
                AppendOrdinal(id, ordinal);
            }
            // 敵の ID 自体が「#2」などで終わる場合も、使用済みの ID は飛ばす。
        } while (!m_UsedMarkerIds.insert(id).second);
        return id;
    }

    void MapEnemySource::CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const
    {
        if (!m_World)
        {
            return;
        }

        VisitComponents<Enemy::EnemyComponent>(m_World->GetRootEntities(), [&](const Entity& owner, const Enemy::EnemyComponent& enemy)
        {
            const auto& enemyId = enemy.GetEnemyId();
            if (enemyId.empty())
            {
                return false;
            }

            // 撃破済みの個体にも番号を確保し、発見済みの印が別の個体に移るのを防ぐ。
            const auto& id = GetOrAssignMarkerId(owner.GetObjectId(), enemyId);
            MapPlayerPose pose;
            if (enemy.GetState() == Enemy::EEnemyState::Defeated || !ReadMapPose(owner, pose))
            {
                return false;
            }

            auto& marker = out.emplace_back();
            marker.Id = id;
            marker.Category = MapMarkerCategory::Enemy;
            marker.WorldX = pose.WorldX;
            marker.WorldZ = pose.WorldZ;
            marker.YawDegrees = pose.YawDegrees;
            return false;
        });
    }
}
