#pragma once

/**
 * @file LiquidSolverState.h
 * @brief 液体の計算を次の歩へ引き継ぐために、格子、粒、源と時刻をまとめて保持する。
 */

#include "Simulation/LiquidGrid.h"
#include "Simulation/LiquidPressure.h"
#include "Simulation/LiquidSeeding.h"
#include "Simulation/LiquidTransfer.h"

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    struct LiquidSolverState
    {
        LiquidSolverConfig Config; // 自動設定の欄を実際の値で埋めた設定。
        LiquidGrid Grid;
        LiquidParticles Particles;
        LiquidParticleBins Bins;
        LiquidPressureWorkspace Pressure;
        LiquidSeedingWorkspace Seeding;
        LiquidTransferWorkspace Transfer;
        double TimeCorrection = 0.0; // 刻みの加算で丸めた分を次の歩で補う作業領域。
        Container::VariableArray<LiquidSource> Sources; // 検査を終え、向きを正規化した写し。
        Container::VariableArray<uint8_t> SourceFired;  // Once の源が既に粒を出したか。
        double ElapsedTime = 0.0;
        uint64_t StepIndex = 0;
        bool bFailed = false; // 計算中に有限でない値が出たら、再初期化まで進めない。
    };
}
