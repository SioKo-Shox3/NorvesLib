#pragma once

// 液体の距離と速度の格子から、メッシュ列に書き出す 1 コマを作る。
#include "Asset/CookedMeshSequenceFormat.h"
#include "Container/String.h"
#include "Math/IsoSurface.h"

namespace NorvesLib::Tools::AssetCook
{
    struct LiquidSurfaceMeshInput
    {
        Math::IsoSurfaceGrid Distance; // 液体の中は負、格子の縁は正
        Core::Container::Span<const Math::Vector3> WeightedVelocities; // 標本ごとの重みと速度の積の和
        Core::Container::Span<const float> VelocityWeights; // 標本ごとの重みの和
    };

    struct LiquidSurfaceMeshSettings
    {
        uint32_t MaxTriangles = 50000; // 仮の値
        Thread::JobSystem* Jobs = nullptr;
    };

    struct LiquidSurfaceMesh
    {
        Core::Container::VariableArray<Core::Asset::CookedMeshSequenceVertex> Vertices;
        Core::Container::VariableArray<uint32_t> Indices; // 時計回りが表
        size_t SourceTriangleCount = 0; // 簡略化前の枚数
        float SimplifyErrorMeters = 0.0f; // 簡略化しなければ 0
    };

    /// 全軸の標本数が 0 のときと面がないときは空のメッシュを返す。失敗時は out を変えない。
    [[nodiscard]] bool BuildLiquidSurfaceMesh(const LiquidSurfaceMeshInput& input, const LiquidSurfaceMeshSettings& settings,
                                             LiquidSurfaceMesh& out, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
