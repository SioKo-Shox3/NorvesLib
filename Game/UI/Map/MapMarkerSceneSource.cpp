// ワールドの配置階層を辿り、寝床と見どころを地図のマーカーに変換する。
#include "MapMarkerSceneSource.h"

#include "Container/Set.h"
#include "Gameplay/Level/LevelMarkerComponent.h"
#include "Gameplay/Level/PoiMarkerComponent.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Logging/LogMacros.h"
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

        constexpr char kRestMarkerType[] = "rest";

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

        void AppendOrdinal(Container::String& id, size_t ordinal)
        {
            char digits[std::numeric_limits<size_t>::digits10 + 1];
            const auto number = std::to_chars(digits, digits + sizeof(digits), ordinal);
            id += '#';
            id.append(digits, number.ptr - digits);
        }

        Container::String MakeIndividualMarkerId(const char* type, const Container::String& id)
        {
            if (id.empty())
            {
                return {};
            }
            return Container::String(type) + ":" + id;
        }

        Container::String MakeMarkerId(const char* type, const Container::String& id,
                                       const Container::String& key, size_t& emptyIdCount)
        {
            if (!id.empty())
            {
                return MakeIndividualMarkerId(type, id);
            }
            if (key.empty())
            {
                return {};
            }

            Container::String result(type);
            if (++emptyIdCount > 1)
            {
                AppendOrdinal(result, emptyIdCount);
            }
            result += '@';
            result += key;
            return result;
        }

        bool ReserveMarkerId(Container::Set<Container::String>& seen, const Container::String& id,
                             const Container::String& key)
        {
            if (id.empty())
            {
                return false;
            }
            if (!seen.insert(id).second)
            {
                NORVES_LOG_WARNING("MapMarker", "マーカー ID %s が重複しています。Key「%s」の配置は地図に出しません",
                                   id.c_str(), key.c_str());
                return false;
            }
            return true;
        }

        void CollectEntity(const Entity& entity, Container::VariableArray<MapMarkerDesc>& out,
                           Container::Set<Container::String>& seen)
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
                        auto id = MakeMarkerId(kRestMarkerType, *rest->getPointId(), key, emptyRestIdCount);
                        if (!ReserveMarkerId(seen, id, key))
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
                        // 非表示でも ID を確保し、発見の印が後の配置へ移るのを防ぐ。
                        auto id = MakeMarkerId("poi", *poi->getPoiId(), key, emptyPoiIdCount);
                        if (!ReserveMarkerId(seen, id, key) || !poi->getbShownOnMap())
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
                CollectEntity(*child, out, seen);
            }
        }
    } // namespace

    Container::String MapMarkerSceneSource::MakeRestMarkerId(const Container::String& pointId)
    {
        return MakeIndividualMarkerId(kRestMarkerType, pointId);
    }

    MapMarkerSceneSource::MapMarkerSceneSource(const NorvesLib::Core::World* world)
        : m_World(world)
    {
    }

    void MapMarkerSceneSource::SetWorld(const NorvesLib::Core::World* world)
    {
        m_World = world;
    }

    bool MapMarkerSceneSource::SetRetainedMarkers(Container::VariableArray<MapMarkerDesc> markers)
    {
        if (m_RetainedMarkers == markers)
        {
            return false;
        }
        m_RetainedMarkers = std::move(markers);
        return true;
    }

    const char* MapMarkerSceneSource::GetSourceName() const
    {
        return SourceName;
    }

    void MapMarkerSceneSource::CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const
    {
        if (!m_World)
        {
            return;
        }

        Container::Set<Container::String> seen;
        for (const Entity* root : m_World->GetRootEntities())
        {
            CollectEntity(*root, out, seen);
        }
        for (const auto& marker : m_RetainedMarkers)
        {
            if (seen.insert(marker.Id).second)
            {
                out.push_back(marker);
            }
        }
    }
} // namespace Game::UI::Map
