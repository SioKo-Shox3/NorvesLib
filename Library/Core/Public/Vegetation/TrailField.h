#pragma once

/**
 * 走った直後に草が倒れて戻る WorldFieldChannelTrail とは別に、保存対象となる踏み跡を持つ。
 * 同じ通り手が 1 日に足す量 i には、升目ごとの上限と全升目の合計の上限がある。
 * 線分の途中で合計が上限に達したら、残りの升目には足さない。
 * 升目の中心で c = 1 − 道を作らせない強さ、f = 凍結の強さとする。
 * G < c なら通るたびに G = min(c, G + i × (1 − G / c) × (1 − f))。刻みの始めに G を上限 c まで切り下げる。
 * 凍結が完全なら上限だけを適用し、加算も回復もしない。ほかは t = min(焼いた強さ G0, c) として
 * G += (t − G) × (1 − exp(−日数 / T)) × (1 − f)。差が固定する差 × (1 − f) 以下なら t にそろえる。
 * T = 戻る日数 × (1 + 消えにくさ × (倍率 − 1))。刻みの始めに植生と同時に保護を写す。
 * 保護が変わる範囲では、外れたチャンクを前の保護で追いつかせてから新しい保護で加算や回復を行う。
 * 道の印は出す値以上で付き、消す値以下で消え、その間では直前の状態を保つ。c が 0 なら印も消す。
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
        float DailyCellLimit = 0.1f;          // 通り手ごとの 1 升目の上限（仮）
        float ShowThreshold = 0.35f;          // 仮
        float HideThreshold = 0.25f;          // 仮
        float SettleThreshold = 1.0e-4f;      // 仮
        double DailyWalkerLimit = 1000.0;     // 通り手ごとに全升目で合計した量の上限（仮）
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

    /**
     * @brief GameThread 専用。持ち主が時計の TrailDeposit と TrailRecovery に登録し、破棄前に解除する。
     * TrailDeposit で保護を写し、TrailRecovery で元の強さへ戻す。単独で使うときは回復の終わりまで写しを使う。
     * TrailDeposit に登録しないときは、加算や回復の始めに保護を写す。
     * 植生と踏み跡が使う保護の地図は、Vegetation が持つ 1 つだけ。
     * 保護を変えるには、Vegetation::GetProtectionMap() が返す地図の領域を変える。
     */
    class TrailField final : public IWorldSimulationStage
    {
    public:
        TrailField() = default;
        TrailField(const TrailField&) = delete;
        TrailField& operator=(const TrailField&) = delete;
        TrailField(TrailField&&) = delete;
        TrailField& operator=(TrailField&&) = delete;

        /** @brief チャンクの記録も外れた印もないときだけ変更できる。升目やチャンクの寸法を変えると当日の加算量も消える。 */
        bool SetConfig(const TrailFieldConfig& config) noexcept;
        /**
         * @brief 設定と格子を残し、強さと印を始まりの状態に戻す。保護の写しと外れた印は消す。
         * 刻みの途中でも、次に保護を使うときに地図を写し直す。
         */
        bool Reset(uint64_t stepIndex) noexcept;
        void OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept override;

        /**
         * @brief 植生の入力元が踏み跡を読む場合は、両方のチャンクの一辺をそろえる。
         * 同じ座標のチャンクを両方から続けて外し、付けるときも続けて付ける。付ける順番は問わない。
         * 片方だけが外れている間は時計を進めないこと。一辺が違う場合は踏み跡から植生を進めない。
         */
        bool DetachChunk(VegetationChunkCoord coord) noexcept;
        bool AttachChunk(VegetationChunkCoord coord) noexcept;
        bool CatchUpChunk(VegetationChunkCoord coord) noexcept;
        /**
         * @brief 外れたチャンクを指定の刻みの終わりまで進める。進めた分より前や現在より先は指定できない。
         * 復元中に限り、遅れが保存されていないチャンクでは過去の刻みも同じ値として読み取れる。
         * 植生を同じチャンクで 1 刻みずつ追いつかせるときに、各刻みの踏み跡を読み取るために使う。
         * 植生の入力元が問い合わせ中に踏み跡に対して行えるのは、この関数の呼び出しと値の読み取りだけ。
         */
        bool CatchUpChunkTo(VegetationChunkCoord coord, uint64_t stepIndex) noexcept;
        /** @brief 両端を含む世界座標の範囲に掛かる、外れたチャンクを進める。 */
        bool CatchUpRange(float minX, float minZ, float maxX, float maxZ) noexcept;
        bool IsAttached(VegetationChunkCoord coord) const noexcept;
        uint64_t GetLastStepIndex(VegetationChunkCoord coord) const noexcept;

        /** @brief 格子は登録中に変更しないこと。登録できなければ 0 を返す。 */
        TrailBaseId AttachBase(Container::TSharedPtr<const TrailBaseGrid> grid) noexcept;
        bool DetachBase(TrailBaseId id) noexcept;

        /**
         * @brief TrailDeposit の段か、時計が止まっている間に呼ぶ。その場で足す。
         * TrailDeposit の段では、刻みの始めに写した保護を使う。
         * 時計が止まっている間は、呼んだ時点の地図を使い、次の刻みの始めに足した分として数える。
         * 飽和と凍結で減る前の量 i を、通り手ごとに 1 日分ずつ数える。
         * その升目の上限に達したら次の升目へ進み、全升目の合計が上限に達したら線分の途中でも加算を終える。
         * 無効な線分は何も変えず false を返す。
         */
        bool AddSegment(TrailWalkerId walker, const TrailSegment& segment) noexcept;

        // 外れたチャンクは最後に進めた時点の値を返し、読み取りでは追いつかない。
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
        friend class Vegetation;
        friend class TrailDepositQueue;
        struct SavedState;

        bool Serialize(const WorldSimulationClockState& clock, Container::VariableArray<uint8_t>& outBytes) const noexcept;
        VegetationRestoreResult ReadSave(Container::Span<const uint8_t> bytes, const WorldSimulationClockState& clock,
                                         SavedState& out) const noexcept;
        VegetationRestoreResult ApplySave(SavedState& saved, bool bStepChanged, const WorldSimulationClock& clock) noexcept;
        void FinishRestore(const SavedState& saved) noexcept;

        struct Base
        {
            TrailBaseId Id;
            Container::TSharedPtr<const TrailBaseGrid> Grid;
            // この格子だけで升目の中心に正の強さを与えるチャンク。
            Container::UnorderedMap<uint64_t, VegetationChunkCoord> Chunks;
            bool bCheckProtection = true;
        };

        struct DetachedChunk
        {
            VegetationChunkCoord Coord;
            uint64_t LastStep;
            bool bSavedDelay = false;
        };

        struct Chunk
        {
            VegetationChunkCoord Coord;
            // 強さや印を記録する升目だけを詰め、チャンク内の升目番号から配列の位置を引く。
            Container::UnorderedMap<uint32_t, size_t> Offsets;
            Container::VariableArray<TrailCell> Cells;
            VegetationPlane Coefficients;
            size_t CoefficientCount = 0;
            ProtectionGrid Protection;
            bool bStopped = false;
        };

        using CellAmounts = Container::UnorderedMap<uint32_t, float>;
        struct WalkerAmounts
        {
            double Total = 0;
            Container::UnorderedMap<uint64_t, CellAmounts> Chunks;
        };

        using DailyAmounts = Container::UnorderedMap<TrailWalkerId, WalkerAmounts>;

        enum class DepositDay
        {
            Start,
            Intermediate,
            End
        };

        // 世界の原点から遠い場所でも、小片の中点を升目に割り当てるまで精度を保つ。
        struct DepositPoint
        {
            double X, Z;
        };

        struct CellDeposit
        {
            VegetationChunkCoord Coord;
            uint32_t Index;
            double Amount;
        };

        enum class VisitResult
        {
            Completed,
            Stopped,
            Invalid
        };

        struct Revision
        {
            VegetationChunkCoord Coord;
            uint64_t Value;
        };

        bool DiffersFromBase(const TrailCell& cell) const noexcept;
        bool ChangedSince(const Chunk& previous) const noexcept;
        void ResetProtection() noexcept;
        void CaptureProtection() noexcept;
        void PrepareStep(bool bStepDaysChanged) noexcept;
        Chunk& GetOrCreateChunk(VegetationChunkCoord coord, bool& outInserted) noexcept;
        void SampleProtection(Chunk& chunk) const noexcept;
        void CheckBaseProtection(const Container::VariableArray<ProtectionBounds>& changed) noexcept;
        void TrackLimitedCells(VegetationChunkCoord coord) noexcept;
        void ResumeChunk(Chunk& chunk) noexcept;
        void CatchUp(DetachedChunk& detached, uint64_t stepIndex, bool bMarkChanges = true) noexcept;
        void CatchUpBounds(const ProtectionBounds& bounds) noexcept;
        void CatchUpBase(const TrailBaseGrid& grid) noexcept;
        void BuildCoverage(Base& base) const noexcept;
        void RefreshBase(const Base& base) noexcept;
        void TrackVisibleCells(const Base& removed) noexcept;
        bool ChangesUntrackedCell(const Base& base, VegetationChunkCoord coord, const Chunk* chunk) const noexcept;
        TrailCell InitialCell(VegetationChunkCoord coord, uint32_t index, TrailBaseId exclude = 0) const noexcept;
        TrailCell ReadCell(VegetationChunkCoord coord, uint32_t index) const noexcept;
        void SetStrength(TrailCell& cell, float strength) const noexcept;
        // visit が false を返したときは Stopped、範囲外などで線分を受け付けられないときは Invalid を返す。
        template<typename Visitor>
        VisitResult VisitCells(DepositPoint start, DepositPoint end, float width, double amount,
                               bool bCheckOnly, const Visitor& visit) const noexcept;
        template<typename Source>
        bool ApplyDeposits(TrailWalkerId walker, DepositDay day, const Source& forEachCell) noexcept;
        // 出力先がない場合は、線分を受け付けられるかだけを調べる。
        bool CollectCells(DepositPoint start, DepositPoint end, float width, double amount,
                          Container::VariableArray<CellDeposit>* outCells) const noexcept;
        void AddCells(TrailWalkerId walker, DepositDay day, Container::Span<const CellDeposit> cells) noexcept;
        void Deposit(WalkerAmounts& today, Chunk& chunk, uint32_t index, double strength) noexcept;
        void PrepareCoefficients(Chunk& chunk) const noexcept;
        bool Recover(Chunk& chunk) noexcept;
        void MarkChanged(VegetationChunkCoord coord) noexcept;

        VegetationState* m_pVegetationState = nullptr;
        const bool* m_pClockAdvancing = nullptr;
        const ProtectionMap* m_pProtectionMap = nullptr;
        // 外れたチャンクの未計算の刻みには、どのチャンクでもこの写しを使える。
        ProtectionSnapshot m_Protection;
        // 刻みの始めに写した変更は、前の保護で追いつくまで別に持つ。
        ProtectionSnapshot m_NextProtection;
        bool m_bHasNextProtection = false;
        bool m_bCapturedAtDeposit = false;
        uint64_t m_ProtectionRevision = 0;
        bool m_bNeedsProtectionCapture = false;
        bool m_bRestoring = false;
        TrailFieldConfig m_Config;
        uint32_t m_CellsPerSide = static_cast<uint32_t>(m_Config.ChunkSizeMeters / m_Config.CellSizeMeters);
        uint64_t m_StepIndex = 0;
        double m_StepDays = 0;
        TrailBaseId m_NextId = 1;
        uint64_t m_BakedAssetHash = 0;
        Container::VariableArray<Base> m_Bases;
        Container::UnorderedMap<uint64_t, Chunk> m_Chunks;
        Container::UnorderedMap<uint64_t, DetachedChunk> m_Detached;
        Container::UnorderedSet<Chunk*> m_Active;
        // 今日の量と版は、強さが元に戻ってチャンクの記録が消えても残す。
        DailyAmounts m_Today;
        // 日をまたぐ刻みの途中だけ、終わりの日の分を別に数える。
        DailyAmounts m_EndDay;
        uint64_t m_Generation = 1;
        uint64_t m_Revision = 0;
        Container::UnorderedMap<uint64_t, Revision> m_Revisions;
    };
} // namespace NorvesLib::Core::Vegetation
