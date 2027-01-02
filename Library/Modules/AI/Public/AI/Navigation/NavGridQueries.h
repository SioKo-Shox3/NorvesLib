#pragma once

#include "AI/Navigation/NavGrid.h"
#include "AI/Navigation/NavTraversal.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::AI
{
    class NavDynamicOverlay;

    /// 視線が止まったセルと、線分上の位置。
    struct NavRaycastResult
    {
        bool bHit = false;
        float Fraction = 1.0f; // 始点を 0、終点を 1 とした進行割合
        NavCellCoord HitCell;
        Math::Vector3 HitPosition;
    };

    namespace NavGridQueries
    {
        /// 読み込み済みで、地形とクリアランス、動的な押印が通行を許すセルかを返す。
        bool IsCellPassable(const NavGrid& grid, NavCellCoord cell, const NavTraversal& traversal,
                            const NavDynamicOverlay* overlay = nullptr);

        /// 指定した層と位置のセルを、進む向きを決めずに通行候補にできるかを返す。
        bool IsWalkable(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                        const NavDynamicOverlay* overlay = nullptr, uint16_t layer = kNavSurfaceLayer);

        /// searchRadius 内で XZ 距離が最小の通行可能なセル中心を地面の高さで返す。
        /// 指定した層だけを調べ、同距離なら Z、X の昇順で選ぶ。候補がなければ false を返す。
        bool FindNearestWalkable(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                                 float searchRadius, Math::Vector3& outPosition,
                                 const NavDynamicOverlay* overlay = nullptr, uint16_t layer = kNavSurfaceLayer);

        /// 指定した層で XZ 線分が触れる全セルをたどる。角や格子線では両側を調べ、最初の当たりで止まる。
        /// 始点セルでは動的な塞ぎだけを無視し、押印の中からの移動を許す。
        /// 傾きの上限か登り・下りの割増があれば探索の一歩と主軸の列中心間の両方で傾きを調べる。
        /// 非有限入力や表現できない半径は始点で、走査上限に達した場合は最初の未確認位置で当たりとする。
        /// outStepCost は線が通ったときの合計コスト。補間前の高さで探索と同じ一歩を数え、折り返しの割増だけを除く。
        /// 縦横に続く二歩は前から順に組にする。まとめられなければ一歩目だけを確定し、二歩目は次の一歩とまとめられるか調べる。
        /// 二歩を斜めにまとめた場合は、途中のセルを経る二歩を斜めの長さに換算し、斜め一歩との高い方を使う。
        /// ただし、途中のセルを横切る長さがセル幅の 0.01 倍以下なら、角を通る場合と同じく斜め一歩だけを数える。
        /// セル中心は float に丸める前の座標でたどるので、隣り合う中心を結ぶ斜め一歩は探索と同じコストになる。
        /// 傾きを調べない場合と同じセル内の移動は 0。
        NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from,
                                 const Math::Vector3& to, const NavAgentProfile& profile,
                                 const NavDynamicOverlay* overlay = nullptr, uint16_t layer = kNavSurfaceLayer,
                                 uint64_t* outStepCost = nullptr);

        /// Raycast と同じ走査をし、通行や高さを調べたタイルの座標を未読み込みのものも含めて outTestedTiles に足す。
        /// 斜めの両脇や補間に使う隣のセルも含め、傾きの当たりでは記録を止めない。既に outTestedTiles にある座標は足さない。
        NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                                 const NavAgentProfile& profile, Core::Container::VariableArray<NavTileCoord>& outTestedTiles,
                                 const NavDynamicOverlay* overlay = nullptr, uint16_t layer = kNavSurfaceLayer);

        /// 始点セルを除き、セルの当たりまでに通れた各セルの動的な割増を一度ずつ足して outCostExtraPer128 に返す。
        /// outStepCost は上の Raycast と同じく、線が通ったときの合計コストを返す。
        NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                                 const NavAgentProfile& profile, const NavDynamicOverlay& overlay,
                                 uint64_t& outCostExtraPer128, uint16_t layer = kNavSurfaceLayer, uint64_t* outStepCost = nullptr);

        /// 指定した層と位置のセルに直進で入るコストを返す。通れなければ kNavCostImpassable。
        /// 進む向きを指定しないため、傾きや折り返しの割増は含めない。
        uint32_t SampleCost(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                            const NavDynamicOverlay* overlay = nullptr, uint16_t layer = kNavSurfaceLayer);
    } // namespace NavGridQueries
} // namespace NorvesLib::Modules::AI
