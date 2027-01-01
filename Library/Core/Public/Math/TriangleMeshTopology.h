#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Math/GeometryTypes.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Math
{
    struct TriangleMeshTopologySettings
    {
        double DegenerateAreaThreshold = 0.0; // この面積以下をつぶれた面とする。
        bool bUseBoundaryBounds = false;
        AABB BoundaryBounds;
        double BoundaryTolerance = 0.0; // 箱の面から許す距離
    };

    enum class ETriangleMeshError
    {
        None,
        InvalidIndexCount,
        IndexOutOfRange,
        NonFinitePosition
    };

    /// 辺と面は最小の三角形番号、頂点は最小の頂点番号。該当なしは SIZE_MAX。
    struct TriangleMeshLocation
    {
        size_t Index = SIZE_MAX;
        Vector3 Position; // 辺の中点、面の重心、または頂点の位置
    };

    struct TriangleMeshComponent
    {
        size_t FirstTriangle = 0;
        size_t TriangleCount = 0;
        AABB Bounds;
        size_t OpenEdgeCount = 0;
        double SignedVolume = 0.0; // 閉じて向きがそろったとき、外向きなら正。開いていれば 0。
    };

    struct TriangleMeshTopologyReport
    {
        ETriangleMeshError Error = ETriangleMeshError::None;
        // 余った最初の索引か範囲外の索引の配列内位置。非有限の位置なら頂点番号。
        size_t ErrorIndex = SIZE_MAX;

        size_t TriangleCount = 0;
        size_t UsedVertexCount = 0;
        size_t ComponentCount = 0;
        size_t OpenEdgeCount = 0;
        size_t UnexpectedOpenEdgeCount = 0; // 両端が箱の同じ面に載らない開いた辺。箱の指定がなければ全て。
        size_t NonManifoldEdgeCount = 0; // 3 枚以上で共有
        size_t OrientationConflictCount = 0; // 2 枚が同じ向きで共有
        size_t DegenerateTriangleCount = 0;
        size_t SplitVertexCount = 0; // 頂点の周りで面の扇が複数に分かれる

        TriangleMeshLocation FirstOpenEdge;
        TriangleMeshLocation FirstUnexpectedOpenEdge;
        TriangleMeshLocation FirstNonManifoldEdge;
        TriangleMeshLocation FirstOrientationConflict;
        TriangleMeshLocation FirstDegenerateTriangle;
        TriangleMeshLocation FirstSplitVertex;
        Core::Container::VariableArray<TriangleMeshComponent> Components; // FirstTriangle の昇順

        bool IsValid() const
        {
            return Error == ETriangleMeshError::None;
        }

        bool IsClosed() const
        {
            return IsValid() && OpenEdgeCount == 0;
        }

        bool IsClosedExceptBoundary() const
        {
            return IsValid() && UnexpectedOpenEdgeCount == 0;
        }

        /// 開いた縁を許し、辺の共有枚数と頂点の扇で判定する。
        bool IsManifold() const
        {
            return IsValid() && NonManifoldEdgeCount == 0 && SplitVertexCount == 0;
        }

        bool IsConsistentlyOriented() const
        {
            return IsValid() && NonManifoldEdgeCount == 0 && OrientationConflictCount == 0;
        }
    };

    /// 頂点番号が同じ辺を共有する面を一つのつながりとする。つぶれた面も含める。
    TriangleMeshTopologyReport AnalyzeTriangleMesh(
        Core::Container::Span<const Vector3> positions, Core::Container::Span<const uint32_t> indices,
        const TriangleMeshTopologySettings& settings = {});

    struct BoundaryLoop
    {
        size_t Start = 0;
        size_t Length = 0;
    };

    struct BoundaryLoops
    {
        Core::Container::VariableArray<uint32_t> Vertices;
        Core::Container::VariableArray<BoundaryLoop> Loops; // Vertices 内の範囲
    };

    /// 三角形の辺と同じ向き（面を左に見る向き）でたどり、始点は末尾に繰り返さない。
    /// 各輪の最小の頂点番号から始め、始点の昇順に並べる。同じ始点なら次の頂点で比べる。
    /// 索引の不備、面内の頂点番号の重複、辺の向きの不一致、3 枚以上の共有では空にして false を返す。
    bool ExtractBoundaryLoops(Core::Container::Span<const uint32_t> indices, size_t vertexCount, BoundaryLoops& outLoops);
} // namespace NorvesLib::Math
