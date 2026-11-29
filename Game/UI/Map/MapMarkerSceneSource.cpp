// ワールドの配置階層を辿り、寝床と見どころを地図のマーカーに変換する。
#include "MapMarkerSceneSource.h"

#include "Gameplay/Level/LevelMarkerComponent.h"
#include "Gameplay/Level/PoiMarkerComponent.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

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

        Container::String MakeMarkerId(const char* type, const Container::String& id,
                                       const Container::String& key, size_t& emptyIdCount)
        {
            if (!id.empty())
            {
                return Container::String(type) + ":" + id;
            }
            if (key.empty())
            {
                return {};
            }

            Container::String result(type);
            if (++emptyIdCount > 1)
            {
                char digits[std::numeric_limits<size_t>::digits10 + 1];
                const auto number = std::to_chars(digits, digits + sizeof(digits), emptyIdCount);
                result += '#';
                result.append(digits, number.ptr - digits);
            }
            result += '@';
            result += key;
            return result;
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
                Container::String key;
                if (const auto* levelMarker = entity.GetComponent<Level::LevelMarkerComponent>())
                {
                    key = levelMarker->getKey();
                }
                size_t emptyRestIdCount = 0;
                size_t emptyPoiIdCount = 0;
                for (const auto* inner : entity.GetInners())
                {
                    if (const auto* rest = NorvesLib::Core::CastTo<Level::RestPointComponent>(inner))
                    {
                        auto id = MakeMarkerId("rest", *rest->getPointId(), key, emptyRestIdCount);
                        if (id.empty())
                        {
                            continue;
                        }
                        auto& marker = out.emplace_back();
                        marker.Id = std::move(id);
                        marker.Category = MapMarkerCategory::Bed;
                        marker.LabelKey = *rest->getNameKey();
                        marker.WorldX = position.x;
                        marker.WorldZ = position.z;
                        const float yaw = rest->getArrivalYaw();
                        marker.YawDegrees = std::isfinite(yaw) ? yaw : 0.0;
                    }
                    else if (const auto* poi = NorvesLib::Core::CastTo<Level::PoiMarkerComponent>(inner))
                    {
                        // 地図での表示を切り替えても、後続の見どころの番号を保つ。
                        auto id = MakeMarkerId("poi", *poi->getPoiId(), key, emptyPoiIdCount);
                        if (!poi->getbShownOnMap() || id.empty())
                        {
                            continue;
                        }
                        auto& marker = out.emplace_back();
                        marker.Id = std::move(id);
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
