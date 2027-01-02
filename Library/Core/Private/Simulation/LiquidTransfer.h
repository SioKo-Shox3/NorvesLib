#pragma once

/**
 * @file LiquidTransfer.h
 * @brief 粒と面の間で速度とその傾きを受け渡し、液体の外へ速度を延ばす。
 */

#include "Simulation/LiquidGrid.h"

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    /// 各成分で値を持つ面に 1 を付ける。前の層の印を写す配列は 3 成分で共用する。
    struct LiquidTransferWorkspace
    {
        Container::VariableArray<uint8_t> ValidU;
        Container::VariableArray<uint8_t> ValidV;
        Container::VariableArray<uint8_t> ValidW;
        Container::VariableArray<uint8_t> Previous;
    };

    /// 固体を保ち、それ以外の升目を粒の有無で液体と空気に分ける。
    void MarkLiquidCells(LiquidGrid& grid, const LiquidParticleBins& bins, const LiquidParallel& parallel);

    /// 現在の粒の位置で作った索引を使い、各面で粒の速度を傾きに沿って補正する。
    /// 各面の重み付き平均と重みの和を書き直す。
    /// 非有限値を検出したら false を返す。失敗した場合は書きかけの結果を使わない。
    [[nodiscard]] bool TransferLiquidParticlesToGrid(LiquidGrid& grid, const LiquidParticles& particles,
                                                     const LiquidParticleBins& bins, const LiquidParallel& parallel);

    /// 圧力を求める前は、粒の重みが届いた面を延長の起点にする。
    /// 重みが有限でないか、作業領域を確保できなければ false を返す。
    [[nodiscard]] bool MarkLiquidFacesByWeight(const LiquidGrid& grid, LiquidTransferWorkspace& workspace,
                                               const LiquidParallel& parallel);

    /// 圧力を反映した後は、片側でも液体に接する面を起点にする。
    /// 作業領域を確保できなければ false を返す。
    [[nodiscard]] bool MarkLiquidFacesByFluid(const LiquidGrid& grid, LiquidTransferWorkspace& workspace,
                                              const LiquidParallel& parallel);

    /// 起点から同じ成分の隣の面へ 1 層ずつ速度と印を広げる。重みは変えない。
    /// 印の数が面の数と合わない場合、確保の失敗や非有限値を検出した場合は false を返す。
    [[nodiscard]] bool ExtrapolateLiquidVelocity(LiquidGrid& grid, uint32_t layers, LiquidTransferWorkspace& workspace,
                                                 const LiquidParallel& parallel);

    /// 各粒に補間した速度と、成分ごとの位置に対する勾配を戻す。
    /// 非有限値を検出したら false を返す。失敗した場合は書きかけの結果を使わない。
    [[nodiscard]] bool TransferLiquidGridToParticles(const LiquidGrid& grid, LiquidParticles& particles,
                                                     const LiquidParallel& parallel);
}
