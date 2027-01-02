// 洞窟の基本形と変位の値を計算し、同じ位置での勾配を返す。
#include "CaveShapes.h"

#include "Random/RandomHash.h"

#include <algorithm>
#include <cfloat>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        double Sign(double x)
        {
            return x < 0.0 ? -1.0 : 1.0;
        }

        double MaxComponent(const CaveVector3& v)
        {
            return std::max(v.X, std::max(v.Y, v.Z));
        }

        CaveVector3 Absolute(const CaveVector3& v)
        {
            return {std::abs(v.X), std::abs(v.Y), std::abs(v.Z)};
        }

        CaveVector3 RestoreSigns(const CaveVector3& v, const CaveVector3& local)
        {
            return {v.X * Sign(local.X), v.Y * Sign(local.Y), v.Z * Sign(local.Z)};
        }

        // 最短軸の分母 d を直接解き、中心近くでほぼ等しい二数を引くのを避ける。
        double SolveEllipsoid(const CaveVector3& product, const CaveVector3& delta)
        {
            // 根では各項が 1 以下なので、各軸の下限のうち最大のものから始められる。
            double low = MaxComponent(product - delta);
            double high = CaveLength(product);
            double d = low;
            for (int i = 0; i < 96 && low < high; ++i)
            {
                const double rx = 1.0 / (delta.X + d);
                const double ry = 1.0 / (delta.Y + d);
                const double rz = 1.0 / (delta.Z + d);
                const double x = product.X * rx;
                const double y = product.Y * ry;
                const double z = product.Z * rz;
                const double f = x * x + y * y + z * z - 1.0;
                if (std::abs(f) <= 4e-16)
                {
                    break;
                }
                if (f > 0.0)
                {
                    low = d;
                }
                else
                {
                    high = d;
                }
                const double next = d + 0.5 * f / (x * x * rx + y * y * ry + z * z * rz);
                if (next == d)
                {
                    break;
                }
                d = (next > low && next < high) ? next : (low + high) * 0.5;
                if (d == low || d == high)
                {
                    break;
                }
            }
            return d;
        }
    } // namespace

    void CaveSinCosDegrees(double degrees, double& outSin, double& outCos)
    {
        // 大きな角度も象限を整数に変換する前に一周未満にする。
        double angle = std::abs(degrees);
        if (!(angle <= DBL_MAX))
        {
            outSin = outCos = degrees - degrees;
            return;
        }
        if (angle >= 360.0)
        {
            double period = 360.0;
            while (period <= angle * 0.5)
            {
                period *= 2.0;
            }
            while (period >= 360.0)
            {
                if (angle >= period)
                {
                    angle -= period;
                }
                period *= 0.5;
            }
        }
        const int quadrant = static_cast<int>(std::floor((angle + 45.0) / 90.0));
        const double x = (angle - quadrant * 90.0) * (3.14159265358979323846 / 180.0);
        double sine = x;
        double cosine = 1.0;
        double sinTerm = x;
        double cosTerm = 1.0;
        for (int i = 2; i <= 18; i += 2)
        {
            sinTerm *= -x * x / (i * (i + 1));
            cosTerm *= -x * x / (i * (i - 1));
            sine += sinTerm;
            cosine += cosTerm;
        }
        const bool bOdd = (quadrant & 1) != 0;
        outSin = Sign(degrees) * ((quadrant & 2) ? -1.0 : 1.0) * (bOdd ? cosine : sine);
        outCos = ((quadrant + 1) & 2 ? -1.0 : 1.0) * (bOdd ? sine : cosine);
    }

    CaveFieldSample SampleCaveEllipsoid(const CaveVector3& local, const CaveVector3& semiAxes)
    {
        const CaveVector3& e = semiAxes;
        const double shortest = std::min(e.X, std::min(e.Y, e.Z));
        const double epsilon = MaxComponent(e) * 1e-12;
        const CaveVector3 p = Absolute(local);
        const CaveVector3 y{std::max(p.X, epsilon), std::max(p.Y, epsilon), std::max(p.Z, epsilon)};
        const CaveVector3 delta{(e.X - shortest) * (e.X + shortest),
                                (e.Y - shortest) * (e.Y + shortest),
                                (e.Z - shortest) * (e.Z + shortest)};
        const double d = SolveEllipsoid({e.X * y.X, e.Y * y.Y, e.Z * y.Z}, delta);
        const CaveVector3 normal{y.X / (delta.X + d), y.Y / (delta.Y + d), y.Z / (delta.Z + d)};
        const CaveVector3 closest{e.X * e.X * normal.X, e.Y * e.Y * normal.Y, e.Z * e.Z * normal.Z};
        const CaveVector3 scaled{p.X / e.X, p.Y / e.Y, p.Z / e.Z};
        const double distance = CaveLength(y - closest);
        return {CaveDot(scaled, scaled) < 1.0 ? -distance : distance,
                RestoreSigns(normal, local) * (1.0 / CaveLength(normal))};
    }

    CaveFieldSample SampleCaveRoundedBox(const CaveVector3& local, const CaveVector3& halfExtents, double cornerRadius)
    {
        const CaveVector3 radius{cornerRadius, cornerRadius, cornerRadius};
        const CaveVector3 q = Absolute(local) - (halfExtents - radius);
        const CaveVector3 outside{std::max(q.X, 0.0), std::max(q.Y, 0.0), std::max(q.Z, 0.0)};
        const double length = CaveLength(outside);
        const double nearest = MaxComponent(q);
        CaveVector3 normal;
        if (length > 0.0)
        {
            normal = outside * (1.0 / length);
        }
        else if (nearest == q.X)
        {
            normal.X = 1.0;
        }
        else if (nearest == q.Y)
        {
            normal.Y = 1.0;
        }
        else
        {
            normal.Z = 1.0;
        }
        return {length + std::min(nearest, 0.0) - cornerRadius, RestoreSigns(normal, local)};
    }

    namespace
    {
        constexpr double SweepTolerance = 1e-9;

        struct SweepSample
        {
            double T;
            double Distance;
            double Wall;
            double Floor;
            CaveVector3 Normal;
        };

        struct SweepSegment
        {
            CaveVector3 Local;
            CaveVector3 Travel;
            CaveVector3 Radii;
            CaveVector3 RadiusChange;
            double WallOffset;
            bool bCutFloor;
            double FloorStart;
            double FloorSlope;

            SweepSample Evaluate(double t) const
            {
                const auto shape = SampleCaveEllipsoid(Local - Travel * t, Radii + RadiusChange * t);
                const double wall = shape.Distance + WallOffset;
                const double floor = FloorStart + FloorSlope * t;
                return {t, bCutFloor ? std::max(wall, floor) : wall, wall, floor, shape.Gradient};
            }

            double WallSlope(const SweepSample& sample) const
            {
                const CaveVector3 x = Local - Travel * sample.T - sample.Normal * (sample.Wall - WallOffset);
                const CaveVector3 r = Radii + RadiusChange * sample.T;
                const CaveVector3 growth{x.X * (RadiusChange.X / r.X), x.Y * (RadiusChange.Y / r.Y),
                                         x.Z * (RadiusChange.Z / r.Z)};
                return -CaveDot(sample.Normal, Travel + growth);
            }

            // 固定した法線に対する接平面までの符号付き距離は楕円体の距離の下限。
            // 半径が線形に変わるとき、この下限は t の凹関数なので両端を結ぶ直線も下限になる。
            double PlaneDistance(double t, const CaveVector3& n) const
            {
                const CaveVector3 r = Radii + RadiusChange * t;
                const double horizontal = r.X * r.X * (n.X * n.X + n.Z * n.Z);
                return CaveDot(Local - Travel * t, n) - std::sqrt(horizontal + r.Y * r.Y * n.Y * n.Y) + WallOffset;
            }
        };

        void KeepMinimum(SweepSample& best, const SweepSample& candidate)
        {
            if (candidate.Distance < best.Distance)
            {
                best = candidate;
            }
        }

        void RefineValley(const SweepSegment& segment, double left, double right, SweepSample& best)
        {
            constexpr double ratio = 0.38196601125010515;
            auto a = segment.Evaluate(left + ratio * (right - left));
            auto b = segment.Evaluate(right - ratio * (right - left));
            for (int i = 0; i < 48 && right - left > SweepTolerance; ++i)
            {
                if (a.Distance <= b.Distance)
                {
                    right = b.T;
                    b = a;
                    a = segment.Evaluate(left + ratio * (right - left));
                }
                else
                {
                    left = a.T;
                    a = b;
                    b = segment.Evaluate(right - ratio * (right - left));
                }
            }
            KeepMinimum(best, a);
            KeepMinimum(best, b);
        }

        // 直線の値が下限を下回る部分だけに探索範囲を絞る。
        bool ClipBelow(double a, double b, double limit, double& low, double& high)
        {
            if (a >= limit && b >= limit)
            {
                return false;
            }
            if (a >= limit)
            {
                low = std::max(low, (a - limit) / (a - b));
            }
            else if (b >= limit)
            {
                high = std::min(high, (limit - a) / (b - a));
            }
            return low < high;
        }

        // 半径の比が変わると、隣り合う標本の間に別の谷が隠れることがある。
        void FindHiddenValleys(const SweepSegment& segment, const SweepSample& a, const SweepSample& b,
                               double tolerance, SweepSample& best)
        {
            const double bound = best.Distance - tolerance;
            double low = 0.0;
            double high = 1.0;
            if ((segment.bCutFloor && !ClipBelow(a.Floor, b.Floor, bound, low, high)) ||
                !ClipBelow(a.Wall, segment.PlaneDistance(b.T, a.Normal), bound, low, high) ||
                !ClipBelow(segment.PlaneDistance(a.T, b.Normal), b.Wall, bound, low, high) ||
                !ClipBelow(segment.PlaneDistance(a.T, best.Normal), segment.PlaneDistance(b.T, best.Normal), bound, low, high))
            {
                return;
            }
            const auto mid = segment.Evaluate((a.T + b.T) * 0.5);
            KeepMinimum(best, mid);
            if (b.T - a.T > SweepTolerance)
            {
                FindHiddenValleys(segment, a, mid, tolerance, best);
                FindHiddenValleys(segment, mid, b, tolerance, best);
            }
        }

        SweepSample MinimizeSegment(const SweepSegment& segment)
        {
            constexpr int divisions = 8;
            SweepSample grid[divisions + 1];
            grid[0] = segment.Evaluate(0.0);
            SweepSample best = grid[0];
            for (int i = 1; i <= divisions; ++i)
            {
                grid[i] = segment.Evaluate(static_cast<double>(i) / divisions);
                KeepMinimum(best, grid[i]);
            }
            // 端点で床または接平面の下限に達し、反対の端でも下限が下がらなければ最小値が確定する。
            if (best.T == 0.0 || best.T == 1.0)
            {
                const auto& other = grid[best.T == 0.0 ? divisions : 0];
                if ((segment.bCutFloor && best.Distance == best.Floor && other.Floor >= best.Distance) ||
                    (best.Distance == best.Wall && segment.PlaneDistance(other.T, best.Normal) >= best.Distance))
                {
                    return best;
                }
            }
            if (segment.bCutFloor && segment.FloorSlope == 0.0 && best.Distance == segment.FloorStart)
            {
                return best;
            }
            for (int i = 0; i <= divisions; ++i)
            {
                const auto& left = grid[std::max(i - 1, 0)];
                const auto& right = grid[std::min(i + 1, divisions)];
                if (grid[i].Distance <= left.Distance && grid[i].Distance <= right.Distance)
                {
                    RefineValley(segment, left.T, right.T, best);
                }
            }
            if (segment.Radii.X * segment.RadiusChange.Y != segment.Radii.Y * segment.RadiusChange.X)
            {
                const double scale = MaxComponent(segment.Radii) + MaxComponent(Absolute(segment.RadiusChange));
                for (int i = 0; i < divisions; ++i)
                {
                    FindHiddenValleys(segment, grid[i], grid[i + 1], scale * 1e-11, best);
                }
            }
            return best;
        }

        struct SweepFace
        {
            double Slope;
            CaveVector3 Gradient;
        };

        // 端の楕円体の計算で生じる丸め誤差の上限。
        double EndRounding(const SweepSegment& segment, double t)
        {
            return 2e-12 * MaxComponent(segment.Radii + segment.RadiusChange * t) +
                   32.0 * DBL_EPSILON * (CaveLength(segment.Local) + CaveLength(segment.Travel) * t);
        }

        // t を q だけ動かしたとき、各面の変化量 g・方向 + q * 傾き の最大値を最小にする。
        CaveVector3 SweepGradient(const SweepSegment& segment, const SweepSample& best, bool bMirror, bool bTie,
                                  bool bEndMinimum, const CaveVector3& wallGradient, const CaveVector3& floorGradient)
        {
            const auto& v = segment.Travel;
            const auto& change = segment.RadiusChange;
            const CaveVector3 p = segment.Local - v * best.T;
            const CaveVector3 r = segment.Radii + change * best.T;
            const double length = CaveLength(v);
            const double scale = length + MaxComponent(Absolute(change));
            const double tolerance = SweepTolerance * length;
            // 端では区間が長くても、球の中心からのずれは丸め誤差までしか許さない。
            const double rounding = EndRounding(segment, best.T);
            const double radiusTolerance = bEndMinimum ? rounding : SweepTolerance * std::abs(change.X - change.Y);
            const double centerTolerance = bEndMinimum ? rounding : SweepTolerance * scale;
            const bool bSphere = std::abs(r.X - r.Y) <= radiusTolerance &&
                                 CaveDot(p, p) <= centerTolerance * centerTolerance;
            const bool bRing = r.Y > r.X && p.X * p.X + p.Z * p.Z <= tolerance * tolerance &&
                               std::abs(p.Y) <= (r.Y - r.X) * (r.Y + r.X) / r.Y + tolerance;
            if (!bTie && !bMirror && !bRing && !bSphere)
            {
                return best.Normal + wallGradient;
            }

            CaveVector3 direction = SweepDirection;
            if (bRing || bSphere)
            {
                // 端では探索の誤差がないので、軸方向のずれも残す。
                const CaveVector3 axis{v.X, bSphere ? v.Y : 0.0, v.Z};
                const CaveVector3 offset{p.X, bSphere ? p.Y : 0.0, p.Z};
                const double squared = CaveDot(axis, axis);
                const auto side = !bEndMinimum && squared > 0.0
                    ? offset - axis * (CaveDot(offset, axis) / squared) : offset;
                const double travel = bEndMinimum ? length * best.T : length;
                if (CaveLength(side) > 32.0 * DBL_EPSILON * (travel + CaveLength(segment.Local)))
                {
                    direction = offset * (1.0 / CaveLength(offset));
                }
            }

            // 球の中心以外では、並ぶ法線の間で半径の変化による傾きは一定。
            const double growth = -segment.WallSlope(best) - CaveDot(best.Normal, v);
            const auto face = [&](double q)
            {
                CaveVector3 a = direction - v * q;
                CaveVector3 n = best.Normal;
                if (bSphere)
                {
                    // 縦横の伸びが違うと傾きに n.Y² が効く。単位法線を求める分母は楕円体と同じ式になる。
                    const double k = 2.0 * q * (change.Y - change.X);
                    const double x = std::max(0.0, -k);
                    const double y = std::max(0.0, k);
                    if (a.Y == 0.0)
                    {
                        a.Y = DBL_EPSILON;
                    }
                    if (a.X == 0.0 && a.Z == 0.0)
                    {
                        a.X = DBL_EPSILON;
                    }
                    const double d = SolveEllipsoid(Absolute(a), {x, y, x});
                    n = {a.X / (x + d), a.Y / (y + d), a.Z / (x + d)};
                }
                else if (bRing)
                {
                    // 輪の上では縦成分と半径の変化による傾きが一定なので、水平成分だけを向ける。
                    const double horizontal = a.X * a.X + a.Z * a.Z;
                    if (horizontal > 0.0)
                    {
                        const double s = std::sqrt(std::max(0.0, 1.0 - n.Y * n.Y) / horizontal);
                        n = {a.X * s, n.Y, a.Z * s};
                    }
                }
                else if (bMirror)
                {
                    n.Y = Sign(a.Y) * std::abs(n.Y);
                }
                const double expansion = bSphere ? change.X + (change.Y - change.X) * n.Y * n.Y : growth;
                const double slope = -CaveDot(n, v) - expansion;
                if (bTie && CaveDot(floorGradient - wallGradient - n, direction) + q * (segment.FloorSlope - slope) > 0.0)
                {
                    return SweepFace{segment.FloorSlope, floorGradient};
                }
                return SweepFace{slope, n + wallGradient};
            };

            auto left = face(0.0);
            const double slope = left.Slope;
            if (std::abs(slope) <= SweepTolerance * scale || (best.T == 0.0 && slope > 0.0) ||
                (best.T == 1.0 && slope < 0.0))
            {
                return left.Gradient;
            }

            // u / (1 - u) で半直線をたどり、傾きの符号が変わる位置を二分する。
            double low = 0.0;
            double high = 1.0;
            auto right = left;
            for (int i = 0; i < 48; ++i)
            {
                const double u = (low + high) * 0.5;
                const auto candidate = face(-Sign(slope) * u / ((1.0 - u) * scale));
                if (candidate.Slope * slope > 0.0)
                {
                    low = u;
                    left = candidate;
                }
                else
                {
                    high = u;
                    right = candidate;
                }
            }
            if (high == 1.0)
            {
                return left.Gradient;
            }
            // 切り替わりの両側で t 方向の傾きが打ち消し合う比率にする。
            const double weight = right.Slope / (right.Slope - left.Slope);
            return left.Gradient * weight + right.Gradient * (1.0 - weight);
        }

        CaveFieldSample SweepResult(const SweepSegment& segment, SweepSample best,
                                    const CaveVector3& wallGradient, const CaveVector3& floorGradient)
        {
            // 軸上ではわずかな探索のずれでも距離が増え、重なる区間を見落とす。
            const auto& v = segment.Travel;
            const double horizontal = v.X * v.X + v.Z * v.Z;
            const double axis = horizontal > 0.0
                ? std::clamp((segment.Local.X * v.X + segment.Local.Z * v.Z) / horizontal, 0.0, 1.0)
                : best.T;
            if (axis != best.T && std::abs(axis - best.T) <= SweepTolerance)
            {
                const auto radii = segment.Radii + segment.RadiusChange * axis;
                if (radii.Y >= radii.X)
                {
                    KeepMinimum(best, segment.Evaluate(axis));
                }
            }

            // 端で値を決める面が区間の内側へ減らなければ、最小値は端で決まり、探索の誤差は入らない。
            const double activeSlope = segment.bCutFloor && best.Floor > best.Wall
                ? segment.FloorSlope : segment.WallSlope(best);
            const double slopeTolerance = SweepTolerance * (CaveLength(v) + MaxComponent(Absolute(segment.RadiusChange)));
            const bool bEndMinimum = (best.T == 0.0 && activeSlope >= -slopeTolerance) ||
                                     (best.T == 1.0 && activeSlope <= slopeTolerance);

            double distance = best.Distance;
            bool bCrossingMinimum = false;
            bool bTie = false;
            if (segment.bCutFloor)
            {
                const double gap = best.Wall - best.Floor;
                const double wallSlope = segment.WallSlope(best);
                const double slope = segment.FloorSlope - wallSlope;
                // 楕円体の軸をずらした分も、壁と床の差に含まれる。
                const double radius = MaxComponent(segment.Radii + Absolute(segment.RadiusChange));
                const double rounding = 2e-12 * radius + 16.0 * DBL_EPSILON *
                    (std::abs(best.Wall) + std::abs(segment.FloorStart) + std::abs(segment.WallOffset) + radius);
                bTie = std::abs(gap) <= (bEndMinimum ? rounding : std::abs(slope) * SweepTolerance + rounding);
                if (!bTie && gap < 0.0)
                {
                    return {best.Distance, floorGradient};
                }
                // 水平な区間では、探索のずれで壁に傾きがあるように見え、床だけが選ばれることがある。
                if (bTie && axis != best.T && v.Y == 0.0 && segment.RadiusChange.Y == 0.0)
                {
                    const auto projected = segment.Evaluate(axis);
                    if (projected.Wall < projected.Floor - rounding)
                    {
                        return {distance, floorGradient};
                    }
                    // 幅が一定か、上下の接平面までの距離に達していれば、射影した位置で壁が最も近い。
                    const double vertical = std::abs(segment.Local.Y) - segment.Radii.Y + segment.WallOffset;
                    if (segment.RadiusChange.X == 0.0 || projected.Wall <= vertical + rounding)
                    {
                        best = projected;
                    }
                }
                // 端でも両面を候補にする。距離の補正は区間内で傾きが反転する交点を優先する。
                if (best.T > 0.0 && best.T < 1.0 && wallSlope * segment.FloorSlope < 0.0 &&
                    std::abs(gap) <= std::abs(slope) * SweepTolerance)
                {
                    const double t = std::clamp(best.T + gap / slope, 0.0, 1.0);
                    if (t > 0.0 && t < 1.0)
                    {
                        KeepMinimum(best, segment.Evaluate(t));
                        distance = best.Distance;
                        bCrossingMinimum = segment.WallSlope(best) * segment.FloorSlope < 0.0;
                    }
                }
            }

            // 端で最小値が決まるときは、中心面に移すと値を決める面が変わり得るため、端で判定する。
            const double center = !bEndMinimum && v.Y != 0.0 ? segment.Local.Y / v.Y : best.T;
            const CaveVector3 r = segment.Radii + segment.RadiusChange * center;
            const bool bOnPlane = bEndMinimum
                ? std::abs(segment.Local.Y - v.Y * best.T) <= EndRounding(segment, best.T)
                : (v.Y != 0.0 || segment.Local.Y == 0.0) && center >= 0.0 && center <= 1.0 &&
                  std::abs(center - best.T) <= SweepTolerance;
            const bool bMirror = r.Y < r.X && bOnPlane;
            if (bMirror && center != best.T)
            {
                best = segment.Evaluate(center);
            }
            if (bMirror && !bCrossingMinimum && center > 0.0 && center < 1.0 && best.Distance == best.Wall)
            {
                auto other = best;
                other.Normal.Y = -best.Normal.Y;
                if (segment.WallSlope(best) * segment.WallSlope(other) < 0.0)
                {
                    distance = std::min(distance, best.Distance);
                }
            }
            return {distance, SweepGradient(segment, best, bMirror, bTie, bEndMinimum, wallGradient, floorGradient)};
        }
    } // namespace

    bool SampleCaveSweep(Core::Container::Span<const CaveSweepPoint> points, double floorFlatness,
                         const CaveVector3& p, const CaveFieldSample& wallOffset, const CaveFieldSample& floorOffset,
                         double limit, CaveFieldSample& out)
    {
        CaveFieldSample best{DBL_MAX, {}};
        // 楕円体の計算で各軸を半径の 1e-12 までずらすため、同じ距離でも半径によって差が出る。
        double maxRadius = 0.0;
        for (const auto& point : points)
        {
            maxRadius = std::max(maxRadius, std::max(point.RadiusHorizontal, point.RadiusVertical));
        }
        // 上限と最小値に同じ幅を足せば、最小値と並ぶ区間は limit でも飛ばされない。
        const auto upper = [&](double value)
        {
            return value + 2e-12 * maxRadius + 32.0 * DBL_EPSILON * (1.0 + std::abs(value) + std::abs(wallOffset.Distance));
        };
        double cutoff = upper(limit);
        const CaveVector3 floorGradient = floorOffset.Gradient - CaveVector3{0, 1, 0};
        for (size_t i = 1; i < points.size(); ++i)
        {
            const auto& a = points[i - 1];
            const auto& b = points[i];
            const CaveVector3 local = p - a.Center;
            const CaveVector3 travel = b.Center - a.Center;
            const double radius = std::max(std::max(a.RadiusHorizontal, a.RadiusVertical),
                                           std::max(b.RadiusHorizontal, b.RadiusVertical));
            const double start = MaxComponent(Absolute(local));
            const double span = MaxComponent(Absolute(travel));
            // 下限の誤差は同値とみなす幅とは別に引く。明らかに遠ければ線分への射影も省ける。
            const double margin = 2e-12 * radius + 16.0 * DBL_EPSILON * (start + span + std::abs(wallOffset.Distance));
            if (start - span - radius + wallOffset.Distance - margin > cutoff)
            {
                continue;
            }
            const double lengthSquared = CaveDot(travel, travel);
            const double t = lengthSquared > 0.0 ? std::clamp(CaveDot(local, travel) / lengthSquared, 0.0, 1.0) : 0.0;
            const double bound = CaveLength(local - travel * t) - radius + wallOffset.Distance;
            if (bound - margin > cutoff)
            {
                continue;
            }

            const double dh = b.RadiusHorizontal - a.RadiusHorizontal;
            const double dv = b.RadiusVertical - a.RadiusVertical;
            const double depth = 1.0 - floorFlatness;
            const SweepSegment segment{local, travel, {a.RadiusHorizontal, a.RadiusVertical, a.RadiusHorizontal},
                                       {dh, dv, dh}, wallOffset.Distance, floorFlatness >= 0.0,
                                       -local.Y - a.RadiusVertical * depth + floorOffset.Distance, travel.Y - dv * depth};
            const auto sample = SweepResult(segment, MinimizeSegment(segment), wallOffset.Gradient, floorGradient);
            // 継ぎ目で値が並ぶときは、同じ向きに動かして変化量が小さい区間の勾配を使う。
            const double threshold = upper(std::min(sample.Distance, best.Distance));
            if (best.Distance > threshold || (sample.Distance <= threshold &&
                CaveDot(sample.Gradient, SweepDirection) < CaveDot(best.Gradient, SweepDirection)))
            {
                best.Gradient = sample.Gradient;
            }
            best.Distance = std::min(best.Distance, sample.Distance);
            cutoff = upper(std::min(best.Distance, limit));
        }
        if (best.Distance < limit && best.Distance < DBL_MAX)
        {
            out = best;
            return true;
        }
        return false;
    }

    CaveFieldSample CaveSmoothUnion(const CaveFieldSample& a, const CaveFieldSample& b, double blend)
    {
        const bool bFirst = a.Distance <= b.Distance;
        const CaveFieldSample& smaller = bFirst ? a : b;
        const CaveFieldSample& larger = bFirst ? b : a;
        const double gap = larger.Distance - smaller.Distance;
        if (gap >= blend)
        {
            return smaller;
        }
        const double h = (blend - gap) / blend;
        return {smaller.Distance - h * h * blend * 0.25,
                smaller.Gradient * (1.0 - h * 0.5) + larger.Gradient * (h * 0.5)};
    }

    CaveFieldSample CaveSmoothIntersection(const CaveFieldSample& a, const CaveFieldSample& b, double blend)
    {
        const auto sample = CaveSmoothUnion({-a.Distance, -a.Gradient}, {-b.Distance, -b.Gradient}, blend);
        return {-sample.Distance, -sample.Gradient};
    }

    namespace
    {
        // 格子の番号はハッシュが使う下位 32 ビットにそろえる。
        uint32_t CellIndex(double index)
        {
            constexpr double period = 4294967296.0;
            return static_cast<uint32_t>(index - std::floor(index / period) * period);
        }

        CaveVector3 NoiseDirection(uint32_t hash)
        {
            const double scale = 1.0 / std::sqrt(2.0);
            const uint32_t index = hash % 12;
            const double a = (index & 1) ? scale : -scale;
            const double b = (index & 2) ? scale : -scale;
            if (index < 4)
            {
                return {a, b, 0.0};
            }
            if (index < 8)
            {
                return {a, 0.0, b};
            }
            return {0.0, a, b};
        }

        CaveFieldSample BlendNoise(const CaveFieldSample& a, const CaveFieldSample& b, double t, const CaveVector3& axis)
        {
            const double w = t * t * t * (t * (6.0 * t - 15.0) + 10.0);
            const double slope = 30.0 * t * t * (t - 1.0) * (t - 1.0);
            const double gap = b.Distance - a.Distance;
            return {a.Distance + w * gap, a.Gradient + (b.Gradient - a.Gradient) * w + axis * (gap * slope)};
        }

        double LayerValue(uint32_t index, uint32_t seed)
        {
            return Random::NvHashCombine(seed, index) * (2.0 / 4294967295.0) - 1.0;
        }
    } // namespace

    CaveFieldSample SampleCaveNoise(const CaveVector3& p, double wavelength, uint32_t seed)
    {
        const CaveVector3 grid{p.X / wavelength, p.Y / wavelength, p.Z / wavelength};
        const CaveVector3 cell{std::floor(grid.X), std::floor(grid.Y), std::floor(grid.Z)};
        const CaveVector3 f = grid - cell;
        const uint32_t x = CellIndex(cell.X);
        const uint32_t y = CellIndex(cell.Y);
        const uint32_t z = CellIndex(cell.Z);
        CaveFieldSample corners[8];
        for (uint32_t i = 0; i < 8; ++i)
        {
            const uint32_t dx = i & 1;
            const uint32_t dy = (i >> 1) & 1;
            const uint32_t dz = i >> 2;
            const Random::NvInt3 id{static_cast<int32_t>(x + dx), static_cast<int32_t>(y + dy), static_cast<int32_t>(z + dz)};
            const CaveVector3 direction = NoiseDirection(Random::NvHashCell(id, seed));
            corners[i] = {CaveDot(direction, {f.X - dx, f.Y - dy, f.Z - dz}), direction};
        }
        for (int i = 0; i < 8; i += 2)
        {
            corners[i] = BlendNoise(corners[i], corners[i + 1], f.X, {1, 0, 0});
        }
        for (int i = 0; i < 8; i += 4)
        {
            corners[i] = BlendNoise(corners[i], corners[i + 2], f.Y, {0, 1, 0});
        }
        const auto sample = BlendNoise(corners[0], corners[4], f.Z, {0, 0, 1});
        // 角の勾配の加重平均は長さ 1 以下。重みの変化は各軸 3.25、合計 5.63 以下。
        // 正規化後も (1 + 5.63) × 2/√3 ≈ 7.66 なので上限を 8 とする。
        const double scale = 2.0 / std::sqrt(3.0);
        return {sample.Distance * scale, sample.Gradient * (scale / wavelength)};
    }

    CaveFieldSample SampleCaveStrata(double y, double thickness, double edgeRatio, uint32_t seed)
    {
        const double height = y / thickness;
        const double layer = std::floor(height);
        const uint32_t index = CellIndex(layer);
        const double a = LayerValue(index, seed);
        const double edge = (height - layer) - (1.0 - edgeRatio);
        if (edge <= 0.0)
        {
            return {a, {}};
        }
        const double u = std::min(edge / edgeRatio, 1.0);
        const double gap = LayerValue(index + 1, seed) - a;
        const double slope = gap * 6.0 * u * (1.0 - u) / (edgeRatio * thickness);
        return {a + gap * u * u * (3.0 - 2.0 * u), {0.0, slope, 0.0}};
    }
} // namespace NorvesLib::Tools::AssetCook
