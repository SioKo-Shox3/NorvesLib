// 視線のうち物理判定が必要な区間だけを集め、固体による遮蔽を要求順に返す。
#include "AI/Perception/LineOfSightQuery.h"

#include "Logging/LogMacros.h"
#include "Scene/SceneQuery.h"
#include <cmath>

namespace NorvesLib::Modules::AI::Perception
{
    using Core::Scene::EPhysicsSceneQueryResult;

    namespace
    {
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
            for (uint32_t j = 0; j < kLineOfSightMaxIgnoredColliders; ++j)
            {
                desc.Filter.IgnoreColliders[j] = request.IgnoreColliders[j];
            }
            m_RequestIndices.push_back(i);
        }

        if (m_Rays.empty())
        {
            return;
        }

        auto failure = query.ExecuteBatch(m_Rays, m_Hits, m_BatchResults);
        if (failure != EPhysicsSceneQueryResult::Success)
        {
            for (const size_t index : m_RequestIndices)
            {
                outResults[index] = ELineOfSightResult::AssumedVisible;
            }
            m_LastAssumedVisibleCount = GetLastRayCount();
        }
        else
        {
            for (size_t i = 0; i < m_BatchResults.size(); ++i)
            {
                const auto& item = m_BatchResults[i];
                auto& result = outResults[m_RequestIndices[i]];
                if (item.Result == EPhysicsSceneQueryResult::Success)
                {
                    result = item.HitCount > 0 ? ELineOfSightResult::Blocked : ELineOfSightResult::Clear;
                }
                else if (item.Result == EPhysicsSceneQueryResult::NoHit)
                {
                    result = ELineOfSightResult::Clear;
                }
                else
                {
                    result = ELineOfSightResult::AssumedVisible;
                    ++m_LastAssumedVisibleCount;
                    if (failure == EPhysicsSceneQueryResult::Success)
                    {
                        failure = item.Result;
                    }
                }
            }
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
