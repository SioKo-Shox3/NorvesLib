// 静的な障害物を球で掃引し、離れていく接触で結果が埋まれば上限を広げて進路を確かめる。
#include "AI/Flight/SceneQueryFlightProbe.h"

#include "Scene/SceneQuery.h"

#include <cstdint>

namespace NorvesLib::Modules::AI::Flight
{
    namespace
    {
        constexpr uint32_t kInitialSweepHits = 8;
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
        query.MaxHits = kInitialSweepHits;
        query.Filter.IgnoreEntity = m_IgnoreEntity;
        query.Filter.TriggerPolicy = EPhysicsQueryTriggerPolicy::Exclude;
        query.Filter.MobilityPolicy = EPhysicsQueryMobilityPolicy::StaticOnly;
        query.Filter.bExcludeHeightFields = true;
        for (;;)
        {
            const auto result = m_SceneQuery->ExecuteQuery(query, m_Hits);
            if (result == EPhysicsSceneQueryResult::NoHit)
            {
                return EFlightProbeResult::NoHit;
            }
            if (result == EPhysicsSceneQueryResult::Unavailable)
            {
                // 照会先が未接続なら物理は無い。接続済みなら進路を確認できなかった。
                uint64_t sequence{};
                return m_SceneQuery->GetPublishedSnapshotSequence(sequence) == EPhysicsSceneQueryResult::Unavailable
                    ? EFlightProbeResult::NoHit
                    : EFlightProbeResult::Failed;
            }
            if (result != EPhysicsSceneQueryResult::Success)
            {
                return EFlightProbeResult::Failed;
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
            if (m_Hits.size() < query.MaxHits)
            {
                return EFlightProbeResult::NoHit;
            }
            // 始点の接触で上限まで埋まると、その先にある障害物が結果から漏れることがある。
            if (query.MaxHits == UINT32_MAX)
            {
                return EFlightProbeResult::Failed;
            }
            query.MaxHits = query.MaxHits > UINT32_MAX / 2 ? UINT32_MAX : query.MaxHits * 2;
        }
    }
}
