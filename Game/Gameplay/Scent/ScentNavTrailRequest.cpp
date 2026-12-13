// 嗅ぐ操作で要求した経路を平滑化し、目的地に対応する痕跡として登録する。
#include "ScentNavTrailRequest.h"

#include "AI/Navigation/INavigationService.h"
#include "AI/Scent/ScentTrailBuilder.h"
#include "AI/Scent/ScentTrailService.h"
#include <utility>

namespace Game::Gameplay::Scent
{
    bool ScentNavTrailRequest::Begin(AI::INavigationService& nav, const NorvesLib::Math::Vector3& start,
                                     const NorvesLib::Math::Vector3& goal, const AI::NavAgentProfile& profile)
    {
        CancelRequest(&nav);
        m_PathHandle = nav.RequestPath(start, goal, profile);
        return m_PathHandle.IsValid();
    }

    AI::ScentTrailId ScentNavTrailRequest::Poll(AI::INavigationService& nav, AI::ScentTrailService& trails,
                                                const AI::INavTerrainSource* terrain,
                                                const NorvesLib::Core::Container::String& destinationKey, float width)
    {
        if (!m_PathHandle.IsValid())
            return AI::kInvalidScentTrailId;

        const auto status = nav.GetPathStatus(m_PathHandle);
        if (status == AI::ENavPathStatus::Pending)
            return AI::kInvalidScentTrailId;

        AI::ScentTrail trail;
        const bool hasPath = status == AI::ENavPathStatus::Succeeded || status == AI::ENavPathStatus::Partial;
        const bool built = hasPath && AI::BuildScentTrailFromNavPath(nav.GetPath(m_PathHandle), 1.0f, terrain, {}, trail);
        nav.ReleasePath(m_PathHandle);
        m_PathHandle = {};
        if (!built)
            return AI::kInvalidScentTrailId;

        trail.Name = "NavScentTrail";
        trail.DestinationKey = destinationKey;
        trail.Width = width;
        if (m_TrailId != AI::kInvalidScentTrailId)
            trails.RemoveTrail(m_TrailId);
        m_TrailId = trails.AddTrail(std::move(trail));
        return m_TrailId;
    }

    void ScentNavTrailRequest::Reset(AI::INavigationService* nav, AI::ScentTrailService* trails)
    {
        CancelRequest(nav);
        if (trails && m_TrailId != AI::kInvalidScentTrailId)
            trails->RemoveTrail(m_TrailId);
        m_TrailId = AI::kInvalidScentTrailId;
    }

    void ScentNavTrailRequest::CancelRequest(AI::INavigationService* nav)
    {
        if (nav && m_PathHandle.IsValid())
        {
            nav->CancelPath(m_PathHandle);
            nav->ReleasePath(m_PathHandle);
        }
        m_PathHandle = {};
    }
}
