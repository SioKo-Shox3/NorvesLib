// 三角形メッシュの格子から座標と法線を求め、配列の範囲、隣接関係、境界の木を検査する。
#include "Math/TriangleMesh.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Math
{
    namespace
    {
        using Status = TriangleMeshStatus;

        struct GridPoint
        {
            int64_t X;
            int64_t Y;
            int64_t Z;

            bool operator==(const GridPoint&) const = default;
        };

        GridPoint ToGridPoint(const TriangleMeshChunk& chunk, const TriangleMeshVertex& vertex)
        {
            return {static_cast<int64_t>(chunk.GridMin[0]) + vertex.X,
                    static_cast<int64_t>(chunk.GridMin[1]) + vertex.Y,
                    static_cast<int64_t>(chunk.GridMin[2]) + vertex.Z};
        }

        const TriangleMeshVertex& VertexAt(const TriangleMesh& mesh, const TriangleMeshChunk& chunk, size_t index)
        {
            return mesh.Vertices[chunk.VertexFirst + index];
        }

        GridPoint TriangleCross(const TriangleMesh& mesh, const TriangleMeshChunk& chunk, const TriangleMeshTriangle& triangle)
        {
            const auto& a = VertexAt(mesh, chunk, triangle.Vertices[0]);
            const auto& b = VertexAt(mesh, chunk, triangle.Vertices[1]);
            const auto& c = VertexAt(mesh, chunk, triangle.Vertices[2]);
            // 各成分の差は ±65535 以内だが、積は符号付き 32 ビットに収まらない。
            const int64_t bx = b.X - a.X;
            const int64_t by = b.Y - a.Y;
            const int64_t bz = b.Z - a.Z;
            const int64_t cx = c.X - a.X;
            const int64_t cy = c.Y - a.Y;
            const int64_t cz = c.Z - a.Z;
            return {by * cz - bz * cy, bz * cx - bx * cz, bx * cy - by * cx};
        }

        bool IsFinite(const Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        Status ValidateChunks(const TriangleMesh& mesh)
        {
            if (mesh.Chunks.empty() || mesh.SurfaceNames.empty() || mesh.SurfaceNames.size() > TriangleMeshMaxSurfaces)
            {
                return Status::CountOutOfRange;
            }
            if (!IsFinite(mesh.Origin) || !std::isfinite(mesh.Step) || mesh.Step <= 0.0f)
            {
                return Status::InvalidQuantization;
            }

            // 開始位置と個数を 32 ビットのまま足すと、末尾が先頭付近に戻ってしまう。
            uint64_t vertices = 0;
            uint64_t triangles = 0;
            uint64_t nodes = 0;
            for (const auto& chunk : mesh.Chunks)
            {
                if (chunk.VertexCount == 0 || chunk.VertexCount > TriangleMeshMaxVerticesPerChunk
                    || chunk.TriangleCount == 0 || chunk.TriangleCount > TriangleMeshMaxTrianglesPerChunk
                    || chunk.NodeCount == 0 || chunk.NodeCount > 2 * chunk.TriangleCount - 1)
                {
                    return Status::CountOutOfRange;
                }
                if (chunk.VertexFirst != vertices || chunk.TriangleFirst != triangles || chunk.NodeFirst != nodes)
                {
                    return Status::ChunkRangeMismatch;
                }
                vertices += chunk.VertexCount;
                triangles += chunk.TriangleCount;
                nodes += chunk.NodeCount;
                for (uint32_t base : chunk.GridMin)
                {
                    if (base > UINT32_MAX - UINT16_MAX)
                    {
                        return Status::InvalidQuantization;
                    }
                }
            }
            if (vertices != mesh.Vertices.size() || triangles != mesh.Triangles.size() || nodes != mesh.Nodes.size())
            {
                return Status::ChunkRangeMismatch;
            }
            return Status::Success;
        }

        Status ValidateTriangles(const TriangleMesh& mesh, const TriangleMeshChunk& chunk)
        {
            for (size_t i = 0; i < chunk.TriangleCount; ++i)
            {
                const size_t index = chunk.TriangleFirst + i;
                const auto& triangle = mesh.Triangles[index];
                for (uint16_t vertex : triangle.Vertices)
                {
                    if (vertex >= chunk.VertexCount)
                    {
                        return Status::VertexIndexOutOfRange;
                    }
                }
                if (triangle.Surface >= mesh.SurfaceNames.size())
                {
                    return Status::SurfaceIndexOutOfRange;
                }
                for (uint32_t neighbor : triangle.Neighbors)
                {
                    if (neighbor != TriangleMeshNoNeighbor && (neighbor >= mesh.Triangles.size() || neighbor == index))
                    {
                        return Status::NeighborIndexOutOfRange;
                    }
                }
                if (TriangleCross(mesh, chunk, triangle) == GridPoint{})
                {
                    return Status::DegenerateTriangle;
                }
            }
            return Status::Success;
        }

        bool HasReverseEdge(const TriangleMesh& mesh, const TriangleMeshChunk& chunk, size_t index, uint32_t edge)
        {
            const auto& triangle = mesh.Triangles[index];
            const uint32_t neighbor = triangle.Neighbors[edge];
            const TriangleMeshChunk* other = &chunk;
            if (neighbor < chunk.TriangleFirst || neighbor - chunk.TriangleFirst >= chunk.TriangleCount)
            {
                const size_t otherIndex = mesh.FindChunk(neighbor);
                if (otherIndex == mesh.Chunks.size())
                {
                    return false;
                }
                other = &mesh.Chunks[otherIndex];
            }

            // 塊ごとに頂点番号と GridMin が異なるので、メッシュ全体の格子で両端を比べる。
            const auto& adjacent = mesh.Triangles[neighbor];
            const GridPoint start = ToGridPoint(chunk, VertexAt(mesh, chunk, triangle.Vertices[edge]));
            const GridPoint end = ToGridPoint(chunk, VertexAt(mesh, chunk, triangle.Vertices[(edge + 1) % 3]));
            for (uint32_t k = 0; k < 3; ++k)
            {
                if (adjacent.Neighbors[k] == index && adjacent.Neighbors[k] != TriangleMeshNoNeighbor
                    && ToGridPoint(*other, VertexAt(mesh, *other, adjacent.Vertices[k])) == end
                    && ToGridPoint(*other, VertexAt(mesh, *other, adjacent.Vertices[(k + 1) % 3])) == start)
                {
                    return true;
                }
            }
            return false;
        }

        bool ContainsVertex(const TriangleMeshNode& node, const TriangleMeshVertex& vertex)
        {
            return node.Min[0] <= vertex.X && vertex.X <= node.Max[0]
                && node.Min[1] <= vertex.Y && vertex.Y <= node.Max[1]
                && node.Min[2] <= vertex.Z && vertex.Z <= node.Max[2];
        }

        Status ValidateTree(const TriangleMesh& mesh, const TriangleMeshChunk& chunk)
        {
            struct PendingNode
            {
                uint32_t Index;
                uint32_t Depth;
                const TriangleMeshNode* Parent;
            };
            PendingNode stack[TriangleMeshMaxTreeDepth];
            stack[0] = {0, 1, nullptr};
            uint32_t pending = 1;
            uint32_t nextNode = 0;
            uint32_t nextTriangle = 0;
            while (pending != 0)
            {
                // 左からたどると節の番号は連続する。小さければ再訪、大きければ未訪問の節がある。
                const auto current = stack[--pending];
                if (current.Index < nextNode)
                {
                    return Status::TreeCycle;
                }
                if (current.Index > nextNode)
                {
                    return Status::TreeCoverageMismatch;
                }
                ++nextNode;
                const auto& node = mesh.Nodes[static_cast<size_t>(chunk.NodeFirst) + current.Index];
                if (node.IsLeaf() && (node.Data & TriangleMeshNode::ReservedLeafBits) != 0)
                {
                    return Status::InvalidNodeData;
                }
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    if (node.Min[axis] > node.Max[axis])
                    {
                        return Status::InvalidNodeData;
                    }
                    if (current.Parent && (node.Min[axis] < current.Parent->Min[axis] || node.Max[axis] > current.Parent->Max[axis]))
                    {
                        return Status::TreeBoundsMismatch;
                    }
                }

                if (!node.IsLeaf())
                {
                    const uint32_t left = current.Index + 1;
                    const uint32_t right = node.GetRightChild();
                    if (left >= chunk.NodeCount || right >= chunk.NodeCount)
                    {
                        return Status::NodeIndexOutOfRange;
                    }
                    if (right < nextNode)
                    {
                        return Status::TreeCycle;
                    }
                    // 各祖先につき待機する右の子は最大一つ。深さ 64 では子を積まない。
                    if (current.Depth == TriangleMeshMaxTreeDepth)
                    {
                        return Status::TreeTooDeep;
                    }
                    stack[pending++] = {right, current.Depth + 1, &node};
                    stack[pending++] = {left, current.Depth + 1, &node};
                    continue;
                }

                const uint32_t first = node.GetFirstTriangle();
                const uint32_t end = first + node.GetTriangleCount();
                if (end > chunk.TriangleCount)
                {
                    return Status::NodeIndexOutOfRange;
                }
                if (first != nextTriangle)
                {
                    return Status::TreeCoverageMismatch;
                }
                for (size_t i = first; i < end; ++i)
                {
                    for (uint16_t vertex : mesh.Triangles[chunk.TriangleFirst + i].Vertices)
                    {
                        if (!ContainsVertex(node, VertexAt(mesh, chunk, vertex)))
                        {
                            return Status::TreeBoundsMismatch;
                        }
                    }
                }
                nextTriangle = end;
            }
            if (nextNode != chunk.NodeCount || nextTriangle != chunk.TriangleCount)
            {
                return Status::TreeCoverageMismatch;
            }
            return Status::Success;
        }
    }

    Vector3 TriangleMesh::DecodeGridPosition(int64_t x, int64_t y, int64_t z) const noexcept
    {
        const double step = Step;
        return Vector3(static_cast<float>(Origin.x + static_cast<double>(x) * step),
                       static_cast<float>(Origin.y + static_cast<double>(y) * step),
                       static_cast<float>(Origin.z + static_cast<double>(z) * step));
    }

    Vector3 TriangleMesh::DecodePosition(const TriangleMeshChunk& chunk, const TriangleMeshVertex& vertex) const noexcept
    {
        const GridPoint point = ToGridPoint(chunk, vertex);
        return DecodeGridPosition(point.X, point.Y, point.Z);
    }

    Vector3 TriangleMesh::GetVertexPosition(const TriangleMeshChunk& chunk, uint32_t vertexIndex) const noexcept
    {
        return DecodePosition(chunk, VertexAt(*this, chunk, vertexIndex));
    }

    AABB TriangleMesh::GetNodeBounds(const TriangleMeshChunk& chunk, const TriangleMeshNode& node) const noexcept
    {
        return AABB(DecodePosition(chunk, {node.Min[0], node.Min[1], node.Min[2]}),
                    DecodePosition(chunk, {node.Max[0], node.Max[1], node.Max[2]}));
    }

    AABB TriangleMesh::GetChunkBounds(const TriangleMeshChunk& chunk) const noexcept
    {
        return GetNodeBounds(chunk, Nodes[chunk.NodeFirst]);
    }

    Vector3 TriangleMesh::GetTriangleNormal(const TriangleMeshChunk& chunk, uint32_t triangleIndex) const noexcept
    {
        const auto& triangle = Triangles[static_cast<size_t>(chunk.TriangleFirst) + triangleIndex];
        const Vector3 a = GetVertexPosition(chunk, triangle.Vertices[0]);
        const Vector3 b = GetVertexPosition(chunk, triangle.Vertices[1]);
        const Vector3 c = GetVertexPosition(chunk, triangle.Vertices[2]);
        const double bx = static_cast<double>(b.x) - a.x;
        const double by = static_cast<double>(b.y) - a.y;
        const double bz = static_cast<double>(b.z) - a.z;
        const double cx = static_cast<double>(c.x) - a.x;
        const double cy = static_cast<double>(c.y) - a.y;
        const double cz = static_cast<double>(c.z) - a.z;
        const double x = by * cz - bz * cy;
        const double y = bz * cx - bx * cz;
        const double z = bx * cy - by * cx;
        const double length = std::sqrt(x * x + y * y + z * z);
        return Vector3(static_cast<float>(x / length), static_cast<float>(y / length), static_cast<float>(z / length));
    }

    size_t TriangleMesh::FindChunk(size_t triangleIndex) const noexcept
    {
        size_t lower = 0;
        size_t upper = Chunks.size();
        while (lower < upper)
        {
            const size_t middle = lower + (upper - lower) / 2;
            const auto& chunk = Chunks[middle];
            if (triangleIndex < chunk.TriangleFirst)
            {
                upper = middle;
            }
            else if (triangleIndex - chunk.TriangleFirst >= chunk.TriangleCount)
            {
                lower = middle + 1;
            }
            else
            {
                return middle;
            }
        }
        return Chunks.size();
    }

    size_t TriangleMesh::GetMemorySize() const noexcept
    {
        size_t bytes = sizeof(*this) + Chunks.capacity() * sizeof(TriangleMeshChunk)
            + Vertices.capacity() * sizeof(TriangleMeshVertex) + Triangles.capacity() * sizeof(TriangleMeshTriangle)
            + Nodes.capacity() * sizeof(TriangleMeshNode) + SurfaceNames.capacity() * sizeof(Core::Container::String);
        for (const auto& name : SurfaceNames)
        {
            bytes += (name.capacity() + 1) * sizeof(Core::Container::String::value_type);
        }
        return bytes;
    }

    TriangleMeshStatus ValidateTriangleMesh(const TriangleMesh& mesh) noexcept
    {
        const Status ranges = ValidateChunks(mesh);
        if (ranges != Status::Success)
        {
            return ranges;
        }

        // 隣の辺を調べるときには、別の塊にある三角形の頂点番号も検査済みにしておく。
        for (const auto& chunk : mesh.Chunks)
        {
            const Status triangles = ValidateTriangles(mesh, chunk);
            if (triangles != Status::Success)
            {
                return triangles;
            }
        }

        float maxCoordinate = 0.0f;
        for (const auto& chunk : mesh.Chunks)
        {
            for (size_t i = 0; i < chunk.TriangleCount; ++i)
            {
                const size_t index = chunk.TriangleFirst + i;
                for (uint32_t edge = 0; edge < 3; ++edge)
                {
                    if (mesh.Triangles[index].Neighbors[edge] != TriangleMeshNoNeighbor
                        && !HasReverseEdge(mesh, chunk, index, edge))
                    {
                        return Status::NeighborMismatch;
                    }
                }
            }

            const Status tree = ValidateTree(mesh, chunk);
            if (tree != Status::Success)
            {
                return tree;
            }

            // 各軸の両端を調べれば、箱の全ての角を調べたことになる。
            const AABB bounds = mesh.GetChunkBounds(chunk);
            if (!IsFinite(bounds.Min) || !IsFinite(bounds.Max))
            {
                return Status::InvalidQuantization;
            }
            maxCoordinate = (std::max)({maxCoordinate, std::abs(bounds.Min.x), std::abs(bounds.Min.y), std::abs(bounds.Min.z),
                                        std::abs(bounds.Max.x), std::abs(bounds.Max.y), std::abs(bounds.Max.z)});
        }
        // 刻みが単精度の丸め幅より細かいと、異なる格子点が同じ座標になって三角形がつぶれる。
        if (mesh.Step < maxCoordinate * TriangleMeshMinStepRatio)
        {
            return Status::InvalidQuantization;
        }

        // 全ての塊で復元した座標と刻みが有効だと分かってから、単精度に丸めた後の面積を調べる。
        for (const auto& chunk : mesh.Chunks)
        {
            for (size_t i = 0; i < chunk.TriangleCount; ++i)
            {
                const auto& vertices = mesh.Triangles[chunk.TriangleFirst + i].Vertices;
                if (IsDecodedTriangleDegenerate(mesh.GetVertexPosition(chunk, vertices[0]),
                                                mesh.GetVertexPosition(chunk, vertices[1]),
                                                mesh.GetVertexPosition(chunk, vertices[2])))
                {
                    return Status::DegenerateTriangle;
                }
            }
        }
        return Status::Success;
    }

    const char* GetTriangleMeshStatusName(TriangleMeshStatus status) noexcept
    {
        switch (status)
        {
        case Status::Success: return "Success";
        case Status::CountOutOfRange: return "CountOutOfRange";
        case Status::ChunkRangeMismatch: return "ChunkRangeMismatch";
        case Status::InvalidQuantization: return "InvalidQuantization";
        case Status::VertexIndexOutOfRange: return "VertexIndexOutOfRange";
        case Status::SurfaceIndexOutOfRange: return "SurfaceIndexOutOfRange";
        case Status::NeighborIndexOutOfRange: return "NeighborIndexOutOfRange";
        case Status::DegenerateTriangle: return "DegenerateTriangle";
        case Status::NeighborMismatch: return "NeighborMismatch";
        case Status::InvalidNodeData: return "InvalidNodeData";
        case Status::NodeIndexOutOfRange: return "NodeIndexOutOfRange";
        case Status::TreeCycle: return "TreeCycle";
        case Status::TreeTooDeep: return "TreeTooDeep";
        case Status::TreeCoverageMismatch: return "TreeCoverageMismatch";
        case Status::TreeBoundsMismatch: return "TreeBoundsMismatch";
        }
        return "Unknown";
    }
}
