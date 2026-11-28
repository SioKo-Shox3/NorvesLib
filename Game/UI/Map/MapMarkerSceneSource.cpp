// ワールドの配置階層を辿り、寝床と見どころを地図のマーカーに変換する。
#include "MapMarkerSceneSource.h"

#include "Gameplay/Level/PoiMarkerComponent.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Object/Entity.h"
#include "Object/World.h"

#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        namespace Level = NorvesLib::Modules::Gameplay::Level;
        using NorvesLib::Core::Entity;

        bool IsDestination(const Container::String& category)
        {
            constexpr char destination[] = "destination";
            if (category.size() != sizeof(destination) - 1)
            {
                return false;
            }
            for (size_t i = 0; i < category.size(); ++i)
            {
                const char c = category[i];
                if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != destination[i])
                {
                    return false;
                }
            }
            return true;
        }

        void CollectEntity(const Entity& entity, Container::VariableArray<MapMarkerDesc>& out)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }

            const auto position = entity.GetWorldTransform().position;
            if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z))
            {
                if (const auto* rest = entity.GetComponent<Level::RestPointComponent>())
                {
                    const Container::String& id = *rest->getPointId();
                    if (!id.empty())
                    {
                        auto& marker = out.emplace_back();
                        marker.Id = "rest:" + id;
                        marker.Category = MapMarkerCategory::Bed;
                        marker.LabelKey = *rest->getNameKey();
                        marker.WorldX = position.x;
                        marker.WorldZ = position.z;
                        const float yaw = rest->getArrivalYaw();
                        marker.YawDegrees = std::isfinite(yaw) ? yaw : 0.0;
                    }
                }
                if (const auto* poi = entity.GetComponent<Level::PoiMarkerComponent>(); poi && poi->getbShownOnMap())
                {
                    const Container::String& id = *poi->getPoiId();
                    if (!id.empty())
                    {
                        auto& marker = out.emplace_back();
                        marker.Id = "poi:" + id;
                        marker.Category = IsDestination(*poi->getCategory())
                            ? MapMarkerCategory::Destination : MapMarkerCategory::Landmark;
                        marker.LabelKey = *poi->getNameKey();
                        marker.WorldX = position.x;
                        marker.WorldZ = position.z;
                        const float radius = poi->getDiscoverRadius();
                        marker.DiscoverRadiusMeters = std::isfinite(radius) && radius >= 0.0f ? radius : -1.0;
                    }
                }
            }

            for (const Entity* child : entity.GetChildEntities())
            {
                CollectEntity(*child, out);
            }
        }
    }

    MapMarkerSceneSource::MapMarkerSceneSource(const NorvesLib::Core::World* world)
        : m_World(world)
    {
    }

    void MapMarkerSceneSource::SetWorld(const NorvesLib::Core::World* world)
    {
        m_World = world;
    }

    const char* MapMarkerSceneSource::GetSourceName() const
    {
        return SourceName;
    }

    void MapMarkerSceneSource::CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const
    {
        if (m_World)
        {
            for (const Entity* root : m_World->GetRootEntities())
            {
                CollectEntity(*root, out);
            }
        }
    }
}
