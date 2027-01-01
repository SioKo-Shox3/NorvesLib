// Entity 階層全体のマーカーのキー、個別 ID、配置条件を検証する。
#include "Gameplay/Level/LevelMarkerValidation.h"

#include "Component/ProtectionRegionComponent.h"
#include "Container/Set.h"
#include "Container/StringBuilder.h"
#include "Gameplay/Level/AnimalSpawnPointComponent.h"
#include "Gameplay/Level/LevelMarkerComponent.h"
#include "Gameplay/Level/PoiMarkerComponent.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Gameplay/Level/ScentTrailComponent.h"
#include "Gameplay/Level/TerritoryMarkerComponent.h"
#include "Gameplay/World/EncounterZoneComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

namespace NorvesLib::Modules::Gameplay::Level
{
    Core::Container::String DescribeProtectionRegionIssue(const Core::Vegetation::ProtectionRegionValidation& validation)
    {
        if (validation.Succeeded())
        {
            return {};
        }

        Core::Container::StringBuilder text(Core::Vegetation::GetProtectionRegionErrorDescription(validation.Error));
        if (validation.OtherEdgeIndex != SIZE_MAX)
        {
            text.AppendFormat("（辺の始点は頂点 %zu と %zu、0 から数えます）", validation.PointIndex, validation.OtherEdgeIndex);
        }
        else if (validation.PointIndex != SIZE_MAX)
        {
            text.AppendFormat("（頂点 %zu、0 から数えます）", validation.PointIndex);
        }
        return text.ToString();
    }

    namespace
    {
        bool HasLiveProtectionRegion(const Core::Entity& entity)
        {
            if (entity.IsPendingDestroy())
            {
                return false;
            }
            for (const auto* inner : entity.GetInners())
            {
                const auto* protection = Core::CastTo<Core::Component::ProtectionRegionComponent>(inner);
                if (protection && !protection->IsPendingDestroy())
                {
                    return true;
                }
            }
            return false;
        }

        void ValidateEntity(Core::Entity& entity, Core::Container::VariableArray<Core::Container::String>& keys,
                            Core::Container::Set<Core::Container::String>& restPointIds,
                            Core::Container::Set<Core::Container::String>& poiIds,
                            Core::Container::VariableArray<LevelMarkerIssue>& outIssues)
        {
            const auto* marker = entity.GetComponent<LevelMarkerComponent>();
            Core::Container::String key;
            if (marker != nullptr)
            {
                key = marker->getKey();
                if (key.empty())
                {
                    outIssues.push_back({ELevelMarkerIssue::EmptyKey, &entity, key});
                }
                for (const auto& previous : keys)
                {
                    if (previous == key)
                    {
                        outIssues.push_back({ELevelMarkerIssue::DuplicateKey, &entity, key});
                        break;
                    }
                }
                keys.push_back(key);
            }

            const bool bTerritory = entity.GetComponent<TerritoryMarkerComponent>() != nullptr;
            const bool bTypedMarker = bTerritory || entity.GetComponent<RestPointComponent>() != nullptr ||
                entity.GetComponent<PoiMarkerComponent>() != nullptr ||
                entity.GetComponent<AnimalSpawnPointComponent>() != nullptr ||
                entity.GetComponent<ScentTrailComponent>() != nullptr;
            if (marker == nullptr && (bTypedMarker || HasLiveProtectionRegion(entity)))
            {
                outIssues.push_back({ELevelMarkerIssue::MissingLevelMarker, &entity, key});
            }
            if (bTerritory && entity.GetComponent<World::EncounterZoneComponent>() == nullptr)
            {
                outIssues.push_back({ELevelMarkerIssue::TerritoryWithoutZone, &entity, key});
            }
            if (entity.GetComponent<ScentTrailPointComponent>() != nullptr)
            {
                const Core::Entity* parent = entity.GetParentEntity();
                if (parent == nullptr || parent->GetComponent<ScentTrailComponent>() == nullptr)
                {
                    outIssues.push_back({ELevelMarkerIssue::OrphanTrailPoint, &entity, key});
                }
            }

            const auto checkMarkerId = [&](const Core::Container::String& id, Core::Container::Set<Core::Container::String>& seenIds)
            {
                if (!id.empty() && !seenIds.insert(id).second)
                {
                    outIssues.push_back({ELevelMarkerIssue::DuplicateMarkerId, &entity, id});
                }
            };
            for (const auto* inner : entity.GetInners())
            {
                if (const auto* rest = Core::CastTo<RestPointComponent>(inner))
                {
                    checkMarkerId(*rest->getPointId(), restPointIds);
                }
                else if (const auto* poi = Core::CastTo<PoiMarkerComponent>(inner))
                {
                    checkMarkerId(*poi->getPoiId(), poiIds);
                }
                else if (const auto* protection = Core::CastTo<Core::Component::ProtectionRegionComponent>(inner))
                {
                    Core::Vegetation::ProtectionRegion region;
                    if (!protection->BuildRegion(region))
                    {
                        continue;
                    }
                    const auto validation = Core::Vegetation::ValidateProtectionRegion(region);
                    if (!validation.Succeeded())
                    {
                        outIssues.push_back({ELevelMarkerIssue::InvalidProtectionRegion, &entity, key,
                                             DescribeProtectionRegionIssue(validation)});
                    }
                }
            }

            for (Core::Entity* child : entity.GetChildEntities())
            {
                ValidateEntity(*child, keys, restPointIds, poiIds, outIssues);
            }
        }
    }

    bool ValidateLevelMarkers(const Core::World& world, Core::Container::VariableArray<LevelMarkerIssue>& outIssues)
    {
        outIssues.clear();
        Core::Container::VariableArray<Core::Container::String> keys;
        Core::Container::Set<Core::Container::String> restPointIds;
        Core::Container::Set<Core::Container::String> poiIds;
        for (Core::Entity* root : world.GetRootEntities())
        {
            ValidateEntity(*root, keys, restPointIds, poiIds, outIssues);
        }
        return outIssues.empty();
    }
} // namespace NorvesLib::Modules::Gameplay::Level
