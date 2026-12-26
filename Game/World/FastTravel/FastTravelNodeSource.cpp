// 休憩点の配置を読み取り、到達記録を保って行き先を更新する。
#include "FastTravelNodeSource.h"

#include "FastTravelRegistry.h"
#include "Container/Set.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Gameplay/World/InteractableComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"
#include "UI/Map/MapMarkerSceneSource.h"

#include <cmath>

namespace Game::FastTravel
{
    namespace
    {
        using NorvesLib::Core::Entity;
        using NorvesLib::Modules::Gameplay::Level::RestPointComponent;
        using NorvesLib::Modules::Gameplay::World::InteractableComponent;

        float GetUnlockRadius(const Entity& entity)
        {
            if (const auto* interactable = entity.GetComponent<InteractableComponent>())
            {
                const float radius = interactable->getEnterRadius();
                if (std::isfinite(radius) && radius > 0.0f)
                {
                    return radius;
                }
            }
            return kFastTravelDefaultUnlockRadiusMeters;
        }

        void CollectEntity(const Entity& entity, Container::VariableArray<FastTravelRestPoint>& out,
                           Container::Set<Container::String>& seen)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }

            const auto position = entity.GetWorldTransform().position;
            if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z))
            {
                for (const auto* inner : entity.GetInners())
                {
                    const auto* rest = NorvesLib::Core::CastTo<RestPointComponent>(inner);
                    if (!rest)
                    {
                        continue;
                    }
                    const auto& id = *rest->getPointId();
                    if (id.empty() || !seen.insert(id).second)
                    {
                        continue;
                    }

                    const bool savePoint = rest->getbSavePoint();
                    const bool advancesTime = rest->getbAdvancesTime();
                    const float yaw = rest->getArrivalYaw();
                    auto& point = out.emplace_back();
                    point.ObjectId = entity.GetObjectId();
                    point.bFastTravel = rest->getbFastTravel();
                    point.bCanRest = savePoint || advancesTime;
                    point.UnlockRadiusMeters = GetUnlockRadius(entity);

                    auto& node = point.Node;
                    node.Id = id;
                    node.Position = position;
                    node.YawDegrees = std::isfinite(yaw) ? yaw : 0.0f;
                    node.NameKey = *rest->getNameKey();
                    node.Kind = point.bCanRest ? EFastTravelNodeKind::Bed : EFastTravelNodeKind::Landmark;
                    node.Unlock = EFastTravelUnlock::Visit;
                    node.bAutoSaveOnArrival = savePoint;
                    node.AdvanceTimeMinutes = advancesTime ? kFastTravelDefaultSleepMinutes : 0.0;
                }
            }

            for (const Entity* child : entity.GetChildEntities())
            {
                CollectEntity(*child, out, seen);
            }
        }
    } // namespace

    void CollectRestPoints(const NorvesLib::Core::World& world, Container::VariableArray<FastTravelRestPoint>& out)
    {
        out.clear();
        Container::Set<Container::String> seen;
        for (const Entity* root : world.GetRootEntities())
        {
            CollectEntity(*root, out, seen);
        }
    }

    bool MergeFastTravelNodes(Container::Span<const FastTravelRestPoint> points, FastTravelRegistry& registry)
    {
        bool bChanged = false;
        for (const auto& point : points)
        {
            bChanged |= point.bFastTravel ? registry.SetNode(point.Node) : registry.RemoveNode(point.Node.Id);
        }
        return bChanged;
    }

    const FastTravelNode* FindFastTravelNodeByMarkerId(const FastTravelRegistry& registry,
                                                     const Container::String& markerId)
    {
        const auto separator = markerId.find(':');
        if (separator == Container::String::npos)
        {
            return nullptr;
        }
        const auto id = markerId.substr(separator + 1);
        return UI::Map::MapMarkerSceneSource::MakeRestMarkerId(id) == markerId ? registry.FindNode(id) : nullptr;
    }
} // namespace Game::FastTravel
