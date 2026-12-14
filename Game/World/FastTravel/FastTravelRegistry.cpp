// ノードの解放を判定し、到達記録を共有のウェイポイント列と読み書きする。
#include "FastTravelRegistry.h"
#include <algorithm>

namespace Game::FastTravel
{
    namespace
    {
        bool IsFastTravelKind(Game::Save::WaypointKind kind)
        {
            return kind == Game::Save::WaypointKind::Bed || kind == Game::Save::WaypointKind::Poi;
        }

        Game::Save::WaypointKind ToWaypointKind(EFastTravelNodeKind kind)
        {
            return kind == EFastTravelNodeKind::Bed ? Game::Save::WaypointKind::Bed : Game::Save::WaypointKind::Poi;
        }

        auto FindWaypoint(Container::VariableArray<Game::Save::WaypointRef>& waypoints,
                          const Container::String& id, Game::Save::WaypointKind kind)
        {
            return std::ranges::find_if(waypoints, [&](const auto& waypoint) {
                return waypoint.Id == id && waypoint.Kind == kind;
            });
        }

        void AppendUniqueWaypoint(Container::VariableArray<Game::Save::WaypointRef>& waypoints,
                                  const Game::Save::WaypointRef& waypoint)
        {
            if (FindWaypoint(waypoints, waypoint.Id, waypoint.Kind) == waypoints.end())
            {
                waypoints.push_back(waypoint);
            }
        }
    }

    size_t FastTravelRegistry::FindNodeIndex(const Container::String& id) const
    {
        const auto found = std::ranges::find(m_Nodes, id, &FastTravelNode::Id);
        return static_cast<size_t>(found - m_Nodes.begin());
    }

    size_t FastTravelRegistry::FindWaypointNodeIndex(const Game::Save::WaypointRef& waypoint) const
    {
        const size_t index = FindNodeIndex(waypoint.Id);
        if (index < m_Nodes.size() && ToWaypointKind(m_Nodes[index].Kind) == waypoint.Kind)
        {
            return index;
        }
        return m_Nodes.size();
    }

    bool FastTravelRegistry::AddNode(const FastTravelNode& node)
    {
        if (node.Id.empty() || FindNode(node.Id))
        {
            return false;
        }

        const auto retained = FindWaypoint(m_RetainedUnknown, node.Id, ToWaypointKind(node.Kind));
        const bool bRetained = retained != m_RetainedUnknown.end();
        m_ExplicitlyReached.reserve(m_Nodes.size() + 1);
        m_Nodes.push_back(node);
        m_ExplicitlyReached.push_back(bRetained);
        if (bRetained)
        {
            m_RetainedUnknown.erase(retained);
        }
        return true;
    }

    void FastTravelRegistry::Clear()
    {
        m_Nodes.clear();
        m_ExplicitlyReached.clear();
        m_RetainedUnknown.clear();
    }

    const FastTravelNode* FastTravelRegistry::FindNode(const Container::String& id) const
    {
        const size_t index = FindNodeIndex(id);
        return index < m_Nodes.size() ? &m_Nodes[index] : nullptr;
    }

    const Container::VariableArray<FastTravelNode>& FastTravelRegistry::GetNodes() const
    {
        return m_Nodes;
    }

    bool FastTravelRegistry::IsReachedAt(size_t index) const
    {
        return m_ExplicitlyReached[index] || m_Nodes[index].Unlock == EFastTravelUnlock::Always;
    }

    bool FastTravelRegistry::IsReached(const Container::String& id) const
    {
        const size_t index = FindNodeIndex(id);
        return index < m_Nodes.size() && IsReachedAt(index);
    }

    bool FastTravelRegistry::MarkReached(const Container::String& id)
    {
        const size_t index = FindNodeIndex(id);
        if (index == m_Nodes.size() || IsReachedAt(index))
        {
            return false;
        }
        m_ExplicitlyReached[index] = 1;
        return true;
    }

    bool FastTravelRegistry::NotifyUnlockEvent(const Container::String& id, EFastTravelUnlockEvent unlockEvent)
    {
        const FastTravelNode* node = FindNode(id);
        if (!node)
        {
            return false;
        }
        switch (unlockEvent)
        {
        case EFastTravelUnlockEvent::Visit:
            return node->Unlock == EFastTravelUnlock::Visit && MarkReached(id);
        case EFastTravelUnlockEvent::Sleep:
            return (node->Unlock == EFastTravelUnlock::Visit || node->Unlock == EFastTravelUnlock::Sleep)
                && MarkReached(id);
        }
        return false;
    }

    void FastTravelRegistry::GetReachedNodeIds(Container::VariableArray<Container::String>& out) const
    {
        out.clear();
        for (size_t index = 0; index < m_Nodes.size(); ++index)
        {
            if (IsReachedAt(index))
            {
                out.push_back(m_Nodes[index].Id);
            }
        }
    }

    size_t FastTravelRegistry::GetRetainedUnknownCount() const
    {
        return m_RetainedUnknown.size();
    }

    void FastTravelRegistry::WriteReached(Game::Save::ProgressSaveData& data) const
    {
        Container::VariableArray<Game::Save::WaypointRef> waypoints;
        for (const auto& waypoint : data.Progress.UnlockedWaypoints)
        {
            if (!IsFastTravelKind(waypoint.Kind))
            {
                waypoints.push_back(waypoint);
            }
            else if (FindWaypointNodeIndex(waypoint) == m_Nodes.size())
            {
                AppendUniqueWaypoint(waypoints, waypoint);
            }
        }
        for (size_t index = 0; index < m_Nodes.size(); ++index)
        {
            const auto& node = m_Nodes[index];
            if (m_ExplicitlyReached[index])
            {
                waypoints.push_back({node.Id, ToWaypointKind(node.Kind)});
            }
        }
        for (const auto& waypoint : m_RetainedUnknown)
        {
            AppendUniqueWaypoint(waypoints, waypoint);
        }
        data.Progress.UnlockedWaypoints.swap(waypoints);
    }

    void FastTravelRegistry::ReadReached(const Game::Save::ProgressSaveData& data)
    {
        Container::VariableArray<uint8_t> reached(m_Nodes.size(), 0);
        Container::VariableArray<Game::Save::WaypointRef> retained;
        for (const auto& waypoint : data.Progress.UnlockedWaypoints)
        {
            if (!IsFastTravelKind(waypoint.Kind) || waypoint.Id.empty())
            {
                continue;
            }
            const size_t index = FindWaypointNodeIndex(waypoint);
            if (index < m_Nodes.size())
            {
                reached[index] = 1;
            }
            else
            {
                AppendUniqueWaypoint(retained, waypoint);
            }
        }
        m_ExplicitlyReached.swap(reached);
        m_RetainedUnknown.swap(retained);
    }
} // 名前空間 Game::FastTravel
