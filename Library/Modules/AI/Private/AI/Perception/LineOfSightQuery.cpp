// 視線のうち物理判定が必要な区間だけを集め、固体による遮蔽を要求順に返す。
#include "AI/Perception/LineOfSightQuery.h"

#include "Logging/LogMacros.h"
#include "Scene/SceneQuery.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace NorvesLib::Modules::AI::Perception
{
    using Core::Scene::EPhysicsSceneQueryResult;

    namespace
    {
        constexpr uint32_t kMaxSelfHitRetries = 4;

        bool IsFinitePoint(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

#if NORVES_ENABLE_LOGGING
        const char* GetQueryResultName(EPhysicsSceneQueryResult result)
        {
            switch (result)
            {
            case EPhysicsSceneQueryResult::Success: return "Success";
            case EPhysicsSceneQueryResult::NoHit: return "NoHit";
            case EPhysicsSceneQueryResult::Unavailable: return "Unavailable";
            case EPhysicsSceneQueryResult::NotReady: return "NotReady";
            case EPhysicsSceneQueryResult::InvalidArgument: return "InvalidArgument";
            case EPhysicsSceneQueryResult::WrongThread: return "WrongThread";
            case EPhysicsSceneQueryResult::AlreadyBound: return "AlreadyBound";
            case EPhysicsSceneQueryResult::ProviderMismatch: return "ProviderMismatch";
            case EPhysicsSceneQueryResult::IterationLimit: return "IterationLimit";
            default: return "Unknown";
            }
        }
#endif
    }

    void LineOfSightQuery::ExecuteBatch(const Core::Scene::SceneQuery& query, Core::Container::Span<const LineOfSightRequest> requests,
                                        const LineOfSightSettings& settings, Core::Container::VariableArray<ELineOfSightResult>& outResults)
    {
        outResults.resize(requests.size());
        m_Rays.clear();
        m_RequestIndices.clear();
        m_LastRayCount = 0;
        m_LastAssumedVisibleCount = 0;

        for (size_t i = 0; i < requests.size(); ++i)
        {
            const auto& request = requests[i];
            if (!IsFinitePoint(request.From) || !IsFinitePoint(request.To) || !std::isfinite(settings.ClearanceMeters))
            {
                outResults[i] = ELineOfSightResult::Blocked;
                continue;
            }

            const double dx = static_cast<double>(request.To.x) - request.From.x;
            const double dy = static_cast<double>(request.To.y) - request.From.y;
            const double dz = static_cast<double>(request.To.z) - request.From.z;
            const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (length <= settings.ClearanceMeters)
            {
                outResults[i] = ELineOfSightResult::Clear;
                continue;
            }

            auto& desc = m_Rays.emplace_back();
            desc.Kind = Core::Scene::EPhysicsQueryKind::RaycastClosest;
            desc.Ray.Origin = request.From;
            if (length > 0.0)
            {
                desc.Ray.Direction = {static_cast<float>(dx / length), static_cast<float>(dy / length), static_cast<float>(dz / length)};
            }
            desc.MaxDistance = static_cast<float>(length - settings.ClearanceMeters);
            desc.MaxHits = 1;
            desc.Filter.LayerMask = settings.LayerMask;
            desc.Filter.TriggerPolicy = Core::Scene::EPhysicsQueryTriggerPolicy::Exclude;
            desc.Filter.bExcludeHeightFields = true;
            auto& ignored = desc.Filter.IgnoreColliders;
            const size_t selfCount = std::min(std::size(ignored), request.SelfColliders.size());
            const size_t targetCount = std::min(std::size(ignored) - selfCount, request.TargetColliders.size());
            std::copy_n(request.SelfColliders.begin(), selfCount, ignored);
            std::copy_n(request.TargetColliders.begin(), targetCount, ignored + selfCount);
            m_RequestIndices.push_back(i);
        }

        if (m_Rays.empty())
        {
            return;
        }

        auto failure = EPhysicsSceneQueryResult::Success;
        for (uint32_t retry = 0; !m_Rays.empty(); ++retry)
        {
            m_LastRayCount += static_cast<uint32_t>(m_Rays.size());
            const auto batchResult = query.ExecuteBatch(m_Rays, m_Hits, m_BatchResults);
            if (batchResult != EPhysicsSceneQueryResult::Success)
            {
                for (const size_t index : m_RequestIndices)
                {
                    outResults[index] = ELineOfSightResult::AssumedVisible;
                }
                m_LastAssumedVisibleCount += static_cast<uint32_t>(m_RequestIndices.size());
                failure = batchResult;
                break;
            }

            size_t retryCount = 0;
            for (size_t i = 0; i < m_BatchResults.size(); ++i)
            {
                const auto& item = m_BatchResults[i];
                const size_t index = m_RequestIndices[i];
                auto& result = outResults[index];
                if (item.Result == EPhysicsSceneQueryResult::NoHit ||
                    (item.Result == EPhysicsSceneQueryResult::Success && item.HitCount == 0))
                {
                    result = ELineOfSightResult::Clear;
                    continue;
                }
                if (item.Result != EPhysicsSceneQueryResult::Success)
                {
                    result = ELineOfSightResult::AssumedVisible;
                    ++m_LastAssumedVisibleCount;
                    if (failure == EPhysicsSceneQueryResult::Success)
                    {
                        failure = item.Result;
                    }
                    continue;
                }

                const auto& request = requests[index];
                const auto collider = m_Hits[item.FirstHit].Collider;
                if (std::ranges::contains(request.TargetColliders, collider))
                {
                    result = ELineOfSightResult::Clear;
                }
                else if (!std::ranges::contains(request.SelfColliders, collider))
                {
                    result = ELineOfSightResult::Blocked;
                }
                else if (retry == kMaxSelfHitRetries)
                {
                    // 上限まで自分に当たり続けても、自分の体では視線を遮らない。
                    result = ELineOfSightResult::Clear;
                }
                else
                {
                    // 直近の当たりを先頭に足し、過去の当たりを残したまま次の一括照会を詰める。
                    auto& ignored = m_Rays[i].Filter.IgnoreColliders;
                    std::shift_right(std::begin(ignored), std::end(ignored), 1);
                    ignored[0] = collider;
                    m_Rays[retryCount] = m_Rays[i];
                    m_RequestIndices[retryCount] = index;
                    ++retryCount;
                }
            }
            m_Rays.resize(retryCount);
            m_RequestIndices.resize(retryCount);
        }

        if (failure == m_LastFailure)
        {
            return;
        }
        m_LastFailure = failure;
        if (failure == EPhysicsSceneQueryResult::Success)
        {
            NORVES_LOG_INFO("AI", "物理の問い合わせが使えるようになったので、固体の遮蔽の判定を再開します。");
        }
        else if (failure == EPhysicsSceneQueryResult::NotReady || failure == EPhysicsSceneQueryResult::Unavailable)
        {
            NORVES_LOG_INFO("AI", "物理の問い合わせが使えないため（%s）、固体の遮蔽は見える扱いにします。", GetQueryResultName(failure));
        }
        else
        {
            NORVES_LOG_WARNING("AI", "物理の問い合わせに失敗したため（%s）、固体の遮蔽は見える扱いにします。", GetQueryResultName(failure));
        }
    }
}
