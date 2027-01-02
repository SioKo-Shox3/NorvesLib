#pragma once

/**
 * @file LiquidSurfaceField.h
 * @brief 液体の粒から、表面とその速度を求めるための格子を作る。
 */

#include "Container/String.h"
#include "Math/IsoSurface.h"
#include "Simulation/LiquidSolver.h"

namespace NorvesLib::Tools::AssetCook
{
    struct LiquidSurfaceFieldSettings
    {
        Core::Simulation::LiquidVector3 LatticeOrigin; // 全コマに共通の領域の最小の角。
        double SolverCellSize = 0.0;                  // 計算の升目の幅 h（m）。指定必須。
        // 標本の密度、半径、平滑化の回数と標本数の上限は仮の値。
        uint32_t SamplesPerCell = 2;       // 標本の間隔は h をこの数で割った値。
        double KernelRadiusCells = 1.5;    // 平均を取る半径（h の倍数）。
        double ParticleRadiusCells = 0.43; // 平均位置から液面までの半径（h の倍数）。
        uint32_t SmoothingIterations = 2;
        size_t MaxSampleCount = 512u * 1024u * 1024u;
        Thread::JobSystem* Jobs = nullptr; // 呼び出し側が所有する。省略時は直列。
    };

    struct LiquidSurfaceField
    {
        Math::Vector3 Origin;
        float CellSize = 0.0f;
        size_t CountX = 0;
        size_t CountY = 0;
        size_t CountZ = 0;
        // x、y、z の順に番号を進める。速度は両方の配列を補間してから割る。
        Core::Container::VariableArray<float> Distance; // 液体の中で負、表面で 0（m）。
        // 平均の半径よりしぶきの球が大きく、球だけが届く点は、その粒の速度と重み 1 を使う。
        Core::Container::VariableArray<Math::Vector3> WeightedVelocity;
        Core::Container::VariableArray<float> VelocityWeight;

        /// 返した格子はこのオブジェクトの Distance を参照する。
        [[nodiscard]] Math::IsoSurfaceGrid GetGrid() const;
    };

    /// 粒がなければ空の格子を返す。失敗時は out を変えず、error に理由を返す。
    [[nodiscard]] bool BuildLiquidSurfaceField(Core::Container::Span<const Core::Simulation::LiquidVector3> positions,
                                               Core::Container::Span<const Core::Simulation::LiquidVector3> velocities,
                                               const LiquidSurfaceFieldSettings& settings, LiquidSurfaceField& out,
                                               Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
