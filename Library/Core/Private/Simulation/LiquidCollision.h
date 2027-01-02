#pragma once

/**
 * @file LiquidCollision.h
 * @brief 粒の移動中に遮る物へ入る位置を求め、接触した面に沿って粒を動かす。
 */

#include "Simulation/LiquidGrid.h"

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    struct LiquidSolidEntry
    {
        bool bFailed = false;      // 有限でない値が出た。
        bool bStartInside = false; // 領域内の線分の始点で既に距離が負だった。
        bool bHit = false;         // 途中で距離が負の領域に入った。
        double Fraction = 1.0;     // 当たったときは、距離がまだ負でない直前の位置を元の線分上の割合で表す。
    };

    /// 領域の箱の中だけを調べ、遮る物に最初に入る位置を求める。
    [[nodiscard]] LiquidSolidEntry FindLiquidSolidEntry(const LiquidGrid& grid, const LiquidVector3& from,
                                                       const LiquidVector3& to) noexcept;

    /// 壁と遮る物に向かう速度成分を除きながら粒を動かす。計算に失敗したときは false を返す。
    [[nodiscard]] bool MoveLiquidParticle(const LiquidGrid& grid, const LiquidVector3& target,
                                          LiquidVector3& position, LiquidVector3& velocity) noexcept;
}
