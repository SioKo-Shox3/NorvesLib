#include "MeshProcessing.h"

#include "CookMeshOptimizer.h"
#include "GeometryInspection.h"
#include "MeshSurfaceDeviation.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    bool IsRepairableNormal(const float (&normal)[3]) noexcept
    {
        double squaredLength = 0;
        for (double value : normal)
        {
            if (!std::isfinite(value))
            {
                return true;
            }
            squaredLength += value * value;
        }
        return squaredLength < MeshRepairMinimumNormalLength * MeshRepairMinimumNormalLength;
    }

    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;

        MeshRepairInput WithDefaultGroup(MeshRepairInput mesh, MeshRepairGroup& whole)
        {
            if (mesh.Groups.empty())
            {
                whole = {0, static_cast<uint32_t>(mesh.Vertices.size()), 0, static_cast<uint32_t>(mesh.Indices.size())};
                mesh.Groups = {&whole, 1};
            }
            return mesh;
        }

        bool ValidateBuffers(const MeshRepairInput& input, const char* emptyMessage, AnsiString& error)
        {
            if (!input.Vertices.data() || input.Vertices.empty() || !input.Indices.data() || input.Indices.empty())
            {
                error = emptyMessage;
                return false;
            }
            if (input.Vertices.size() > UINT32_MAX || input.Indices.size() > UINT32_MAX)
            {
                error = "頂点数または索引数が 32 ビットで表せる上限を超えています。";
                return false;
            }
            if (input.Indices.size() % 3 != 0)
            {
                error = "メッシュの索引数が 3 の倍数ではありません。";
                return false;
            }
            if (input.ExtraAttributes.size() != input.Vertices.size() * input.ExtraAttributeStride ||
                (!input.ExtraAttributes.empty() && !input.ExtraAttributes.data()))
            {
                error = "追加属性の数が頂点数と頂点ごとの属性数の積に一致しません。";
                return false;
            }
            return true;
        }

        bool ValidateGeometry(const MeshRepairInput& input, bool bRequireFiniteNormals, AnsiString& error);

        bool Validate(const MeshRepairInput& input, const MeshRepairOptions& options, AnsiString& error)
        {
            if (!ValidateBuffers(input, "修復するメッシュに頂点または索引がありません。", error))
            {
                return false;
            }
            const double ratio = options.MaxComponentAreaRatio;
            if (!std::isfinite(ratio) || ratio < 0 || ratio >= 1 ||
                (options.bDropSmallComponents && (options.MaxComponentTriangles == 0 || ratio == 0)))
            {
                error = "小さな成分を除くには、三角形数の上限を 1 以上、面積比の上限を 0 より大きく 1 未満にしてください。";
                return false;
            }
            return ValidateGeometry(input, false, error);
        }

        bool Validate(const MeshRepairInput& input, const MeshSimplifyOptions& options, AnsiString& error)
        {
            if (!ValidateBuffers(input, "簡略化するメッシュに頂点または索引がありません。", error))
            {
                return false;
            }
            const double ratio = options.TargetRatio;
            const bool byCount = options.TargetTriangles != 0;
            const bool byRatio = ratio != 0;
            if (byCount == byRatio || !std::isfinite(ratio) || ratio < 0 || ratio > 1)
            {
                error = "目標の三角形数は 1 以上、割合は 0 より大きく 1 以下で、どちらか一方だけを指定してください。";
                return false;
            }
            if (!std::isfinite(options.MaxError) || options.MaxError <= 0)
            {
                error = "簡略化の誤差の上限には 0 より大きい有限の値を指定してください。";
                return false;
            }
            if (!std::isfinite(options.NormalWeight) || options.NormalWeight < 0 ||
                !std::isfinite(options.TexCoordWeight) || options.TexCoordWeight < 0)
            {
                error = "法線と UV の重みには 0 以上の有限の値を指定してください。";
                return false;
            }
            return ValidateGeometry(input, true, error);
        }

        bool ValidateGeometry(const MeshRepairInput& input, bool bRequireFiniteNormals, AnsiString& error)
        {
            if (!input.Groups.empty() && !input.Groups.data())
            {
                error = "頂点と索引の範囲を読み取れません。";
                return false;
            }
            size_t vertexEnd = 0, indexEnd = 0;
            for (const auto& group : input.Groups)
            {
                if (group.VertexStart != vertexEnd || group.IndexStart != indexEnd || group.IndexCount % 3 != 0 ||
                    group.VertexCount > input.Vertices.size() - vertexEnd || group.IndexCount > input.Indices.size() - indexEnd)
                {
                    error = "頂点と索引の範囲を先頭から重なりやすき間なく並べ、各範囲の索引数を 3 の倍数にしてください。";
                    return false;
                }
                vertexEnd += group.VertexCount;
                indexEnd += group.IndexCount;
                for (size_t i = group.IndexStart; i < indexEnd; ++i)
                {
                    if (input.Indices[i] < group.VertexStart || input.Indices[i] >= vertexEnd)
                    {
                        error = "索引が同じ範囲内の頂点を指していません。";
                        return false;
                    }
                }
            }
            if (vertexEnd != input.Vertices.size() || indexEnd != input.Indices.size())
            {
                error = "指定した範囲に含まれない頂点または索引があります。";
                return false;
            }
            for (const auto& vertex : input.Vertices)
            {
                if (!std::isfinite(vertex.Position[0]) || !std::isfinite(vertex.Position[1]) ||
                    !std::isfinite(vertex.Position[2]))
                {
                    error = "頂点の位置に有限でない値があります。";
                    return false;
                }
                if (bRequireFiniteNormals && (!std::isfinite(vertex.Normal[0]) || !std::isfinite(vertex.Normal[1]) ||
                                              !std::isfinite(vertex.Normal[2])))
                {
                    error = "頂点の法線に有限でない値があります。";
                    return false;
                }
                if (!std::isfinite(vertex.TexCoord[0]) || !std::isfinite(vertex.TexCoord[1]))
                {
                    error = "メッシュの UV に有限でない値があります。";
                    return false;
                }
            }
            return true;
        }

        bool Inspect(Span<const MeshRepairVertex> vertices, Span<const uint32_t> indices,
                     MeshRepairTopology& topology, VariableArray<uint32_t>& positions, uint32_t& positionCount)
        {
            // 検査には位置だけを渡し、修復前の法線にかかわらず同じ基準で数える。
            VariableArray<InspectionVertex> geometry(vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                std::copy_n(vertices[i].Position, 3, geometry[i].Position);
            }
            VariableArray<uint32_t> order(vertices.size()), parents(vertices.size());
            positions.resize(vertices.size());
            VariableArray<GeometryClosureEdge> edges(indices.size());
            GeometryInspection shape;
            GeometryClosureInspection closure;
            if (!InspectGeometryClosure(geometry, indices, order, positions, parents, edges, {}, closure) ||
                !InspectGeometry(geometry, indices, order, positions, parents, shape))
            {
                return false;
            }
            topology = {shape.TriangleCount, shape.VertexCount, shape.ConnectedComponentCount,
                        closure.BoundaryEdges, closure.NonManifoldEdges};
            positionCount = shape.WeldedVertexCount;
            return true;
        }

        uint32_t FloatBits(float value)
        {
            const uint32_t bits = std::bit_cast<uint32_t>(value);
            return bits == 0x80000000u ? 0u : bits;
        }

        int CompareBits(const float* a, const float* b, size_t count)
        {
            for (size_t i = 0; i < count; ++i)
            {
                const uint32_t x = FloatBits(a[i]), y = FloatBits(b[i]);
                if (x != y)
                {
                    return x < y ? -1 : 1;
                }
            }
            return 0;
        }

        // 属性の番号には、同じ範囲で全属性が一致する最初の入力頂点の番号を使う。
        void AssignAttributes(const MeshRepairInput& input, Span<const uint32_t> positions,
                              Span<uint32_t> attributes)
        {
            const auto compare = [&](uint32_t a, uint32_t b)
            {
                if (positions[a] != positions[b])
                {
                    return positions[a] < positions[b] ? -1 : 1;
                }
                const auto& x = input.Vertices[a];
                const auto& y = input.Vertices[b];
                const int normal = CompareBits(x.Normal, y.Normal, 3);
                if (normal != 0)
                {
                    return normal;
                }
                const int uv = CompareBits(x.TexCoord, y.TexCoord, 2);
                const size_t stride = input.ExtraAttributeStride;
                if (uv != 0 || stride == 0)
                {
                    return uv;
                }
                return CompareBits(input.ExtraAttributes.data() + a * stride,
                                   input.ExtraAttributes.data() + b * stride, stride);
            };

            VariableArray<uint32_t> order(input.Vertices.size());
            for (uint32_t i = 0; i < order.size(); ++i)
            {
                order[i] = i;
            }
            for (const auto& group : input.Groups)
            {
                auto* first = order.data() + group.VertexStart;
                std::sort(first, first + group.VertexCount, [&](uint32_t a, uint32_t b)
                {
                    const int comparison = compare(a, b);
                    return comparison != 0 ? comparison < 0 : a < b;
                });
                for (uint32_t i = 0; i < group.VertexCount; ++i)
                {
                    const uint32_t v = first[i];
                    attributes[v] = i && compare(first[i - 1], v) == 0 ? attributes[first[i - 1]] : v;
                }
            }
        }

        struct AreaVector
        {
            double X = 0, Y = 0, Z = 0;

            double Length() const
            {
                return std::sqrt(X * X + Y * Y + Z * Z);
            }
        };

        // 時計回りを表とし、外積の半分を面積で重み付けした法線として使う。
        AreaVector FaceNormal(const MeshRepairInput& input, uint32_t triangle)
        {
            const auto* corners = input.Indices.data() + triangle * 3;
            const auto& p0 = input.Vertices[corners[0]].Position;
            const auto& p1 = input.Vertices[corners[1]].Position;
            const auto& p2 = input.Vertices[corners[2]].Position;
            double a[3], b[3];
            for (size_t i = 0; i < 3; ++i)
            {
                a[i] = static_cast<double>(p2[i]) - p0[i];
                b[i] = static_cast<double>(p1[i]) - p0[i];
            }
            return {0.5 * (a[1] * b[2] - a[2] * b[1]),
                    0.5 * (a[2] * b[0] - a[0] * b[2]),
                    0.5 * (a[0] * b[1] - a[1] * b[0])};
        }

        struct TriangleKey
        {
            uint32_t A, B, C, Triangle;

            bool SameCorners(const TriangleKey& other) const
            {
                return A == other.A && B == other.B && C == other.C;
            }
        };

        void RemoveDegenerate(const MeshRepairInput& input, Span<const uint32_t> positions,
                              Span<const uint32_t> attributes, Span<uint8_t> removed, MeshRepairReport& report)
        {
            VariableArray<TriangleKey> keys;
            keys.reserve(removed.size());
            for (uint32_t t = 0; t < removed.size(); ++t)
            {
                const auto* v = input.Indices.data() + t * 3;
                const uint32_t a = positions[v[0]], b = positions[v[1]], c = positions[v[2]];
                if (a == b || b == c || c == a || FaceNormal(input, t).Length() == 0)
                {
                    removed[t] = 1;
                    ++report.RemovedDegenerateTriangleCount;
                    continue;
                }
                // 最小の属性番号から巡回する。向きは保ち、範囲をまたいで属性番号が一致することはない。
                const uint32_t ids[] = {attributes[v[0]], attributes[v[1]], attributes[v[2]]};
                const size_t start = static_cast<size_t>(std::min_element(ids, ids + 3) - ids);
                keys.push_back({ids[start], ids[(start + 1) % 3], ids[(start + 2) % 3], t});
            }
            std::sort(keys.begin(), keys.end(), [](const TriangleKey& a, const TriangleKey& b)
            {
                if (a.A != b.A)
                {
                    return a.A < b.A;
                }
                if (a.B != b.B)
                {
                    return a.B < b.B;
                }
                return a.C != b.C ? a.C < b.C : a.Triangle < b.Triangle;
            });
            for (size_t i = 1; i < keys.size(); ++i)
            {
                if (keys[i].SameCorners(keys[i - 1]))
                {
                    removed[keys[i].Triangle] = 1;
                    ++report.RemovedDuplicateTriangleCount;
                    report.RemovedTriangleArea += FaceNormal(input, keys[i].Triangle).Length();
                }
            }
        }

        struct Component
        {
            uint32_t Parent = 0, Count = 1;
            double Area = 0;
        };

        uint32_t FindRoot(Span<Component> components, uint32_t t)
        {
            while (components[t].Parent != t)
            {
                components[t].Parent = components[components[t].Parent].Parent;
                t = components[t].Parent;
            }
            return t;
        }

        void DropSmallComponents(const MeshRepairInput& input, const MeshRepairOptions& options,
                                 Span<const uint32_t> positions, uint32_t positionCount,
                                 Span<uint8_t> removed, MeshRepairReport& report)
        {
            // 各位置に最初に接した三角形と結び、共有する三角形の全組を列挙せずに済ませる。
            VariableArray<uint32_t> first(positionCount, UINT32_MAX);
            VariableArray<Component> components(removed.size());
            for (uint32_t t = 0; t < removed.size(); ++t)
            {
                if (removed[t])
                {
                    continue;
                }
                components[t].Parent = t;
                for (size_t i = 0; i < 3; ++i)
                {
                    auto& neighbor = first[positions[input.Indices[t * 3 + i]]];
                    if (neighbor == UINT32_MAX)
                    {
                        neighbor = t;
                        continue;
                    }
                    uint32_t a = FindRoot(components, t), b = FindRoot(components, neighbor);
                    if (a != b)
                    {
                        if (components[a].Count < components[b].Count)
                        {
                            std::swap(a, b);
                        }
                        components[b].Parent = a;
                        components[a].Count += components[b].Count;
                    }
                }
            }

            double totalArea = 0;
            for (uint32_t t = 0; t < removed.size(); ++t)
            {
                if (!removed[t])
                {
                    const double area = FaceNormal(input, t).Length();
                    const uint32_t root = FindRoot(components, t);
                    components[t].Parent = root;
                    components[root].Area += area;
                    totalArea += area;
                }
            }
            for (uint32_t t = 0; t < removed.size(); ++t)
            {
                if (removed[t])
                {
                    continue;
                }
                const uint32_t root = components[t].Parent;
                const auto& component = components[root];
                const double areaRatio = totalArea > 0.0 ? component.Area / totalArea : 0.0;
                if (component.Count <= options.MaxComponentTriangles && areaRatio <= options.MaxComponentAreaRatio)
                {
                    removed[t] = 1;
                    if (t == root)
                    {
                        ++report.RemovedComponentCount;
                        report.RemovedComponentTriangleCount += component.Count;
                        report.RemovedComponentArea += component.Area;
                    }
                }
            }
        }

        void Compact(const MeshRepairInput& input, Span<const uint32_t> attributes, Span<const uint8_t> removed,
                     MeshRepairResult& result)
        {
            VariableArray<uint32_t> remap(input.Vertices.size(), UINT32_MAX);
            result.Groups.reserve(input.Groups.size());
            const size_t indexCount = static_cast<size_t>(std::count(removed.begin(), removed.end(), uint8_t{0})) * 3;
            result.Indices.reserve(indexCount);
            const size_t capacity = std::min(input.Vertices.size(), indexCount);
            result.Vertices.reserve(capacity);
            result.VertexSources.reserve(capacity);
            for (const auto& group : input.Groups)
            {
                MeshRepairGroup output;
                output.IndexStart = static_cast<uint32_t>(result.Indices.size());
                output.VertexStart = static_cast<uint32_t>(result.Vertices.size());
                // 索引を入力順に残し、使う頂点に印を付けてから入力の頂点番号順に詰める。
                for (uint32_t i = group.IndexStart; i < group.IndexStart + group.IndexCount; i += 3)
                {
                    if (removed[i / 3])
                    {
                        continue;
                    }
                    for (size_t corner = 0; corner < 3; ++corner)
                    {
                        const uint32_t v = input.Indices[i + corner];
                        const uint32_t source = attributes.empty() ? v : attributes[v];
                        remap[source] = 0;
                        result.Indices.push_back(source);
                    }
                }
                for (uint32_t v = group.VertexStart; v < group.VertexStart + group.VertexCount; ++v)
                {
                    if (remap[v] != UINT32_MAX)
                    {
                        remap[v] = static_cast<uint32_t>(result.Vertices.size());
                        result.Vertices.push_back(input.Vertices[v]);
                        result.VertexSources.push_back(v);
                    }
                }
                output.IndexCount = static_cast<uint32_t>(result.Indices.size()) - output.IndexStart;
                output.VertexCount = static_cast<uint32_t>(result.Vertices.size()) - output.VertexStart;
                result.Groups.push_back(output);
            }
            for (auto& index : result.Indices)
            {
                index = remap[index];
            }
        }

        struct NormalSum
        {
            AreaVector Sum;
            double TotalArea = 0, LargestArea = 0;
            uint32_t LargestTriangle = 0;
        };

        void RebuildNormals(const MeshRepairInput& input, Span<const uint32_t> positions, uint32_t positionCount,
                            Span<const uint8_t> removed, MeshRepairResult& result)
        {
            // 同じ位置の継ぎ目には、範囲や属性にかかわらず一つの合計を使う。
            VariableArray<uint32_t> slots(positionCount, UINT32_MAX);
            uint32_t count = 0;
            for (size_t i = 0; i < result.Vertices.size(); ++i)
            {
                if (IsRepairableNormal(result.Vertices[i].Normal))
                {
                    auto& slot = slots[positions[result.VertexSources[i]]];
                    if (slot == UINT32_MAX)
                    {
                        slot = count++;
                    }
                }
            }
            if (count == 0)
            {
                return;
            }
            VariableArray<NormalSum> sums(count);
            for (uint32_t t = 0; t < removed.size(); ++t)
            {
                if (removed[t])
                {
                    continue;
                }
                const AreaVector face = FaceNormal(input, t);
                const double area = face.Length();
                for (size_t corner = 0; corner < 3; ++corner)
                {
                    const uint32_t slot = slots[positions[input.Indices[t * 3 + corner]]];
                    if (slot == UINT32_MAX)
                    {
                        continue;
                    }
                    auto& sum = sums[slot];
                    sum.Sum.X += face.X;
                    sum.Sum.Y += face.Y;
                    sum.Sum.Z += face.Z;
                    sum.TotalArea += area;
                    if (area > sum.LargestArea)
                    {
                        sum.LargestArea = area;
                        sum.LargestTriangle = t;
                    }
                }
            }
            for (size_t i = 0; i < result.Vertices.size(); ++i)
            {
                auto& normal = result.Vertices[i].Normal;
                if (!IsRepairableNormal(normal))
                {
                    continue;
                }
                ++result.Report.RebuiltNormalCount;
                const auto& sum = sums[slots[positions[result.VertexSources[i]]]];
                AreaVector direction = sum.Sum;
                double length = direction.Length();
                if (sum.LargestArea == 0)
                {
                    ++result.Report.UnresolvedNormalCount;
                    direction = {0, 1, 0};
                    length = 1;
                }
                else if (length <= sum.TotalArea * 1e-12)
                {
                    // 打ち消し合ったときは、最大面積のうち最初の面の向きを使う。
                    direction = FaceNormal(input, sum.LargestTriangle);
                    length = sum.LargestArea;
                }
                normal[0] = static_cast<float>(direction.X / length);
                normal[1] = static_cast<float>(direction.Y / length);
                normal[2] = static_cast<float>(direction.Z / length);
            }
        }

        // 複数の範囲が共有する位置の全頂点に印を付け、材質の境を越える統合を防ぐ。
        VariableArray<uint8_t> ProtectGroupSeams(const MeshRepairResult& mesh, Span<const uint32_t> positions,
                                                 uint32_t positionCount)
        {
            VariableArray<uint32_t> first(positionCount, UINT32_MAX);
            VariableArray<uint8_t> shared(positionCount, 0);
            for (const auto& group : mesh.Groups)
            {
                for (uint32_t v = group.VertexStart; v < group.VertexStart + group.VertexCount; ++v)
                {
                    const auto p = positions[mesh.VertexSources[v]];
                    if (first[p] == UINT32_MAX)
                    {
                        first[p] = v;
                    }
                    else if (first[p] < group.VertexStart)
                    {
                        shared[p] = 1;
                    }
                }
            }
            VariableArray<uint8_t> protect;
            protect.reserve(mesh.Vertices.size());
            for (uint32_t source : mesh.VertexSources)
            {
                protect.push_back(shared[positions[source]]);
            }
            return protect;
        }

        double BoundingBoxDiagonal(Span<const MeshRepairVertex> vertices, bool (&bFlat)[3])
        {
            double squared = 0;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                float low = vertices[0].Position[axis], high = low;
                for (const auto& vertex : vertices)
                {
                    low = std::min(low, vertex.Position[axis]);
                    high = std::max(high, vertex.Position[axis]);
                }
                bFlat[axis] = low == high;
                const double length = static_cast<double>(high) - low;
                squared += length * length;
            }
            return std::sqrt(squared);
        }

        bool SimplifyGroups(const MeshRepairResult& mesh, Span<const uint32_t> positions, uint32_t positionCount,
                            double diagonal, const bool (&bFlat)[3], const MeshSimplifyOptions& options,
                            MeshSimplifyReport& report, CookSimplifyResult& simplified, AnsiString& error)
        {
            const uint32_t count = report.Input.TriangleCount;
            report.TargetTriangleCount = options.TargetTriangles != 0 ? options.TargetTriangles :
                std::max(1u, static_cast<uint32_t>(std::round(count * options.TargetRatio)));

            // 対角が 0.5 以上 1 未満になるように 2 の累乗で座標と誤差をそろえ、単精度での二乗に備える。
            int exponent = 0;
            const double mantissa = std::frexp(diagonal, &exponent);
            const size_t vertexCount = mesh.Vertices.size();
            VariableArray<float> xyz;
            xyz.reserve(vertexCount * 3);

            constexpr double maxFloat = std::numeric_limits<float>::max();
            CookSimplifyParams params;
            params.TargetErrorRelative = static_cast<float>(std::min(maxFloat, mantissa * options.MaxError));
            params.bErrorAbsolute = true;
            params.bClampAttributeError = true;
            params.bPermissive = options.bPermissive;
            const float normal = static_cast<float>(std::min(maxFloat, options.NormalWeight));
            const float uv = static_cast<float>(std::min(maxFloat, options.TexCoordWeight));
            params.AttributeWeights = {normal, normal, normal, uv, uv};
            params.AttributeCount = params.AttributeWeights.size();
            params.Attributes.reserve(vertexCount * params.AttributeCount);
            for (const auto& vertex : mesh.Vertices)
            {
                // 全頂点で座標が同じ軸は 0 にして、拡大時のオーバーフローを防ぐ。
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const double coordinate = vertex.Position[axis];
                    xyz.push_back(bFlat[axis] ? 0.0f : static_cast<float>(std::ldexp(coordinate, -exponent)));
                }
                params.Attributes.insert(params.Attributes.end(), vertex.Normal, vertex.Normal + 3);
                params.Attributes.insert(params.Attributes.end(), vertex.TexCoord, vertex.TexCoord + 2);
            }

            const auto& indices = mesh.Indices;
            if (options.bLockBoundary)
            {
                params.VertexLock = FindBoundaryVertices(xyz.data(), vertexCount, 3 * sizeof(float),
                                                         indices.data(), indices.size());
            }
            if (options.bPermissive && mesh.Groups.size() > 1)
            {
                params.VertexProtect = ProtectGroupSeams(mesh, positions, positionCount);
            }

            // 全範囲をまとめて簡略化し、材質の境で両側の頂点を一緒に動かす。
            uint32_t target = std::min(count, report.TargetTriangleCount);
            for (;;)
            {
                params.TargetIndexCount = target * 3;
                if (!SimplifyMeshTriangles(xyz.data(), vertexCount, 3 * sizeof(float), indices.data(), indices.size(),
                                           params, simplified, error))
                {
                    return false;
                }
                if (!simplified.Indices.empty())
                {
                    break;
                }
                // 辺の統合で全ての面が消えたら、入力の枚数を上限に目標を増やしてやり直す。
                target = std::min(count, target * 2);
            }
            if (!std::isfinite(simplified.ErrorAbsolute))
            {
                error = "簡略化の誤差が有限の値ではありません。";
                return false;
            }
            const double scaledError = simplified.ErrorAbsolute;
            report.ErrorAbsolute = std::ldexp(scaledError, exponent);
            report.ErrorRelative = mantissa > 0 ? scaledError / mantissa : 0;
            return true;
        }

        bool AssembleGroups(const MeshRepairResult& mesh, Span<const uint32_t> indices,
                            MeshSimplifyResult& result, AnsiString& error)
        {
            VariableArray<size_t> groupOf(mesh.Vertices.size());
            VariableArray<VariableArray<uint32_t>> localIndices(mesh.Groups.size());
            for (size_t g = 0; g < mesh.Groups.size(); ++g)
            {
                const auto& group = mesh.Groups[g];
                std::fill_n(groupOf.begin() + group.VertexStart, group.VertexCount, g);
            }
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                const size_t g = groupOf[indices[i]];
                if (groupOf[indices[i + 1]] != g || groupOf[indices[i + 2]] != g)
                {
                    error = "簡略化後の三角形に異なる材質範囲の頂点が混ざっています。";
                    return false;
                }
                for (size_t j = 0; j < 3; ++j)
                {
                    localIndices[g].push_back(indices[i + j] - mesh.Groups[g].VertexStart);
                }
            }

            result.Indices.reserve(indices.size());
            result.Groups.reserve(mesh.Groups.size());
            VariableArray<uint32_t> sources;
            for (size_t g = 0; g < mesh.Groups.size(); ++g)
            {
                const auto& group = mesh.Groups[g];
                auto& local = localIndices[g];
                MeshRepairGroup output;
                output.VertexStart = static_cast<uint32_t>(result.Vertices.size());
                output.IndexStart = static_cast<uint32_t>(result.Indices.size());
                if (!local.empty())
                {
                    if (!OptimizeVertexCacheTriangles(local, group.VertexCount, error) ||
                        !OptimizeVertexFetchRemap(local, group.VertexCount, sources, error))
                    {
                        return false;
                    }
                    for (uint32_t source : sources)
                    {
                        const uint32_t v = group.VertexStart + source;
                        result.Vertices.push_back(mesh.Vertices[v]);
                        result.VertexSources.push_back(mesh.VertexSources[v]);
                    }
                    for (uint32_t index : local)
                    {
                        result.Indices.push_back(output.VertexStart + index);
                    }
                    output.VertexCount = static_cast<uint32_t>(sources.size());
                    output.IndexCount = static_cast<uint32_t>(local.size());
                }
                result.Groups.push_back(output);
            }
            return true;
        }
    } // namespace

    bool RepairMesh(const MeshRepairInput& input, const MeshRepairOptions& options,
                    MeshRepairResult& out, AnsiString& error)
    {
        MeshRepairGroup whole;
        const auto mesh = WithDefaultGroup(input, whole);
        if (!Validate(mesh, options, error))
        {
            return false;
        }

        MeshRepairResult result{};
        VariableArray<uint32_t> positions;
        uint32_t positionCount = 0;
        if (!Inspect(mesh.Vertices, mesh.Indices, result.Report.Input, positions, positionCount))
        {
            error = "入力メッシュの形状を検査できません。";
            return false;
        }
        {
            VariableArray<uint32_t> attributes;
            if (options.bWeld || options.bRemoveDegenerate)
            {
                attributes.resize(mesh.Vertices.size());
                AssignAttributes(mesh, positions, attributes);
            }
            VariableArray<uint8_t> removed(result.Report.Input.TriangleCount, 0);
            if (options.bRemoveDegenerate)
            {
                RemoveDegenerate(mesh, positions, attributes, removed, result.Report);
            }
            if (options.bDropSmallComponents)
            {
                DropSmallComponents(mesh, options, positions, positionCount, removed, result.Report);
            }
            Compact(mesh, options.bWeld ? Span<const uint32_t>(attributes) : Span<const uint32_t>(), removed, result);
            if (result.Indices.empty())
            {
                error = "修復後のメッシュに三角形が残りません。";
                return false;
            }
            if (options.bRebuildInvalidNormals)
            {
                RebuildNormals(mesh, positions, positionCount, removed, result);
            }
        }
        if (!Inspect(result.Vertices, result.Indices, result.Report.Output, positions, positionCount))
        {
            error = "修復後のメッシュの形状を検査できません。";
            return false;
        }
        error.clear();
        out = std::move(result);
        return true;
    }

    bool SimplifyMesh(const MeshRepairInput& input, const MeshSimplifyOptions& options,
                      MeshSimplifyResult& out, AnsiString& error)
    {
        MeshRepairGroup whole;
        const auto mesh = WithDefaultGroup(input, whole);
        if (!Validate(mesh, options, error))
        {
            return false;
        }

        MeshSimplifyResult result{};
        double diagonal = 0;
        VariableArray<uint32_t> positions;
        uint32_t positionCount = 0;
        if (!Inspect(mesh.Vertices, mesh.Indices, result.Report.Input, positions, positionCount))
        {
            error = "入力メッシュの形状を検査できません。";
            return false;
        }
        {
            MeshRepairResult welded;
            {
                // 同じ範囲で全属性が一致する頂点をまとめ、未使用の頂点を除いてから外形を測る。
                VariableArray<uint32_t> attributes(mesh.Vertices.size());
                AssignAttributes(mesh, positions, attributes);
                VariableArray<uint8_t> removed(result.Report.Input.TriangleCount, 0);
                Compact(mesh, attributes, removed, welded);
            }
            bool bFlat[3]{};
            diagonal = BoundingBoxDiagonal(welded.Vertices, bFlat);
            CookSimplifyResult simplified;
            if (!SimplifyGroups(welded, positions, positionCount, diagonal, bFlat, options, result.Report, simplified, error) ||
                !AssembleGroups(welded, simplified.Indices, result, error))
            {
                return false;
            }
        }
        if (!Inspect(result.Vertices, result.Indices, result.Report.Output, positions, positionCount))
        {
            error = "簡略化後のメッシュの形状を検査できません。";
            return false;
        }
        MeshSurfaceDeviation deviation;
        if (!MeasureMeshSurfaceDeviation({input.Vertices, input.Indices}, {result.Vertices, result.Indices},
                                         result.Report.ErrorAbsolute + diagonal * 1e-6, deviation, error))
        {
            return false;
        }
        result.Report.MaxNormalAngleDegrees = deviation.MaxNormalAngleDegrees;
        result.Report.MaxTexCoordDistance = deviation.MaxTexCoordDistance;
        error.clear();
        out = std::move(result);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
