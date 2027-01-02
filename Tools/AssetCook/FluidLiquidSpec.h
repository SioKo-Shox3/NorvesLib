#pragma once

// 液体の焼き付けに使う版 1 の記述と、検査済みの計算条件をまとめる。
#include "Asset/CookedMeshSequenceFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Simulation/LiquidSolver.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct FluidLiquidObstacle
    {
        enum class EShape : uint8_t
        {
            Sphere,
            Box,
            Capsule
        };

        EShape Shape = EShape::Sphere;
        Core::Simulation::LiquidVector3 Center;
        double Radius = 0.0;
        Core::Simulation::LiquidVector3 HalfExtents;
        Core::Simulation::LiquidVector3 Direction{0.0, 0.0, 1.0}; // 箱の +Z 軸
        Core::Simulation::LiquidVector3 Up{0.0, 1.0, 0.0};        // 箱の +Y 軸の目安
        Core::Simulation::LiquidVector3 Start;                   // カプセルの軸の始点
        Core::Simulation::LiquidVector3 End;                     // カプセルの軸の終点
    };

    struct FluidLiquidSurfaceSpec
    {
        // 表面の標本数、半径、平滑化の回数は仮の値。
        uint32_t SamplesPerCell = 2;
        double KernelRadiusCells = 1.5;
        double ParticleRadiusCells = 0.43;
        uint32_t SmoothingIterations = 2;
    };

    struct FluidLiquidSpec
    {
        static constexpr const char* Format = "norves.fluid_liquid";
        static constexpr uint32_t Version = 1;

        Core::Container::AnsiString Name;
        Core::Simulation::LiquidSolverConfig Solver;
        Core::Container::VariableArray<Core::Simulation::LiquidSource> Sources;
        Core::Container::VariableArray<FluidLiquidObstacle> Obstacles;
        double WarmupSeconds = 0.0;
        uint32_t FrameCount = 0;
        uint32_t FpsNumerator = 30;
        uint32_t FpsDenominator = 1;
        FluidLiquidSurfaceSpec Surface;
        uint32_t MaxTriangles = 50000; // 仮の値
        Core::Asset::CookedMeshSequenceMaterial Material = Core::Asset::CookedMeshSequenceMaterial::Refraction;
        uint64_t MaxOutputBytes = 2ull << 30; // 仮の値
        Core::Container::VariableArray<uint8_t> SourceBytes; // ハッシュに使う、BOM を含む元の全バイト
    };

    /// 成功したときだけ out を置き換える。失敗したときは最初の誤りを error に返す。
    [[nodiscard]] bool ParseFluidLiquidSpec(Core::Container::Span<const uint8_t> utf8, FluidLiquidSpec& out,
                                            Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
