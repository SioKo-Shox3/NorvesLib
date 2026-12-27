// 簡略化の前後で、面上の法線と UV0 のずれを測る。
#pragma once

#include "MeshProcessing.h"

namespace NorvesLib::Tools::AssetCook
{
    struct MeshSurface
    {
        Core::Container::Span<const MeshRepairVertex> Vertices;
        Core::Container::Span<const uint32_t> Indices;
    };

    struct MeshSurfaceDeviation
    {
        double MaxNormalAngleDegrees = 0.0;
        double MaxTexCoordDistance = 0.0;
    };

    // 元の索引が使う各頂点から、簡略化後の各三角形への最近点を求める。面積が 0 なら辺と頂点を使う。
    // 最短距離との差が distanceTolerance 以内の面で最近点の属性を重心補間し、法線の角度と UV 距離を
    // 別々に最小化してから全頂点の最大値を返す。元のゼロ法線は角度を除外し、補間後のゼロ法線は 180 度とする。
    // 失敗した場合は out を保ち、理由を error に返す。
    [[nodiscard]] bool MeasureMeshSurfaceDeviation(const MeshSurface& source, const MeshSurface& simplified,
                                                   double distanceTolerance, MeshSurfaceDeviation& out,
                                                   Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
