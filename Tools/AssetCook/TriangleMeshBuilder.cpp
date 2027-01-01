// 三角形を共通の格子に丸め、塊ごとの境界の木と塊をまたぐ隣接情報を作る。
#include "TriangleMeshBuilder.h"

#include "Container/VariableArray.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <limits>
#include <numeric>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Math::TriangleMesh;
        using Math::TriangleMeshChunk;
        using Math::TriangleMeshNode;
        using Status = TriangleMeshBuildStatus;

        constexpr double MaxIntervals = UINT16_MAX - 1;
        constexpr uint32_t BinCount = 16;
        constexpr uint32_t MedianDepth = 40;
        constexpr uint32_t InvalidIndex = UINT32_MAX;
        static_assert(MedianDepth + std::bit_width(Math::TriangleMeshMaxTrianglesPerChunk - 1) <= Math::TriangleMeshMaxTreeDepth);

        bool ValidInput(const TriangleMeshBuildInput& input)
        {
            const size_t vertices = input.Positions.size() / 3;
            const size_t triangles = input.Indices.size() / 3;
            if (input.Positions.size() % 3 != 0 || input.Indices.size() % 3 != 0 ||
                vertices > UINT32_MAX || triangles > UINT32_MAX ||
                input.SurfaceNames.empty() || input.SurfaceNames.size() > Math::TriangleMeshMaxSurfaces ||
                (!input.SurfaceIndices.empty() && input.SurfaceIndices.size() != triangles) ||
                (!input.Positions.empty() && !input.Positions.data()) || (!input.Indices.empty() && !input.Indices.data()) ||
                (!input.SurfaceIndices.empty() && !input.SurfaceIndices.data()) || !input.SurfaceNames.data())
            {
                return false;
            }
            for (float coordinate : input.Positions)
            {
                if (!std::isfinite(coordinate))
                {
                    return false;
                }
            }
            for (uint32_t index : input.Indices)
            {
                if (index >= vertices)
                {
                    return false;
                }
            }
            for (uint16_t surface : input.SurfaceIndices)
            {
                if (surface >= input.SurfaceNames.size())
                {
                    return false;
                }
            }
            return true;
        }

        bool ValidOptions(const TriangleMeshBuildOptions& options)
        {
            return options.MaxTrianglesPerChunk >= 1 && options.MaxTrianglesPerChunk <= Math::TriangleMeshMaxTrianglesPerChunk &&
                   options.MaxQuantizationStep > 0.0 && options.MaxQuantizationStep <= 1.0 &&
                   options.MaxLeafTriangles >= 1 && options.MaxLeafTriangles <= Math::TriangleMeshMaxTrianglesPerLeaf;
        }

        template<typename T>
        struct TPoint
        {
            T Values[3] = {};

            auto operator<=>(const TPoint&) const = default;
        };

        using Position = TPoint<float>;
        using GridPoint = TPoint<uint32_t>;

        template<typename T>
        struct TBounds
        {
            static constexpr T Low = std::numeric_limits<T>::lowest();
            static constexpr T High = std::numeric_limits<T>::max();
            TPoint<T> Min = {High, High, High};
            TPoint<T> Max = {Low, Low, Low};

            void Include(const TPoint<T>& point)
            {
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    Min.Values[axis] = std::min(Min.Values[axis], point.Values[axis]);
                    Max.Values[axis] = std::max(Max.Values[axis], point.Values[axis]);
                }
            }

            void Include(const TBounds& bounds)
            {
                Include(bounds.Min);
                Include(bounds.Max);
            }

            T Extent(uint32_t axis) const
            {
                return Max.Values[axis] - Min.Values[axis];
            }

            uint32_t WidestAxis() const
            {
                uint32_t widest = 0;
                for (uint32_t axis = 1; axis < 3; ++axis)
                {
                    if (Extent(axis) > Extent(widest))
                    {
                        widest = axis;
                    }
                }
                return widest;
            }
        };

        struct Triangle
        {
            uint32_t Vertices[3];
        };

        template<typename T>
        struct TIndexedPoint
        {
            TPoint<T> Point;
            uint32_t Index;

            auto operator<=>(const TIndexedPoint&) const = default;
        };

        // 位置が一致する頂点と、丸めた結果が一致する頂点の両方に同じ手順で番号を振る。
        template<typename T>
        VariableArray<TPoint<T>> Weld(VariableArray<TIndexedPoint<T>>& points, VariableArray<uint32_t>& remap)
        {
            std::sort(points.begin(), points.end());
            VariableArray<TPoint<T>> unique;
            unique.reserve(points.size());
            for (const auto& entry : points)
            {
                if (unique.empty() || unique.back() != entry.Point)
                {
                    unique.push_back(entry.Point);
                }
                remap[entry.Index] = static_cast<uint32_t>(unique.size() - 1);
            }
            return unique;
        }

        VariableArray<Position> ReadTriangles(const TriangleMeshBuildInput& input, Span<Triangle> triangles)
        {
            VariableArray<uint32_t> remap(input.Positions.size() / 3, InvalidIndex);
            VariableArray<TIndexedPoint<float>> points;
            points.reserve(std::min(remap.size(), input.Indices.size()));
            for (uint32_t index : input.Indices)
            {
                if (remap[index] != InvalidIndex)
                {
                    continue;
                }
                remap[index] = 0;
                Position point;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const float value = input.Positions[3 * static_cast<size_t>(index) + axis];
                    point.Values[axis] = value == 0.0f ? 0.0f : value;
                }
                points.push_back({point, index});
            }
            auto positions = Weld(points, remap);
            for (size_t i = 0; i < triangles.size(); ++i)
            {
                for (size_t corner = 0; corner < 3; ++corner)
                {
                    triangles[i].Vertices[corner] = remap[input.Indices[3 * i + corner]];
                }
            }
            return positions;
        }

        // 非負の有限値に限る。単精度に丸めて小さくなったときだけ次の値を使う。
        float RoundStepUp(double value)
        {
            const float rounded = static_cast<float>(value);
            if (rounded < value)
            {
                return std::bit_cast<float>(std::bit_cast<uint32_t>(rounded) + 1u);
            }
            return rounded;
        }

        struct Range
        {
            size_t First;
            size_t Count;
        };

        struct ChunkPlan
        {
            VariableArray<uint32_t> Order;
            VariableArray<Range> Chunks;
            TBounds<double> Bounds;
            double MaxChunkExtent = 0.0;
        };

        // 分割のたびに全頂点の印を消さず、調べている範囲だけに通し番号を付ける。
        bool FitsChunk(Span<const uint32_t> order, Span<const Triangle> triangles, Span<const Position> positions,
                       Span<size_t> marks, size_t stamp, double limit, double& maxExtent)
        {
            TBounds<double> bounds;
            uint32_t count = 0;
            for (uint32_t index : order)
            {
                for (uint32_t vertex : triangles[index].Vertices)
                {
                    if (marks[vertex] == stamp)
                    {
                        continue;
                    }
                    marks[vertex] = stamp;
                    if (++count > Math::TriangleMeshMaxVerticesPerChunk)
                    {
                        return false;
                    }
                    const auto& p = positions[vertex].Values;
                    bounds.Include(TPoint<double>{p[0], p[1], p[2]});
                }
            }
            const double extent = bounds.Extent(bounds.WidestAxis());
            if (extent > limit)
            {
                return false;
            }
            maxExtent = std::max(maxExtent, extent);
            return true;
        }

        double CoordinateStep(const TBounds<double>& bounds)
        {
            double magnitude = 0.0;
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                magnitude = std::max({magnitude, std::abs(bounds.Min.Values[axis]), std::abs(bounds.Max.Values[axis])});
            }
            // 格子への丸めと単精度への変換で絶対値が増える分を 1 刻み確保する。
            constexpr double ratio = Math::TriangleMeshMinStepRatio;
            return magnitude * ratio / (1.0 - ratio);
        }

        Status SplitChunks(Span<const Triangle> triangles, Span<const Position> positions,
                           const TriangleMeshBuildOptions& options, ChunkPlan& plan, float& requiredStep)
        {
            // 全ての三角形を先に調べ、1 枚でも入らないときは最大のものに必要な間隔を返す。
            VariableArray<TPoint<double>> centers(triangles.size());
            double largest = 0.0;
            for (size_t i = 0; i < triangles.size(); ++i)
            {
                TBounds<double> bounds;
                for (uint32_t vertex : triangles[i].Vertices)
                {
                    const auto& p = positions[vertex].Values;
                    bounds.Include(TPoint<double>{p[0], p[1], p[2]});
                    for (uint32_t axis = 0; axis < 3; ++axis)
                    {
                        centers[i].Values[axis] += p[axis]; // 重心の比較では 3 で割る必要がない。
                    }
                }
                plan.Bounds.Include(bounds);
                largest = std::max(largest, bounds.Extent(bounds.WidestAxis()));
            }
            // 間隔を単精度に切り上げても設定を超えない広がりで分割する。
            float maxStep = static_cast<float>(options.MaxQuantizationStep);
            if (maxStep > options.MaxQuantizationStep)
            {
                maxStep = std::nextafter(maxStep, 0.0f);
            }
            const double limit = MaxIntervals * static_cast<double>(maxStep);
            if (largest > limit)
            {
                requiredStep = RoundStepUp(std::max(largest / MaxIntervals, CoordinateStep(plan.Bounds)));
                return Status::TriangleTooLarge;
            }

            plan.Order.resize(triangles.size());
            std::iota(plan.Order.begin(), plan.Order.end(), 0u);
            VariableArray<size_t> marks(positions.size(), 0);
            size_t stamp = 0;
            VariableArray<Range> pending;
            pending.push_back({0, triangles.size()});
            while (!pending.empty())
            {
                const Range range = pending.back();
                pending.pop_back();
                Span<uint32_t> order(plan.Order.data() + range.First, range.Count);
                if (range.Count <= options.MaxTrianglesPerChunk &&
                    FitsChunk(order, triangles, positions, marks, ++stamp, limit, plan.MaxChunkExtent))
                {
                    plan.Chunks.push_back(range);
                    continue;
                }

                TBounds<double> bounds;
                for (uint32_t index : order)
                {
                    bounds.Include(centers[index]);
                }
                const uint32_t axis = bounds.WidestAxis();
                const size_t half = range.Count / 2;
                std::nth_element(order.begin(), order.begin() + half, order.end(), [&](uint32_t a, uint32_t b)
                {
                    const double x = centers[a].Values[axis];
                    const double y = centers[b].Values[axis];
                    return x == y ? a < b : x < y;
                });
                pending.push_back({range.First + half, range.Count - half});
                pending.push_back({range.First, half});
            }
            return Status::Success;
        }

        VariableArray<GridPoint> Quantize(Span<const Position> positions, Span<Triangle> triangles,
                                          const TPoint<double>& origin, double step)
        {
            // 同じ原点から測る。絶対値が最大の座標でも格子番号は 2 / TriangleMeshMinStepRatio 以下。
            VariableArray<TIndexedPoint<uint32_t>> points;
            points.reserve(positions.size());
            for (size_t i = 0; i < positions.size(); ++i)
            {
                GridPoint point;
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    const double distance = positions[i].Values[axis] - origin.Values[axis];
                    point.Values[axis] = static_cast<uint32_t>(distance / step + 0.5);
                }
                points.push_back({point, static_cast<uint32_t>(i)});
            }
            VariableArray<uint32_t> remap(positions.size());
            auto grid = Weld(points, remap);
            for (auto& triangle : triangles)
            {
                for (uint32_t& vertex : triangle.Vertices)
                {
                    vertex = remap[vertex];
                }
            }
            return grid;
        }

        bool IsDegenerate(const Triangle& triangle, Span<const GridPoint> grid)
        {
            const auto& a = grid[triangle.Vertices[0]].Values;
            const auto& b = grid[triangle.Vertices[1]].Values;
            const auto& c = grid[triangle.Vertices[2]].Values;
            int64_t ab[3];
            int64_t ac[3];
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                ab[axis] = static_cast<int64_t>(b[axis]) - a[axis];
                ac[axis] = static_cast<int64_t>(c[axis]) - a[axis];
            }
            return ab[1] * ac[2] == ab[2] * ac[1] && ab[2] * ac[0] == ab[0] * ac[2] && ab[0] * ac[1] == ab[1] * ac[0];
        }

        void RemoveTriangles(Span<Triangle> triangles, Span<const GridPoint> grid, const TriangleMesh& mesh,
                             TriangleMeshBuildReport& report)
        {
            struct OrientedFace
            {
                uint32_t A, B, C;
                uint32_t Input;

                auto operator<=>(const OrientedFace&) const = default;
            };

            const auto decode = [&](uint32_t vertex)
            {
                const auto& p = grid[vertex].Values;
                return mesh.DecodeGridPosition(p[0], p[1], p[2]);
            };
            VariableArray<OrientedFace> faces;
            faces.reserve(triangles.size());
            for (size_t i = 0; i < triangles.size(); ++i)
            {
                auto& vertices = triangles[i].Vertices;
                if (IsDegenerate(triangles[i], grid) ||
                    Math::IsDecodedTriangleDegenerate(decode(vertices[0]), decode(vertices[1]), decode(vertices[2])))
                {
                    vertices[0] = InvalidIndex;
                    ++report.DegenerateTriangleCount;
                    continue;
                }
                // 先頭を最小の番号にそろえる。残り 2 点は回る向きが分かるように順序を保つ。
                const size_t first = std::min_element(vertices, vertices + 3) - vertices;
                faces.push_back({vertices[first], vertices[(first + 1) % 3], vertices[(first + 2) % 3], static_cast<uint32_t>(i)});
            }
            std::sort(faces.begin(), faces.end());
            for (size_t i = 1; i < faces.size(); ++i)
            {
                const auto& prev = faces[i - 1];
                const auto& face = faces[i];
                if (prev.A == face.A && prev.B == face.B && prev.C == face.C)
                {
                    triangles[face.Input].Vertices[0] = InvalidIndex;
                    ++report.DuplicateTriangleCount;
                }
            }
            report.TriangleCount = faces.size() - report.DuplicateTriangleCount;
        }

        using GridBounds = TBounds<uint32_t>;

        struct Primitive
        {
            GridBounds Bounds;
            GridPoint Center = {}; // 格子上の重心の 3 倍。
            uint32_t Input;
        };

        struct Bin
        {
            GridBounds Bounds;
            uint32_t Count = 0;

            void Add(const GridBounds& bounds, uint32_t count)
            {
                if (count != 0)
                {
                    Bounds.Include(bounds);
                    Count += count;
                }
            }

            uint64_t Cost() const
            {
                // 表面積の共通の係数 2 は省く。平面の箱も面積を持つ。
                const uint64_t x = Bounds.Extent(0);
                const uint64_t y = Bounds.Extent(1);
                const uint64_t z = Bounds.Extent(2);
                return (x * y + y * z + z * x) * Count;
            }
        };

        uint32_t BinIndex(const GridPoint& center, const GridBounds& centers, uint32_t axis)
        {
            const uint32_t offset = center.Values[axis] - centers.Min.Values[axis];
            return std::min(BinCount - 1, offset * BinCount / centers.Extent(axis));
        }

        // 各軸の 15 か所の切れ目を調べる。費用が同じなら軸は X、Y、Z の順、切れ目は小さい順に選ぶ。
        size_t SplitByArea(Span<Primitive> items, const GridBounds& centers)
        {
            uint64_t bestCost = UINT64_MAX;
            uint32_t bestAxis = 0;
            uint32_t bestCut = 0;
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                if (centers.Extent(axis) == 0)
                {
                    continue;
                }
                Bin bins[BinCount];
                for (const auto& item : items)
                {
                    bins[BinIndex(item.Center, centers, axis)].Add(item.Bounds, 1);
                }
                Bin right[BinCount];
                for (uint32_t i = BinCount - 1; i > 0; --i)
                {
                    right[i] = bins[i];
                    if (i + 1 < BinCount)
                    {
                        right[i].Add(right[i + 1].Bounds, right[i + 1].Count);
                    }
                }
                Bin left;
                for (uint32_t i = 1; i < BinCount; ++i)
                {
                    left.Add(bins[i - 1].Bounds, bins[i - 1].Count);
                    if (left.Count == 0 || right[i].Count == 0)
                    {
                        continue;
                    }
                    const uint64_t cost = left.Cost() + right[i].Cost();
                    if (cost < bestCost)
                    {
                        bestCost = cost;
                        bestAxis = axis;
                        bestCut = i;
                    }
                }
            }
            if (bestCut == 0)
            {
                return 0;
            }
            const auto middle = std::partition(items.begin(), items.end(), [&](const Primitive& item)
            {
                return BinIndex(item.Center, centers, bestAxis) < bestCut;
            });
            return middle - items.begin();
        }

        size_t SplitNode(Span<Primitive> items, uint32_t depth)
        {
            GridBounds centers;
            for (const auto& item : items)
            {
                centers.Include(item.Center);
            }
            if (depth < MedianDepth)
            {
                const size_t split = SplitByArea(items, centers);
                if (split != 0)
                {
                    return split;
                }
            }

            // 深さ 40 からは最大 65536 枚を毎回半分にするので、深さ 56 までに必ず葉になる。
            const uint32_t axis = centers.WidestAxis();
            const size_t half = items.size() / 2;
            std::nth_element(items.begin(), items.begin() + half, items.end(), [axis](const Primitive& a, const Primitive& b)
            {
                const uint32_t x = a.Center.Values[axis];
                const uint32_t y = b.Center.Values[axis];
                return x == y ? a.Input < b.Input : x < y;
            });
            return half;
        }

        void BuildTree(Span<Primitive> items, uint32_t leafLimit, TriangleMesh& mesh, TriangleMeshChunk& chunk,
                       uint32_t& maxDepth)
        {
            struct PendingNode
            {
                Range Faces;
                uint32_t Depth;
                uint32_t ParentIfRight;
            };

            PendingNode stack[Math::TriangleMeshMaxTreeDepth];
            size_t pending = 0;
            stack[pending++] = {{0, items.size()}, 1, InvalidIndex};
            while (pending != 0)
            {
                const auto current = stack[--pending];
                const auto range = current.Faces;
                const auto group = items.subspan(range.First, range.Count);
                maxDepth = std::max(maxDepth, current.Depth);
                GridBounds bounds;
                for (const auto& item : group)
                {
                    bounds.Include(item.Bounds);
                }
                const auto local = static_cast<uint32_t>(mesh.Nodes.size() - chunk.NodeFirst);
                if (local == 0)
                {
                    // 根は除外後の全頂点を含む。丸めで広がりが 1 増えても 65534 + 1 に収まる。
                    std::copy_n(bounds.Min.Values, 3, chunk.GridMin);
                }
                if (current.ParentIfRight != InvalidIndex)
                {
                    // 左の部分木を書き終えた時点で、親に右の子の番号を記録する。
                    mesh.Nodes[static_cast<size_t>(chunk.NodeFirst) + current.ParentIfRight].Data = local;
                }
                TriangleMeshNode node;
                if (range.Count <= leafLimit)
                {
                    // 分割中の並び順は使わず、葉の中の順序を入力番号で確定する。
                    std::sort(group.begin(), group.end(), [](const Primitive& a, const Primitive& b)
                    {
                        return a.Input < b.Input;
                    });
                    node = TriangleMeshNode::MakeLeaf(static_cast<uint16_t>(range.First), static_cast<uint32_t>(range.Count));
                }
                else
                {
                    const size_t half = SplitNode(group, current.Depth);
                    node = TriangleMeshNode::MakeBranch(0);
                    stack[pending++] = {{range.First + half, range.Count - half}, current.Depth + 1, local};
                    stack[pending++] = {{range.First, half}, current.Depth + 1, InvalidIndex};
                }
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    node.Min[axis] = static_cast<uint16_t>(bounds.Min.Values[axis] - chunk.GridMin[axis]);
                    node.Max[axis] = static_cast<uint16_t>(bounds.Max.Values[axis] - chunk.GridMin[axis]);
                }
                mesh.Nodes.push_back(node);
            }
            chunk.NodeCount = static_cast<uint32_t>(mesh.Nodes.size() - chunk.NodeFirst);
        }

        struct Edge
        {
            uint32_t Low;
            uint32_t High;
            uint32_t TriangleIndex;
            uint8_t Side;
            bool bForward;

            auto operator<=>(const Edge&) const = default;
        };

        void ConnectEdges(VariableArray<Edge>& edges, TriangleMesh& mesh, TriangleMeshBuildReport& report)
        {
            std::sort(edges.begin(), edges.end());
            for (size_t first = 0; first < edges.size();)
            {
                const auto& a = edges[first];
                size_t end = first + 1;
                while (end < edges.size() && edges[end].Low == a.Low && edges[end].High == a.High)
                {
                    ++end;
                }
                if (end - first == 1)
                {
                    ++report.BoundaryEdgeCount;
                }
                else if (end - first == 2 && a.bForward != edges[first + 1].bForward)
                {
                    const auto& b = edges[first + 1];
                    mesh.Triangles[a.TriangleIndex].Neighbors[a.Side] = b.TriangleIndex;
                    mesh.Triangles[b.TriangleIndex].Neighbors[b.Side] = a.TriangleIndex;
                }
                else
                {
                    ++report.AmbiguousEdgeCount;
                }
                first = end;
            }
        }

        void WriteTriangles(Span<const Primitive> items, Span<const Triangle> triangles, Span<const uint16_t> surfaces,
                            Span<const GridPoint> grid, Span<size_t> vertexNumbers, VariableArray<Edge>& edges,
                            TriangleMesh& mesh, TriangleMeshChunk& chunk)
        {
            for (const auto& item : items)
            {
                const auto& vertices = triangles[item.Input].Vertices;
                const auto index = static_cast<uint32_t>(mesh.Triangles.size());
                auto& output = mesh.Triangles.emplace_back();
                if (!surfaces.empty())
                {
                    output.Surface = surfaces[item.Input];
                }
                for (uint8_t side = 0; side < 3; ++side)
                {
                    const uint32_t a = vertices[side];
                    const uint32_t b = vertices[(side + 1) % 3];
                    edges.push_back({std::min(a, b), std::max(a, b), index, side, a < b});

                    // 同じ格子点でも、前の塊の頂点番号は使い回さない。
                    auto& number = vertexNumbers[a];
                    if (number == SIZE_MAX || number < chunk.VertexFirst)
                    {
                        number = mesh.Vertices.size();
                        const auto& p = grid[a].Values;
                        mesh.Vertices.push_back({static_cast<uint16_t>(p[0] - chunk.GridMin[0]),
                                                 static_cast<uint16_t>(p[1] - chunk.GridMin[1]),
                                                 static_cast<uint16_t>(p[2] - chunk.GridMin[2])});
                    }
                    output.Vertices[side] = static_cast<uint16_t>(number - chunk.VertexFirst);
                }
            }
            chunk.VertexCount = static_cast<uint32_t>(mesh.Vertices.size() - chunk.VertexFirst);
        }

        bool BuildChunks(const ChunkPlan& plan, Span<const Triangle> triangles, Span<const GridPoint> grid,
                         Span<const uint16_t> surfaces, uint32_t leafLimit, TriangleMesh& mesh, TriangleMeshBuildReport& report)
        {
            VariableArray<Primitive> items;
            VariableArray<size_t> vertexNumbers(grid.size(), SIZE_MAX);
            VariableArray<Edge> edges;
            edges.reserve(3 * report.TriangleCount);
            mesh.Triangles.reserve(report.TriangleCount);
            mesh.Vertices.reserve(std::min(grid.size(), 3 * report.TriangleCount));
            mesh.Chunks.reserve(std::min(plan.Chunks.size(), report.TriangleCount));
            for (const auto& range : plan.Chunks)
            {
                items.clear();
                for (size_t i = range.First; i < range.First + range.Count; ++i)
                {
                    const uint32_t input = plan.Order[i];
                    const auto& vertices = triangles[input].Vertices;
                    if (vertices[0] == InvalidIndex)
                    {
                        continue;
                    }
                    auto& item = items.emplace_back();
                    item.Input = input;
                    for (uint32_t vertex : vertices)
                    {
                        item.Bounds.Include(grid[vertex]);
                        for (uint32_t axis = 0; axis < 3; ++axis)
                        {
                            item.Center.Values[axis] += grid[vertex].Values[axis];
                        }
                    }
                }
                if (items.empty())
                {
                    continue;
                }
                auto& chunk = mesh.Chunks.emplace_back();
                chunk.NodeFirst = static_cast<uint32_t>(mesh.Nodes.size());
                chunk.VertexFirst = static_cast<uint32_t>(mesh.Vertices.size());
                chunk.TriangleFirst = static_cast<uint32_t>(mesh.Triangles.size());
                chunk.TriangleCount = static_cast<uint32_t>(items.size());
                BuildTree(items, leafLimit, mesh, chunk, report.MaxTreeDepth);
                WriteTriangles(items, triangles, surfaces, grid, vertexNumbers, edges, mesh, chunk);
                if (mesh.Nodes.size() > UINT32_MAX || mesh.Vertices.size() > UINT32_MAX)
                {
                    return false;
                }
            }
            ConnectEdges(edges, mesh, report);
            report.VertexCount = mesh.Vertices.size();
            report.ChunkCount = mesh.Chunks.size();
            report.NodeCount = mesh.Nodes.size();
            return true;
        }
    }

    TriangleMeshBuildResult BuildTriangleMesh(const TriangleMeshBuildInput& input, const TriangleMeshBuildOptions& options)
    {
        TriangleMeshBuildResult result;
        auto& report = result.Report;
        report.InputTriangleCount = input.Indices.size() / 3;
        if (!ValidOptions(options))
        {
            result.Status = Status::InvalidOptions;
            return result;
        }
        if (!ValidInput(input))
        {
            result.Status = Status::InvalidInput;
            return result;
        }
        if (input.Indices.empty())
        {
            result.Status = Status::NoTriangles;
            return result;
        }

        TriangleMesh mesh;
        ChunkPlan plan;
        VariableArray<Triangle> triangles(report.InputTriangleCount);
        VariableArray<GridPoint> grid;
        {
            const auto positions = ReadTriangles(input, triangles);
            result.Status = SplitChunks(triangles, positions, options, plan, result.RequiredStep);
            if (result.Status != Status::Success)
            {
                return result;
            }
            const float step = RoundStepUp(std::max(plan.MaxChunkExtent / MaxIntervals, CoordinateStep(plan.Bounds)));
            if (step > options.MaxQuantizationStep)
            {
                result.Status = Status::CoordinatesTooFar;
                result.RequiredStep = step;
                return result;
            }
            if (step == 0.0f)
            {
                report.DegenerateTriangleCount = report.InputTriangleCount;
                result.Status = Status::NoTriangles;
                return result;
            }
            const auto& origin = plan.Bounds.Min;
            mesh.Origin = Math::Vector3(static_cast<float>(origin.Values[0]), static_cast<float>(origin.Values[1]),
                                        static_cast<float>(origin.Values[2]));
            mesh.Step = step;
            report.Step = step;
            grid = Quantize(positions, triangles, origin, step);
        }
        RemoveTriangles(triangles, grid, mesh, report);
        if (report.TriangleCount == 0)
        {
            result.Status = Status::NoTriangles;
            return result;
        }

        mesh.SurfaceNames.assign(input.SurfaceNames.begin(), input.SurfaceNames.end());
        if (!BuildChunks(plan, triangles, grid, input.SurfaceIndices, options.MaxLeafTriangles, mesh, report))
        {
            result.Status = Status::InvalidInput;
            return result;
        }
        const auto validation = Math::ValidateTriangleMesh(mesh);
        if (validation != Math::TriangleMeshStatus::Success)
        {
            result.Status = Status::ValidationFailed;
            result.ValidationStatusName = Math::GetTriangleMeshStatusName(validation);
            return result;
        }
        result.Mesh = std::move(mesh);
        result.Status = Status::Success;
        return result;
    }
}
