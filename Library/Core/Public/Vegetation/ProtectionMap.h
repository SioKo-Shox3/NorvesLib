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

    class IProtectionMapObserver
    {
    public:
        virtual ~IProtectionMapObserver() = default;

        /**
         * @brief 保護が変わる直前に、値が変わり得る範囲を両端を含めて知らせる。
         * 移動では移動元と移動先を別々に知らせる。全域は X、Z ともに -FLT_MAX から FLT_MAX まで。
         * 通知中は古い値を引ける。登録や解除を含め、地図を変更してはいけない。
         * false を返すと変更を取りやめ、地図の版も進まない。
         */
        virtual bool OnBeforeProtectionChange(const ProtectionBounds& bounds) = 0;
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

        /** @brief 登録先は借用する。破棄する前に解除すること。null と重複は受け付けない。 */
        bool RegisterObserver(IProtectionMapObserver* observer);
        bool UnregisterObserver(IProtectionMapObserver* observer);

        ProtectionRegionId AddRegion(const ProtectionRegion& region);
        bool UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region);
        bool RemoveRegion(ProtectionRegionId id);
        /** @brief 置いた領域だけを消し、地形はそのまま残す。空なら成功し、変更を断られたら false を返す。 */
        bool ClearRegions();
        const ProtectionRegion* FindRegion(ProtectionRegionId id) const;
        size_t GetRegionCount() const;

        /** @brief 地形を共有し、再利用しない ID を返す。失敗時は 0。付けている間はデータを変更しないこと。 */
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

        /** @brief 結果が変わり得る変更ごとに進む。失敗や同じ値への更新では進まない。 */
        uint64_t GetRevision() const;

    private:
        bool NotifyRegionChange(const ProtectionRegion& region);
        bool NotifyBeforeChange(const ProtectionBounds& bounds);
        void AdvanceRevision();

        Container::VariableArray<IProtectionMapObserver*> m_Observers;

        ProtectionRegionSet m_Regions;
        Container::UnorderedMap<ProtectionTerrainId, Container::TSharedPtr<const ProtectionTerrainData>> m_Terrains;
        ProtectionTerrainId m_NextTerrainId = 1;
        uint64_t m_Revision = 0;
    };
} // namespace NorvesLib::Core::Vegetation
