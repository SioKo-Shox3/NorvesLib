// 保護領域の配置と形を検査し、外接矩形と境界からの距離を倍精度で求める。
#include "Vegetation/ProtectionRegion.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        using Error = ProtectionRegionError;

        struct YawRotation
        {
            double Cos, Sin;
        };

        YawRotation GetYawRotation(float yaw)
        {
            constexpr double quarterTurn = std::numbers::pi / 2;
            constexpr double fullTurn = 2 * std::numbers::pi;
            // 持ち主の回転から atan2 で求めた向きには約 1e-7 rad の誤差があり、親子の回転を重ねると少し増える。
            constexpr double baseTolerance = 8 * std::numeric_limits<float>::epsilon();
            const double angle = static_cast<double>(yaw);
            // 1 周を超えると float の刻みが粗くなる。度とラジアンを float に丸める誤差は各々最大 |yaw| × ε / 2。
            // 幅を約 1.27 × |yaw| × ε に広げ、合計の |yaw| × ε を上回るようにする。
            const double tolerance = baseTolerance * std::max(1.0, std::abs(angle) / fullTurn);
            const double k = std::round(angle / quarterTurn);
            if (std::abs(angle - k * quarterTurn) <= tolerance)
            {
                constexpr YawRotation rotations[] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
                const int remainder = static_cast<int>(std::fmod(k, 4.0));
                return rotations[remainder < 0 ? remainder + 4 : remainder];
            }
            return {std::cos(angle), std::sin(angle)};
        }

        struct Point
        {
            double X, Z;

            Point(double x, double z) : X(x), Z(z)
            {
            }

            Point(const Math::Vector2& v) : X(v.x), Z(v.y)
            {
            }
        };

        double Cross(Point a, Point b, Point p)
        {
            return (b.X - a.X) * (p.Z - a.Z) - (b.Z - a.Z) * (p.X - a.X);
        }

        bool InBounds(Point a, Point b, Point p)
        {
            return p.X >= std::min(a.X, b.X) && p.X <= std::max(a.X, b.X) &&
                   p.Z >= std::min(a.Z, b.Z) && p.Z <= std::max(a.Z, b.Z);
        }

        bool Intersects(Point a, Point b, Point c, Point d)
        {
            const double abc = Cross(a, b, c);
            const double abd = Cross(a, b, d);
            const double cda = Cross(c, d, a);
            const double cdb = Cross(c, d, b);
            return (abc == 0 && InBounds(a, b, c)) || (abd == 0 && InBounds(a, b, d)) ||
                   (cda == 0 && InBounds(c, d, a)) || (cdb == 0 && InBounds(c, d, b)) ||
                   (abc * abd < 0 && cda * cdb < 0);
        }

        ProtectionRegionValidation ValidatePolygon(const Container::VariableArray<Math::Vector2>& points)
        {
            const size_t count = points.size();
            if (count < 3)
            {
                return {Error::TooFewPoints};
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y))
                {
                    return {Error::NonFinite, i};
                }
                if (points[i] == points[(i + 1) % count])
                {
                    return {Error::DuplicatePoint, i};
                }
            }

            double twiceArea = 0;
            for (size_t i = 0; i < count; ++i)
            {
                const size_t next = (i + 1) % count;
                const Point a = points[i];
                const Point b = points[next];
                const Point c = points[(i + 2) % count];
                twiceArea += Cross(points[0], a, b);

                // 隣の辺とは共通の端点でだけ接してよい。同一直線上で折り返すと一部が重なる。
                if (Cross(a, b, c) == 0 && (InBounds(a, b, c) || InBounds(b, c, a)))
                {
                    return {Error::SelfIntersection, i, next};
                }
                for (size_t j = i + 2; j < count; ++j)
                {
                    const size_t end = (j + 1) % count;
                    if (end != i && Intersects(a, b, points[j], points[end]))
                    {
                        return {Error::SelfIntersection, i, j};
                    }
                }
            }
            if (twiceArea == 0)
            {
                return {Error::ZeroArea};
            }
            return {};
        }

        double PolygonDistance(const Container::VariableArray<Math::Vector2>& points, Point p)
        {
            bool bInside = false;
            double distance = std::numeric_limits<double>::max();
            for (size_t i = 0; i < points.size(); ++i)
            {
                const Point a = points[i];
                const Point b = points[(i + 1) % points.size()];
                const double cross = Cross(a, b, p);
                if (cross == 0 && InBounds(a, b, p))
                {
                    return 0;
                }
                // +X 方向の半直線との交差を数える。頂点を二重に数えないよう Z の下端だけを含める。
                if ((a.Z > p.Z) != (b.Z > p.Z) && (cross > 0) == (b.Z > a.Z))
                {
                    bInside = !bInside;
                }

                const double dx = b.X - a.X;
                const double dz = b.Z - a.Z;
                const double projection = (p.X - a.X) * dx + (p.Z - a.Z) * dz;
                const double lengthSquared = dx * dx + dz * dz;
                if (projection <= 0 || projection >= lengthSquared)
                {
                    const Point end = projection <= 0 ? a : b;
                    distance = std::min(distance, std::hypot(p.X - end.X, p.Z - end.Z));
                }
                else
                {
                    distance = std::min(distance, std::abs(cross) / std::sqrt(lengthSquared));
                }
            }
            return bInside ? 0 : distance;
        }
    } // namespace

    ProtectionRegionValidation ValidateProtectionRegion(const ProtectionRegion& region)
    {
        if (!std::isfinite(region.CenterX) || !std::isfinite(region.CenterZ) || !std::isfinite(region.Yaw))
        {
            return {Error::InvalidPlacement};
        }
        if (region.Stage != ProtectionStage::Freeze && region.Stage != ProtectionStage::NoTrail)
        {
            return {Error::UnknownStage};
        }
        if (!std::isfinite(region.Falloff))
        {
            return {Error::NonFinite};
        }
        if (region.Falloff < 0)
        {
            return {Error::NegativeFalloff};
        }
        switch (region.Shape)
        {
        case ProtectionShape::Circle:
            if (!std::isfinite(region.Radius))
            {
                return {Error::NonFinite};
            }
            if (region.Radius <= 0)
            {
                return {Error::NonPositiveRadius};
            }
            return {};
        case ProtectionShape::Box:
            if (!std::isfinite(region.HalfExtentX) || !std::isfinite(region.HalfExtentZ))
            {
                return {Error::NonFinite};
            }
            if (region.HalfExtentX <= 0 || region.HalfExtentZ <= 0)
            {
                return {Error::NonPositiveExtent};
            }
            return {};
        case ProtectionShape::Polygon:
            return ValidatePolygon(region.Points);
        default:
            return {Error::UnknownShape};
        }
    }

    const char* GetProtectionRegionErrorName(ProtectionRegionError error)
    {
        switch (error)
        {
        case Error::None: return "None";
        case Error::UnknownShape: return "UnknownShape";
        case Error::UnknownStage: return "UnknownStage";
        case Error::NonFinite: return "NonFinite";
        case Error::NegativeFalloff: return "NegativeFalloff";
        case Error::NonPositiveRadius: return "NonPositiveRadius";
        case Error::NonPositiveExtent: return "NonPositiveExtent";
        case Error::TooFewPoints: return "TooFewPoints";
        case Error::DuplicatePoint: return "DuplicatePoint";
        case Error::SelfIntersection: return "SelfIntersection";
        case Error::ZeroArea: return "ZeroArea";
        case Error::InvalidPlacement: return "InvalidPlacement";
        }
        return "Unknown";
    }

    const char* GetProtectionRegionErrorDescription(ProtectionRegionError error)
    {
        switch (error)
        {
        case Error::None: return "誤りはありません。";
        case Error::UnknownShape: return "未対応の形です。";
        case Error::UnknownStage: return "未対応の保護段階です。";
        case Error::NonFinite: return "有限の値を指定してください。";
        case Error::NegativeFalloff: return "ぼかし幅は 0 以上にしてください。";
        case Error::NonPositiveRadius: return "半径は 0 より大きくしてください。";
        case Error::NonPositiveExtent: return "箱の半分の寸法は両軸とも 0 より大きくしてください。";
        case Error::TooFewPoints: return "多角形には 3 個以上の頂点が必要です。";
        case Error::DuplicatePoint: return "隣り合う頂点が同じ位置にあります。";
        case Error::SelfIntersection: return "多角形の辺が交差、接触、または重複しています。";
        case Error::ZeroArea: return "多角形の面積が 0 です。";
        case Error::InvalidPlacement:
            return "持ち主の位置か回転が正しくありません。位置の各成分は有限の値に、回転の長さは 0 より大きい有限の値にしてください。";
        }
        return "保護領域に不明な誤りがあります。";
    }

    float EvaluateProtectionCoverage(const ProtectionRegion& region, float x, float z)
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return 0;
        }
        const double dx = static_cast<double>(x) - region.CenterX;
        const double dz = static_cast<double>(z) - region.CenterZ;
        double distance;
        if (region.Shape == ProtectionShape::Circle)
        {
            distance = std::hypot(dx, dz) - region.Radius;
        }
        else
        {
            const auto [c, s] = GetYawRotation(region.Yaw);
            const Point local(dx * c - dz * s, dx * s + dz * c);
            if (region.Shape == ProtectionShape::Box)
            {
                const double ex = std::max(0.0, std::abs(local.X) - region.HalfExtentX);
                const double ez = std::max(0.0, std::abs(local.Z) - region.HalfExtentZ);
                distance = std::hypot(ex, ez);
            }
            else
            {
                distance = PolygonDistance(region.Points, local);
            }
        }
        if (distance <= 0)
        {
            return 1;
        }
        if (distance >= region.Falloff)
        {
            return 0;
        }
        const double t = distance / region.Falloff;
        return static_cast<float>(1 - t * t * (3 - 2 * t));
    }

    ProtectionBounds GetProtectionBounds(const ProtectionRegion& region)
    {
        const double x = region.CenterX;
        const double z = region.CenterZ;
        const double width = region.Falloff;
        if (region.Shape == ProtectionShape::Circle)
        {
            // 中心と半径がともに大きく差が小さいときも、ぼかし幅が消えないよう最後に広げる。
            const double radius = region.Radius;
            return {x - radius - width, z - radius - width, x + radius + width, z + radius + width};
        }

        const auto [c, s] = GetYawRotation(region.Yaw);
        if (region.Shape == ProtectionShape::Box)
        {
            const double ex = std::abs(c) * region.HalfExtentX + std::abs(s) * region.HalfExtentZ;
            const double ez = std::abs(s) * region.HalfExtentX + std::abs(c) * region.HalfExtentZ;
            return {x - ex - width, z - ez - width, x + ex + width, z + ez + width};
        }

        const double limit = std::numeric_limits<double>::max();
        ProtectionBounds bounds{limit, limit, -limit, -limit};
        for (const auto& point : region.Points)
        {
            const double px = x + (point.x * c + point.y * s);
            const double pz = z + (point.y * c - point.x * s);
            bounds.MinX = std::min(bounds.MinX, px);
            bounds.MinZ = std::min(bounds.MinZ, pz);
            bounds.MaxX = std::max(bounds.MaxX, px);
            bounds.MaxZ = std::max(bounds.MaxZ, pz);
        }
        return {bounds.MinX - width, bounds.MinZ - width, bounds.MaxX + width, bounds.MaxZ + width};
    }
} // namespace NorvesLib::Core::Vegetation
