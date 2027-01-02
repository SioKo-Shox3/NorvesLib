#include "AI/Navigation/NavigationService.h"

#include "AI/Navigation/NavAsyncPathJob.h"
#include "AI/Navigation/NavPathSmoothing.h"
#include "Container/UnorderedSet.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        bool IsFinite(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        uint32_t NextGeneration(uint32_t generation)
        {
            return generation == UINT32_MAX ? 1u : generation + 1;
        }
    }

    NavigationService::NavigationService()
        : m_AsyncSink(Core::Container::MakeShared<NavAsyncSink>(this))
    {
        m_Overlay.Reset(m_Grid.GetDesc());
    }

    NavigationService::~NavigationService()
    {
        m_AsyncSink->Service = nullptr;
    }

    ENavTileResult NavigationService::LoadTile(NavTile&& tile)
    {
        const NavGridDesc previous = m_Grid.GetDesc();
        const ENavTileResult result = m_Grid.LoadTile(std::move(tile));
        if (result == ENavTileResult::Ok)
        {
            m_AsyncSnapshot.reset();
            // 空の格子は最初のタイルから設定を取り込む。
            SyncOverlayGridDesc(previous);
        }
        return result;
    }

    bool NavigationService::UnloadTile(NavTileCoord coord)
    {
        if (!m_Grid.UnloadTile(coord))
        {
            return false;
        }
        m_AsyncSnapshot.reset();
        return true;
    }

    const NavGrid& NavigationService::GetGrid() const
    {
        return m_Grid;
    }

    NavDynamicOverlay& NavigationService::GetDynamicOverlay()
    {
        return m_Overlay;
    }

    const NavDynamicOverlay& NavigationService::GetDynamicOverlay() const
    {
        return m_Overlay;
    }

    PathHandle NavigationService::RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                                              const NavAgentProfile& profile, float epsilon)
    {
        return RequestPath(start, goal, profile, epsilon, {});
    }

    PathHandle NavigationService::RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                                              const NavAgentProfile& profile, float epsilon, const NavPathRequestOptions& options)
    {
        if (!IsFinite(start) || !IsFinite(goal) || !std::isfinite(epsilon)
            || !std::isfinite(profile.Radius) || profile.Radius < 0.0f)
        {
            return {};
        }

        uint32_t index;
        if (m_FreeSlots.empty())
        {
            if (m_Slots.size() == UINT32_MAX)
            {
                return {};
            }
            index = GetPathSlotCount();
            if (index == m_Generations.size())
            {
                m_Generations.push_back(1);
            }
            m_Slots.emplace_back();
        }
        else
        {
            index = m_FreeSlots.back();
            m_FreeSlots.pop_back();
        }

        const PathHandle handle{index, m_Generations[index]};
        PathSlot& slot = m_Slots[index];
        slot.bAsyncOwned = options.Execution == ENavPathExecution::Async && options.Owner != nullptr;
        if (slot.bAsyncOwned && !m_AsyncWorld)
        {
            slot.Status = ENavPathStatus::Cancelled;
            slot.Reason = ENavPathReason::None;
            return handle;
        }
        slot.Start = start;
        slot.Goal = goal;
        slot.StartLayer = options.StartLayer;
        slot.GoalLayer = options.GoalLayer;
        slot.Query.Profile = profile;
        slot.Query.Epsilon = epsilon;
        if (!NavGridQueries::IsWalkable(m_Grid, start, profile, nullptr, slot.StartLayer)
            && !NavGridQueries::FindNearestWalkable(m_Grid, start, profile, 2.0f, slot.Start, nullptr, slot.StartLayer))
        {
            const NavCellCoord cell = m_Grid.WorldToCell(start.x, start.z, slot.StartLayer);
            slot.Reason = m_Grid.FindTile(m_Grid.CellToTile(cell))
                ? ENavPathReason::StartBlocked : ENavPathReason::StartTileNotLoaded;
            slot.Status = ENavPathStatus::Failed;
            return handle;
        }
        slot.Status = ENavPathStatus::Pending;
        if (options.Execution == ENavPathExecution::Async && m_AsyncWorld)
        {
            slot.Execution = ENavPathExecution::Async;
            slot.AsyncOwnerKey = options.Owner ? Core::World::FrameAsyncOwnerKeyOf(*options.Owner) : m_AsyncOwnerKey;
            slot.AsyncPriority = options.Priority;
            SubmitAsyncPath(handle, options.Owner);
        }
        else
        {
            QueueBudgetedPath(index);
        }
        return handle;
    }

    void NavigationService::QueueBudgetedPath(uint32_t index)
    {
        m_Slots[index].Execution = ENavPathExecution::Budgeted;
        m_Slots[index].AsyncRequest = {};
        m_Pending.push_back(index);
    }

    void NavigationService::CancelOrQueueBudgetedPath(uint32_t index)
    {
        PathSlot& slot = m_Slots[index];
        if (slot.bAsyncOwned)
        {
            slot.Status = ENavPathStatus::Cancelled;
            return;
        }
        QueueBudgetedPath(index);
    }

    void NavigationService::SubmitAsyncPath(PathHandle handle, Core::Component::Component* owner)
    {
        const uint64_t gridVersion = m_Grid.GetVersion();
        const uint32_t overlaySerial = m_Overlay.GetSerial();
        // オーバーレイの全消去は押印の通し番号を保つので、その世代も照合する。
        if (!m_AsyncSnapshot || m_AsyncSnapshot->GridVersion != gridVersion || m_AsyncSnapshot->OverlaySerial != overlaySerial
            || m_AsyncSnapshot->Overlay.GetGeneration() != m_Overlay.GetGeneration())
        {
            m_AsyncSnapshot = Core::Container::MakeShared<const NavAsyncSnapshot>(m_Grid, m_Overlay, gridVersion, overlaySerial);
        }
        PathSlot& slot = m_Slots[handle.Index];
        slot.Query.Start = m_Grid.WorldToCell(slot.Start.x, slot.Start.z, slot.StartLayer);
        slot.Query.Goal = m_Grid.WorldToCell(slot.Goal.x, slot.Goal.z, slot.GoalLayer);
        // 受付拒否は SubmitFrameAsync の中で通知されるので、照合する番号を先に確定する。
        m_AsyncSerial = NextGeneration(m_AsyncSerial);
        slot.AsyncSerial = m_AsyncSerial;
        auto job = Core::Container::MakeUnique<NavAsyncPathJob>(m_AsyncSnapshot, m_AsyncSink, handle, slot.AsyncSerial,
                                                                slot.Start, slot.Goal, slot.Query);
        const auto id = owner
            ? m_AsyncWorld->SubmitFrameAsync(*owner, std::move(job), slot.AsyncPriority)
            : m_AsyncWorld->SubmitFrameAsync(Thread::FrameAsyncOwner{slot.AsyncOwnerKey, 0}, std::move(job), slot.AsyncPriority);
        if (id.IsValid())
        {
            slot.AsyncRequest = id;
        }
    }

    bool NavigationService::MatchesAsyncPath(const NavAsyncPathJob& job) const
    {
        if (GetPathStatus(job.m_Handle) != ENavPathStatus::Pending)
        {
            return false;
        }
        const PathSlot& slot = m_Slots[job.m_Handle.Index];
        return slot.Execution == ENavPathExecution::Async && slot.AsyncSerial == job.m_Serial;
    }

    void NavigationService::DeliverAsyncPath(NavAsyncPathJob& job)
    {
        if (!MatchesAsyncPath(job))
        {
            return;
        }
        const PathHandle handle = job.m_Handle;
        PathSlot& slot = m_Slots[handle.Index];
        slot.AsyncRequest = {};
        if (m_Grid.GetVersion() != job.m_Snapshot->GridVersion)
        {
            constexpr uint8_t kMaxAsyncResubmits = 4;
            if (!slot.bAsyncOwned)
            {
                if (slot.AsyncResubmits >= kMaxAsyncResubmits)
                {
                    QueueBudgetedPath(handle.Index);
                    return;
                }
                ++slot.AsyncResubmits;
            }
            SubmitAsyncPath(handle);
            return;
        }
        if (job.m_bFinished)
        {
            StorePathFinish(slot, std::move(job.m_Result));
        }
        else
        {
            slot.Status = ENavPathStatus::Failed;
            slot.Reason = ENavPathReason::NoPath;
        }
    }

    void NavigationService::DiscardAsyncPath(const NavAsyncPathJob& job, Thread::FrameAsyncOutcome outcome)
    {
        if (!MatchesAsyncPath(job))
        {
            return;
        }
        PathSlot& slot = m_Slots[job.m_Handle.Index];
        slot.AsyncRequest = {};
        switch (outcome)
        {
        case Thread::FrameAsyncOutcome::Cancelled:
        case Thread::FrameAsyncOutcome::Stale:
            slot.Status = ENavPathStatus::Cancelled;
            break;
        case Thread::FrameAsyncOutcome::Rejected:
        case Thread::FrameAsyncOutcome::Shutdown:
            CancelOrQueueBudgetedPath(job.m_Handle.Index);
            break;
        case Thread::FrameAsyncOutcome::Failed:
            slot.Status = ENavPathStatus::Failed;
            slot.Reason = ENavPathReason::NoPath;
            break;
        case Thread::FrameAsyncOutcome::Delivered:
            break; // 成功の通知は Deliver に届く。
        }
    }

    void NavigationService::CancelAsyncRequest(PathSlot& slot)
    {
        m_AsyncSerial = NextGeneration(m_AsyncSerial);
        slot.AsyncSerial = m_AsyncSerial;
        if (m_AsyncWorld)
        {
            m_AsyncWorld->CancelFrameAsync(slot.AsyncRequest);
        }
        slot.AsyncRequest = {};
    }

    bool NavigationService::HasSlot(PathHandle handle) const
    {
        return handle.Index < m_Slots.size() && handle.Generation == m_Generations[handle.Index]
            && m_Slots[handle.Index].Status != ENavPathStatus::Invalid;
    }

    ENavPathStatus NavigationService::GetPathStatus(PathHandle handle) const
    {
        return HasSlot(handle) ? m_Slots[handle.Index].Status : ENavPathStatus::Invalid;
    }

    ENavPathReason NavigationService::GetPathReason(PathHandle handle) const
    {
        return HasSlot(handle) ? m_Slots[handle.Index].Reason : ENavPathReason::None;
    }

    Core::Container::Span<const Math::Vector3> NavigationService::GetPath(PathHandle handle) const
    {
        if (!HasSlot(handle))
        {
            return {};
        }
        return GetSlotPath(handle.Index);
    }

    Core::Container::Span<const uint16_t> NavigationService::GetPathLayers(PathHandle handle) const
    {
        if (GetPath(handle).empty())
        {
            return {};
        }
        const auto& layers = m_Slots[handle.Index].PointLayers;
        return {layers.data(), layers.size()};
    }

    bool NavigationService::BuildPathPolyline(PathHandle handle, Math::PolylinePath& outPath) const
    {
        const auto points = GetPath(handle);
        if (points.empty())
        {
            return false;
        }
        outPath.Assign(points);
        return true;
    }

    bool NavigationService::CancelPath(PathHandle handle)
    {
        if (GetPathStatus(handle) != ENavPathStatus::Pending)
        {
            return false;
        }
        PathSlot& slot = m_Slots[handle.Index];
        if (slot.Execution == ENavPathExecution::Async)
        {
            CancelAsyncRequest(slot);
        }
        else if (m_Pending.front() == handle.Index)
        {
            m_Pathfinder.Reset();
            m_Pending.pop_front();
        }
        else
        {
            m_Pending.erase(std::find(m_Pending.begin(), m_Pending.end(), handle.Index));
        }
        slot.Status = ENavPathStatus::Cancelled;
        return true;
    }

    bool NavigationService::ReleasePath(PathHandle handle)
    {
        if (!HasSlot(handle))
        {
            return false;
        }
        m_FreeSlots.push_back(handle.Index);
        CancelPath(handle);
        m_Slots[handle.Index] = PathSlot{};
        m_Generations[handle.Index] = NextGeneration(handle.Generation);
        return true;
    }

    bool NavigationService::IsPathStale(PathHandle handle) const
    {
        if (!HasSlot(handle))
        {
            return false;
        }
        const PathSlot& slot = m_Slots[handle.Index];
        if (slot.bDynamicStaleAtFinish)
        {
            return true;
        }
        for (const NavPathTileStamp& tile : slot.Tiles)
        {
            if (m_Grid.GetTileGeneration(tile.Coord) != tile.Generation
                || m_Overlay.GetTileVersion(tile.Coord) != tile.DynamicVersion)
            {
                return true;
            }
        }
        return false;
    }

    void NavigationService::RunBudget()
    {
        uint32_t remaining = m_ExpansionBudget;
        while (remaining > 0 && !m_Pending.empty())
        {
            PathSlot& slot = m_Slots[m_Pending.front()];
            if (m_Pathfinder.GetState() == ENavSearchState::Idle || m_Pathfinder.GetGridVersionAtBegin() != m_Grid.GetVersion())
            {
                slot.Query.Start = m_Grid.WorldToCell(slot.Start.x, slot.Start.z, slot.StartLayer);
                slot.Query.Goal = m_Grid.WorldToCell(slot.Goal.x, slot.Goal.z, slot.GoalLayer);
                m_Pathfinder.Begin(m_Grid, slot.Query, &m_Overlay);
            }

            const uint32_t before = m_Pathfinder.GetExpansionCount();
            // 累計が飽和した後は 1 展開ずつ数え、後続の要求にも正確な残りを渡す。
            const uint32_t limit = before == UINT32_MAX ? 1u : (std::min)(remaining, UINT32_MAX - before);
            const ENavSearchState state = m_Pathfinder.Step(limit);
            remaining -= before == UINT32_MAX ? 1u : m_Pathfinder.GetExpansionCount() - before;
            if (state != ENavSearchState::InProgress)
            {
                const bool finished = TryFinishPath(slot, state);
                m_Pathfinder.Reset();
                if (finished)
                {
                    m_Pending.pop_front();
                }
            }
        }
    }

    bool NavigationService::TryFinishPath(PathSlot& slot, ENavSearchState state)
    {
        NavPathFinish result;
        if (!FinishNavPath(m_Grid, m_Overlay, m_Pathfinder, state, slot.Start, slot.Goal, slot.Query, result))
        {
            return false;
        }
        StorePathFinish(slot, std::move(result));
        return true;
    }

    void NavigationService::StorePathFinish(PathSlot& slot, NavPathFinish&& result)
    {
        slot.Status = result.Status;
        slot.Reason = result.Reason;
        slot.bDynamicStaleAtFinish = result.bDynamicStaleAtFinish;
        slot.Cells = std::move(result.Cells);
        slot.Points = std::move(result.Points);
        slot.PointLayers = std::move(result.PointLayers);
        slot.Tiles = std::move(result.Tiles);
    }

    bool FinishNavPath(const NavGrid& grid, const NavDynamicOverlay& overlay, const NavPathfinder& pathfinder,
                       ENavSearchState state, const Math::Vector3& start, const Math::Vector3& goal,
                       const NavPathQuery& query, NavPathFinish& out)
    {
        out = NavPathFinish{};
        const uint32_t serialAtBegin = pathfinder.GetDynamicSerialAtBegin();
        const auto cells = pathfinder.GetPathCells();
        const auto& profile = query.Profile;
        const NavTraversal traversal(profile, grid.GetDesc().CellSize);
        const auto unreachableReason = [&]()
        {
            if (!grid.FindTile(grid.CellToTile(query.Goal)))
            {
                return ENavPathReason::GoalTileNotLoaded;
            }
            if (state == ENavSearchState::Failed)
            {
                if (!grid.FindTile(grid.CellToTile(query.Start)))
                {
                    return ENavPathReason::StartTileNotLoaded;
                }
                // 探索開始時と同じく、始点では動的な塞ぎを無視する。
                if (!NavGridQueries::IsCellPassable(grid, query.Start, traversal))
                {
                    return ENavPathReason::StartBlocked;
                }
            }
            return ENavPathReason::GoalUnreachable;
        };
        if ((state != ENavSearchState::Succeeded && state != ENavSearchState::Partial)
            || !SmoothNavPath(grid, cells, profile, out.Points, &overlay))
        {
            if (overlay.GetSerial() != serialAtBegin)
            {
                out.Points.clear();
                return false;
            }
            out.Reason = state == ENavSearchState::Failed ? unreachableReason() : ENavPathReason::NoPath;
            out.Status = ENavPathStatus::Failed;
            return true;
        }
        out.Cells.assign(cells.begin(), cells.end());
        const uint16_t layer = query.Start.Layer;
        if (out.Points.size() > 1)
        {
            enum class EndpointAction { KeepCenter, ReplaceCenter, KeepBoth };
            const bool bCheckDynamic = !overlay.IsEmpty();
            const auto castSegment = [&](const Math::Vector3& from, const Math::Vector3& to,
                                         uint64_t& extra, uint64_t& cost)
            {
                auto* stepCost = traversal.bNeedsHeight ? &cost : nullptr;
                return bCheckDynamic
                    ? NavGridQueries::Raycast(grid, from, to, profile, overlay, extra, layer, stepCost)
                    : NavGridQueries::Raycast(grid, from, to, profile, &overlay, layer, stepCost);
            };
            const auto chooseEndpointAction = [&](const Math::Vector3& oldFrom, const Math::Vector3& oldTo,
                                                  const Math::Vector3& newFrom, const Math::Vector3& newTo)
            {
                uint64_t newExtra = 0;
                uint64_t newCost = 0;
                if (castSegment(newFrom, newTo, newExtra, newCost).bHit)
                {
                    return EndpointAction::KeepCenter;
                }
                // 動的な割増か一歩ごとの合計が増えるなら、平滑化で選んだセル中心を経由する。
                if (bCheckDynamic || traversal.bNeedsHeight)
                {
                    uint64_t oldExtra = 0;
                    uint64_t oldCost = 0;
                    castSegment(oldFrom, oldTo, oldExtra, oldCost);
                    if (newExtra > oldExtra || (traversal.bNeedsHeight && newCost > oldCost))
                    {
                        return EndpointAction::KeepBoth;
                    }
                }
                return EndpointAction::ReplaceCenter;
            };

            const auto startAction = chooseEndpointAction(out.Points.front(), out.Points[1], start, out.Points[1]);
            if (startAction == EndpointAction::ReplaceCenter)
            {
                out.Points.front() = start;
            }
            else if (startAction == EndpointAction::KeepBoth
                     && !NavGridQueries::Raycast(grid, start, out.Points.front(), profile, &overlay, layer).bHit)
            {
                out.Points.insert(out.Points.begin(), start);
            }

            if (state == ENavSearchState::Succeeded)
            {
                const auto& previous = out.Points[out.Points.size() - 2];
                const auto& last = out.Points.back();
                const auto goalAction = chooseEndpointAction(previous, last, previous, goal);
                if (goalAction == EndpointAction::ReplaceCenter)
                {
                    out.Points.back() = goal;
                }
                else if (goalAction == EndpointAction::KeepBoth
                         && !NavGridQueries::Raycast(grid, last, goal, profile, &overlay, layer).bHit)
                {
                    out.Points.push_back(goal);
                }
            }
        }

        out.PointLayers.assign(out.Points.size(), layer);
        out.Tiles.clear();
        Core::Container::UnorderedSet<NavCoordKey, NavCoordKeyHash> seen;
        const auto recordTile = [&](NavTileCoord coord)
        {
            if (seen.insert(coord.ToKey()).second)
            {
                const uint32_t version = overlay.GetTileVersion(coord);
                out.Tiles.push_back({coord, grid.GetTileGeneration(coord), version});
                if (version > serialAtBegin)
                {
                    out.bDynamicStaleAtFinish = true;
                }
            }
        };
        for (NavCellCoord cell : out.Cells)
        {
            recordTile(grid.CellToTile(cell));
        }

        Core::Container::VariableArray<NavTileCoord> testedTiles;
        const auto recordSegment = [&](const Math::Vector3& from, const Math::Vector3& to)
        {
            testedTiles.clear();
            NavGridQueries::Raycast(grid, from, to, profile, testedTiles, &overlay, layer);
            for (NavTileCoord coord : testedTiles)
            {
                recordTile(coord);
            }
        };
        if (out.Points.size() == 1)
        {
            recordSegment(out.Points.front(), out.Points.front());
        }
        for (size_t i = 1; i < out.Points.size(); ++i)
        {
            recordSegment(out.Points[i - 1], out.Points[i]);
        }
        out.Status = state == ENavSearchState::Succeeded ? ENavPathStatus::Succeeded : ENavPathStatus::Partial;
        if (state == ENavSearchState::Partial)
        {
            out.Reason = unreachableReason();
        }
        return true;
    }

    bool NavigationService::FindNearestWalkable(const Math::Vector3& position, const NavAgentProfile& profile,
                                                float searchRadius, Math::Vector3& outPosition) const
    {
        return NavGridQueries::FindNearestWalkable(m_Grid, position, profile, searchRadius, outPosition, &m_Overlay);
    }

    bool NavigationService::IsWalkable(const Math::Vector3& position, const NavAgentProfile& profile) const
    {
        return NavGridQueries::IsWalkable(m_Grid, position, profile, &m_Overlay);
    }

    NavRaycastResult NavigationService::NavRaycast(const Math::Vector3& from, const Math::Vector3& to,
                                                   const NavAgentProfile& profile) const
    {
        return NavGridQueries::Raycast(m_Grid, from, to, profile, &m_Overlay);
    }

    uint32_t NavigationService::SampleCost(const Math::Vector3& position, const NavAgentProfile& profile) const
    {
        return NavGridQueries::SampleCost(m_Grid, position, profile, &m_Overlay);
    }

    const NavAgentProfile* NavigationService::FindProfile(const char* name) const
    {
        return m_Profiles.Find(name);
    }

    void NavigationService::SetExpansionBudget(uint32_t expansionsPerStep)
    {
        m_ExpansionBudget = expansionsPerStep;
    }

    uint32_t NavigationService::GetExpansionBudget() const
    {
        return m_ExpansionBudget;
    }

    void NavigationService::SetProfiles(NavAgentProfileSet&& profiles)
    {
        m_Profiles = std::move(profiles);
    }

    const NavAgentProfileSet& NavigationService::GetProfiles() const
    {
        return m_Profiles;
    }

    bool NavigationService::SetGridDesc(const NavGridDesc& desc)
    {
        const NavGridDesc previous = m_Grid.GetDesc();
        if (!m_Grid.SetDesc(desc))
        {
            return false;
        }
        m_AsyncSnapshot.reset();
        SyncOverlayGridDesc(previous);
        return true;
    }

    void NavigationService::SyncOverlayGridDesc(const NavGridDesc& previous)
    {
        const NavGridDesc& current = m_Grid.GetDesc();
        if (current.OriginX != previous.OriginX || current.OriginZ != previous.OriginZ ||
            current.CellSize != previous.CellSize || current.TileCells != previous.TileCells)
        {
            m_Overlay.Reset(current);
        }
    }

    void NavigationService::SetAsyncWorld(Core::World* world)
    {
        if (world == m_AsyncWorld)
        {
            return;
        }
        for (uint32_t i = 0; i < GetPathSlotCount(); ++i)
        {
            PathSlot& slot = m_Slots[i];
            if (slot.Status == ENavPathStatus::Pending && slot.Execution == ENavPathExecution::Async)
            {
                CancelAsyncRequest(slot);
                CancelOrQueueBudgetedPath(i);
            }
        }
        m_AsyncWorld = world;
        m_AsyncOwnerKey = world ? world->AllocateFrameAsyncOwnerKey() : 0;
    }

    void NavigationService::Reset()
    {
        for (PathSlot& slot : m_Slots)
        {
            if (slot.Status == ENavPathStatus::Pending && slot.Execution == ENavPathExecution::Async)
            {
                CancelAsyncRequest(slot);
            }
        }
        m_AsyncSink->Service = nullptr;
        m_AsyncSink = Core::Container::MakeShared<NavAsyncSink>(this);
        m_AsyncSnapshot.reset();
        m_Pathfinder = NavPathfinder{};
        m_Pending.clear();
        m_FreeSlots.clear();
        for (size_t i = 0; i < m_Slots.size(); ++i)
        {
            if (m_Slots[i].Status != ENavPathStatus::Invalid)
            {
                m_Generations[i] = NextGeneration(m_Generations[i]);
            }
        }
        m_Slots.clear();
        m_Grid.Clear();
        m_Overlay.Clear();
    }

    uint32_t NavigationService::GetPathSlotCount() const
    {
        return static_cast<uint32_t>(m_Slots.size());
    }

    ENavPathStatus NavigationService::GetSlotStatus(uint32_t i) const
    {
        return i < m_Slots.size() ? m_Slots[i].Status : ENavPathStatus::Invalid;
    }

    Core::Container::Span<const Math::Vector3> NavigationService::GetSlotPath(uint32_t i) const
    {
        const ENavPathStatus status = GetSlotStatus(i);
        if (status == ENavPathStatus::Succeeded || status == ENavPathStatus::Partial)
        {
            return {m_Slots[i].Points.data(), m_Slots[i].Points.size()};
        }
        return {};
    }
} // namespace NorvesLib::Modules::AI
