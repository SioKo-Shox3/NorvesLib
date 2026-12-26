// ノードの解放を判定し、到達記録を共有のウェイポイント列と読み書きする。
#include "FastTravelRegistry.h"
#include <algorithm>
#include <utility>

namespace Game::FastTravel
{
    namespace
    {
        using Game::Save::WaypointKind;
        using Game::Save::WaypointRef;

        bool IsFastTravelKind(WaypointKind kind)
        {
            return kind == WaypointKind::Bed || kind == WaypointKind::Poi;
        }

        WaypointKind ToWaypointKind(EFastTravelNodeKind kind)
        {
            return kind == EFastTravelNodeKind::Bed ? WaypointKind::Bed : WaypointKind::Poi;
        }

        WaypointRef MakeReachedRecord(const FastTravelNode& node, const Container::String& region, bool bFastTravel)
        {
            return {
                .Id = node.Id,
                .Kind = ToWaypointKind(node.Kind),
                .Destination = {
                    .Region = region,
                    .Pos = {node.Position.x, node.Position.y, node.Position.z},
                    .Yaw = node.YawDegrees,
                    .NameKey = node.NameKey,
                    .bAutoSaveOnArrival = node.bAutoSaveOnArrival,
                    .AdvanceTimeMinutes = node.AdvanceTimeMinutes,
                    .bFastTravel = bFastTravel,
                },
            };
        }

        auto FindDefinition(Container::VariableArray<WaypointRef>& records, const Container::String& id,
                            const Container::String& region)
        {
            return std::ranges::find_if(records, [&](const auto& record) {
                return record.Id == id && record.HasDestination() && record.Destination.Region == region;
            });
        }

        bool IsSameReachedRecord(const WaypointRef& lhs, const WaypointRef& rhs)
        {
            if (lhs.Id != rhs.Id || lhs.HasDestination() != rhs.HasDestination())
            {
                return false;
            }
            if (!lhs.HasDestination())
            {
                return lhs.Kind == rhs.Kind;
            }
            return lhs.Destination.Region == rhs.Destination.Region &&
                   IsFastTravelKind(lhs.Kind) == IsFastTravelKind(rhs.Kind);
        }
    }

    void FastTravelRegistry::BeginScene(const Container::String& mapRegion)
    {
        m_Region = mapRegion;
        RestoreNodes();
    }

    void FastTravelRegistry::EndScene()
    {
        m_Nodes.clear();
        m_FromSave.clear();
        m_DisabledNodeIds.clear();
        m_Region.clear();
    }

    void FastTravelRegistry::RestoreNodes()
    {
        if (m_Region.empty())
        {
            return;
        }
        for (const auto& record : m_Reached)
        {
            const auto& destination = record.Destination;
            if (!destination.bFastTravel || destination.Region != m_Region || FindNode(record.Id))
            {
                continue;
            }

            auto& node = m_Nodes.emplace_back();
            node.Id = record.Id;
            node.Kind = record.Kind == WaypointKind::Bed ? EFastTravelNodeKind::Bed : EFastTravelNodeKind::Landmark;
            node.Unlock = EFastTravelUnlock::Visit;
            node.Position = {static_cast<float>(destination.Pos[0]), static_cast<float>(destination.Pos[1]),
                             static_cast<float>(destination.Pos[2])};
            node.YawDegrees = static_cast<float>(destination.Yaw);
            node.NameKey = destination.NameKey;
            node.bAutoSaveOnArrival = destination.bAutoSaveOnArrival;
            node.AdvanceTimeMinutes = destination.AdvanceTimeMinutes;
            m_FromSave.push_back(1);
        }
    }

    size_t FastTravelRegistry::FindNodeIndex(const Container::String& id) const
    {
        const auto found = std::ranges::find(m_Nodes, id, &FastTravelNode::Id);
        return static_cast<size_t>(found - m_Nodes.begin());
    }

    void FastTravelRegistry::EraseNodeAt(size_t index)
    {
        m_Nodes.erase(m_Nodes.begin() + index);
        m_FromSave.erase(m_FromSave.begin() + index);
    }

    bool FastTravelRegistry::SetNode(const FastTravelNode& node)
    {
        if (node.Id.empty())
        {
            return false;
        }

        m_DisabledNodeIds.erase(node.Id);
        const size_t index = FindNodeIndex(node.Id);
        const bool exists = index < m_Nodes.size();
        if (exists && !m_FromSave[index] && m_Nodes[index] == node)
        {
            return false;
        }

        const bool wasReached = exists && HasReachedRecord(m_Nodes[index]);
        if (exists)
        {
            m_Nodes[index] = node;
            m_FromSave[index] = 0;
        }
        else
        {
            m_Nodes.push_back(node);
            m_FromSave.push_back(0);
        }
        if (wasReached || HasReachedRecord(node))
        {
            RecordReached(node);
        }
        return true;
    }

    bool FastTravelRegistry::RemoveNode(const FastTravelNode& node)
    {
        m_DisabledNodeIds.insert(node.Id);
        const auto record = FindDefinition(m_Reached, node.Id, m_Region);
        bool changed = false;
        if (record != m_Reached.end())
        {
            auto updated = MakeReachedRecord(node, m_Region, false);
            if (*record != updated)
            {
                *record = std::move(updated);
                changed = true;
            }
        }

        const size_t index = FindNodeIndex(node.Id);
        if (index == m_Nodes.size())
        {
            return changed;
        }
        EraseNodeAt(index);
        return true;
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

    bool FastTravelRegistry::HasReachedRecord(const FastTravelNode& node) const
    {
        return std::ranges::any_of(m_Reached, [&](const auto& record) {
            if (record.Id != node.Id)
            {
                return false;
            }
            if (record.HasDestination() && !m_Region.empty())
            {
                return record.Destination.Region == m_Region;
            }
            return record.Kind == ToWaypointKind(node.Kind);
        });
    }

    void FastTravelRegistry::RecordReached(const FastTravelNode& node)
    {
        if (m_Region.empty())
        {
            if (!HasReachedRecord(node))
            {
                m_Reached.push_back({node.Id, ToWaypointKind(node.Kind)});
            }
            return;
        }

        // 地域の分からない記録は、別の地域の同じ ID にも対応するため残す。
        const auto found = FindDefinition(m_Reached, node.Id, m_Region);
        auto& record = found == m_Reached.end() ? m_Reached.emplace_back() : *found;
        record = MakeReachedRecord(node, m_Region, true);
    }

    bool FastTravelRegistry::IsReachedAt(size_t index) const
    {
        return m_Nodes[index].Unlock == EFastTravelUnlock::Always || HasReachedRecord(m_Nodes[index]);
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
        RecordReached(m_Nodes[index]);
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

    bool FastTravelRegistry::IsRecordOfCurrentNode(const WaypointRef& record) const
    {
        const FastTravelNode* node = FindNode(record.Id);
        if (!node)
        {
            return false;
        }
        return record.HasDestination() ? record.Destination.Region == m_Region
                                       : record.Kind == ToWaypointKind(node->Kind);
    }

    void FastTravelRegistry::WriteReached(Game::Save::ProgressSaveData& data) const
    {
        Container::VariableArray<WaypointRef> waypoints;
        for (const auto& waypoint : data.Progress.UnlockedWaypoints)
        {
            if (!IsFastTravelKind(waypoint.Kind))
            {
                waypoints.push_back(waypoint);
                continue;
            }

            const auto matches = [&](const WaypointRef& record) {
                return IsSameReachedRecord(record, waypoint);
            };
            if (!IsRecordOfCurrentNode(waypoint) && !std::ranges::any_of(m_Reached, matches) &&
                !std::ranges::any_of(waypoints, matches))
            {
                waypoints.push_back(waypoint);
            }
        }
        waypoints.insert(waypoints.end(), m_Reached.begin(), m_Reached.end());
        data.Progress.UnlockedWaypoints.swap(waypoints);
    }

    void FastTravelRegistry::ReadReached(const Game::Save::ProgressSaveData& data)
    {
        m_Reached.clear();
        for (const auto& waypoint : data.Progress.UnlockedWaypoints)
        {
            if (!IsFastTravelKind(waypoint.Kind) || waypoint.Id.empty())
            {
                continue;
            }
            const bool duplicate = std::ranges::any_of(m_Reached, [&](const auto& record) {
                return IsSameReachedRecord(record, waypoint);
            });
            if (!duplicate)
            {
                m_Reached.push_back(waypoint);
            }
        }

        for (auto& record : m_Reached)
        {
            if (record.HasDestination() && record.Destination.Region == m_Region &&
                m_DisabledNodeIds.contains(record.Id))
            {
                record.Destination.bFastTravel = false;
            }
        }

        // 前の進行から復元した行き先だけを外し、確認済みの配置を新しい記録に反映する。
        for (size_t index = m_Nodes.size(); index > 0; --index)
        {
            if (m_FromSave[index - 1])
            {
                EraseNodeAt(index - 1);
            }
        }
        for (const auto& node : m_Nodes)
        {
            if (HasReachedRecord(node))
            {
                RecordReached(node);
            }
        }
        RestoreNodes();
    }
} // 名前空間 Game::FastTravel
