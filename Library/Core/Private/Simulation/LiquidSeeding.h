#pragma once

/**
 * @file LiquidSeeding.h
 * @brief 源から粒を出し、液面を広げずに升目ごとの粒の数を調整する。
 */

#include "Simulation/LiquidGrid.h"

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    /// 自動設定の上下限は呼び出し側で実際の数に置き換える。
    struct LiquidSeedingSettings
    {
        uint32_t ParticlesPerCellAxis;
        uint32_t MinPerCell;
        uint32_t MaxPerCell;
        size_t MaxParticleCount;
        uint64_t Seed;
    };

    struct LiquidSeedingResult
    {
        size_t Added = 0;
        size_t Removed = 0;
        size_t Dropped = 0; // 総数の上限で足せなかった粒だけを数える。
        bool bFailed = false; // 数値異常か確保の失敗かは作業領域で区別する。
    };

    struct LiquidSeedingWorkspace
    {
        // 源ごとに外接範囲の次の升目を持ち、重なる源も升目の番号順にたどる。
        struct SourceRange
        {
            size_t SourceIndex;
            LiquidVector3 AxisX;
            LiquidVector3 AxisY;
            size_t MinX, MinY;
            size_t MaxX, MaxY, MaxZ;
            size_t Cell;
        };

        // 粒を詰めると元の索引を使えないので、先に空き枠を調べておく。
        struct RefillCell
        {
            size_t Cell;
            uint64_t Occupied;
        };

        Container::VariableArray<SourceRange> Ranges;
        Container::VariableArray<RefillCell> Refills;
        Container::VariableArray<uint32_t> Keep;
        bool bNumericalFailure = false; // 非有限値が出た場合や丸めで枠を区別できない場合に立てる。
    };

    /// 検査済みの源を使う。箱の +Z 軸は Direction、+Y 軸の目安は Up とする。
    [[nodiscard]] bool IsInsideLiquidSource(const LiquidSource& source, const LiquidVector3& position) noexcept;

    /// 放出前の粒の索引を渡す。Once の源は放出の処理を終えた時点で印を付ける。
    [[nodiscard]] LiquidSeedingResult EmitLiquidSources(Container::Span<const LiquidSource> sources,
                                                       Container::Span<uint8_t> fired, double time, uint64_t stepIndex,
                                                       const LiquidGrid& grid, const LiquidParticleBins& bins,
                                                       LiquidParticles& particles, const LiquidSeedingSettings& settings,
                                                       LiquidSeedingWorkspace& workspace);

    /// 調整前の粒に合わせて CellType と bins を更新してから呼ぶ。
    [[nodiscard]] LiquidSeedingResult BalanceLiquidParticles(const LiquidGrid& grid, const LiquidParticleBins& bins,
                                                            LiquidParticles& particles, uint64_t stepIndex,
                                                            const LiquidSeedingSettings& settings,
                                                            LiquidSeedingWorkspace& workspace);
}
