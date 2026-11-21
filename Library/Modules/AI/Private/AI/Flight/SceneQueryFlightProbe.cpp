// 地形と動く物を除き、飛行個体を押し返す最初の障害物を返す。
#include "AI/Flight/SceneQueryFlightProbe.h"

#include "Scene/SceneQuery.h"

namespace NorvesLib::Modules::AI::Flight
{
    bool SceneQueryFlightProbe::SweepSphere(const Math::Vector3& origin, float radius, const Math::Vector3& direction,
                                            float maxDistance, FlightProbeHit& outHit) const
    {
        using namespace Core::Scene;
        if (!m_SceneQuery)
        {
            return false;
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
        if (m_SceneQuery->ExecuteQuery(query, m_Hits) != EPhysicsSceneQueryResult::Success || m_Hits.empty())
        {
            return false;
        }
        const auto& hit = m_Hits.front();
        outHit = {hit.Distance, hit.Normal, hit.bStartPenetrating};
        return true;
    }
}
