/**
 * @file LiquidCollision.cpp
 * @brief 粒の通る升目ごとに距離の極値を調べ、薄い遮蔽物との接触も拾う。
 */

#include "Simulation/LiquidCollision.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    namespace
    {
        constexpr size_t MaxCorrections = 8; // 接触の繰り返しと押し出しの仮の上限。
        constexpr double Clearance = 1.0e-8; // 丸めで内側に戻るのを防ぐ仮の隙間（升目の幅に対する割合）。

        bool IsFinite(const LiquidVector3& v) noexcept
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
        }

        LiquidVector3 Difference(const LiquidVector3& to, const LiquidVector3& from) noexcept
        {
            return {to.X - from.X, to.Y - from.Y, to.Z - from.Z};
        }

        LiquidVector3 Offset(const LiquidVector3& point, const LiquidVector3& direction, double scale) noexcept
        {
            return {point.X + scale * direction.X, point.Y + scale * direction.Y, point.Z + scale * direction.Z};
        }

        // 升目の幅を単位にして、元の線分が次にこの軸の格子面を横切る割合を持つ。
        struct GridAxis
        {
            double Start;
            double End;
            size_t Count;
            size_t Cell = 0;
            double Next = 1.0;

            bool Clip(double& begin, double& end) const noexcept
            {
                const double upper = static_cast<double>(Count);
                if ((Start < 0.0 && End < 0.0) || (Start > upper && End > upper))
                {
                    return false;
                }
                if (Start < 0.0 || Start > upper)
                {
                    begin = (std::max)(begin, ((Start < 0.0 ? 0.0 : upper) - Start) / (End - Start));
                }
                if (End < 0.0 || End > upper)
                {
                    end = (std::min)(end, ((End < 0.0 ? 0.0 : upper) - Start) / (End - Start));
                }
                return begin <= end;
            }

            void FindNext() noexcept
            {
                // 面の間隔を足し続けると、遠くの面ほど交点のずれが大きくなる。
                const bool bForward = End > Start;
                const size_t face = bForward ? Cell + 1 : Cell;
                const double plane = static_cast<double>(face);
                if (face == 0 || face == Count || (bForward ? End <= plane : End >= plane))
                {
                    Next = 1.0;
                    return;
                }
                Next = (plane - Start) / (End - Start);
            }

            void Locate(double begin) noexcept
            {
                const double p = std::clamp(Start + begin * (End - Start), 0.0, static_cast<double>(Count));
                Cell = (std::min)(static_cast<size_t>(p), Count - 1);
                FindNext();
            }

            void Advance(double t) noexcept
            {
                if (Next == t)
                {
                    Cell = End > Start ? Cell + 1 : Cell - 1;
                    FindNext();
                }
            }

            double Local(double t) const noexcept
            {
                return std::clamp(Start + t * (End - Start) - static_cast<double>(Cell), 0.0, 1.0);
            }
        };

        struct Segment
        {
            const LiquidGrid& Grid;
            const LiquidVector3& From;
            const LiquidVector3& To;
            LiquidVector3 Delta;

            double Distance(double t) const noexcept
            {
                return SampleLiquidSolidDistance(Grid, t == 1.0 ? To : Offset(From, Delta, t));
            }

            // 増減が変わらない区間の終端を調べる。最終的な符号は格子の補間と同じ丸めで判定する。
            LiquidSolidEntry CheckInterval(double low, double high) const noexcept
            {
                const double distance = Distance(high);
                if (!std::isfinite(distance))
                {
                    return {.bFailed = true};
                }
                if (distance >= 0.0)
                {
                    return {};
                }

                // 升目の対角線を 2 の 64 乗で割ると double の相対精度より十分小さい。
                for (size_t i = 0; i < 64; ++i)
                {
                    const double middle = low + (high - low) * 0.5;
                    if (middle == low || middle == high)
                    {
                        break;
                    }
                    const double d = Distance(middle);
                    if (!std::isfinite(d))
                    {
                        return {.bFailed = true};
                    }
                    if (d < 0.0)
                    {
                        high = middle;
                    }
                    else
                    {
                        low = middle;
                    }
                }
                return {.bHit = true, .Fraction = low};
            }
        };

        struct Derivative
        {
            double A, B, C; // 升目内の線分上の割合を s としたときの A s² + B s + C。

            // 桁落ちを避けるため、絶対値の小さい方の根は根の積から求める。
            bool Roots(double& first, double& second) const noexcept
            {
                if (!std::isfinite(A) || !std::isfinite(B) || !std::isfinite(C))
                {
                    return false;
                }
                const double scale = (std::max)({std::abs(A), std::abs(B), std::abs(C)});
                if (scale == 0.0)
                {
                    return true;
                }
                const double a = A / scale;
                const double b = B / scale;
                const double c = C / scale;
                const double discriminant = b * b - 4.0 * a * c;
                if (discriminant <= 0.0)
                {
                    return true;
                }
                const double q = -0.5 * (b + std::copysign(std::sqrt(discriminant), b));
                // 区間外の根は割り算の前に除く。一次式のときも c / q の根だけが残る。
                if (std::abs(q) < std::abs(a))
                {
                    first = q / a;
                }
                if (std::abs(c) < std::abs(q))
                {
                    second = c / q;
                }
                if (first > second)
                {
                    std::swap(first, second);
                }
                return true;
            }
        };

        // 各軸の重みは s の一次式。X、Y、Z の順に補間すると一次、二次、三次と次数が上がる。
        Derivative DistanceDerivative(const double (&v)[2][2][2], const LiquidVector3& p, const LiquidVector3& d) noexcept
        {
            struct Linear
            {
                double Value, Slope;
            };
            struct Quadratic
            {
                double Value, Slope, Curve;
            };
            const auto alongX = [&](size_t z, size_t y)
            {
                const double left = v[z][y][0];
                const double right = v[z][y][1];
                return Linear{(1.0 - p.X) * left + p.X * right, d.X * (right - left)};
            };
            const auto alongY = [&](size_t z)
            {
                const auto low = alongX(z, 0);
                const auto high = alongX(z, 1);
                return Quadratic{(1.0 - p.Y) * low.Value + p.Y * high.Value,
                                 (1.0 - p.Y) * low.Slope + p.Y * high.Slope + d.Y * (high.Value - low.Value),
                                 d.Y * (high.Slope - low.Slope)};
            };
            const auto low = alongY(0);
            const auto high = alongY(1);
            return {3.0 * d.Z * (high.Curve - low.Curve),
                    2.0 * ((1.0 - p.Z) * low.Curve + p.Z * high.Curve + d.Z * (high.Slope - low.Slope)),
                    (1.0 - p.Z) * low.Slope + p.Z * high.Slope + d.Z * (high.Value - low.Value)};
        }

        LiquidSolidEntry CheckCell(const Segment& line, const GridAxis& x, const GridAxis& y, const GridAxis& z,
                                   double begin, double end, double start) noexcept
        {
            double v[2][2][2];
            bool bNonnegative = true;
            for (size_t k = 0; k < 2; ++k)
            {
                for (size_t j = 0; j < 2; ++j)
                {
                    for (size_t i = 0; i < 2; ++i)
                    {
                        const double value = line.Grid.SolidDistance[line.Grid.NodeIndex(x.Cell + i, y.Cell + j, z.Cell + k)];
                        if (!std::isfinite(value))
                        {
                            return {.bFailed = true};
                        }
                        v[k][j][i] = value;
                        bNonnegative &= value >= 0.0;
                    }
                }
            }
            // 三線形補間の重みは負にならないので、節点だけで通過を確定できる。
            if (bNonnegative)
            {
                return {};
            }

            // 格子面の割合を座標に戻すと、丸めで隣の升目に入ることがある。
            // 直前の升目を節点だけで通過した場合も、二分する下端が本当に外にあるか調べる。
            const double distance = line.Distance(begin);
            if (!std::isfinite(distance))
            {
                return {.bFailed = true};
            }
            if (distance < 0.0)
            {
                if (begin == start)
                {
                    return {.bStartInside = true};
                }
                return line.CheckInterval(start, begin);
            }
            if (begin == end)
            {
                return {};
            }

            const LiquidVector3 p{x.Local(begin), y.Local(begin), z.Local(begin)};
            const LiquidVector3 q{x.Local(end), y.Local(end), z.Local(end)};
            double first = 1.0;
            double second = 1.0;
            if (!DistanceDerivative(v, p, Difference(q, p)).Roots(first, second))
            {
                return {.bFailed = true};
            }
            double low = begin;
            for (double root : {first, second})
            {
                if (root > 0.0 && root < 1.0)
                {
                    const double high = begin + root * (end - begin);
                    const auto entry = line.CheckInterval(low, high);
                    if (entry.bFailed || entry.bHit)
                    {
                        return entry;
                    }
                    low = high;
                }
            }
            return line.CheckInterval(low, end);
        }

        void ApplyWalls(const LiquidGrid& grid, LiquidFace lowFace, double low, double high,
                        double& position, double& velocity) noexcept
        {
            constexpr double WallInset = 1.0e-3; // 壁に戻した粒を境から離す仮の割合（升目の幅に対して）。
            const size_t face = static_cast<size_t>(lowFace);
            if (position < low && grid.Boundaries[face] == LiquidBoundaryType::Wall)
            {
                position = low + grid.CellSize * WallInset;
                velocity = (std::max)(velocity, 0.0);
            }
            if (position > high && grid.Boundaries[face + 1] == LiquidBoundaryType::Wall)
            {
                position = high - grid.CellSize * WallInset;
                velocity = (std::min)(velocity, 0.0);
            }
        }

        void ApplyWalls(const LiquidGrid& grid, const LiquidVector3& high, LiquidVector3& p, LiquidVector3& v) noexcept
        {
            const auto& low = grid.Origin;
            ApplyWalls(grid, LiquidFace::MinX, low.X, high.X, p.X, v.X);
            ApplyWalls(grid, LiquidFace::MinY, low.Y, high.Y, p.Y, v.Y);
            ApplyWalls(grid, LiquidFace::MinZ, low.Z, high.Z, p.Z, v.Z);
        }

        bool GetNormal(const LiquidGrid& grid, const LiquidVector3& p, LiquidVector3& normal, double& length) noexcept
        {
            const auto gradient = SampleLiquidSolidGradient(grid, p);
            length = std::hypot(gradient.X, gradient.Y, gradient.Z);
            if (!std::isfinite(length) || length <= 0.0)
            {
                return false;
            }
            normal = {gradient.X / length, gradient.Y / length, gradient.Z / length};
            return true;
        }

        bool RemoveInward(const LiquidVector3& normal, LiquidVector3& v) noexcept
        {
            const double speed = v.X * normal.X + v.Y * normal.Y + v.Z * normal.Z;
            if (!std::isfinite(speed))
            {
                return false;
            }
            if (speed < 0.0)
            {
                v = Offset(v, normal, -speed);
            }
            return IsFinite(v);
        }

        // 遮る物の置き換えで既に中にいる粒は、従来と同じ順序で行き先から押し出す。
        bool ResolveContact(const LiquidGrid& grid, const LiquidVector3& high, const LiquidVector3& previous,
                            LiquidVector3& p, LiquidVector3& v) noexcept
        {
            for (size_t n = 0; n < MaxCorrections; ++n)
            {
                const double distance = SampleLiquidSolidDistance(grid, p);
                if (!std::isfinite(distance))
                {
                    return false;
                }
                if (distance < 0.0)
                {
                    LiquidVector3 normal;
                    double length;
                    if (!GetNormal(grid, p, normal, length))
                    {
                        return false;
                    }
                    // まず距離だけ押し出し、まだ内側なら勾配の長さから残りの変位を求める。
                    const double depth = n == 0 ? -distance : -distance / length;
                    p = Offset(p, normal, depth + grid.CellSize * Clearance);
                    if (!IsFinite(p) || !RemoveInward(normal, v))
                    {
                        return false;
                    }
                }
                const auto beforeWalls = p;
                ApplyWalls(grid, high, p, v);
                if (distance >= 0.0 && p.X == beforeWalls.X && p.Y == beforeWalls.Y && p.Z == beforeWalls.Z)
                {
                    return true;
                }
            }
            p = previous;
            const double distance = SampleLiquidSolidDistance(grid, p);
            return std::isfinite(distance) && distance >= 0.0;
        }
    }

    LiquidSolidEntry FindLiquidSolidEntry(const LiquidGrid& grid, const LiquidVector3& from, const LiquidVector3& to) noexcept
    {
        const Segment line{grid, from, to, Difference(to, from)};
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(line.Delta) || !IsFinite(grid.Origin) ||
            !std::isfinite(grid.CellSize) || grid.CellSize <= 0.0 || grid.NX == 0 || grid.NY == 0 || grid.NZ == 0 ||
            grid.SolidDistance.size() != grid.NodeCount())
        {
            return {.bFailed = true};
        }

        const auto axis = [&](double a, double b, double origin, size_t count)
        {
            return GridAxis{(a - origin) / grid.CellSize, (b - origin) / grid.CellSize, count};
        };
        auto x = axis(from.X, to.X, grid.Origin.X, grid.NX);
        auto y = axis(from.Y, to.Y, grid.Origin.Y, grid.NY);
        auto z = axis(from.Z, to.Z, grid.Origin.Z, grid.NZ);
        if (!std::isfinite(x.End - x.Start) || !std::isfinite(y.End - y.Start) || !std::isfinite(z.End - z.Start))
        {
            return {.bFailed = true};
        }
        double start = 0.0;
        double end = 1.0;
        if (!x.Clip(start, end) || !y.Clip(start, end) || !z.Clip(start, end))
        {
            return {};
        }

        x.Locate(start);
        y.Locate(start);
        z.Locate(start);
        double begin = start;
        for (;;)
        {
            const double next = (std::min)({x.Next, y.Next, z.Next, end});
            if (next > begin || start == end)
            {
                const auto entry = CheckCell(line, x, y, z, begin, next, start);
                if (entry.bFailed || entry.bStartInside || entry.bHit)
                {
                    return entry;
                }
            }
            if (next == end)
            {
                return {};
            }
            // 辺や節点を通るときは同時に越えた面を全て進める。各軸で同じ面は二度越えない。
            x.Advance(next);
            y.Advance(next);
            z.Advance(next);
            begin = (std::max)(begin, next);
        }
    }

    namespace
    {
        bool IsInsideBox(const LiquidVector3& p, const LiquidVector3& low, const LiquidVector3& high) noexcept
        {
            return p.X >= low.X && p.X <= high.X && p.Y >= low.Y && p.Y <= high.Y && p.Z >= low.Z && p.Z <= high.Z;
        }

        // 遮る物の面と格子面が重なると、接触点が圧力を解かない側の升目に入ることがある。
        void TryLeaveSolidCell(const LiquidGrid& grid, const LiquidVector3& high, LiquidVector3& position) noexcept
        {
            const auto isSolid = [&grid](const LiquidVector3& p)
            {
                size_t i, j, k;
                LocateLiquidCell(grid, p, i, j, k);
                return grid.CellType[grid.CellIndex(i, j, k)] == LiquidCellType::Solid;
            };
            LiquidVector3 normal;
            double length;
            if (!isSolid(position) || !GetNormal(grid, position, normal, length))
            {
                return;
            }
            const auto candidate = Offset(position, normal, grid.CellSize * Clearance);
            if (!IsInsideBox(candidate, grid.Origin, high) || isSolid(candidate))
            {
                return;
            }
            // 隣の升目の中心が物の外でも、そこへ移る途中で面を横切ることがある。
            const auto entry = FindLiquidSolidEntry(grid, position, candidate);
            if (!entry.bFailed && !entry.bStartInside && !entry.bHit)
            {
                position = candidate;
            }
        }
    }

    bool MoveLiquidParticle(const LiquidGrid& grid, const LiquidVector3& target,
                            LiquidVector3& position, LiquidVector3& velocity) noexcept
    {
        const auto& low = grid.Origin;
        const LiquidVector3 high{low.X + grid.CellSize * static_cast<double>(grid.NX),
                                 low.Y + grid.CellSize * static_cast<double>(grid.NY),
                                 low.Z + grid.CellSize * static_cast<double>(grid.NZ)};
        if (!IsFinite(position) || !IsFinite(target) || !IsFinite(velocity) || !IsFinite(high))
        {
            return false;
        }

        auto a = position;
        auto b = target;
        for (size_t n = 0; n < MaxCorrections; ++n)
        {
            auto v = velocity;
            ApplyWalls(grid, high, b, v);
            const auto entry = FindLiquidSolidEntry(grid, a, b);
            if (entry.bFailed)
            {
                return false;
            }
            if (entry.bStartInside)
            {
                if (n != 0)
                {
                    // 丸めで接触点が内側と判定されたら、直前に確認した位置で止める。
                    break;
                }
                // 最初から中にいた粒は、壁で補正する前の行き先と速度を使う。
                position = target;
                if (!ResolveContact(grid, high, a, position, velocity))
                {
                    return false;
                }
                a = position;
                break;
            }
            velocity = v;
            if (!entry.bHit)
            {
                a = b;
                break;
            }

            a = Offset(a, Difference(b, a), entry.Fraction);
            LiquidVector3 normal;
            double length;
            auto remaining = Difference(b, a);
            if (!GetNormal(grid, a, normal, length) || !RemoveInward(normal, velocity) || !RemoveInward(normal, remaining))
            {
                return false;
            }

            // へこんだ面では接線の先が物の中に入る。押し出した先までも次の反復で線分を調べる。
            const auto projected = Offset(a, remaining, 1.0);
            const auto correction = Difference(projected, b);
            if (!IsFinite(correction))
            {
                return false;
            }
            b = projected;
            // 接線上でも丸めで同じ面に再接触することがある。行き先がほぼ変わらないときだけ隙間を取る。
            const double gap = grid.CellSize * Clearance;
            if (n > 0 && std::abs(correction.X) <= gap && std::abs(correction.Y) <= gap && std::abs(correction.Z) <= gap)
            {
                b = Offset(b, normal, gap);
            }
            if (!IsFinite(b))
            {
                return false;
            }
            if (IsInsideBox(b, low, high) && !ResolveContact(grid, high, a, b, velocity))
            {
                return false;
            }
            const auto delta = Difference(b, a);
            const double distance = std::hypot(delta.X, delta.Y, delta.Z);
            if (!std::isfinite(distance))
            {
                return false;
            }
            if (distance <= gap)
            {
                break;
            }
        }
        // 回数を使い切ったときも、最後に通過を確認できた位置から補正する。
        position = a;
        TryLeaveSolidCell(grid, high, position);
        return true;
    }
}
