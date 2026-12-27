#include "MeshSurfaceDeviation.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;
        constexpr double Infinity = std::numeric_limits<double>::infinity();

        bool Validate(const MeshSurface& mesh, AnsiString& error)
        {
            if (mesh.Indices.empty() || !mesh.Indices.data() || !mesh.Vertices.data())
            {
                error = "メッシュの索引または頂点がありません。";
                return false;
            }
            if (mesh.Indices.size() % 3 != 0)
            {
                error = "メッシュの索引数が 3 の倍数ではありません。";
                return false;
            }
            for (uint32_t index : mesh.Indices)
            {
                if (index >= mesh.Vertices.size())
                {
                    error = "メッシュの索引が頂点の範囲外です。";
                    return false;
                }
            }
            for (const auto& v : mesh.Vertices)
            {
                if (!std::isfinite(v.Position[0]) || !std::isfinite(v.Position[1]) || !std::isfinite(v.Position[2]) ||
                    !std::isfinite(v.Normal[0]) || !std::isfinite(v.Normal[1]) || !std::isfinite(v.Normal[2]) ||
                    !std::isfinite(v.TexCoord[0]) || !std::isfinite(v.TexCoord[1]))
                {
                    error = "頂点の位置、法線、UV のいずれかに有限でない値があります。";
                    return false;
                }
            }
            return true;
        }

        struct Double3
        {
            double X, Y, Z;

            Double3 operator-(Double3 b) const
            {
                return {X - b.X, Y - b.Y, Z - b.Z};
            }
        };

        Double3 Read3(const float* v)
        {
            return {v[0], v[1], v[2]};
        }

        double Dot(Double3 a, Double3 b)
        {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        }

        Double3 Cross(Double3 a, Double3 b)
        {
            return {a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X};
        }

        struct Triangle
        {
            const MeshRepairVertex* V[3];

            double CenterSum(size_t axis) const
            {
                return double(V[0]->Position[axis]) + V[1]->Position[axis] + V[2]->Position[axis];
            }
        };

        struct Candidate
        {
            const Triangle* Face;
            double Distance;
            double Weight[3];
        };

        Candidate ClosestPoint(Double3 p, const Triangle& face)
        {
            const Double3 v[] = {Read3(face.V[0]->Position), Read3(face.V[1]->Position), Read3(face.V[2]->Position)};
            const Double3 n = Cross(v[1] - v[0], v[2] - v[0]);
            const double areaSquared = Dot(n, n);
            if (areaSquared > 0.0)
            {
                // 各辺に対する符号付き面積から、平面への射影が面内にあるか判定する。
                const double a = Dot(Cross(v[2] - v[1], p - v[1]), n);
                const double b = Dot(Cross(v[0] - v[2], p - v[2]), n);
                const double c = Dot(Cross(v[1] - v[0], p - v[0]), n);
                if (a > 0.0 && b > 0.0 && c > 0.0)
                {
                    const double sum = a + b + c;
                    return {&face, std::abs(Dot(p - v[0], n)) / std::sqrt(areaSquared), {a / sum, b / sum, c / sum}};
                }
            }

            // 面外と面積ゼロの場合は三辺を比べる。長さゼロの辺は始点を使う。
            Candidate best{&face, Infinity, {}};
            for (size_t i = 0; i < 3; ++i)
            {
                const size_t j = (i + 1) % 3;
                // 辺を逆向きに共有する面でも同じ距離になるよう、両端から対称に重みを求める。
                const Double3 edge = v[j] - v[i], a = p - v[i], b = p - v[j];
                const double left = std::max(0.0, -Dot(b, edge)), right = std::max(0.0, Dot(a, edge));
                const double sum = left + right;
                const double u = sum > 0.0 ? left / sum : 1.0, w = sum > 0.0 ? right / sum : 0.0;
                const Double3 delta{a.X * u + b.X * w, a.Y * u + b.Y * w, a.Z * u + b.Z * w};
                const double distance = std::sqrt(Dot(delta, delta));
                if (distance < best.Distance)
                {
                    best = {&face, distance, {}};
                    best.Weight[i] = u;
                    best.Weight[j] = w;
                }
            }
            return best;
        }

        struct Node
        {
            size_t Begin, End, FirstChild = 0;
            double Min[3] = {Infinity, Infinity, Infinity};
            double Max[3] = {-Infinity, -Infinity, -Infinity};

            double Distance(const float* p) const
            {
                double squared = 0.0;
                for (size_t k = 0; k < 3; ++k)
                {
                    const double d = p[k] - std::clamp(double(p[k]), Min[k], Max[k]);
                    squared += d * d;
                }
                return std::sqrt(squared);
            }
        };

        VariableArray<Node> BuildTree(VariableArray<Triangle>& faces)
        {
            VariableArray<Node> nodes;
            nodes.reserve(faces.size() / 2 + 1);
            nodes.push_back({0, faces.size()});
            for (size_t index = 0; index < nodes.size(); ++index)
            {
                Node& node = nodes[index];
                const size_t begin = node.Begin, end = node.End;
                // 重心の分布が最も広い軸を選び、長い三角形が混じっても近くの面をまとめる。
                size_t axis = 0;
                double widest = 0.0;
                for (size_t k = 0; k < 3; ++k)
                {
                    double low = Infinity, high = -Infinity;
                    for (size_t i = begin; i < end; ++i)
                    {
                        const double center = faces[i].CenterSum(k);
                        low = std::min(low, center);
                        high = std::max(high, center);
                        for (const auto* v : faces[i].V)
                        {
                            node.Min[k] = std::min(node.Min[k], double(v->Position[k]));
                            node.Max[k] = std::max(node.Max[k], double(v->Position[k]));
                        }
                    }
                    if (high - low > widest)
                    {
                        widest = high - low;
                        axis = k;
                    }
                }
                if (end - begin <= 8)
                {
                    continue;
                }
                const size_t mid = begin + (end - begin) / 2;
                std::nth_element(faces.data() + begin, faces.data() + mid, faces.data() + end,
                                 [axis](const Triangle& a, const Triangle& b)
                                 {
                                     return a.CenterSum(axis) < b.CenterSum(axis);
                                 });
                node.FirstChild = nodes.size();
                nodes.push_back({begin, mid});
                nodes.push_back({mid, end});
            }
            return nodes;
        }

        struct Visit
        {
            size_t Index;
            double Distance;
        };

        struct SurfaceSearch
        {
            VariableArray<Visit> Stack;
            VariableArray<Candidate> Candidates;

            double Collect(const float* position, const VariableArray<Node>& nodes,
                           const VariableArray<Triangle>& faces, double tolerance)
            {
                const Double3 p = Read3(position);
                double limit = Infinity;
                Candidates.clear();
                Stack.push_back({0, 0.0});
                while (!Stack.empty())
                {
                    const Visit visit = Stack.back();
                    Stack.pop_back();
                    if (visit.Distance > limit)
                    {
                        continue;
                    }
                    const Node& node = nodes[visit.Index];
                    if (node.FirstChild)
                    {
                        const size_t left = node.FirstChild, right = left + 1;
                        Visit a{left, nodes[left].Distance(position)}, b{right, nodes[right].Distance(position)};
                        if (a.Distance > b.Distance)
                        {
                            std::swap(a, b);
                        }
                        Stack.push_back(b);
                        Stack.push_back(a);
                        continue;
                    }
                    for (size_t i = node.Begin; i < node.End; ++i)
                    {
                        const Candidate hit = ClosestPoint(p, faces[i]);
                        if (hit.Distance <= limit)
                        {
                            limit = std::min(limit, hit.Distance + tolerance);
                            Candidates.push_back(hit);
                        }
                    }
                }
                return limit;
            }
        };

        void Accumulate(const MeshRepairVertex& vertex, const VariableArray<Candidate>& candidates,
                        double limit, MeshSurfaceDeviation& result)
        {
            const Double3 normal = Read3(vertex.Normal);
            double angle = Dot(normal, normal) > 0.0 ? 180.0 : 0.0;
            double uvDistance = Infinity;
            for (const auto& hit : candidates)
            {
                if (hit.Distance > limit)
                {
                    continue;
                }
                Double3 n{};
                double u = 0.0, v = 0.0;
                for (size_t i = 0; i < 3; ++i)
                {
                    const auto& corner = *hit.Face->V[i];
                    const double w = hit.Weight[i];
                    n.X += w * corner.Normal[0];
                    n.Y += w * corner.Normal[1];
                    n.Z += w * corner.Normal[2];
                    u += w * corner.TexCoord[0];
                    v += w * corner.TexCoord[1];
                }
                uvDistance = std::min(uvDistance, std::hypot(u - vertex.TexCoord[0], v - vertex.TexCoord[1]));
                if (angle > 0.0 && Dot(n, n) > 0.0)
                {
                    const Double3 cross = Cross(normal, n);
                    const double radians = std::atan2(std::sqrt(Dot(cross, cross)), Dot(normal, n));
                    angle = std::min(angle, radians * (180.0 / 3.14159265358979323846));
                }
            }
            result.MaxNormalAngleDegrees = std::max(result.MaxNormalAngleDegrees, angle);
            result.MaxTexCoordDistance = std::max(result.MaxTexCoordDistance, uvDistance);
        }
    } // namespace

    bool MeasureMeshSurfaceDeviation(const MeshSurface& source, const MeshSurface& simplified,
                                     double distanceTolerance, MeshSurfaceDeviation& out, AnsiString& error)
    {
        if (!std::isfinite(distanceTolerance) || distanceTolerance < 0.0)
        {
            error = "距離の許容幅には 0 以上の有限値を指定してください。";
            return false;
        }
        if (!Validate(source, error) || !Validate(simplified, error))
        {
            return false;
        }

        VariableArray<Triangle> faces(simplified.Indices.size() / 3);
        for (size_t i = 0; i < simplified.Indices.size(); ++i)
        {
            faces[i / 3].V[i % 3] = &simplified.Vertices[simplified.Indices[i]];
        }
        const auto nodes = BuildTree(faces);
        SurfaceSearch search;
        search.Stack.reserve(std::numeric_limits<size_t>::digits + 1);
        search.Candidates.reserve(faces.size());
        VariableArray<uint8_t> visited(source.Vertices.size(), 0);
        MeshSurfaceDeviation result;
        for (uint32_t index : source.Indices)
        {
            if (!visited[index])
            {
                visited[index] = 1;
                const auto& vertex = source.Vertices[index];
                const double limit = search.Collect(vertex.Position, nodes, faces, distanceTolerance);
                Accumulate(vertex, search.Candidates, limit, result);
            }
        }
        out = result;
        error.clear();
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
