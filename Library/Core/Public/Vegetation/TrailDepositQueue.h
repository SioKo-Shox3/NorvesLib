// 移動を記録し、世界の時計が次に進む刻みの始めに踏み跡へ足す。
#pragma once

#include "Container/Map.h"
#include "Vegetation/TrailField.h"

namespace NorvesLib::Core::Component
{
    class TrailDepositComponent;
    class TrailDepositGatherer;
}

namespace NorvesLib::Core::Vegetation
{
    struct TrailDepositQueueConfig
    {
        size_t MaxPendingSegments = 4096; // 仮
    };

    /**
     * @brief 世界座標での移動。升目の一辺と幅の大きい方を span とする。
     * Weight は span だけ進む間に、通っている各升目へ足す強さ（凍結と飽和で減る前）。
     * 各升目を通った距離に応じて足すので、固定歩の長さや速さ、線分の切り方が変わっても
     * 同じ道を通ったときの量はほぼ変わらない。
     */
    struct TrailMovement
    {
        float StartX, StartZ, EndX, EndZ, WidthMeters, Weight;
    };

    /**
     * @brief GameThread 専用。借りた時計の TrailDeposit で、保護を写した後に呼ぶ。
     * 世界の保存には未反映の線分と升目ごとの量を含める。踏み跡の差を捨てるときは両方とも捨てる。
     */
    class TrailDepositQueue final : public IWorldSimulationStage
    {
    public:
        TrailDepositQueue(const WorldSimulationClock& clock, TrailField& field) noexcept;
        TrailDepositQueue(const TrailDepositQueue&) = delete;
        TrailDepositQueue& operator=(const TrailDepositQueue&) = delete;

        /**
         * @brief 上限を下げたときは古い線分からその場でまとめる。
         * 時計の進行中、入力の問い合わせ中、上限が 0 のときは断る。
         */
        bool SetConfig(const TrailDepositQueueConfig& config) noexcept;
        /** @brief 移動した日と線分を記録する。日ごとの上限は踏み跡に足すときに適用する。 */
        bool Add(TrailWalkerId walker, const TrailMovement& movement) noexcept;

        size_t GetPendingSegmentCount() const noexcept
        {
            return m_Segments.size();
        }

        /** @brief まとめた升目の数。同じ位置でも日や通り手が違えば別々に数える。 */
        size_t GetPendingCellCount() const noexcept
        {
            return m_CellCount;
        }

        void OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept override;

    private:
        friend class Vegetation;
        friend class Component::TrailDepositComponent;
        friend class Component::TrailDepositGatherer;

        struct GroupKey
        {
            int64_t Day;
            TrailWalkerId Walker;

            bool operator<(const GroupKey& other) const noexcept
            {
                return Day == other.Day ? Walker < other.Walker : Day < other.Day;
            }
        };

        struct PendingSegment
        {
            GroupKey Key;
            TrailMovement Movement;
        };

        struct Group
        {
            // 合計の上限まで、初めて通った升目から順に足す。再訪時は同じ位置に加算する。
            Container::VariableArray<TrailField::CellDeposit> Cells;
            Container::UnorderedMap<uint64_t, Container::UnorderedMap<uint32_t, size_t>> Offsets;
        };

        struct SavedState
        {
            Container::VariableArray<PendingSegment> Segments;
            Container::Map<GroupKey, Group> Groups;
            size_t CellCount = 0;
        };

        bool Serialize(Container::VariableArray<uint8_t>& bytes) const noexcept;
        static VegetationRestoreResult ReadSave(Container::Span<const uint8_t> bytes, const WorldSimulationClockState& clock,
                                                 const TrailField::SavedState& trails, SavedState& out) noexcept;
        void ApplySave(SavedState&& saved, VegetationRestoreResult trailResult) noexcept;
        void Clear() noexcept;
        static bool IsValidMovement(const TrailField& field, const TrailMovement& movement) noexcept;
        int64_t CurrentDay() const noexcept;
        bool AddPending(const PendingSegment& segment) noexcept;
        void CompactIfFull() noexcept;
        void Accumulate(size_t count) noexcept;

        const WorldSimulationClock& m_Clock;
        TrailField& m_Field;
        Component::TrailDepositGatherer* m_Gatherer = nullptr;
        TrailDepositQueueConfig m_Config;
        Container::VariableArray<PendingSegment> m_Segments;
        Container::Map<GroupKey, Group> m_Groups;
        size_t m_CellCount = 0;
        float m_CellSizeMeters = 0;
        float m_ChunkSizeMeters = 0;
    };
}
