// 移動を記録し、世界の時計が次に進む刻みの始めに踏み跡へ足す。
#pragma once

#include "Container/Map.h"
#include "Vegetation/TrailField.h"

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

    /** @brief GameThread 専用。借りた時計の TrailDeposit で、保護を写した後に呼ぶ。 */
    class TrailDepositQueue final : public IWorldSimulationStage
    {
    public:
        TrailDepositQueue(const WorldSimulationClock& clock, TrailField& field) noexcept;
        TrailDepositQueue(const TrailDepositQueue&) = delete;
        TrailDepositQueue& operator=(const TrailDepositQueue&) = delete;

        /** @brief 0 は受け付けない。上限を下げたときは古い線分からその場でまとめる。 */
        bool SetConfig(const TrailDepositQueueConfig& config) noexcept;
        /** @brief 移動した日と線分を記録する。日ごとの上限は踏み跡に足すときに適用する。 */
        bool Add(TrailWalkerId walker, const TrailMovement& movement) noexcept;
        void Clear() noexcept;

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

        bool IsValidMovement(const TrailMovement& movement) const noexcept;
        void CompactIfFull() noexcept;
        void Accumulate(size_t count) noexcept;

        const WorldSimulationClock& m_Clock;
        TrailField& m_Field;
        TrailDepositQueueConfig m_Config;
        Container::VariableArray<PendingSegment> m_Segments;
        Container::Map<GroupKey, Group> m_Groups;
        size_t m_CellCount = 0;
        float m_CellSizeMeters = 0;
        float m_ChunkSizeMeters = 0;
    };
}
