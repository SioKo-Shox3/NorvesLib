// 保護領域を大きさに応じた升目に登録し、位置と優先度から保護の強さを求める。
#pragma once

#include "Vegetation/ProtectionRegion.h"
#include "Container/UnorderedMap.h"

namespace NorvesLib::Core::Vegetation
{
    using ProtectionRegionId = uint32_t;
    inline constexpr ProtectionRegionId InvalidProtectionRegionId = 0;

    struct ProtectionSample
    {
        float Freeze = 0;
        float NoTrail = 0;
    };

    /**
     * @brief 変更は GameThread だけで行う。変更していない間は複数のスレッドで同時に引ける。
     * ID は 1 から発行し、削除や全消去の後も再利用しない。
     */
    class ProtectionRegionSet
    {
    public:
        /** @brief 検査に失敗した場合と ID を使い切った場合は 0 を返す。 */
        ProtectionRegionId Add(const ProtectionRegion& region);
        /** @brief ID が無い場合や検査に失敗した場合は何も変えず false を返す。 */
        bool Update(ProtectionRegionId id, const ProtectionRegion& region);
        bool Remove(ProtectionRegionId id);
        void Clear();
        /** @brief 領域を借りる。ID が無ければ null を返す。 */
        const ProtectionRegion* Find(ProtectionRegionId id) const;
        size_t GetCount() const;

        /**
         * @brief 優先度が同じ領域を一組にし、Freeze と NoTrail それぞれの最大値を F、N とする。
         * 残りを 1 から始め、優先度の高い組から結果に 残り × (F, N) を加える。
         * 残りに 1 - max(F, N) を掛け、0 になったら終える。登録順は問わない。
         *
         * 高い組の内側では、その組だけで両方の値が決まる。両方を効かせるには同じ優先度で重ねる。
         * ぼかしの帯では弱まった分を次の組に渡す。これで広い保護領域の中に優先度の高い領域を
         * 置いても、縁だけ保護が抜けることがない。完全に凍結した場所では厳密に 1 を返す。
         */
        ProtectionSample Sample(float x, float z) const;

    private:
        struct Level
        {
            size_t RegionCount = 0;
            Container::UnorderedMap<uint64_t, Container::VariableArray<ProtectionRegionId>> Cells;
        };

        void IndexRegion(ProtectionRegionId id, const ProtectionRegion& region);
        void UnindexRegion(ProtectionRegionId id, const ProtectionRegion& region);

        Container::UnorderedMap<ProtectionRegionId, ProtectionRegion> m_Regions;
        Container::UnorderedMap<double, Level> m_Levels; // 升目の一辺をキーにし、空の段は残さない。
        ProtectionRegionId m_NextId = 1;
    };
} // namespace NorvesLib::Core::Vegetation
