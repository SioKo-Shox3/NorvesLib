// ワールドの階層を辿り、追従対象と敵の位置と向きを地図用に変換する。
#include "MapWorldSources.h"

#include "Component/SpringArmComponent.h"
#include "Container/Map.h"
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

        bool ReadMapPose(const Entity& entity, MapPlayerPose& out)
        {
            const auto transform = entity.GetWorldTransform();
            const auto& position = transform.position;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
            {
                return false;
            }

            const auto forward = transform.rotation * NorvesLib::Math::Vector3(0.0f, 0.0f, -1.0f);
            const double x = forward.x;
            const double z = forward.z;
            constexpr double DegreesPerRadian = 180.0 / 3.14159265358979323846;
            constexpr double MinHorizontalLength = 1.0e-6;
            out.WorldX = position.x;
            out.WorldZ = position.z;
            out.YawDegrees = std::isfinite(x) && std::isfinite(z) && x * x + z * z > MinHorizontalLength * MinHorizontalLength
                ? std::atan2(-x, -z) * DegreesPerRadian : 0.0;
            return true;
        }

        void AppendOrdinal(Container::String& id, size_t ordinal)
        {
            char digits[std::numeric_limits<size_t>::digits10 + 1];
            const auto number = std::to_chars(digits, digits + sizeof(digits), ordinal);
            id += '#';
            id.append(digits, number.ptr - digits);
        }

        Container::String MakeEnemyMarkerId(const Container::String& enemyId, Container::Map<Container::String, size_t>& seen)
        {
            Container::String id = "enemy:";
            id += enemyId;
            auto [it, inserted] = seen.try_emplace(id, 1);
            if (!inserted)
            {
                // 敵の ID 自体が「#2」などで終わる場合も、使用済みの番号を飛ばす。
                do
                {
                    id = it->first;
                    AppendOrdinal(id, ++it->second);
                } while (!seen.try_emplace(id, 1).second);
            }
            return id;
        }
    }

    bool FindMapPlayerPose(const NorvesLib::Core::World& world, MapPlayerPose& out)
    {
        const Entity* pivot = nullptr;
        VisitComponents<SpringArmComponent>(world.GetRootEntities(), [&](const Entity&, const SpringArmComponent& arm)
        {
            if (!arm.HasValidPivot())
            {
                return false;
            }
            pivot = arm.ResolvePivot();
            return true;
        });
        return pivot && ReadMapPose(*pivot, out);
    }

    MapEnemySource::MapEnemySource(const NorvesLib::Core::World* world)
        : m_World(world)
    {
    }

    void MapEnemySource::SetWorld(const NorvesLib::Core::World* world)
    {
        m_World = world;
    }

    const char* MapEnemySource::GetSourceName() const
    {
        return SourceName;
    }

    void MapEnemySource::CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const
    {
        if (!m_World)
        {
            return;
        }

        Container::Map<Container::String, size_t> seen;
        VisitComponents<Enemy::EnemyComponent>(m_World->GetRootEntities(), [&](const Entity& owner, const Enemy::EnemyComponent& enemy)
        {
            if (enemy.GetState() == Enemy::EEnemyState::Defeated)
            {
                return false;
            }
            const auto& id = enemy.GetEnemyId();
            MapPlayerPose pose;
            if (id.empty() || !ReadMapPose(owner, pose))
            {
                return false;
            }

            auto& marker = out.emplace_back();
            marker.Id = MakeEnemyMarkerId(id, seen);
            marker.Category = MapMarkerCategory::Enemy;
            marker.WorldX = pose.WorldX;
            marker.WorldZ = pose.WorldZ;
            marker.YawDegrees = pose.YawDegrees;
            return false;
        });
    }
}
