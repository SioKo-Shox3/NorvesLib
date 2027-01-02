#pragma once

/**
 * @file LiquidPressure.h
 * @brief 液体の格子上で圧力を解き、各升目の流入量と流出量が釣り合うように速度を補正する。
 */

#include "Simulation/LiquidGrid.h"

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    struct LiquidPressureSettings
    {
        double Tolerance;
        uint32_t MaxIterations;
        double Tau;
        double Sigma;
    };

    struct LiquidPressureResult
    {
        uint32_t Iterations = 0;
        double Residual = 0.0; // 残差の最大絶対値を右辺の最大絶対値で割った値。右辺が全て 0 なら 0。
        bool bConverged = true;
        bool bFailed = false; // 有限でない値が生じたか、メモリを確保できなかった。
    };

    /// 格子の大きさと帯の数が変わらない間は、同じ配列を歩ごとに使い回す。
    struct LiquidPressureWorkspace
    {
        struct Row
        {
            double Diagonal;
            double Plus[3]; // 負方向の係数は隣の行にあるので、+X、+Y、+Z だけを持つ。
        };

        size_t Strides[3]{};
        Container::VariableArray<Row> Matrix;
        Container::VariableArray<size_t> Parent; // 開いた面でつながる領域ごとに圧力の基準を決める。
        Container::VariableArray<double> InverseDiagonal; // 不完全コレスキー因子の対角の逆数。
        Container::VariableArray<double> RightHandSide;
        Container::VariableArray<double> Residual;
        Container::VariableArray<double> Direction;
        Container::VariableArray<double> Temporary; // 前処理の結果と行列ベクトル積に交互に使う。
        Container::VariableArray<double> BandSums;
    };

    /// 面の開いた割合には壁と遮る物を反映しておく。反復上限に達した場合もその時点の圧力で補正する。
    [[nodiscard]] LiquidPressureResult ProjectLiquidVelocity(LiquidGrid& grid, const LiquidPressureSettings& settings,
                                                             const LiquidParallel& parallel, LiquidPressureWorkspace& workspace);
}
