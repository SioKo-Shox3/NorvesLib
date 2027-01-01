#include "Math/TriangleMeshTopology.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Math
{
namespace
{
    using Core::Container::Span;
    using Core::Container::VariableArray;
    using Indices = Span<const uint32_t>;
    using Positions = Span<const Vector3>;

    struct Double3
    {
        double X, Y, Z;
    };

    Double3 Difference(const Vector3& a, const Vector3& b)
    {
        return {static_cast<double>(a.x) - b.x, static_cast<double>(a.y) - b.y, static_cast<double>(a.z) - b.z};
    }

    Double3 Cross(const Double3& a, const Double3& b)
    {
        return {a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X};
    }

    double Dot(const Double3& a, const Double3& b)
    {
        return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    }

    bool OnBoundary(const Vector3& a, const Vector3& b, const TriangleMeshTopologySettings& settings)
    {
        if (!settings.bUseBoundaryBounds)
        {
            return false;
        }
        const AABB& box = settings.BoundaryBounds;
        const double tolerance = settings.BoundaryTolerance;
        const auto inside = [tolerance](double x, double y, double low, double high)
        {
            return (std::min)(x, y) >= low - tolerance && (std::max)(x, y) <= high + tolerance;
        };
        // 面を延長した平面上でも、箱の外にある辺は除く。
        if (!inside(a.x, b.x, box.Min.x, box.Max.x) || !inside(a.y, b.y, box.Min.y, box.Max.y)
            || !inside(a.z, b.z, box.Min.z, box.Max.z))
        {
            return false;
        }
        const auto onFace = [tolerance](double x, double y, double plane)
        {
            return std::abs(x - plane) <= tolerance && std::abs(y - plane) <= tolerance;
        };
        return onFace(a.x, b.x, box.Min.x) || onFace(a.x, b.x, box.Max.x)
            || onFace(a.y, b.y, box.Min.y) || onFace(a.y, b.y, box.Max.y)
            || onFace(a.z, b.z, box.Min.z) || onFace(a.z, b.z, box.Max.z);
    }

    // 索引列の位置で、三角形の角とそこから出る辺を表す。
    size_t Next(size_t corner)
    {
        return corner % 3 == 2 ? corner - 2 : corner + 1;
    }

    struct Edge
    {
        uint32_t Low, High;
        size_t Corner;
    };

    VariableArray<Edge> SortedEdges(Indices indices)
    {
        VariableArray<Edge> edges;
        edges.reserve(indices.size());
        for (size_t i = 0; i < indices.size(); ++i)
        {
            const uint32_t a = indices[i];
            const uint32_t b = indices[Next(i)];
            // 同じ頂点を繰り返す面では、長さのない辺を除き、往復する辺を一度だけ数える。
            if (a != b && b != indices[Next(Next(i))])
            {
                edges.push_back({(std::min)(a, b), (std::max)(a, b), i});
            }
        }
        std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b)
        {
            if (a.Low != b.Low)
            {
                return a.Low < b.Low;
            }
            if (a.High != b.High)
            {
                return a.High < b.High;
            }
            return a.Corner < b.Corner;
        });
        return edges;
    }

    size_t GroupEnd(const VariableArray<Edge>& edges, size_t start)
    {
        size_t end = start + 1;
        while (end < edges.size() && edges[start].Low == edges[end].Low && edges[start].High == edges[end].High)
        {
            ++end;
        }
        return end;
    }

    // 根には集合の大きさの負値を持たせ、小さい集合を大きい方につなぐ。
    class DisjointSets
    {
    public:
        explicit DisjointSets(size_t count) : m_Parents(count, -1)
        {
        }

        size_t Find(size_t index)
        {
            if (m_Parents[index] < 0)
            {
                return index;
            }
            const size_t root = Find(static_cast<size_t>(m_Parents[index]));
            m_Parents[index] = static_cast<ptrdiff_t>(root);
            return root;
        }

        void Join(size_t a, size_t b)
        {
            a = Find(a);
            b = Find(b);
            if (a == b)
            {
                return;
            }
            if (m_Parents[a] > m_Parents[b])
            {
                std::swap(a, b);
            }
            m_Parents[a] += m_Parents[b];
            m_Parents[b] = static_cast<ptrdiff_t>(a);
        }

    private:
        VariableArray<ptrdiff_t> m_Parents;
    };

    void RecordEdge(TriangleMeshLocation& location, const Edge& edge, Positions positions)
    {
        const size_t triangle = edge.Corner / 3;
        if (triangle < location.Index)
        {
            const Vector3& a = positions[edge.Low];
            const Vector3& b = positions[edge.High];
            location.Index = triangle;
            location.Position = Vector3(static_cast<float>((static_cast<double>(a.x) + b.x) * 0.5),
                                        static_cast<float>((static_cast<double>(a.y) + b.y) * 0.5),
                                        static_cast<float>((static_cast<double>(a.z) + b.z) * 0.5));
        }
    }

    void AnalyzeEdges(Positions positions, Indices indices, const TriangleMeshTopologySettings& settings,
                      DisjointSets& triangles, VariableArray<uint8_t>& openEdges, TriangleMeshTopologyReport& report)
    {
        DisjointSets fans(indices.size());
        const auto edges = SortedEdges(indices);
        for (size_t start = 0; start < edges.size();)
        {
            const Edge& edge = edges[start];
            const size_t end = GroupEnd(edges, start);
            const size_t first = edge.Corner;
            if (end - start == 1)
            {
                ++openEdges[first / 3];
                ++report.OpenEdgeCount;
                RecordEdge(report.FirstOpenEdge, edge, positions);
                if (!OnBoundary(positions[edge.Low], positions[edge.High], settings))
                {
                    ++report.UnexpectedOpenEdgeCount;
                    RecordEdge(report.FirstUnexpectedOpenEdge, edge, positions);
                }
            }
            else if (end - start > 2)
            {
                ++report.NonManifoldEdgeCount;
                RecordEdge(report.FirstNonManifoldEdge, edge, positions);
            }
            else if (indices[first] == indices[edges[start + 1].Corner])
            {
                ++report.OrientationConflictCount;
                RecordEdge(report.FirstOrientationConflict, edge, positions);
            }

            // 面同士をつなぎ、両端の頂点ごとに同じ扇の角をまとめる。
            for (size_t i = start + 1; i < end; ++i)
            {
                const size_t other = edges[i].Corner;
                triangles.Join(first / 3, other / 3);
                const bool bSameDirection = indices[first] == indices[other];
                fans.Join(first, bSameDirection ? other : Next(other));
                fans.Join(Next(first), bSameDirection ? Next(other) : other);
            }
            start = end;
        }

        VariableArray<uint8_t> fanCounts(positions.size(), 0);
        for (size_t i = 0; i < indices.size(); ++i)
        {
            if (indices[i] == indices[Next(i)])
            {
                fans.Join(i, Next(i));
            }
        }
        for (size_t i = 0; i < indices.size(); ++i)
        {
            if (fans.Find(i) != i)
            {
                continue;
            }
            const uint32_t vertex = indices[i];
            if (fanCounts[vertex] == 0)
            {
                ++report.UsedVertexCount;
                fanCounts[vertex] = 1;
            }
            else if (fanCounts[vertex] == 1)
            {
                ++report.SplitVertexCount;
                fanCounts[vertex] = 2;
                if (vertex < report.FirstSplitVertex.Index)
                {
                    report.FirstSplitVertex = {vertex, positions[vertex]};
                }
            }
        }
    }

    void AnalyzeComponents(Positions positions, Indices indices, double areaThreshold, DisjointSets& triangles,
                           const VariableArray<uint8_t>& openEdges, TriangleMeshTopologyReport& report)
    {
        VariableArray<size_t> componentIds(report.TriangleCount, SIZE_MAX);
        for (size_t t = 0; t < report.TriangleCount; ++t)
        {
            const Vector3& a = positions[indices[3 * t]];
            const Vector3& b = positions[indices[3 * t + 1]];
            const Vector3& c = positions[indices[3 * t + 2]];
            size_t& id = componentIds[triangles.Find(t)];
            if (id == SIZE_MAX)
            {
                id = report.Components.size();
                TriangleMeshComponent& component = report.Components.emplace_back();
                component.FirstTriangle = t;
                component.Bounds = AABB(a, a);
            }
            TriangleMeshComponent& component = report.Components[id];
            ++component.TriangleCount;
            component.OpenEdgeCount += openEdges[t];
            component.Bounds.Expand(a);
            component.Bounds.Expand(b);
            component.Bounds.Expand(c);

            const Double3 normal = Cross(Difference(b, a), Difference(c, a));
            const double area = 0.5 * std::sqrt(Dot(normal, normal));
            if (area <= areaThreshold)
            {
                ++report.DegenerateTriangleCount;
                if (report.DegenerateTriangleCount == 1)
                {
                    report.FirstDegenerateTriangle.Index = t;
                    report.FirstDegenerateTriangle.Position = Vector3(
                        static_cast<float>((static_cast<double>(a.x) + b.x + c.x) / 3.0),
                        static_cast<float>((static_cast<double>(a.y) + b.y + c.y) / 3.0),
                        static_cast<float>((static_cast<double>(a.z) + b.z + c.z) / 3.0));
                }
            }

            // 最初の面の一点を基準に、各四面体の符号付き体積の 6 倍を足す。
            const Vector3& origin = positions[indices[3 * component.FirstTriangle]];
            component.SignedVolume += Dot(Difference(a, origin), normal);
        }
        report.ComponentCount = report.Components.size();
        for (TriangleMeshComponent& component : report.Components)
        {
            component.SignedVolume = component.OpenEdgeCount == 0 ? component.SignedVolume / 6.0 : 0.0;
        }
    }

    bool PairEdges(Indices indices, VariableArray<size_t>& opposite, VariableArray<uint32_t>& boundaryVertices)
    {
        const auto edges = SortedEdges(indices);
        if (edges.size() != indices.size())
        {
            return false;
        }
        for (size_t start = 0; start < edges.size();)
        {
            const size_t end = GroupEnd(edges, start);
            const size_t first = edges[start].Corner;
            if (end - start == 1)
            {
                boundaryVertices.push_back(indices[first]);
            }
            else
            {
                const size_t other = edges[start + 1].Corner;
                if (end - start > 2 || indices[first] == indices[other])
                {
                    return false;
                }
                opposite[first] = other;
                opposite[other] = first;
            }
            start = end;
        }
        return true;
    }

    void TraceLoops(Indices indices, VariableArray<size_t>& opposite, VariableArray<uint32_t>& boundaryVertices,
                    BoundaryLoops& result)
    {
        // 頂点番号が飛び飛びでも、縁の頂点の分だけ経路上の位置を持つ。
        std::sort(boundaryVertices.begin(), boundaryVertices.end());
        VariableArray<size_t> pathOffsets(boundaryVertices.size(), SIZE_MAX);
        const auto offset = [&](uint32_t vertex) -> size_t&
        {
            const auto it = std::lower_bound(boundaryVertices.begin(), boundaryVertices.end(), vertex);
            return pathOffsets[it - boundaryVertices.begin()];
        };
        VariableArray<uint32_t> path;
        result.Vertices.reserve(boundaryVertices.size());
        for (size_t start = 0; start < indices.size(); ++start)
        {
            if (opposite[start] != SIZE_MAX)
            {
                continue;
            }
            size_t edge = start;
            do
            {
                offset(indices[edge]) = path.size();
                path.push_back(indices[edge]);
                opposite[edge] = edge; // たどり終えた縁
                edge = Next(edge);
                // 終点を共有する扇の中で、隣の面へ渡りながら次の縁を探す。
                while (opposite[edge] != SIZE_MAX && opposite[edge] != edge)
                {
                    edge = Next(opposite[edge]);
                }

                // 一点で触れ合う穴を続けて回ったときは、同じ頂点に戻った区間を切り出す。
                const size_t begin = offset(indices[edge]);
                if (begin != SIZE_MAX)
                {
                    const auto first = path.begin() + begin;
                    std::rotate(first, std::min_element(first, path.end()), path.end());
                    result.Loops.push_back({result.Vertices.size(), path.size() - begin});
                    result.Vertices.insert(result.Vertices.end(), first, path.end());
                    for (size_t i = begin; i < path.size(); ++i)
                    {
                        offset(path[i]) = SIZE_MAX;
                    }
                    path.resize(begin);
                }
            } while (edge != start);
        }
    }

    void OrderLoops(BoundaryLoops& result)
    {
        if (result.Loops.size() < 2)
        {
            return;
        }
        const auto& vertices = result.Vertices;
        std::sort(result.Loops.begin(), result.Loops.end(), [&](const BoundaryLoop& a, const BoundaryLoop& b)
        {
            if (vertices[a.Start] != vertices[b.Start])
            {
                return vertices[a.Start] < vertices[b.Start];
            }
            return vertices[a.Start + 1] < vertices[b.Start + 1];
        });
        VariableArray<uint32_t> ordered;
        ordered.reserve(vertices.size());
        for (BoundaryLoop& loop : result.Loops)
        {
            const auto first = vertices.begin() + loop.Start;
            loop.Start = ordered.size();
            ordered.insert(ordered.end(), first, first + loop.Length);
        }
        result.Vertices.swap(ordered);
    }

    ETriangleMeshError CheckIndices(Indices indices, size_t vertexCount, size_t& errorIndex)
    {
        if (indices.size() % 3 != 0)
        {
            errorIndex = indices.size() - indices.size() % 3;
            return ETriangleMeshError::InvalidIndexCount;
        }
        for (size_t i = 0; i < indices.size(); ++i)
        {
            if (indices[i] >= vertexCount)
            {
                errorIndex = i;
                return ETriangleMeshError::IndexOutOfRange;
            }
        }
        return ETriangleMeshError::None;
    }
} // namespace

    TriangleMeshTopologyReport AnalyzeTriangleMesh(Positions positions, Indices indices,
                                                   const TriangleMeshTopologySettings& settings)
    {
        TriangleMeshTopologyReport report;
        report.Error = CheckIndices(indices, positions.size(), report.ErrorIndex);
        if (!report.IsValid())
        {
            return report;
        }
        for (size_t i = 0; i < positions.size(); ++i)
        {
            const Vector3& p = positions[i];
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            {
                report.Error = ETriangleMeshError::NonFinitePosition;
                report.ErrorIndex = i;
                return report;
            }
        }
        if (indices.empty())
        {
            return report;
        }

        report.TriangleCount = indices.size() / 3;
        DisjointSets triangles(report.TriangleCount);
        VariableArray<uint8_t> openEdges(report.TriangleCount, 0);
        AnalyzeEdges(positions, indices, settings, triangles, openEdges, report);
        AnalyzeComponents(positions, indices, settings.DegenerateAreaThreshold, triangles, openEdges, report);
        return report;
    }

    bool ExtractBoundaryLoops(Indices indices, size_t vertexCount, BoundaryLoops& outLoops)
    {
        size_t errorIndex;
        if (CheckIndices(indices, vertexCount, errorIndex) != ETriangleMeshError::None)
        {
            outLoops = {};
            return false;
        }
        VariableArray<size_t> opposite(indices.size(), SIZE_MAX);
        VariableArray<uint32_t> boundaryVertices;
        if (!PairEdges(indices, opposite, boundaryVertices))
        {
            outLoops = {};
            return false;
        }
        BoundaryLoops result;
        if (!boundaryVertices.empty())
        {
            TraceLoops(indices, opposite, boundaryVertices, result);
            OrderLoops(result);
        }
        outLoops = std::move(result);
        return true;
    }
} // namespace NorvesLib::Math
