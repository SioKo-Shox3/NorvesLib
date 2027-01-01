// 置いた保護領域と地形に付属する保護を合わせ、植生と踏み跡の保護の強さを返す。
// 保護の対象は植生と踏み跡だけで、移動や行動は制限しない。
#pragma once

#include "Vegetation/ProtectionTerrainData.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Core::Vegetation
{
    using ProtectionTerrainId = uint32_t;
    inline constexpr ProtectionTerrainId InvalidProtectionTerrainId = 0;

    /** @brief Cells が空なら全升目が Uniform と同じ値。配列の行は +Z、行内は +X の順。 */
    struct ProtectionPlane
    {
        float Uniform = 0;
        Container::VariableArray<float> Cells;

        float Get(size_t index) const noexcept
        {
            return Cells.empty() ? Uniform : Cells[index];
        }
    };

    struct ProtectionGrid
    {
        ProtectionPlane Freeze;
        ProtectionPlane NoTrail;
    };

    /** @brief 置いた領域は値で持ち、読み取り専用の地形データは地図と共有する。 */
    class ProtectionSnapshot
    {
    public:
        ProtectionSample Sample(float x, float z) const;
        bool SampleGrid(double originX, double originZ, double cellSize, uint32_t columns, uint32_t rows,
                        ProtectionGrid& out) const;

        /**
         * @brief 指定した段階の保護が効き得る範囲を、置いた領域と地形の領域ごとに返す。焼いた凍結の格子は含めない。
         * 領域の優先度は見ないので、範囲の中の強さは Sample か SampleGrid で確かめる。
         */
        Container::VariableArray<ProtectionBounds> GetStageBounds(ProtectionStage stage) const;

        /** @brief 値が変わり得る範囲を返す。移動は前後の両方、地形の組が違えば全域を含める。 */
        Container::VariableArray<ProtectionBounds> GetChangedBounds(const ProtectionSnapshot& next) const;

    private:
        friend class ProtectionMap;

        ProtectionRegionSet m_Placed;
        Container::UnorderedMap<ProtectionTerrainId, Container::TSharedPtr<const ProtectionTerrainData>> m_Terrains;
    };

    /** @brief 変更は GameThread だけで行う。変更していない間は複数のスレッドから同時に引ける。 */
    class ProtectionMap
    {
    public:
        ProtectionMap() = default;
        ProtectionMap(const ProtectionMap&) = delete;
        ProtectionMap& operator=(const ProtectionMap&) = delete;
        ProtectionMap(ProtectionMap&&) = delete;
        ProtectionMap& operator=(ProtectionMap&&) = delete;

        // 領域の変更と地形の付け外しはその場で地図に反映し、植生と踏み跡には次の刻みから効く。
        // 刻みの途中や入力元への問い合わせ中に変えた分も、両方に次の刻みから効く。
        // 時計の外で踏み跡を足すときは、呼んだ時点の地図を使う。
        ProtectionRegionId AddRegion(const ProtectionRegion& region);
        bool UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region);
        bool RemoveRegion(ProtectionRegionId id);
        /** @brief 置いた領域だけを消し、地形はそのまま残す。 */
        void ClearRegions();
        const ProtectionRegion* FindRegion(ProtectionRegionId id) const;
        size_t GetRegionCount() const;

        /** @brief 地形を共有し、再利用しない ID を返す。失敗時は 0。写しも共有するため、取り外した後もデータは変更しないこと。 */
        ProtectionTerrainId AttachTerrain(Container::TSharedPtr<const ProtectionTerrainData> terrain);
        bool DetachTerrain(ProtectionTerrainId id);

        /**
         * @brief 置いた領域全体と各地形の一覧で別々に優先度を比べる。
         * 焼いた格子には優先度が無いので、格子を含めた各結果の最大を段階ごとに取る。
         */
        ProtectionSample Sample(float x, float z) const;

        /**
         * @brief 原点は並びの X、Z が最小の角で、一辺の単位は m。各軸の中心座標を
         * 原点 + (添字 + 0.5) × 一辺の式で double で求め、float に変換して Sample した値を返す。
         * 升目の中心を含まない小さな領域は効かない。全升目が同じ値の面は Uniform だけにする。
         * 原点か一辺が有限でない、一辺が正でない、列か行が 0 の場合は両面を一様な 0 にして false を返す。
         */
        bool SampleGrid(double originX, double originZ, double cellSize, uint32_t columns, uint32_t rows,
                        ProtectionGrid& out) const;

        /** @brief 地図を変更しても値が変わらない、現在の保護の写しを返す。 */
        ProtectionSnapshot CaptureSnapshot() const;

        /** @brief 結果が変わり得る変更ごとに進む。失敗や同じ値への更新では進まない。 */
        uint64_t GetRevision() const;

    private:
        void AdvanceRevision();

        ProtectionSnapshot m_Current;
        ProtectionTerrainId m_NextTerrainId = 1;
        uint64_t m_Revision = 0;
    };
} // namespace NorvesLib::Core::Vegetation
