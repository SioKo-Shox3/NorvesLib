// 地形と動く物を除いて球を掃引し、始点で触れて離れていく当たりを飛ばして最初に動きを塞ぐ障害物を返す。
#include "AI/Flight/SceneQueryFlightProbe.h"

#include "Scene/SceneQuery.h"

namespace NorvesLib::Modules::AI::Flight
{
    namespace
    {
        constexpr uint32_t kMaxSweepHits = 8;
    }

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
        query.MaxHits = kMaxSweepHits;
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
        for (const auto& hit : m_Hits)
        {
            const bool atStart = hit.bStartPenetrating || hit.Distance <= Math::GeometrySweepSettings{}.DistanceTolerance;
            if (atStart && Math::Vector3::Dot(hit.Normal, direction) > 0.0f)
            {
                continue;
            }
            outHit = {hit.Distance, hit.Normal, hit.bStartPenetrating};
            return EFlightProbeResult::Hit;
        }
        // 上限まで始点の当たりで埋まると、より先の障害物の有無を判定できない。
        return m_Hits.size() == query.MaxHits ? EFlightProbeResult::Failed : EFlightProbeResult::NoHit;
    }
}
