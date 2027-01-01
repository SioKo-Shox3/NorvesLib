#pragma once

#include "AI/Navigation/INavigationService.h"
#include "AI/Navigation/NavAgentProfiles.h"
#include "AI/Navigation/NavPathfinder.h"
#include "Container/Deque.h"
#include "Container/PointerTypes.h"
#include "Thread/FrameAsyncQueue.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::AI
{
    class NavAsyncPathJob;
    struct NavAsyncSnapshot;
    struct NavAsyncSink;

    struct NavPathTileStamp
    {
        NavTileCoord Coord;
        uint32_t Generation;
        uint32_t DynamicVersion;
    };

    /// 平滑化した経路と、経路が通ったタイルの完了時点の印。
    struct NavPathFinish
    {
        ENavPathStatus Status = ENavPathStatus::Failed;
        ENavPathReason Reason = ENavPathReason::None;
        bool bDynamicStaleAtFinish = false;
        Core::Container::VariableArray<NavCellCoord> Cells;
        Core::Container::VariableArray<Math::Vector3> Points;
        Core::Container::VariableArray<uint16_t> PointLayers;
        Core::Container::VariableArray<NavPathTileStamp> Tiles;
    };

    /// 予算実行と非同期実行で共通の結果を作る。押印の変化で再探索が必要なら false を返し、out は使わない。
    bool FinishNavPath(const NavGrid& grid, const NavDynamicOverlay& overlay, const NavPathfinder& pathfinder,
                       ENavSearchState state, const Math::Vector3& start, const Math::Vector3& goal,
                       const NavPathQuery& query, NavPathFinish& out);

    /// GameThread 上で格子と経路要求を所有する。探索中の格子のアドレスは固定する。
    class NavigationService final : public INavigationService
    {
    public:
        NavigationService();
        ~NavigationService() override;
        NavigationService(const NavigationService&) = delete;
        NavigationService& operator=(const NavigationService&) = delete;

        ENavTileResult LoadTile(NavTile&& tile) override;
        bool UnloadTile(NavTileCoord coord) override;
        const NavGrid& GetGrid() const override;
        NavDynamicOverlay& GetDynamicOverlay();
        const NavDynamicOverlay& GetDynamicOverlay() const override;
        PathHandle RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                               const NavAgentProfile& profile, float epsilon = 1.2f) override;
        PathHandle RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                               const NavAgentProfile& profile, float epsilon, const NavPathRequestOptions& options) override;
        ENavPathStatus GetPathStatus(PathHandle handle) const override;
        ENavPathReason GetPathReason(PathHandle handle) const override;
        Core::Container::Span<const Math::Vector3> GetPath(PathHandle handle) const override;
        Core::Container::Span<const uint16_t> GetPathLayers(PathHandle handle) const override;
        bool BuildPathPolyline(PathHandle handle, Math::PolylinePath& outPath) const override;
        bool CancelPath(PathHandle handle) override;
        bool ReleasePath(PathHandle handle) override;
        bool IsPathStale(PathHandle handle) const override;
        bool FindNearestWalkable(const Math::Vector3& position, const NavAgentProfile& profile,
                                 float searchRadius, Math::Vector3& outPosition) const override;
        bool IsWalkable(const Math::Vector3& position, const NavAgentProfile& profile) const override;
        NavRaycastResult NavRaycast(const Math::Vector3& from, const Math::Vector3& to,
                                    const NavAgentProfile& profile) const override;
        uint32_t SampleCost(const Math::Vector3& position, const NavAgentProfile& profile) const override;
        const NavAgentProfile* FindProfile(const char* name) const override;
        void SetExpansionBudget(uint32_t expansionsPerStep) override;
        uint32_t GetExpansionBudget() const override;

        /// PreFixedTick で 1 回呼ぶ。到着順に同じ探索を 1 本ずつ続けるため、格子と押印が変わらなければ
        /// 固定ステップに展開を分けても一括で探索したときと同じ経路になる。
        void RunBudget();
        void SetProfiles(NavAgentProfileSet&& profiles);
        const NavAgentProfileSet& GetProfiles() const;
        bool SetGridDesc(const NavGridDesc& desc);
        void SetAsyncWorld(Core::World* world);
        void Reset();

        uint32_t GetPathSlotCount() const;
        ENavPathStatus GetSlotStatus(uint32_t i) const;
        Core::Container::Span<const Math::Vector3> GetSlotPath(uint32_t i) const;

    private:
        friend class NavAsyncPathJob;

        struct PathSlot
        {
            // 枠配列の拡張で、貸し出し中の点列をコピーして移動元を破棄することを防ぐ。
            PathSlot() = default;
            PathSlot(PathSlot&&) = default;
            PathSlot& operator=(PathSlot&&) = default;

            ENavPathStatus Status = ENavPathStatus::Invalid;
            ENavPathReason Reason = ENavPathReason::None;
            ENavPathExecution Execution = ENavPathExecution::Budgeted;
            Thread::FrameAsyncRequestId AsyncRequest;
            uint32_t AsyncSerial = 0;
            uint8_t AsyncResubmits = 0;
            // Component 所有の要求は予算実行へ移さず、同じキーと優先度で再投入する。
            bool bAsyncOwned = false;
            uint64_t AsyncOwnerKey = 0;
            int32_t AsyncPriority = 0;
            bool bDynamicStaleAtFinish = false;
            Math::Vector3 Start;
            Math::Vector3 Goal;
            uint16_t StartLayer = kNavSurfaceLayer;
            uint16_t GoalLayer = kNavSurfaceLayer;
            NavPathQuery Query;
            Core::Container::VariableArray<NavCellCoord> Cells;
            Core::Container::VariableArray<Math::Vector3> Points;
            Core::Container::VariableArray<uint16_t> PointLayers;
            Core::Container::VariableArray<NavPathTileStamp> Tiles;
        };

        bool HasSlot(PathHandle handle) const;
        void SubmitAsyncPath(PathHandle handle, Core::Component::Component* owner = nullptr);
        bool MatchesAsyncPath(const NavAsyncPathJob& job) const;
        void DeliverAsyncPath(NavAsyncPathJob& job);
        void DiscardAsyncPath(const NavAsyncPathJob& job, Thread::FrameAsyncOutcome outcome);
        void QueueBudgetedPath(uint32_t index);
        void CancelOrQueueBudgetedPath(uint32_t index);
        void CancelAsyncRequest(PathSlot& slot);
        static void StorePathFinish(PathSlot& slot, NavPathFinish&& result);
        /// 探索中に押印が変わり、現在の版で探し直す場合は false を返す。
        bool TryFinishPath(PathSlot& slot, ENavSearchState state);

        void SyncOverlayGridDesc(const NavGridDesc& previous);

        NavGrid m_Grid;
        NavDynamicOverlay m_Overlay;
        NavAgentProfileSet m_Profiles;
        NavPathfinder m_Pathfinder;
        Core::Container::VariableArray<PathSlot> m_Slots;
        // 世代は枠と同じ添字で保持し、Reset 後に枠を作り直しても古いハンドルを失効させる。
        Core::Container::VariableArray<uint32_t> m_Generations;
        Core::Container::VariableArray<uint32_t> m_FreeSlots;
        Core::Container::Deque<uint32_t> m_Pending;
        Core::World* m_AsyncWorld = nullptr;
        uint64_t m_AsyncOwnerKey = 0;
        uint32_t m_AsyncSerial = 0;
        Core::Container::TSharedPtr<const NavAsyncSnapshot> m_AsyncSnapshot;
        Core::Container::TSharedPtr<NavAsyncSink> m_AsyncSink;
        uint32_t m_ExpansionBudget = kDefaultNavExpansionBudget;
    };
} // namespace NorvesLib::Modules::AI
