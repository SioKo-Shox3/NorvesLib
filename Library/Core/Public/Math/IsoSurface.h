#pragma once

#include "Math/TriangleMeshTopology.h"
#include <functional>

namespace NorvesLib::Thread
{
    class JobSystem;
} // namespace NorvesLib::Thread

namespace NorvesLib::Math
{
    /// 各軸の標本位置は、原点に標本番号と升目の幅の積を倍精度で加えてから float に丸める。
    struct IsoSurfaceGrid
    {
        Vector3 Origin; // 標本 (0, 0, 0) の位置
        float CellSize = 1.0f;
        size_t CountX = 0;
        size_t CountY = 0;
        size_t CountZ = 0;
        Core::Container::Span<const float> Values; // x が最も速く進み、次に y、z
    };

    /// 並列時は両方の関数を複数のスレッドから同時に呼ぶ。同じ位置には同じ値を返すこと。
    /// 長さが 0 か有限でない勾配は使わない。値が有限でない辺や端の符号が格子と異なる辺では線形補間を使う。
    struct IsoSurfaceField
    {
        std::function<Vector3(const Vector3&)> Gradient; // 必須。値が増える向き。長さは任意。
        std::function<float(const Vector3&)> Value; // 省くと格子の辺の交点を線形補間で求める。
    };

    struct IsoSurfaceSettings
    {
        float IsoValue = 0.0f; // この値より小さい標本だけを内側とする。
        float Inset = 0.01f; // 仮。升目の幅に対する余白の割合。0 より大きく 0.25 以下。
        double FeatureThreshold = 0.1; // 仮。最大特異値に対する比の下限。0～1。
        int RefinementSteps = 8; // 仮。0 で線形補間のみ。
        int LayersPerBand = 8; // 仮。1 以上。
        bool bFaceIncreasing = true; // true なら値の大きい側、false なら小さい側を表にする。
        Thread::JobSystem* Jobs = nullptr; // 指定しなければ直列
    };

    struct IsoSurfaceReport
    {
        size_t ActiveCellCount = 0;
        size_t MultiLoopCellCount = 0;
        size_t ClampedCellCount = 0; // 箱に収めた輪がある升目
        size_t NoGradientCellCount = 0; // どの輪にも使える勾配がない升目
        size_t SplitFaceCount = 0; // 頂点を足した格子の面。線分が 2 本でも 1 面。
    };

    struct IsoSurfaceMesh
    {
        Core::Container::VariableArray<Vector3> Positions;
        Core::Container::VariableArray<Vector3> Normals;
        Core::Container::VariableArray<uint32_t> Indices;
        BoundaryLoops Boundary;
        IsoSurfaceReport Report;
    };

    enum class EIsoSurfaceError
    {
        None,
        InvalidDimensions,
        SampleCountOverflow,
        SampleCountMismatch,
        NonFiniteSample,
        NonFiniteOrigin,
        InvalidCellSize,
        NonFiniteIsoValue,
        InvalidInset,
        InvalidFeatureThreshold,
        InvalidRefinementSteps,
        InvalidLayersPerBand,
        MissingGradient,
        InsufficientPrecision,
        VertexCountOverflow,
        IndexCountOverflow,
        InvalidTriangle,
        InvalidBoundary
    };

    struct IsoSurfaceResult
    {
        EIsoSurfaceError Error = EIsoSurfaceError::None;
        size_t SampleIndex = SIZE_MAX; // 原因の標本。辺の場合は始点。該当なしは SIZE_MAX。
    };

    const char* DescribeIsoSurfaceError(EIsoSurfaceError error);

    /// cross(p1 - p0, p2 - p0) が表を向く。角の法線は平均なので、硬い陰影には面の向きごとに頂点を分けること。
    /// 失敗時は出力を空にする。格子に等値面がない場合は空のまま成功する。
    IsoSurfaceResult BuildIsoSurface(const IsoSurfaceGrid& grid, const IsoSurfaceField& field,
                                     IsoSurfaceMesh& outMesh, const IsoSurfaceSettings& settings = {});
} // namespace NorvesLib::Math
