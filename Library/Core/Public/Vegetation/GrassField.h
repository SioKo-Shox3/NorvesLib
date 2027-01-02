#pragma once

#include "Vegetation/GrassSpecies.h"
#include "Vegetation/GroundHeightSource.h"
#include "Rendering/GrassFieldRenderData.h"
#include "Rendering/SkyOcclusion.h"

namespace NorvesLib::Core::Vegetation
{
    class DrynessMap;

    /** @brief 草の場のチャンク寸法と画素数。寸法は有限の正数、解像度は正数を指定する。 */
    struct GrassFieldDesc
    {
        float ChunkSizeMeters = 32.0f;
        uint32_t LayerAResolution = 64;
        uint32_t LayerBResolution = 32;
        /** @brief 描画中の区画を残して更新するための予備の区画数。両層のバイト位置が収まる範囲で確保する。 */
        uint32_t SpareChunkSlots = 64;
    };

    struct GrassChunkCoord
    {
        int32_t X = 0;
        int32_t Z = 0;
    };

    /** @brief 1 チャンクの更新。bRemove が true なら両層の画素を読まずに除去する。 */
    struct GrassChunkUpdate
    {
        GrassChunkCoord Coord;
        Container::Span<const uint8_t> LayerA;
        Container::Span<const uint8_t> LayerB;
        bool bRemove = false;
    };

    struct GrassSample
    {
        bool bValid = false;
        float Density = 0.0f;
        float HeightMeters = 0.0f;
        float Moisture = 0.0f;
        uint32_t SpeciesId = 0;
        Math::Vector3 Tint{1.0f, 1.0f, 1.0f};
    };

    struct GrassSurface
    {
        bool bValid = false;
        uint32_t SpeciesId = 0;
        float MoistureBias = 0.0f;
    };

    /**
     * @brief 全体の濡れ度と LayerA.B / 255（0.5 付近が中立）から有効な濡れ度を求める。
     * 計算式はこの関数の実装に集約する。
     */
    float ComputeEffectiveWetness(float globalWetness, float moistureBias);

    /**
     * @brief GameThread 専用の草の場。チャンクの LayerA / LayerB を正本として保持する。
     * BuildRenderData を含む const クエリは内部状態を書き換えず再入可能。
     * 更新とクエリを並行して実行しないこと。
     * 踏み倒し（GR44）と枯れ度（GR45）は別系統で扱い、この本体を書き換えない。
     * 遮蔽による「見えない」のしきい値は GR24 が決める。
     */
    class GrassField
    {
    public:
        /** @brief プロセス内で一意の番号を持つ空の場を作る。 */
        explicit GrassField(const GrassFieldDesc& desc = {});
        /** @brief 画素を複製し、新しい番号の場を作る。地面の借用先は同じ。 */
        GrassField(const GrassField& other);
        /** @brief 画素を複製し、場の番号を新しくする。代入前の写しは引き続き読める。 */
        GrassField& operator=(const GrassField& other);
        /** @brief 場の番号ごと引き継ぎ、元を同じ設定で新しい番号の空の場にする。 */
        GrassField(GrassField&& other) noexcept;
        /** @brief 場の番号ごと引き継ぎ、元を同じ設定で新しい番号の空の場にする。 */
        GrassField& operator=(GrassField&& other) noexcept;

        /** @brief チャンクの寸法と両層の解像度を返す。 */
        const GrassFieldDesc& GetDesc() const;

        /**
         * @brief LayerAResolution^2 * 4、LayerBResolution^2 * 4 バイトの画素をコピーする。
         * 大きさや設定が不正、または画素の領域が 32bit のバイト位置を超えるなら false。
         * 種別 ID は 0..63。密度 R がすべて 0 なら既存チャンクを除去する。
         * 行は +Z、行内は +X。画素 (i,j) の中心は原点 + (i+0.5,j+0.5) * 画素幅。
         */
        bool SetChunk(GrassChunkCoord coord, Container::Span<const uint8_t> layerA,
                      Container::Span<const uint8_t> layerB);

        /**
         * @brief 全件を検査してからまとめて反映する。同じ座標では最後の指定を採用する。
         * 画素の条件は SetChunk と同じ。領域の上限は反映後のチャンク数で判定する。
         * 存在しない座標の除去も成功する。除去後に入れ直すと同じ画素でも新しい版になる。
         * 不正な指定があれば何も変えずに false を返す。空の一覧は何も変えずに成功する。
         */
        bool ApplyChunks(Container::Span<const GrassChunkUpdate> updates);
        /** @brief 指定したチャンクを除去する。存在しなければ false を返す。 */
        bool RemoveChunk(GrassChunkCoord coord);
        /** @brief 指定した座標にチャンクがあるかを返す。 */
        bool HasChunk(GrassChunkCoord coord) const;
        /** @brief 両層の画素を次に場を変更するまで借用できる。チャンクがなければ出力を変えずに false を返す。 */
        bool GetChunkPixels(GrassChunkCoord coord, Container::Span<const uint8_t>& outLayerA,
                            Container::Span<const uint8_t>& outLayerB) const;
        /** @brief 場が保持するチャンク数を返す。 */
        uint32_t GetChunkCount() const;
        /** @brief 種の表を差し替える。チャンクの画素の版は変えない。 */
        void SetSpeciesTable(const GrassSpeciesTable& table);
        /** @brief 現在の種の表を返す。 */
        const GrassSpeciesTable& GetSpeciesTable() const;

        /** @brief 地面を借用する。nullptr は既定の高さ 0 の定数面に戻す。借用先は場より長く生存すること。 */
        void SetGroundHeightSource(const IGroundHeightSource* pSource);
        /**
         * @brief 場全体の版を返す。SetChunk と空でない ApplyChunks は成功ごとに 1 進む。
         * 画素が同じでも進み、RemoveChunk と SetSpeciesTable は呼び出すたびに 1 進む。
         */
        uint64_t GetRevision() const;
        /** @brief 種の表を最後に設定したときの場の版を返す。 */
        uint64_t GetSpeciesRevision() const;
        /** @brief 描画用の写しと共通の、プロセス内で一意な場の番号を返す。 */
        uint64_t GetFieldId() const;
        /** @brief いずれかの層の画素が最後に変わったときの場の版を返す。チャンクがなければ 0。 */
        uint64_t GetChunkRevision(GrassChunkCoord coord) const;
        /**
         * @brief 出力を空にし、指定した版より後に追加・変更・除去した座標を重複なく返す。
         * 指定した版が履歴の範囲より古いか現在より新しければ、出力を空のまま false を返す。
         */
        bool CollectChangedChunks(uint64_t sinceRevision, Container::VariableArray<GrassChunkCoord>& outChunks) const;

        /** @brief 指定位置の草を調べる。チャンクがなければ bValid は false。 */
        GrassSample Sample(float x, float z) const;
        /** @brief 地面の高さに草丈を加えた値を返す。 */
        float QueryTopHeight(float x, float z) const;
        /** @brief 区間を 0.5m 以下の刻みで積分した透過率（0..1）を返す。 */
        float QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b) const;
        /**
         * @brief 区間を stepMeters 以下の刻みで積分した透過率（0..1）を返す。積分回数には上限がある。
         * stepMeters が有限の正数でなければ 0.5 m を使う。0.5 m かつ pDryness が nullptr なら 2 引数版と一致する。
         * pDryness を渡すと、DrynessMap::Sample と LayerB の A による基礎の枯れ度の大きい方を描画と同様に使う。
         * 種別の枯れ度応答で密度と草丈を補正し、枯れ度 0 の点では補正なしの値とビット一致する。
         * 踏み倒し（GR44）は GPU 上の場にのみ記録され、CPU から読めないため含めない。
         */
        float QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                             const DrynessMap* pDryness = nullptr) const;
        /**
         * @brief 刻みと枯れ度は 4 引数版と同様に扱い、積分した光学的厚さ τ から透過率（0..1）を返す。
         * τ に opacityScale を掛けてから指数関数を 1 回だけ適用し、exp(-τ × opacityScale) を求める。
         * opacityScale が有限の非負数でなければ倍率 1 を使う。倍率が 0 なら透過率は 1、それ以外で τ が NaN なら 0。
         * pOutMaxTopHeight には草のある積分点での、地面の高さと枯れ度を反映した草丈の和の最大値（m）を書く。
         * 草のある積分点がない場合や区間が不正な場合は負の無限大を書く。
         */
        float QueryOcclusion(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                             const DrynessMap* pDryness, float opacityScale, float* pOutMaxTopHeight = nullptr) const;
        /** @brief 指定位置の草の種別と湿りの偏りを返す。 */
        GrassSurface QuerySurface(float x, float z) const;
        /** @brief カメラの位置で地面から確保する草丈を返す。 */
        float GetCameraClearance(const Math::Vector3& position) const;
        /**
         * @brief 場の番号と各版を含む描画用の写しを作る。
         * 画素の領域とチャンクの一覧の根を共有する。更新時に共有中の節だけを複製する。
         */
        Container::TSharedPtr<const Rendering::GrassFieldRenderData> BuildRenderData() const;
        /** @brief 指定した地面の高さ場と下草の層を含む描画用の写しを作る。 */
        Container::TSharedPtr<const Rendering::GrassFieldRenderData> BuildRenderDataWithGround(
            Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> groundHeightField,
            Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> undergrowth = nullptr) const;
        /**
         * @brief 保持する全チャンクを覆う下草の層を、テクセル中心の草丈と密度から作る。
         * 同じ場と配置なら値が変わらない区画を共有し、全区画が同じなら前の層を返す。
         * 不正な幅・解像度、チャンクなし、配置を表せない場合は nullptr を返す。
         * 解像度の上限は配置の制約に合わせて最大 8192 とする。
         */
        Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> BuildSkyOcclusionUndergrowth(
            const Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer>& previous = nullptr,
            float texelMeters = 1.0f, uint32_t maxResolution = 1024u) const;
        /**
         * @brief 追加・除去・画素変更のあったチャンクとその縁だけを再計算し、値が変わった区画を差し替える。
         * 前の層が使えない場合は全域を作り直す。種の表が変わった場合は呼び手が BuildSkyOcclusionUndergrowth を使う。
         * 失敗時は BuildSkyOcclusionUndergrowth と同じ条件で nullptr を返す。
         */
        Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer> UpdateSkyOcclusionUndergrowth(
            const Container::TSharedPtr<const Rendering::SkyOcclusionUndergrowthLayer>& previous,
            Container::Span<const GrassChunkCoord> changedChunks,
            float texelMeters = 1.0f, uint32_t maxResolution = 1024u) const;

    private:
        struct Chunk
        {
            GrassChunkCoord Coord;
            uint64_t ContentRevision = 0;
            uint32_t Slot = 0;
            uint64_t WrittenAt = 0;
        };

        struct ChunkChange
        {
            GrassChunkCoord Coord;
            uint64_t Revision;
        };

        struct PendingChunk
        {
            const GrassChunkUpdate* Pixels = nullptr;
            bool bRemoved = false;
        };

        struct PixelStorage
        {
            Container::VariableArray<uint8_t> LayerA;
            Container::VariableArray<uint8_t> LayerB;
        };

        // 更新を挟まない写しは、同じ区画を参照するので持ち主を共有する。
        struct PixelOwner
        {
            Container::TSharedPtr<const PixelStorage> Storage;
        };

        struct Snapshot
        {
            uint64_t Serial;
            Container::TWeakPtr<const void> Owner;
        };

        struct RetiredSlot
        {
            uint32_t Slot;
            uint64_t WrittenAt;
            uint64_t RetiredAt;
        };

        struct UndergrowthRect
        {
            uint32_t BeginX;
            uint32_t BeginZ;
            uint32_t EndX;
            uint32_t EndZ;
        };

        bool ComputeUndergrowthLayout(Rendering::SkyOcclusionFieldLayout& outLayout,
            float texelMeters, uint32_t maxResolution) const;
        void FillUndergrowth(const Rendering::SkyOcclusionFieldLayout& layout,
            Container::Span<Rendering::SkyOcclusionUndergrowthTexel> texels,
            Rendering::SkyOcclusionUndergrowthTileRect tile, UndergrowthRect rect) const;

        void Swap(GrassField& other) noexcept;
        void PreparePixelUpdate();
        void PruneSnapshots();
        void ReclaimSlots();
        bool IsSlotVisible(const Chunk& chunk) const;
        void RebuildStorage(uint32_t chunkCount, const Container::UnorderedMap<uint64_t, PendingChunk>& pending);

        static uint64_t MakeChunkKey(GrassChunkCoord coord);
        bool TryGetChunkCoord(float x, float z, GrassChunkCoord& outCoord) const;
        const Chunk* FindChunk(GrassChunkCoord coord) const;
        const uint8_t* ReadPixel(const Chunk& chunk, int32_t pixelX, int32_t pixelZ,
                                 bool bLayerA) const;
        Math::Vector3 SampleLayer(const Chunk& chunk, float localX, float localZ, bool bLayerA,
                                  float* pOutAlpha = nullptr) const;
        GrassSample SampleInternal(float x, float z, float* pOutBaseDryness) const;
        float GetGroundHeight(float x, float z) const;
        /**
         * @brief QueryOcclusion の各版が使う積分で、区間の草の光学的厚さ τ（0 以上）を返す。
         * pOutMaxTopHeight には草のある積分点での、地面の高さと枯れ度を反映した草丈の和の最大値（m）を書く。
         * 草のある積分点がない場合や区間が不正な場合は負の無限大を書く。
         */
        float QueryOpticalDepth(const Math::Vector3& a, const Math::Vector3& b, float stepMeters,
                                const DrynessMap* pDryness = nullptr, float* pOutMaxTopHeight = nullptr) const;

        GrassFieldDesc m_Desc;
        Container::UnorderedMap<uint64_t, Chunk> m_Chunks;
        Rendering::GrassFieldChunkList m_RenderChunks;
        Container::TSharedPtr<PixelStorage> m_Pixels;
        Container::TSharedPtr<const PixelOwner> m_PixelOwner;
        Container::VariableArray<uint32_t> m_FreeSlots;
        Container::VariableArray<RetiredSlot> m_RetiredSlots;
        Container::VariableArray<Snapshot> m_Snapshots;
        uint64_t m_SnapshotSerial = 0;
        GrassSpeciesTable m_SpeciesTable;
        ConstantGroundHeightSource m_DefaultGround;
        const IGroundHeightSource* m_pGroundHeightSource = nullptr;
        uint64_t m_FieldId;
        uint64_t m_Revision = 0;
        uint64_t m_SpeciesRevision = 0;
        Container::VariableArray<ChunkChange> m_ChunkHistory;
        uint64_t m_OldestCollectableRevision = 0;
    };
} // namespace NorvesLib::Core::Vegetation
