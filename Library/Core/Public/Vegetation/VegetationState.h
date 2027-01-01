#pragma once

/**
 * 焼いた密度を上限とし、草・低木・木の割合をそれぞれ掛けて表示密度を求める。
 * 始まりの割合は入力の積（目標）に等しく、入力がなければ 1。
 * 毎刻み、割合 += (目標 − 割合) × (1 − exp(−刻み日数 / 時定数)) × (1 − 凍結の強さ) とする。
 * 凍結の強さは升目の中心で決め、強さが 1 の升目は目標に固定するときも書き換えない。
 * 刻みの始めに踏み跡と同時に保護を写す。保護が変わる範囲では、外れたチャンクを前の写しで追いつかせる。
 * 追いつくときは各刻みの入力を先に反映し、全種別の割合も入力も変わらない区間はまとめて進める。
 */

#include "Vegetation/ProtectionMap.h"
#include "Vegetation/WorldSimulationClock.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/UnorderedMap.h"
#include "Container/UnorderedSet.h"

namespace NorvesLib::Core::Vegetation
{
    enum class VegetationKind : uint8_t
    {
        Grass,
        Shrub,
        Tree,
        Count
    };

    inline constexpr uint32_t VegetationKindCount = static_cast<uint32_t>(VegetationKind::Count);
    using VegetationInputId = uint64_t;

    enum class VegetationRestoreResult : uint8_t
    {
        Restored,
        DiscardedAssetMismatch,
        DiscardedConfigMismatch,
        InvalidData,
        UnsupportedVersion,
        Busy // 時計を進めている間、または入力を問い合わせている間。
    };

    struct VegetationStateConfig
    {
        float ChunkSizeMeters = 64.0f; // 仮
        float CellSizeMeters = 2.0f;   // 仮
        double TimeConstantDays[VegetationKindCount] = {10.0, 200.0, 3000.0}; // 草・低木・木の順。仮
        float SettleThreshold = 1.0e-6f; // 仮
    };

    struct VegetationChunkCoord
    {
        int32_t X = 0;
        int32_t Z = 0;
    };

    /**
     * @brief Cells が空なら一様で、Uniform を使う。配列なら行は +Z、行内は +X。
     * 升目 (i, j) はチャンク原点 + (i, j) × CellSizeMeters から始まる。
     */
    struct VegetationPlane
    {
        float Uniform = 1.0f;
        Container::VariableArray<float> Cells;

        float Get(size_t index) const noexcept
        {
            return Cells.empty() ? Uniform : Cells[index];
        }
    };

    struct VegetationInput
    {
        VegetationPlane Planes[VegetationKindCount]; // 草・低木・木の順
    };

    /**
     * @brief 外れたチャンクの追いつきと保存時の一定区間の確認で借用する。
     * 問い合わせ中は植生の状態の変更を受け付けず、SetInput などは false を返す。
     * 問い合わせ中に保護地図を変更したり借り替えたりした分は、植生にも踏み跡にも次の刻みから効く。
     * 踏み跡に対して行えるのは、値の読み取りと CatchUpChunkTo の呼び出しだけ。
     */
    class IVegetationInputSource
    {
    public:
        virtual ~IVegetationInputSource() = default;

        /** @brief 前の値から変わる刻みだけ、3 種別をまとめて書き込んで true を返す。 */
        virtual bool GetInputForStep(VegetationChunkCoord coord, uint64_t stepIndex,
                                     VegetationInput& outInput) noexcept = 0;
        /** @brief stepIndex の次から同じ値が続く最後の番号。保証なしなら stepIndex、無期限なら UINT64_MAX。 */
        virtual uint64_t GetConstantThrough(VegetationChunkCoord coord, uint64_t stepIndex) const noexcept = 0;
    };

    /** @brief 利用者と種別ごとに持つ、最後に読み取った位置。 */
    struct VegetationChangeCursor
    {
        uint64_t Generation = 0;
        uint64_t Revision = 0;
        VegetationKind Kind = VegetationKind::Count;
    };

    /**
     * @brief GameThread 専用。持ち主が時計の TrailDeposit と VegetationApproach に登録し、破棄前に解除する。
     * TrailDeposit で保護を写す。この段に登録しないときは VegetationApproach の始めに写す。
     */
    class VegetationState final : public IWorldSimulationStage
    {
    public:
        VegetationState() = default;
        VegetationState(const VegetationState&) = delete;
        VegetationState& operator=(const VegetationState&) = delete;
        VegetationState(VegetationState&&) = delete;
        VegetationState& operator=(VegetationState&&) = delete;

        /** @brief チャンクの記録も外れた印もないときだけ変更できる。チャンクの一辺は升目の一辺の 1〜256 倍の整数倍。 */
        bool SetConfig(const VegetationStateConfig& config) noexcept;
        /** @brief 入力の登録、設定と資産のハッシュを残し、チャンクの記録と外れた印を消す。 */
        bool Reset(uint64_t stepIndex) noexcept;
        void OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept override;

        /**
         * @brief 保護地図を借りる。nullptr は保護なし。刻みの途中で借り替えた地図は次の刻みから使う。
         * 地図を破棄する前に、別の地図に借り替えるか nullptr で外すこと。
         * 保護領域は復元の前でも後でも、次の刻みが始まるまでに登録すればよい。
         */
        void SetProtectionMap(const ProtectionMap* pMap) noexcept;

        /** @brief 呼び手が焼いた資産のハッシュを設定してから始まりの値を渡す。変更時は控えも消す。 */
        bool SetBakedAssetHash(uint64_t hash) noexcept;
        uint64_t GetBakedAssetHash() const noexcept
        {
            return m_BakedAssetHash;
        }

        /** @brief 同名なら以前の ID を返す。空の名前、途中に終端文字を含む名前、再入の場合は 0。 */
        VegetationInputId RegisterInput(const Container::AnsiString& name) noexcept;
        bool UnregisterInput(VegetationInputId id) noexcept;
        /**
         * @brief 交換前に古い入力で追いつく。借用先の破棄前に nullptr を渡して解除すること。
         * 入力元が踏み跡を読む場合は、植生と踏み跡のチャンクの一辺をそろえる。
         * 同じ座標のチャンクを両方から続けて外し、付けるときも続けて付ける。
         * どちらを先に付けてもよい。片方だけが外れている間は時計を進めないこと。
         */
        bool SetInputSource(VegetationInputId id, IVegetationInputSource* pSource) noexcept;
        /** @brief 今の刻みまで進めてから目標を変更する。割合が動くのは次の刻みから。 */
        bool SetInput(VegetationInputId id, VegetationChunkCoord coord, const VegetationInput& input) noexcept;
        bool ClearInput(VegetationInputId id, VegetationChunkCoord coord) noexcept;
        /**
         * @brief 始まりの値は、その座標の SetInput・ClearInput や、AttachChunk・CatchUpChunk などで
         * 追いつく処理より先に渡す。保存に含まれる口だけは復元後に渡してもよい。
         * 始まりの割合は、保存にないチャンクの復元と同じく凍結中の升目にも反映する。
         * 記録のない口に初めて渡す値は、まだ追いついていない刻みにも始まりからあった入力として使う。
         * 復元・SetInput・入力元のいずれかで既に記録がある口に初めて渡すときは、
         * 控えだけを更新し、現在の入力・割合・版を保つ。
         * 受け取り済みの始まりの値を変えるときは、古い入力で今の刻みまで追いついてから変更する。
         */
        bool SetInitialInput(VegetationInputId id, VegetationChunkCoord coord, const VegetationInput& input) noexcept;

        bool DetachChunk(VegetationChunkCoord coord) noexcept;
        bool AttachChunk(VegetationChunkCoord coord) noexcept;
        bool CatchUpChunk(VegetationChunkCoord coord) noexcept;
        /** @brief 両端を含む世界座標の範囲に掛かる、外れたチャンクを進める。 */
        bool CatchUpRange(float minX, float minZ, float maxX, float maxZ) noexcept;

        // 外れたチャンクの値は最後に進めた時点のもの。読み取りでは追いつかない。
        float GetRatio(float x, float z, VegetationKind kind) const noexcept;
        bool CopyRatios(VegetationChunkCoord coord, VegetationKind kind,
                        Container::VariableArray<float>& outCells) const noexcept;
        bool TryGetUniformRatio(VegetationChunkCoord coord, VegetationKind kind, float& outRatio) const noexcept;
        uint64_t GetRevision(VegetationChunkCoord coord, VegetationKind kind) const noexcept;
        /** @brief 初回、種別変更、設定変更、Reset 後は true（全部見直す）。通常は差分を Z、X 順に返す。 */
        bool CollectChanges(VegetationKind kind, VegetationChangeCursor& cursor,
                            Container::VariableArray<VegetationChunkCoord>& outChunks) const noexcept;
        /**
         * @brief 割合が目標と異なるときは、凍結などで止まっていても true。入力が始まりの値と異なる場合も含む。
         * 復元した口の始まりの値を待っている間も true を返す。
         */
        bool HasDifference(VegetationChunkCoord coord) const noexcept;
        bool IsAttached(VegetationChunkCoord coord) const noexcept;
        uint64_t GetLastStepIndex(VegetationChunkCoord coord) const noexcept;

        const VegetationStateConfig& GetConfig() const noexcept
        {
            return m_Config;
        }

        uint64_t GetStepIndex() const noexcept
        {
            return m_StepIndex;
        }

        size_t GetActiveChunkCount() const noexcept
        {
            return m_Active.size();
        }

    private:
        friend class Vegetation;
        friend class TrailField;

        struct Channel
        {
            Container::AnsiString Name;
            VegetationInputId Id;
            IVegetationInputSource* pSource = nullptr;
        };

        enum class InitialInputState : uint8_t
        {
            None,
            Pending, // 復元した入力に対応する始まりの値がまだ届いていない。
            Received
        };

        struct InputRecord
        {
            VegetationInput Current;
            VegetationInput Initial;
            InitialInputState InitialState = InitialInputState::None;
        };

        struct Layer
        {
            VegetationPlane Ratio;
            VegetationPlane Target; // 落ち着いた後の目標は Ratio と同じなので配列を残さない。
            bool bSettled = true;
            bool bStopped = false; // 目標と違うまま、今の凍結と係数では割合が変わらない。
        };

        struct Chunk
        {
            VegetationChunkCoord Coord;
            Container::UnorderedMap<VegetationInputId, InputRecord> Inputs;
            Layer Layers[VegetationKindCount];

            bool NeedsStep() const noexcept;
            bool HasDifference() const noexcept;
        };

        // 復元で入力と割合の記録が消えた座標も、変更一覧に残す。
        struct ChunkRevisions
        {
            VegetationChunkCoord Coord;
            uint64_t Values[VegetationKindCount] = {};
        };

        struct DetachedChunk
        {
            VegetationChunkCoord Coord;
            uint64_t LastStep;
        };

        struct SavedState;

        bool Serialize(const WorldSimulationClockState& clock, Container::VariableArray<uint8_t>& outBytes) const noexcept;
        VegetationRestoreResult ReadSave(Container::Span<const uint8_t> bytes, SavedState& out) const noexcept;
        VegetationRestoreResult ApplySave(SavedState&& saved, bool bStepChanged, const WorldSimulationClock& clock) noexcept;
        uint64_t ConstantThrough(const DetachedChunk& detached) const noexcept;
        void CaptureProtection() noexcept;
        void PrepareStep(bool bStepDaysChanged) noexcept;
        void ResumeChunk(Chunk& chunk) noexcept;
        ProtectionPlane SampleFreeze(VegetationChunkCoord coord) const noexcept;
        const ProtectionPlane& GetFreeze(VegetationChunkCoord coord) noexcept;
        void SetStepDays(double days) noexcept;
        Channel* FindChannel(VegetationInputId id) noexcept;
        const Chunk* FindChunk(VegetationChunkCoord coord) const noexcept;
        const Layer* FindLayer(VegetationChunkCoord coord, VegetationKind kind) const noexcept;
        bool IsValidInput(const VegetationInput& input) const noexcept;
        const InputRecord* FindInput(VegetationInputId id, VegetationChunkCoord coord) const noexcept;
        bool IsCurrentInput(VegetationInputId id, VegetationChunkCoord coord, const VegetationInput& input) const noexcept;
        void RebuildTargets(Chunk& chunk, bool bStartSettled = false, bool bPending = false) noexcept;
        void MarkChanged(VegetationChunkCoord coord, uint32_t kind) noexcept;
        void Approach(Chunk& chunk, const ProtectionPlane& freeze) noexcept;
        void CatchUpChunkTo(VegetationChunkCoord coord, uint64_t stepIndex) noexcept;
        void CatchUp(DetachedChunk& detached, uint64_t stepIndex, const ProtectionPlane* pSavedFreeze = nullptr) noexcept;
        void CatchUpAllDetached() noexcept;

        const ProtectionMap* m_pProtectionMap = nullptr;
        // どの外れたチャンクでも、まだ計算していない過去の刻みにはこの写しを使える。
        ProtectionSnapshot m_Protection;
        // 刻みの始めに写した変更は、前の保護で追いつくまで別に持つ。
        ProtectionSnapshot m_NextProtection;
        bool m_bHasNextProtection = false;
        bool m_bCapturedAtDeposit = false;
        uint64_t m_ProtectionRevision = 0;
        bool m_bProtectionMapChanged = false;
        VegetationStateConfig m_Config;
        uint32_t m_CellsPerSide = static_cast<uint32_t>(m_Config.ChunkSizeMeters / m_Config.CellSizeMeters);
        uint64_t m_StepIndex = 0;
        uint64_t m_BakedAssetHash = 0;
        double m_CoefficientDays = 0.0;
        float m_Coefficients[VegetationKindCount] = {};
        uint64_t m_Generation = 1;
        uint64_t m_Revision = 0;
        uint64_t m_Latest[VegetationKindCount] = {};
        VegetationInputId m_NextId = 1;
        mutable bool m_bInSource = false;
        Container::VariableArray<Channel> m_Channels; // 入力名の昇順
        Container::UnorderedMap<uint64_t, Chunk> m_Chunks;
        // 保護を引いたチャンクだけに控えを持つ。記録がなければ次に進めるときに引き直す。
        Container::UnorderedMap<uint64_t, ProtectionPlane> m_FreezeByChunk;
        Container::UnorderedMap<uint64_t, ChunkRevisions> m_Revisions;
        Container::UnorderedMap<uint64_t, DetachedChunk> m_Detached;
        Container::UnorderedSet<Chunk*> m_Active; // 再ハッシュしても要素のアドレスは変わらない。
    };
} // namespace NorvesLib::Core::Vegetation
