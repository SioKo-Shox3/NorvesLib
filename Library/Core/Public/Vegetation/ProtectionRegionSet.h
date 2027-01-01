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
         * @brief 指定した位置で強さが 0 より大きい領域のうち、優先度が最も高いものだけを使う。
         * その中で Freeze と NoTrail それぞれの最大値を返す。該当する領域がない段階は 0 になる。
         * 登録順は結果に影響しない。両方の段階を効かせるには、同じ優先度で領域を重ねる。
         *
         * 優先度の高い領域のぼかしが効いている間は、優先度の低い領域の方が強くても、
         * 優先度の高い領域の弱い値を返す。広い領域の中に別の領域を置き、その縁で保護を弱めたくない
         * 場合は、内側の領域のぼかし幅を 0 にするか、両方の領域を同じ優先度にする。
         */
        ProtectionSample Sample(float x, float z) const;

    private:
        friend class ProtectionMap;

        // 一括取得の間だけ領域を借りる。並びごとに候補を持つので、同時に読み取っても干渉しない。
        struct Candidate
        {
            const ProtectionRegion* Region;
            ProtectionBounds Bounds;
        };
        using Candidates = Container::VariableArray<Candidate>;

        static ProtectionBounds GetSampleBounds(const ProtectionRegion& region);
        Candidates CollectCandidates(const ProtectionBounds& bounds) const;
        static ProtectionSample SampleCandidates(const Candidates& candidates, float x, float z);

        // 地図が検査と書き込みの間に通知できるように分ける。
        bool CanAdd(const ProtectionRegion& region) const;
        ProtectionRegionId AddValidated(const ProtectionRegion& region);
        void UpdateValidated(ProtectionRegionId id, const ProtectionRegion& region);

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
