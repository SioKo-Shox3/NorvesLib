// 静的な当たり判定に使う三角形メッシュと、格子から座標を復元する操作を定義する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/GeometryTypes.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Math
{
    inline constexpr uint32_t TriangleMeshNoNeighbor = 0xFFFFFFFFu;
    inline constexpr uint32_t TriangleMeshMaxTrianglesPerChunk = 65536;
    inline constexpr uint32_t TriangleMeshMaxVerticesPerChunk = 65536;
    inline constexpr uint32_t TriangleMeshMaxTrianglesPerLeaf = 16;
    inline constexpr uint32_t TriangleMeshMaxTreeDepth = 64; // 根の深さは 1。
    inline constexpr uint32_t TriangleMeshMaxSurfaces = 1024;
    inline constexpr double TriangleMeshMinStepRatio = 0x1p-22;

    /// 単精度に復元した 3 点から、三角形の面積が 0 かどうかを調べる。
    inline bool IsDecodedTriangleDegenerate(const Vector3& a, const Vector3& b, const Vector3& c) noexcept
    {
        const double bx = static_cast<double>(b.x) - a.x;
        const double by = static_cast<double>(b.y) - a.y;
        const double bz = static_cast<double>(b.z) - a.z;
        const double cx = static_cast<double>(c.x) - a.x;
        const double cy = static_cast<double>(c.y) - a.y;
        const double cz = static_cast<double>(c.z) - a.z;
        // 積和命令で片方の積だけが丸められるのを避けるため、外積の各成分で 2 つの積を直接比べる。
        return by * cz == bz * cy && bz * cx == bx * cz && bx * cy == by * cx;
    }

    /// 塊の GridMin から各軸に沿って数えた格子の数。
    struct TriangleMeshVertex
    {
        uint16_t X = 0;
        uint16_t Y = 0;
        uint16_t Z = 0;
    };

    /// 頂点番号は塊の中で数える。頂点を順に a, b, c とすると、表は (b - a) × (c - a) の向き。
    struct TriangleMeshTriangle
    {
        uint16_t Vertices[3] = {};
        uint16_t Surface = 0; // SurfaceNames の番号が同じ三角形を一つの表面にまとめる。

        // 辺 k は Vertices[k] から Vertices[(k + 1) % 3] へ向かう。
        // 逆向きに同じ辺を使う隣の三角形を、塊をまたいでメッシュ全体の通し番号で指す。
        uint32_t Neighbors[3] = {TriangleMeshNoNeighbor, TriangleMeshNoNeighbor, TriangleMeshNoNeighbor};
    };

    /// 塊の格子で表した境界の箱。Min と Max の両端を含む。
    struct TriangleMeshNode
    {
        uint16_t Min[3] = {};
        uint16_t Max[3] = {};
        uint32_t Data = 0;

        static constexpr uint32_t LeafBit = 0x80000000u;
        static constexpr uint32_t ReservedLeafBits = 0x7FF00000u;

        constexpr bool IsLeaf() const noexcept
        {
            return (Data & LeafBit) != 0;
        }

        /// 葉が含む最初の三角形の番号を塊の先頭から数える。
        constexpr uint32_t GetFirstTriangle() const noexcept
        {
            return Data & 0xFFFFu;
        }

        constexpr uint32_t GetTriangleCount() const noexcept
        {
            return ((Data >> 16) & 0xFu) + 1;
        }

        /// 枝の右の子の番号を塊の先頭から数える。左の子はこの枝のすぐ次にある。
        constexpr uint32_t GetRightChild() const noexcept
        {
            return Data;
        }

        /// 三角形を 1～16 個含む葉を作る。境界は呼び出し側で設定する。
        static constexpr TriangleMeshNode MakeLeaf(uint16_t firstTriangle, uint32_t count) noexcept
        {
            TriangleMeshNode node;
            node.Data = LeafBit | ((count - 1) << 16) | firstTriangle;
            return node;
        }

        /// 右の子を指定して枝を作る。境界は呼び出し側で設定する。
        static constexpr TriangleMeshNode MakeBranch(uint32_t rightChild) noexcept
        {
            TriangleMeshNode node;
            node.Data = rightChild;
            return node;
        }
    };

    /// 各 First はメッシュ全体の配列での開始位置。節は親、左の部分木、右の部分木の順で、根は NodeFirst にある。
    struct TriangleMeshChunk
    {
        uint32_t GridMin[3] = {};
        uint32_t VertexFirst = 0;
        uint32_t VertexCount = 0;
        uint32_t TriangleFirst = 0;
        uint32_t TriangleCount = 0;
        uint32_t NodeFirst = 0;
        uint32_t NodeCount = 0;
    };

    static_assert(sizeof(TriangleMeshVertex) == 6);
    static_assert(sizeof(TriangleMeshTriangle) == 20);
    static_assert(sizeof(TriangleMeshNode) == 16);
    static_assert(sizeof(TriangleMeshChunk) == 36);

    /// 資産の局所空間で表す三角形メッシュ。座標、境界、法線を得るときは検査済みの塊と有効な番号を渡す。
    struct TriangleMesh
    {
        Vector3 Origin;
        float Step = 0.0f; // 3 軸に共通の格子の刻み。
        Core::Container::VariableArray<TriangleMeshChunk> Chunks;
        Core::Container::VariableArray<TriangleMeshVertex> Vertices;
        Core::Container::VariableArray<TriangleMeshTriangle> Triangles;
        Core::Container::VariableArray<TriangleMeshNode> Nodes;
        Core::Container::VariableArray<Core::Container::String> SurfaceNames; // 空の名前は既定の表面を表す。

        /// メッシュ全体の格子点に刻みを掛け、原点を足すまで倍精度で計算する。
        /// 最後に一度だけ単精度に丸めると、別の塊でも同じ格子点は同じ座標になり、境に隙間ができない。
        Vector3 DecodeGridPosition(int64_t x, int64_t y, int64_t z) const noexcept;

        /// GridMin と頂点を 64 ビット整数で足し、メッシュ全体の格子点から座標を復元する。
        Vector3 DecodePosition(const TriangleMeshChunk& chunk, const TriangleMeshVertex& vertex) const noexcept;

        /// 塊の中の頂点番号から座標を求める。
        Vector3 GetVertexPosition(const TriangleMeshChunk& chunk, uint32_t vertexIndex) const noexcept;
        AABB GetNodeBounds(const TriangleMeshChunk& chunk, const TriangleMeshNode& node) const noexcept;
        AABB GetChunkBounds(const TriangleMeshChunk& chunk) const noexcept;

        /// 復元した 3 頂点から倍精度で外積を求め、正規化して表の単位法線を返す。
        Vector3 GetTriangleNormal(const TriangleMeshChunk& chunk, uint32_t triangleIndex) const noexcept;

        /// 三角形の通し番号を含む塊を二分探索する。範囲外なら Chunks.size() を返す。
        size_t FindChunk(size_t triangleIndex) const noexcept;

        /// 本体、各配列の容量、終端文字を含む各表面名の容量をバイト単位で合計する。
        size_t GetMemorySize() const noexcept;
    };

    enum class TriangleMeshStatus : uint8_t
    {
        Success,
        CountOutOfRange,
        ChunkRangeMismatch,
        InvalidQuantization,
        VertexIndexOutOfRange,
        SurfaceIndexOutOfRange,
        NeighborIndexOutOfRange,
        DegenerateTriangle,
        NeighborMismatch,
        InvalidNodeData,
        NodeIndexOutOfRange,
        TreeCycle,
        TreeTooDeep,
        TreeCoverageMismatch,
        TreeBoundsMismatch
    };

    /// 動的なメモリ確保や再帰を使わずに検査し、最初に見つけた問題を返す。
    [[nodiscard]] TriangleMeshStatus ValidateTriangleMesh(const TriangleMesh& mesh) noexcept;
    const char* GetTriangleMeshStatusName(TriangleMeshStatus status) noexcept;
}
