#pragma once

/**
 * 走った直後に草が倒れて戻る WorldFieldChannelTrail とは別に、保存対象となる踏み跡を持つ。
 * 通り手ごとに、各升目へ 1 日に足す量 i の合計を制限する。強さ G の上限を c とすると、
 * 通るたびに G = min(c, G + i × (1 − G / c))、刻みごとに G += (min(G0, c) − G) × (1 − exp(−日数 / T))。
 * G0 は焼いた元の強さ。T = 戻る日数 × (1 + 消えにくさ × (倍率 − 1))。
 * 道の印は出す値以上で付き、消す値以下で消え、その間では直前の状態を保つ。
 */

#include "Container/PointerTypes.h"
#include "Vegetation/TrailBaseGrid.h"
#include "Vegetation/VegetationState.h"

namespace NorvesLib::Core::Vegetation
{
    using TrailBaseId = uint64_t;
    using TrailWalkerId = uint64_t;

    inline constexpr float TrailMaxSegmentLengthMeters = 1024.0f; // 仮
    inline constexpr float TrailMaxSegmentWidthMeters = 64.0f;    // 仮

    struct TrailFieldConfig
    {
        float ChunkSizeMeters = 64.0f;
        float CellSizeMeters = 1.0f;
        double RecoveryDays = 30.0;           // 仮
        double PersistenceMultiplier = 10.0; // 仮
        float DailyLimit = 0.1f;              // 仮
        float ShowThreshold = 0.35f;          // 仮
        float HideThreshold = 0.25f;          // 仮
        float SettleThreshold = 1.0e-4f;      // 仮
    };

    struct TrailSegment
    {
        float StartX, StartZ, EndX, EndZ, WidthMeters, Strength;
    };

    struct TrailCell
    {
        float Strength = 0;
        float BaseStrength = 0;
        float Persistence = 0;
        bool bVisible = false;
    };

    struct TrailChangeCursor
    {
        uint64_t Generation = 0;
        uint64_t Revision = 0;
    };

    /** @brief GameThread 専用。時計の TrailRecovery で元の強さへ戻す。 */
    class TrailField final : public IWorldSimulationStage
    {
    public:
        TrailField() = default;
        TrailField(const TrailField&) = delete;
        TrailField& operator=(const TrailField&) = delete;
        TrailField(TrailField&&) = delete;
        TrailField& operator=(TrailField&&) = delete;

        /** @brief チャンクの記録がないときだけ変更できる。升目やチャンクの寸法を変えると当日の加算量も消える。 */
        bool SetConfig(const TrailFieldConfig& config) noexcept;
        /** @brief 設定と格子を残し、強さと印を始まりの状態に戻す。 */
        bool Reset(uint64_t stepIndex) noexcept;
        void OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept override;

        /** @brief 格子は登録中に変更しないこと。登録できなければ 0 を返す。 */
        TrailBaseId AttachBase(Container::TSharedPtr<const TrailBaseGrid> grid) noexcept;
        bool DetachBase(TrailBaseId id) noexcept;

        /**
         * @brief TrailDeposit か時計が止まっている間に呼ぶ。その場で足し、停止中の分は次の刻みの始めに足した扱いになる。
         * 線分を分けると同じ升目に重ねて足すため、通り手ごとの 1 日の上限が効く。
         * 数えるのは飽和による減少を掛ける前の i。無効な線分は何も変えず false を返す。
         */
        bool AddSegment(TrailWalkerId walker, const TrailSegment& segment) noexcept;

        TrailCell Sample(float x, float z) const noexcept;
        /** @brief チャンク全体を行は +Z、行内は +X の順で写す。印は 0 か 1。 */
        bool CopyStrengths(VegetationChunkCoord coord, Container::VariableArray<float>& outCells) const noexcept;
        bool CopyVisible(VegetationChunkCoord coord, Container::VariableArray<uint8_t>& outCells) const noexcept;
        bool HasDifference(VegetationChunkCoord coord) const noexcept;
        uint64_t GetRevision(VegetationChunkCoord coord) const noexcept;
        /** @brief 初回、設定変更、Reset 後は true（全部見直す）。通常は差分を Z、X 順に返す。 */
        bool CollectChanges(TrailChangeCursor& cursor, Container::VariableArray<VegetationChunkCoord>& outChunks) const noexcept;

        const TrailFieldConfig& GetConfig() const noexcept
        {
            return m_Config;
        }

        uint64_t GetStepIndex() const noexcept
        {
            return m_StepIndex;
        }

        uint64_t GetBakedAssetHash() const noexcept
        {
            return m_BakedAssetHash;
        }

        size_t GetActiveChunkCount() const noexcept
        {
            return m_Active.size();
        }

    private:
        struct Base
        {
            TrailBaseId Id;
            Container::TSharedPtr<const TrailBaseGrid> Grid;
            // この格子だけで升目の中心に正の強さを与えるチャンク。
            Container::UnorderedMap<uint64_t, VegetationChunkCoord> Chunks;
        };

        struct Chunk
        {
            VegetationChunkCoord Coord;
            // 通った升目だけを詰め、チャンク内の升目番号から配列の位置を引く。
            Container::UnorderedMap<uint32_t, size_t> Offsets;
            Container::VariableArray<TrailCell> Cells;
            VegetationPlane Coefficients;
            size_t CoefficientCount = 0;
        };

        struct Revision
        {
            VegetationChunkCoord Coord;
            uint64_t Value;
        };

        void BuildCoverage(Base& base) const noexcept;
        void RefreshBase(const Base& base) noexcept;
        bool ChangesUntrackedCell(const Base& base, VegetationChunkCoord coord, const Chunk* chunk) const noexcept;
        TrailCell InitialCell(VegetationChunkCoord coord, uint32_t index, TrailBaseId exclude = 0) const noexcept;
        TrailCell ReadCell(VegetationChunkCoord coord, uint32_t index) const noexcept;
        void SetStrength(TrailCell& cell, float strength) const noexcept;
        void Deposit(TrailWalkerId walker, VegetationChunkCoord coord, uint32_t index, float strength) noexcept;
        void PrepareCoefficients(Chunk& chunk) const noexcept;
        bool Recover(Chunk& chunk) noexcept;
        void MarkChanged(VegetationChunkCoord coord) noexcept;

        TrailFieldConfig m_Config;
        uint32_t m_CellsPerSide = static_cast<uint32_t>(m_Config.ChunkSizeMeters / m_Config.CellSizeMeters);
        uint64_t m_StepIndex = 0;
        double m_StepDays = 0;
        TrailBaseId m_NextId = 1;
        uint64_t m_BakedAssetHash = 0;
        Container::VariableArray<Base> m_Bases;
        Container::UnorderedMap<uint64_t, Chunk> m_Chunks;
        Container::UnorderedSet<Chunk*> m_Active;
        // 今日の量と版は、強さが元に戻ってチャンクの記録が消えても残す。
        using CellAmounts = Container::UnorderedMap<uint32_t, float>;
        Container::UnorderedMap<TrailWalkerId, Container::UnorderedMap<uint64_t, CellAmounts>> m_Today;
        uint64_t m_Generation = 1;
        uint64_t m_Revision = 0;
        Container::UnorderedMap<uint64_t, Revision> m_Revisions;
    };
} // namespace NorvesLib::Core::Vegetation
