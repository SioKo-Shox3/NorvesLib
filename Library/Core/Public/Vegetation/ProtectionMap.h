// 置いた保護領域と地形に付属する保護を合わせ、植生と踏み跡の保護の強さを返す。
// プレイヤーや敵の行動は制限しない。
#pragma once

#include "Vegetation/ProtectionTerrainData.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Core::Vegetation
{
    using ProtectionTerrainId = uint32_t;
    inline constexpr ProtectionTerrainId InvalidProtectionTerrainId = 0;

    /** @brief 変更は GameThread だけで行う。変更していない間は複数のスレッドから同時に引ける。 */
    class ProtectionMap
    {
    public:
        ProtectionRegionId AddRegion(const ProtectionRegion& region);
        bool UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region);
        bool RemoveRegion(ProtectionRegionId id);
        /** @brief 置いた領域だけを消し、地形はそのまま残す。 */
        void ClearRegions();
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

        /** @brief 結果が変わり得る変更ごとに進む。失敗や同じ値への更新では進まない。 */
        uint64_t GetRevision() const;

    private:
        void AdvanceRevision();

        ProtectionRegionSet m_Regions;
        Container::UnorderedMap<ProtectionTerrainId, Container::TSharedPtr<const ProtectionTerrainData>> m_Terrains;
        ProtectionTerrainId m_NextTerrainId = 1;
        uint64_t m_Revision = 0;
    };
} // namespace NorvesLib::Core::Vegetation
