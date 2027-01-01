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
    /// Gradient は辺の交点と三角形の重心で呼ぶ。候補の位置を調べるときにも呼ぶ。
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
        // 割り直し後の逆向きの枚数が上限を超えたら失敗。0 なら頂点の移動先を探さない。
        size_t MaxRepairTriangleCount = 4096; // 仮
    };

    struct IsoSurfaceReport
    {
        size_t ActiveCellCount = 0;
        size_t MultiLoopCellCount = 0;
        size_t ClampedCellCount = 0; // 箱に収めた輪がある升目
        size_t NoGradientCellCount = 0; // どの輪にも使える勾配がない升目
        size_t SplitFaceCount = 0; // 頂点を足した格子の面。線分が 2 本でも 1 面。
        size_t RevertedVertexCount = 0; // 交点の平均に戻して位置が変わった頂点
        // 割り直し後の探索で動かした頂点数。同じ頂点は 1 回だけ数え、やり直した場合は最後の探索だけを数える。
        size_t AdjustedVertexCount = 0;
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
        InvalidBoundary,
        OpposedTriangle
    };

    struct IsoSurfaceResult
    {
        EIsoSurfaceError Error = EIsoSurfaceError::None;
        size_t SampleIndex = SIZE_MAX; // 原因の標本。辺の場合は始点。該当なしは SIZE_MAX。
    };

    const char* DescribeIsoSurfaceError(EIsoSurfaceError error);

    /// 成功時は格子の境を除いて閉じ、三角形はつぶれず、元の辺に沿って見ても裏返らない。
    /// 値が増える側の面法線と重心の勾配の内積は正になる。重心の勾配が使えない場合は、
    /// 頂点の元になった交点の勾配のうち少なくとも 1 つと内積が正になる。どれも使えなければ判定しない。
    /// 升目より薄い形は欠けることがあり、近い面どうしの交わりは防げない。
    /// cross(p1 - p0, p2 - p0) が表を向く。角の法線は平均なので、硬い陰影には面の向きごとに頂点を分けること。
    ///
    /// 面の向かい合う 2 つの角だけが内側なら、等値との差の積が小さい対角を分ける。同点なら内側を分ける。
    /// 升目の輪ごとに頂点を求める。勾配が使えなければ交点の平均を使い、箱を出た解は軸を固定して解き直す。
    /// 隣の升目と同じ頂点の組を 2 本の線分が結ぶときは、線分ごとに中点を置く。
    /// 逆を向く三角形があれば、枚数が減るときだけ四角形の対角線を替える。逆向きが残ったら、
    /// 升目の頂点を交点の平均、面の頂点を中点に戻し、箱に収めて同じ手順で割り直す。
    /// さらに残れば箱の中で 1 頂点ずつ動かし、逆向きが減る位置だけを採る。辺の交点は動かさない。
    /// 枚数が同じなら移動前の位置に近い点を選び、距離も同じなら先に調べた点を選ぶ。
    /// 動かしても直らなければ探索前の状態に戻し、同じ枚数なら先の候補を選んで一度だけやり直す。
    /// 値と勾配が食い違うなどして逆向きが残ると OpposedTriangle で失敗する。
    /// 失敗時は出力を空にする。格子に等値面がない場合は空のまま成功する。
    IsoSurfaceResult BuildIsoSurface(const IsoSurfaceGrid& grid, const IsoSurfaceField& field,
                                     IsoSurfaceMesh& outMesh, const IsoSurfaceSettings& settings = {});
} // namespace NorvesLib::Math
