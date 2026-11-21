// 地形と動く物を除き、飛行個体を押し返す最初の障害物を返す。
#include "AI/Flight/SceneQueryFlightProbe.h"

#include "Scene/SceneQuery.h"

namespace NorvesLib::Modules::AI::Flight
{
    EFlightProbeResult SceneQueryFlightProbe::SweepSphere(const Math::Vector3& origin, float radius,
                                                          const Math::Vector3& direction, float maxDistance,
                                                          FlightProbeHit& outHit) const
    {
        using namespace Core::Scene;
        if (!m_SceneQuery)
        {
            return EFlightProbeResult::NoHit;
        }
        PhysicsQueryDesc query{};
        query.Kind = EPhysicsQueryKind::SweepSphere;
        query.Sphere = {origin, radius};
        query.Direction = direction;
        query.MaxDistance = maxDistance;
        query.MaxHits = 1;
        query.Filter.IgnoreEntity = m_IgnoreEntity;
        query.Filter.TriggerPolicy = EPhysicsQueryTriggerPolicy::Exclude;
        query.Filter.MobilityPolicy = EPhysicsQueryMobilityPolicy::StaticOnly;
        query.Filter.bExcludeHeightFields = true;
        const auto result = m_SceneQuery->ExecuteQuery(query, m_Hits);
        if (result == EPhysicsSceneQueryResult::NoHit || result == EPhysicsSceneQueryResult::Unavailable)
        {
            return EFlightProbeResult::NoHit;
        }
        if (result != EPhysicsSceneQueryResult::Success)
        {
            return EFlightProbeResult::Failed;
        }
        if (m_Hits.empty())
        {
            return EFlightProbeResult::NoHit;
        }
        const auto& hit = m_Hits.front();
        outHit = {hit.Distance, hit.Normal, hit.bStartPenetrating};
        return EFlightProbeResult::Hit;
    }
}
