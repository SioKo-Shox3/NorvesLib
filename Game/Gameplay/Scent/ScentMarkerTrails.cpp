// 配置された制御点とマーカーの属性を匂いの痕跡へ写す。
#include "Gameplay/Scent/ScentMarkerTrails.h"

#include "AI/Scent/ScentTrailService.h"
#include "Gameplay/Level/ScentTrailComponent.h"
#include "Object/Entity.h"
#include <utility>

namespace Game::Gameplay::Scent
{
    namespace AI = NorvesLib::Modules::AI;
    namespace Level = NorvesLib::Modules::Gameplay::Level;
    using NorvesLib::Core::Container::VariableArray;

    bool GatherScentControlPoints(const Level::ScentTrailComponent& marker, VariableArray<AI::ScentControlPoint>& out)
    {
        VariableArray<NorvesLib::Math::Vector3> positions;
        VariableArray<float> intensities;
        marker.GatherPoints(positions, intensities);

        out.clear();
        if (positions.size() < 2)
        {
            return false;
        }
        out.reserve(positions.size());
        for (size_t i = 0; i < positions.size(); ++i)
        {
            out.push_back({positions[i], intensities[i]});
        }
        return true;
    }

    AI::ScentTrailId RegisterScentTrailFromMarker(const Level::ScentTrailComponent& marker,
        AI::ScentTrailService& trails, const AI::INavTerrainSource* terrain)
    {
        const auto* owner = marker.GetOwner();
        if (!owner || owner->GetObjectId() == 0)
        {
            return AI::kInvalidScentTrailId;
        }
        const auto sourceId = owner->GetObjectId();
        const auto existing = trails.FindTrailBySource(sourceId);
        if (existing != AI::kInvalidScentTrailId)
        {
            return existing;
        }

        VariableArray<AI::ScentControlPoint> points;
        AI::ScentTrail trail;
        if (!GatherScentControlPoints(marker, points) || !AI::BuildScentTrailFromControlPoints(points, terrain, {}, trail))
        {
            return AI::kInvalidScentTrailId;
        }

        trail.Name = *owner->getName();
        trail.DestinationKey = *marker.getTargetKey();
        const float width = marker.getWidth();
        trail.Width = width > 0.0f ? width : 1.0f;
        trail.SourceObjectId = sourceId;
        return trails.AddTrail(std::move(trail));
    }
}
