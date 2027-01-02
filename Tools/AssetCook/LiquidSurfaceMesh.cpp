// 距離が 0 の面を取り出し、残った頂点で法線と速度を求める。
#include "LiquidSurfaceMesh.h"

#include "CookMeshOptimizer.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <compare>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Format = Core::Asset::CookedMeshSequenceFormatV0;
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;
        using Math::IsoSurfaceGrid;
        using Math::IsoSurfaceMesh;
        using Math::Vector3;

        AnsiString Decimal(size_t value)
        {
            char digits[20];
            const auto end = std::to_chars(digits, digits + sizeof(digits), value);
            AnsiString text;
            text.append(digits, static_cast<size_t>(end.ptr - digits));
            return text;
        }

        AnsiString SampleLocation(const IsoSurfaceGrid& grid, size_t index)
        {
            return "標本 (" + Decimal(index % grid.CountX) + ", " + Decimal(index / grid.CountX % grid.CountY) +
                   ", " + Decimal(index / grid.CountX / grid.CountY) + ") ";
        }

        bool IsFinite(const Vector3& v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        bool Validate(const LiquidSurfaceMeshInput& input, bool& bHasVelocity, AnsiString& error)
        {
            const auto& grid = input.Distance;
            const size_t count = grid.Values.size();
            if (input.WeightedVelocities.size() != count || input.VelocityWeights.size() != count)
            {
                error = "距離、速度と重みの積、重みの標本数が一致しません。";
                return false;
            }
            if (!IsFinite(grid.Origin) || !std::isfinite(grid.CellSize))
            {
                error = "格子の原点と升目の幅には有限値を指定してください。";
                return false;
            }
            if (grid.CountX == 0 && grid.CountY == 0 && grid.CountZ == 0 && count == 0)
            {
                return true;
            }
            if (grid.CountX < 2 || grid.CountY < 2 || grid.CountZ < 2 || grid.CountX > SIZE_MAX / grid.CountY ||
                grid.CountX * grid.CountY > SIZE_MAX / grid.CountZ || grid.CountX * grid.CountY * grid.CountZ != count ||
                !grid.Values.data() || !input.WeightedVelocities.data() || !input.VelocityWeights.data())
            {
                error = "格子の各軸に標本が 2 個以上必要です。各軸の個数と標本の配列を確認してください。";
                return false;
            }
            size_t index = 0;
            for (size_t z = 0; z < grid.CountZ; ++z)
            {
                for (size_t y = 0; y < grid.CountY; ++y)
                {
                    for (size_t x = 0; x < grid.CountX; ++x, ++index)
                    {
                        const float weight = input.VelocityWeights[index];
                        if (!std::isfinite(weight) || weight < 0.0f || !IsFinite(input.WeightedVelocities[index]) ||
                            !std::isfinite(grid.Values[index]))
                        {
                            error = SampleLocation(grid, index) + "に有限でない値か負の重みがあります。";
                            return false;
                        }
                        bHasVelocity |= weight > 0.0f;
                        if (grid.Values[index] <= 0.0f && (x == 0 || x + 1 == grid.CountX || y == 0 ||
                            y + 1 == grid.CountY || z == 0 || z + 1 == grid.CountZ))
                        {
                            error = SampleLocation(grid, index) + "は格子の縁にあるので、距離を正にしてください。";
                            return false;
                        }
                    }
                }
            }
            return true;
        }

        struct Direction
        {
            double X = 0.0;
            double Y = 0.0;
            double Z = 0.0;

            Vector3 Unit() const
            {
                const double length = std::sqrt(X * X + Y * Y + Z * Z);
                if (length == 0.0)
                {
                    return {};
                }
                return {static_cast<float>(X / length), static_cast<float>(Y / length), static_cast<float>(Z / length)};
            }
        };

        struct Axis
        {
            size_t Low;
            double Fraction;
        };

        Axis Locate(double position, double origin, double step, size_t count)
        {
            double sample = std::clamp((position - origin) / step, 0.0, static_cast<double>(count - 1));
            // 等値面が float に丸めた格子点を、隣の升目の内部と取り違えないようにする。
            const double nearest = std::round(sample);
            if (position == static_cast<float>(origin + nearest * step))
            {
                sample = nearest;
            }
            const size_t low = std::min(static_cast<size_t>(sample), count - 2);
            return {low, sample - low};
        }

        struct Cell
        {
            Axis X, Y, Z;

            Cell(const IsoSurfaceGrid& grid, const Vector3& p)
                : X(Locate(p.x, grid.Origin.x, grid.CellSize, grid.CountX)),
                  Y(Locate(p.y, grid.Origin.y, grid.CellSize, grid.CountY)),
                  Z(Locate(p.z, grid.Origin.z, grid.CellSize, grid.CountZ))
            {
            }

            template <typename F>
            void ForEachCorner(const IsoSurfaceGrid& grid, F visit) const
            {
                for (size_t z = Z.Low; z <= Z.Low + 1; ++z)
                {
                    const double wz = z == Z.Low ? 1.0 - Z.Fraction : Z.Fraction;
                    for (size_t y = Y.Low; y <= Y.Low + 1; ++y)
                    {
                        const double wy = y == Y.Low ? 1.0 - Y.Fraction : Y.Fraction;
                        for (size_t x = X.Low; x <= X.Low + 1; ++x)
                        {
                            const double wx = x == X.Low ? 1.0 - X.Fraction : X.Fraction;
                            visit((z * grid.CountY + y) * grid.CountX + x, x, y, z, wx, wy, wz);
                        }
                    }
                }
            }
        };

        // 格子の縁だけ片側差分にする。全軸に共通の升目の幅は正規化で消える。
        double Difference(const IsoSurfaceGrid& grid, size_t i, size_t coordinate, size_t count, size_t stride)
        {
            const size_t low = coordinate == 0 ? i : i - stride;
            const size_t high = coordinate + 1 == count ? i : i + stride;
            const double delta = static_cast<double>(grid.Values[high]) - grid.Values[low];
            return low == i || high == i ? delta : delta * 0.5;
        }

        enum class EGradientMode
        {
            GridDifferences,
            Interpolant,
            None
        };

        Vector3 Gradient(const IsoSurfaceGrid& grid, const Cell& cell, EGradientMode mode)
        {
            if (mode == EGradientMode::None)
            {
                return {};
            }
            Direction g;
            cell.ForEachCorner(grid, [&](size_t i, size_t x, size_t y, size_t z, double wx, double wy, double wz)
            {
                if (mode == EGradientMode::Interpolant)
                {
                    // 辺を横切る方向の成分は、両端の値の大小と一致する。
                    const double value = grid.Values[i];
                    g.X += (x == cell.X.Low ? -value : value) * wy * wz;
                    g.Y += (y == cell.Y.Low ? -value : value) * wx * wz;
                    g.Z += (z == cell.Z.Low ? -value : value) * wx * wy;
                }
                else
                {
                    const double w = wx * wy * wz;
                    g.X += w * Difference(grid, i, x, grid.CountX, 1);
                    g.Y += w * Difference(grid, i, y, grid.CountY, grid.CountX);
                    g.Z += w * Difference(grid, i, z, grid.CountZ, grid.CountX * grid.CountY);
                }
            });
            return g.Unit();
        }

        bool Extract(const IsoSurfaceGrid& grid, Thread::JobSystem* jobs, IsoSurfaceMesh& surface, AnsiString& error)
        {
            Math::IsoSurfaceSettings settings;
            settings.Jobs = jobs;
            settings.IsoValue = 0.0f;
            settings.bFaceIncreasing = true;
            // 最大の特異値に対応する方向だけを使い、小さな凹凸を角とみなして頂点が尖るのを防ぐ。
            settings.FeatureThreshold = 1.0;
            // 粗い格子では、逆向きの面を 1 枚ずつ動かす前に勾配を切り替える。
            const size_t repairs = settings.MaxRepairTriangleCount;
            struct Attempt
            {
                EGradientMode Mode;
                float Inset;
                size_t Repairs;
            };
            // 逆向きが残るときは、勾配の求め方を替え、さらに頂点を升目の中央に寄せる。
            const Attempt attempts[] =
            {
                {EGradientMode::GridDifferences, settings.Inset, 0},
                {EGradientMode::Interpolant, settings.Inset, repairs},
                {EGradientMode::Interpolant, 0.25f, repairs},
                {EGradientMode::GridDifferences, 0.25f, repairs},
                // 勾配と面の向きが合わない 1 コマで長い焼き付けが止まらないよう、最後だけ勾配を使わず交点の平均を取る。
                {EGradientMode::None, settings.Inset, 0}
            };
            Math::IsoSurfaceResult result;
            for (const auto& attempt : attempts)
            {
                settings.Inset = attempt.Inset;
                settings.MaxRepairTriangleCount = attempt.Repairs;
                Math::IsoSurfaceField field;
                field.Gradient = [&](const Vector3& p)
                {
                    return Gradient(grid, Cell(grid, p), attempt.Mode);
                };
                result = Math::BuildIsoSurface(grid, field, surface, settings);
                if (result.Error == Math::EIsoSurfaceError::None)
                {
                    return true;
                }
                if (result.Error != Math::EIsoSurfaceError::OpposedTriangle)
                {
                    break;
                }
            }
            error = result.SampleIndex == SIZE_MAX ? AnsiString{} : SampleLocation(grid, result.SampleIndex);
            error += Math::DescribeIsoSurfaceError(result.Error);
            return false;
        }

        size_t FindVelocitySample(const LiquidSurfaceMeshInput& input, const Cell& cell)
        {
            const auto& grid = input.Distance;
            size_t best = SIZE_MAX;
            double bestSquared = 0.0;
            // 探索範囲を倍に広げる。同じ距離なら番号が小さい標本を優先する。
            const size_t limit = std::max({grid.CountX, grid.CountY, grid.CountZ});
            for (size_t radius = 1; ; radius = std::min(radius * 2, limit))
            {
                const auto low = [radius](size_t i)
                {
                    return i > radius ? i - radius : 0;
                };
                const size_t endX = std::min(grid.CountX, cell.X.Low + radius + 2);
                const size_t endY = std::min(grid.CountY, cell.Y.Low + radius + 2);
                const size_t endZ = std::min(grid.CountZ, cell.Z.Low + radius + 2);
                for (size_t z = low(cell.Z.Low); z < endZ; ++z)
                {
                    for (size_t y = low(cell.Y.Low); y < endY; ++y)
                    {
                        for (size_t x = low(cell.X.Low); x < endX; ++x)
                        {
                            const size_t i = (z * grid.CountY + y) * grid.CountX + x;
                            if (input.VelocityWeights[i] > 0.0f)
                            {
                                const double dx = static_cast<double>(x) - cell.X.Low - cell.X.Fraction;
                                const double dy = static_cast<double>(y) - cell.Y.Low - cell.Y.Fraction;
                                const double dz = static_cast<double>(z) - cell.Z.Low - cell.Z.Fraction;
                                const double squared = dx * dx + dy * dy + dz * dz;
                                if (best == SIZE_MAX || squared < bestSquared || (squared == bestSquared && i < best))
                                {
                                    best = i;
                                    bestSquared = squared;
                                }
                            }
                        }
                    }
                }
                const double outside = static_cast<double>(radius) + 1.0;
                if (radius == limit || (best != SIZE_MAX && bestSquared < outside * outside))
                {
                    return best;
                }
            }
        }

        bool Velocity(const LiquidSurfaceMeshInput& input, const Cell& cell, float (&velocity)[3])
        {
            Direction sum;
            double weight = 0.0;
            cell.ForEachCorner(input.Distance, [&](size_t i, size_t, size_t, size_t, double wx, double wy, double wz)
            {
                const double w = wx * wy * wz;
                const auto& v = input.WeightedVelocities[i];
                sum.X += w * v.x;
                sum.Y += w * v.y;
                sum.Z += w * v.z;
                weight += w * input.VelocityWeights[i];
            });
            if (weight == 0.0)
            {
                // 重みが正の標本が 1 個以上あるときだけここに来る。
                const size_t i = FindVelocitySample(input, cell);
                const auto& v = input.WeightedVelocities[i];
                sum = {v.x, v.y, v.z};
                weight = input.VelocityWeights[i];
            }
            const double values[] = {sum.X / weight, sum.Y / weight, sum.Z / weight};
            for (size_t axis = 0; axis < 3; ++axis)
            {
                if (!std::isfinite(values[axis]) || std::abs(values[axis]) > Format::MaxAbsoluteVelocity)
                {
                    return false;
                }
                velocity[axis] = static_cast<float>(values[axis]);
            }
            return true;
        }

        Direction FaceNormal(const Vector3& a, const Vector3& b, const Vector3& c)
        {
            const double x = static_cast<double>(b.x) - a.x;
            const double y = static_cast<double>(b.y) - a.y;
            const double z = static_cast<double>(b.z) - a.z;
            const double u = static_cast<double>(c.x) - a.x;
            const double v = static_cast<double>(c.y) - a.y;
            const double w = static_cast<double>(c.z) - a.z;
            return {y * w - z * v, z * u - x * w, x * v - y * u};
        }

        // 辺を縮め切ると、同じ 3 頂点を表と裏から結ぶ面だけが残ることがある。
        // 逆向きの組を一緒に取り除けば、隣の面との間に穴が開かない。
        void RemoveOppositePairs(VariableArray<uint32_t>& indices)
        {
            struct Triangle
            {
                uint32_t A, B, C;
                bool bReverse;
                auto operator<=>(const Triangle&) const = default;
            };
            VariableArray<Triangle> triangles;
            triangles.reserve(indices.size() / 3);
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                const auto* t = indices.data() + i;
                const size_t first = std::min_element(t, t + 3) - t;
                const uint32_t a = t[first], b = t[(first + 1) % 3], c = t[(first + 2) % 3];
                if (a != b && b != c && c != a)
                {
                    triangles.push_back({a, std::min(b, c), std::max(b, c), b > c});
                }
            }
            std::sort(triangles.begin(), triangles.end());
            indices.clear();
            for (size_t i = 0; i < triangles.size();)
            {
                const auto& t = triangles[i];
                ptrdiff_t winding = 0;
                do
                {
                    winding += triangles[i++].bReverse ? -1 : 1;
                } while (i < triangles.size() && t.A == triangles[i].A && t.B == triangles[i].B && t.C == triangles[i].C);
                for (ptrdiff_t j = 0; j < std::abs(winding); ++j)
                {
                    indices.push_back(t.A);
                    indices.push_back(winding > 0 ? t.B : t.C);
                    indices.push_back(winding > 0 ? t.C : t.B);
                }
            }
        }

        // 面だけを消すと穴が開く。一直線に並んだ三角形の短辺と、複数の面が同じ向きに
        // 共有する辺は、両端の番号を全ての面でまとめる。1 周ごとに三角形が必ず減る。
        void CleanTriangles(const VariableArray<Vector3>& positions, VariableArray<uint32_t>& indices)
        {
            VariableArray<uint64_t> edges;
            VariableArray<uint32_t> remap;
            while (!indices.empty())
            {
                RemoveOppositePairs(indices);
                edges.clear();
                edges.reserve(indices.size());
                for (size_t i = 0; i < indices.size(); i += 3)
                {
                    const auto* t = indices.data() + i;
                    for (size_t j = 0; j < 3; ++j)
                    {
                        edges.push_back((uint64_t{t[j]} << 32) | t[(j + 1) % 3]);
                    }
                    const auto n = FaceNormal(positions[t[0]], positions[t[1]], positions[t[2]]);
                    if (n.X == 0.0 && n.Y == 0.0 && n.Z == 0.0)
                    {
                        size_t shortest = 0;
                        double best = 0.0;
                        for (size_t j = 0; j < 3; ++j)
                        {
                            const auto& a = positions[t[j]];
                            const auto& b = positions[t[(j + 1) % 3]];
                            const double x = static_cast<double>(b.x) - a.x;
                            const double y = static_cast<double>(b.y) - a.y;
                            const double z = static_cast<double>(b.z) - a.z;
                            const double length = x * x + y * y + z * z;
                            if (j == 0 || length < best)
                            {
                                best = length;
                                shortest = j;
                            }
                        }
                        // 辺をもう一度入れ、同じ向きの辺が重なった場合と同じ手順で縮める。
                        edges.push_back((uint64_t{t[shortest]} << 32) | t[(shortest + 1) % 3]);
                    }
                }
                std::sort(edges.begin(), edges.end());
                if (std::adjacent_find(edges.begin(), edges.end()) == edges.end())
                {
                    break;
                }
                remap.assign(positions.size(), UINT32_MAX);
                for (size_t i = 1; i < edges.size(); ++i)
                {
                    if (edges[i - 1] == edges[i])
                    {
                        const uint32_t a = static_cast<uint32_t>(edges[i] >> 32);
                        const uint32_t b = static_cast<uint32_t>(edges[i]);
                        if (remap[a] == UINT32_MAX && remap[b] == UINT32_MAX)
                        {
                            remap[a] = remap[b] = std::min(a, b);
                        }
                    }
                }
                for (auto& index : indices)
                {
                    if (remap[index] != UINT32_MAX)
                    {
                        index = remap[index];
                    }
                }
            }
        }

        bool Simplify(const IsoSurfaceMesh& surface, size_t limit, LiquidSurfaceMesh& mesh, AnsiString& error)
        {
            CookSimplifyParams params;
            params.TargetIndexCount = limit * 3;
            // 正規化した座標で誤差を制限せず、内部で二乗しても有限な値を渡す。
            params.TargetErrorRelative = 1.0e18f;
            CookSimplifyResult result;
            const auto reduce = [&]()
            {
                return SimplifyMeshTriangles(&surface.Positions.front().x, surface.Positions.size(), sizeof(Vector3),
                                             surface.Indices.data(), surface.Indices.size(), params, result, error);
            };
            if (!reduce())
            {
                return false;
            }
            if (result.Indices.size() / 3 > limit)
            {
                params.bPrune = true;
                if (!reduce())
                {
                    return false;
                }
            }
            CleanTriangles(surface.Positions, result.Indices);
            if (result.Indices.empty())
            {
                // 目標が 0 だと削除を許さなくても全ての辺が縮み切る場合がある。
                // 面が残り始める目標を二分探索し、残った中で枚数が最も少ない結果を採る。
                params.bPrune = false;
                size_t low = 0;
                size_t high = mesh.SourceTriangleCount;
                CookSimplifyResult best;
                while (low < high)
                {
                    const size_t target = low + (high - low) / 2;
                    params.TargetIndexCount = target * 3;
                    if (!reduce())
                    {
                        return false;
                    }
                    CleanTriangles(surface.Positions, result.Indices);
                    if (result.Indices.empty())
                    {
                        low = target + 1;
                    }
                    else
                    {
                        high = target;
                        if (best.Indices.empty() || best.Indices.size() > result.Indices.size())
                        {
                            best = std::move(result);
                        }
                    }
                }
                result = std::move(best);
            }
            const size_t count = result.Indices.size() / 3;
            if (count == 0 || count > limit)
            {
                error = "液体の面を残して上限に収められません。元の枚数は " + Decimal(mesh.SourceTriangleCount) +
                        "、簡略化後は " + Decimal(count) + "、上限は " + Decimal(limit) + " です。";
                return false;
            }
            if (!std::isfinite(result.ErrorAbsolute))
            {
                error = "液体の面の簡略化で誤差が有限値になりませんでした。";
                return false;
            }
            mesh.SimplifyErrorMeters = result.ErrorAbsolute;
            mesh.Indices = std::move(result.Indices);
            return true;
        }

        double Dot(const Vector3& a, const Vector3& b)
        {
            return static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z;
        }

        // 全ての面の外側を向く範囲が狭いときは、その境界の交線を内側へ足し合わせる。
        // 交線は 2 面の法線に垂直で、残りの面との内積が全て非負になる向きだけを使う。
        Vector3 SharedNormal(uint32_t first, const VariableArray<uint32_t>& next, const VariableArray<Vector3>& faces)
        {
            Direction sum;
            for (uint32_t i = first; i != UINT32_MAX; i = next[i])
            {
                for (uint32_t j = next[i]; j != UINT32_MAX; j = next[j])
                {
                    const Direction line = FaceNormal({}, faces[i / 3], faces[j / 3]);
                    bool bPositive = false;
                    bool bNegative = false;
                    for (uint32_t k = first; k != UINT32_MAX; k = next[k])
                    {
                        if (k == i || k == j)
                        {
                            continue;
                        }
                        const auto& f = faces[k / 3];
                        const double d = line.X * f.x + line.Y * f.y + line.Z * f.z;
                        bPositive |= d > 0.0;
                        bNegative |= d < 0.0;
                        if (bPositive && bNegative)
                        {
                            break;
                        }
                    }
                    if (bPositive != bNegative)
                    {
                        const double sign = bPositive ? 1.0 : -1.0;
                        sum.X += sign * line.X;
                        sum.Y += sign * line.Y;
                        sum.Z += sign * line.Z;
                    }
                }
            }
            return sum.Unit();
        }

        // 薄い液膜の反対側を差分に含むと、長さのある勾配でも内側を向くことがある。
        Vector3 OutwardNormal(Vector3 gradient, Vector3 isoNormal, uint32_t first,
                              const VariableArray<uint32_t>& next, const VariableArray<Vector3>& faces)
        {
            const auto agrees = [&](const Vector3& n)
            {
                for (uint32_t i = first; i != UINT32_MAX; i = next[i])
                {
                    if (Dot(n, faces[i / 3]) <= 0.0)
                    {
                        return false;
                    }
                }
                return true;
            };
            if (agrees(gradient))
            {
                return gradient;
            }
            if (IsFinite(isoNormal) && agrees(isoNormal))
            {
                return isoNormal;
            }
            Direction sum;
            size_t count = 0;
            for (uint32_t i = first; i != UINT32_MAX; i = next[i])
            {
                ++count;
                const auto& face = faces[i / 3];
                sum.X += face.x;
                sum.Y += face.y;
                sum.Z += face.z;
            }
            // 周りの面の平均を、最も向きの合わない面へ寄せる。
            Vector3 best = faces[first / 3];
            double bestDot = -2.0;
            constexpr int MaxSteps = 32; // 仮の値。全ての面と向きが合う方向がない場合にも探索を打ち切る。
            for (int step = 0; step < MaxSteps; ++step)
            {
                const auto n = sum.Unit();
                double minimum = 2.0;
                Vector3 worst;
                for (uint32_t i = first; i != UINT32_MAX; i = next[i])
                {
                    const auto& face = faces[i / 3];
                    const double dot = Dot(n, face);
                    if (dot < minimum)
                    {
                        minimum = dot;
                        worst = face;
                    }
                }
                if (minimum > bestDot && n != Vector3{})
                {
                    bestDot = minimum;
                    best = n;
                }
                if (minimum > 0.0)
                {
                    return n;
                }
                sum.X += worst.x;
                sum.Y += worst.y;
                sum.Z += worst.z;
            }
            // 升目の 12 辺から来る面は各 2 枚まで。簡略化で面が集中した頂点では 3 重ループを避ける。
            if (count <= 24)
            {
                const auto shared = SharedNormal(first, next, faces);
                if (agrees(shared))
                {
                    return shared;
                }
            }
            return best;
        }

        // nvvat を読み戻したときの位置で求めた面の法線。丸めて面積が 0 になった面は長さ 0 のまま返す。
        VariableArray<Vector3> RoundedFaceNormals(const LiquidSurfaceMesh& mesh)
        {
            float minimum[3];
            float maximum[3];
            for (size_t axis = 0; axis < 3; ++axis)
            {
                minimum[axis] = maximum[axis] = mesh.Vertices[0].Position[axis];
                for (const auto& vertex : mesh.Vertices)
                {
                    minimum[axis] = std::min(minimum[axis], vertex.Position[axis]);
                    maximum[axis] = std::max(maximum[axis], vertex.Position[axis]);
                }
            }
            VariableArray<Vector3> positions(mesh.Vertices.size());
            for (size_t i = 0; i < positions.size(); ++i)
            {
                float p[3];
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const auto value = Core::Asset::QuantizeCookedMeshSequenceValue(
                        mesh.Vertices[i].Position[axis], minimum[axis], maximum[axis]);
                    p[axis] = Core::Asset::DequantizeCookedMeshSequenceValue(value, minimum[axis], maximum[axis]);
                }
                positions[i] = {p[0], p[1], p[2]};
            }
            VariableArray<Vector3> faces(mesh.Indices.size() / 3);
            for (size_t i = 0; i < faces.size(); ++i)
            {
                const auto* t = mesh.Indices.data() + 3 * i;
                faces[i] = FaceNormal(positions[t[0]], positions[t[2]], positions[t[1]]).Unit();
            }
            return faces;
        }

        // 面の法線と 3 頂点の法線の和との内積。bRounded なら nvvat を読み戻したときの法線を使う。
        double CornerNormalDot(const LiquidSurfaceMesh& mesh, size_t triangle, const Vector3& face, bool bRounded)
        {
            double sum = 0.0;
            for (size_t j = 0; j < 3; ++j)
            {
                const auto& source = mesh.Vertices[mesh.Indices[3 * triangle + j]].Normal;
                float n[3] = {source[0], source[1], source[2]};
                int16_t encoded[2];
                if (bRounded && Core::Asset::EncodeCookedMeshSequenceNormal(source, encoded))
                {
                    static_cast<void>(Core::Asset::DecodeCookedMeshSequenceNormal(encoded, n));
                }
                sum += Dot({n[0], n[1], n[2]}, face);
            }
            return sum;
        }

        // 直しきれていない面の数。丸めた後の逆向きを最も重く見るので、宣言の順に比べる。
        struct RemainingFaces
        {
            size_t RoundedOpposed = 0;
            size_t Opposed = 0;
            size_t BelowMargin = 0;

            auto operator<=>(const RemainingFaces&) const = default;
        };

        // 頂点を共有する面を直すと、先に直した面がまた逆を向くことがある。
        // また、細い面は位置を丸めると向きが数度変わる。そこで丸める前と後の両方を、残りが無くなるまで確かめ直す。
        void RepairOpposedFaces(LiquidSurfaceMesh& mesh, const VariableArray<Vector3>& faces)
        {
            constexpr int MaxPasses = 64; // 仮の値。全ての面を同時に直せない形でも打ち切る。
            constexpr double Step = 0.05; // 仮の値。1 回に法線を面の方向へ寄せる割合。
            constexpr double Margin = 1.0e-5; // 仮の値。直した面が計算の誤差で逆向きに戻らないための余裕。
            if (faces.empty())
            {
                return;
            }
            const auto roundedFaces = RoundedFaceNormals(mesh);
            const auto count = [&]()
            {
                RemainingFaces remaining;
                for (size_t i = 0; i < faces.size(); ++i)
                {
                    const double original = CornerNormalDot(mesh, i, faces[i], false);
                    // 丸めて面積が 0 になった面には向きがないので、丸めた後の判定から外す。
                    const double rounded = roundedFaces[i] == Vector3{}
                                               ? original
                                               : CornerNormalDot(mesh, i, roundedFaces[i], true);
                    remaining.RoundedOpposed += roundedFaces[i] != Vector3{} && rounded <= 0.0;
                    remaining.Opposed += original <= 0.0;
                    remaining.BelowMargin += std::min(original, rounded) <= Margin;
                }
                return remaining;
            };
            const auto pull = [&](size_t triangle, const Vector3& face, bool bRounded)
            {
                if (face == Vector3{} || CornerNormalDot(mesh, triangle, face, bRounded) > Margin)
                {
                    return;
                }
                for (size_t j = 0; j < 3; ++j)
                {
                    auto& n = mesh.Vertices[mesh.Indices[3 * triangle + j]].Normal;
                    const auto adjusted = Direction{n[0] + Step * face.x, n[1] + Step * face.y,
                                                    n[2] + Step * face.z}.Unit();
                    n[0] = adjusted.x;
                    n[1] = adjusted.y;
                    n[2] = adjusted.z;
                }
            };

            auto best = count();
            if (best.RoundedOpposed == 0 && best.Opposed == 0)
            {
                return;
            }
            VariableArray<Vector3> bestNormals(mesh.Vertices.size());
            const auto keep = [&]()
            {
                for (size_t i = 0; i < bestNormals.size(); ++i)
                {
                    const auto& n = mesh.Vertices[i].Normal;
                    bestNormals[i] = {n[0], n[1], n[2]};
                }
            };
            keep();
            for (int pass = 0; pass < MaxPasses && best.BelowMargin != 0; ++pass)
            {
                for (size_t i = 0; i < faces.size(); ++i)
                {
                    pull(i, roundedFaces[i], true);
                    pull(i, faces[i], false);
                }
                const auto remaining = count();
                if (remaining < best)
                {
                    best = remaining;
                    keep();
                }
            }
            // 残りが無くならなくても、直す前より悪くしないように、残りが最も少なかった時点の法線を採る。
            for (size_t i = 0; i < bestNormals.size(); ++i)
            {
                auto& n = mesh.Vertices[i].Normal;
                n[0] = bestNormals[i].x;
                n[1] = bestNormals[i].y;
                n[2] = bestNormals[i].z;
            }
        }

        // 鋭く折り返す面では、共有頂点に全ての面と同じ側を向く法線を置けないことがある。
        // 重心で補間した法線まで逆向きになる面だけ、最も内側を向く法線を面の方向へ寄せる。
        void AlignFaceNormals(LiquidSurfaceMesh& mesh, const VariableArray<Vector3>& faces)
        {
            for (size_t i = 0; i < faces.size(); ++i)
            {
                const auto& face = faces[i];
                double sum = 0.0;
                double minimum = 0.0;
                uint32_t worst = 0;
                for (size_t j = 0; j < 3; ++j)
                {
                    const auto index = mesh.Indices[3 * i + j];
                    const auto& n = mesh.Vertices[index].Normal;
                    const double dot = Dot({n[0], n[1], n[2]}, face);
                    sum += dot;
                    if (dot <= minimum)
                    {
                        minimum = dot;
                        worst = index;
                    }
                }
                if (sum <= 0.0)
                {
                    auto& n = mesh.Vertices[worst].Normal;
                    // 隣の面への影響を抑えるため、内向きの成分を打ち消して丸め分だけ外向きにする。
                    const double weight = -minimum + 8.0 * std::numeric_limits<float>::epsilon();
                    const auto adjusted = Direction{n[0] + weight * face.x, n[1] + weight * face.y,
                                                    n[2] + weight * face.z}.Unit();
                    n[0] = adjusted.x;
                    n[1] = adjusted.y;
                    n[2] = adjusted.z;
                }
            }
            RepairOpposedFaces(mesh, faces);
        }

        bool MakeVertices(const LiquidSurfaceMeshInput& input, bool bHasVelocity, const IsoSurfaceMesh& surface,
                          LiquidSurfaceMesh& mesh, AnsiString& error)
        {
            auto& indices = mesh.Indices;
            const auto& positions = surface.Positions;
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                std::swap(indices[i + 1], indices[i + 2]);
            }
            VariableArray<uint32_t> sources;
            if (!OptimizeVertexCacheTriangles(indices, positions.size(), error) ||
                !OptimizeVertexFetchRemap(indices, positions.size(), sources, error))
            {
                error = "液体の面の頂点番号を並べ替えられませんでした。";
                return false;
            }
            if (sources.size() > Format::MaxFrameVertexCount || indices.size() / 3 > Format::MaxFrameTriangleCount)
            {
                error = "液体の面が nvvat の 1 コマの頂点数か三角形数の上限を超えています。";
                return false;
            }
            // 逆順に連結し、各頂点では三角形の番号順に法線を足す。
            VariableArray<uint32_t> first(sources.size(), UINT32_MAX);
            VariableArray<uint32_t> next(indices.size());
            VariableArray<Vector3> faces(indices.size() / 3);
            for (size_t i = indices.size(); i > 0; i -= 3)
            {
                const auto* t = indices.data() + i - 3;
                const auto face = FaceNormal(positions[sources[t[0]]], positions[sources[t[2]]],
                                             positions[sources[t[1]]]).Unit();
                if (face == Vector3{} || !IsFinite(face))
                {
                    error = "三角形 " + Decimal(i / 3 - 1) + " の面積が 0 か有限でない値です。";
                    return false;
                }
                faces[i / 3 - 1] = face;
                for (size_t j = i - 3; j < i; ++j)
                {
                    next[j] = first[indices[j]];
                    first[indices[j]] = static_cast<uint32_t>(j);
                }
            }
            mesh.Vertices.resize(sources.size());
            for (size_t i = 0; i < sources.size(); ++i)
            {
                const size_t source = sources[i];
                const Vector3& p = positions[source];
                if (!IsFinite(p) || std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) > Format::MaxAbsolutePosition)
                {
                    error = "頂点 " + Decimal(i) + " の位置が nvvat に書き出せる範囲を超えています。";
                    return false;
                }
                auto& vertex = mesh.Vertices[i];
                vertex.Position[0] = p.x;
                vertex.Position[1] = p.y;
                vertex.Position[2] = p.z;
                const Cell cell(input.Distance, p);
                const Vector3 gradient = Gradient(input.Distance, cell, EGradientMode::GridDifferences);
                const Vector3 normal = OutwardNormal(gradient, surface.Normals[source], first[i], next, faces);
                vertex.Normal[0] = normal.x;
                vertex.Normal[1] = normal.y;
                vertex.Normal[2] = normal.z;
                if (bHasVelocity && !Velocity(input, cell, vertex.Velocity))
                {
                    error = "頂点 " + Decimal(i) + " の速度が nvvat に書き出せる範囲を超えています。";
                    return false;
                }
            }
            AlignFaceNormals(mesh, faces);
            return true;
        }
    } // namespace

    bool BuildLiquidSurfaceMesh(const LiquidSurfaceMeshInput& input, const LiquidSurfaceMeshSettings& settings,
                                LiquidSurfaceMesh& out, Core::Container::AnsiString& error)
    {
        error.clear();
        bool bHasVelocity = false;
        if (!Validate(input, bHasVelocity, error))
        {
            return false;
        }
        IsoSurfaceMesh surface;
        if (!input.Distance.Values.empty() && !Extract(input.Distance, settings.Jobs, surface, error))
        {
            return false;
        }
        LiquidSurfaceMesh mesh;
        mesh.SourceTriangleCount = surface.Indices.size() / 3;
        if (mesh.SourceTriangleCount > settings.MaxTriangles)
        {
            if (!Simplify(surface, settings.MaxTriangles, mesh, error))
            {
                return false;
            }
        }
        else
        {
            mesh.Indices = std::move(surface.Indices);
        }
        if (!mesh.Indices.empty() && !MakeVertices(input, bHasVelocity, surface, mesh, error))
        {
            return false;
        }
        out = std::move(mesh);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
