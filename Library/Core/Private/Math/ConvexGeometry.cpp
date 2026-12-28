#include "Math/ConvexGeometry.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Math
{
namespace
{
    struct Double3
    {
        double x, y, z;
    };

    bool IsFinite(const Vector3& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    Double3 ToDouble(const Vector3& v)
    {
        return {v.x, v.y, v.z};
    }

    bool ToFloat(const Double3& v, Vector3& out)
    {
        if (!(std::abs(v.x) <= FLT_MAX && std::abs(v.y) <= FLT_MAX && std::abs(v.z) <= FLT_MAX))
        {
            return false;
        }
        out = Vector3(static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z));
        return true;
    }

    double Dot(const Double3& a, const Double3& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    Double3 Cross(const Double3& a, const Double3& b)
    {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    }

    double Length(const Double3& v)
    {
        return std::sqrt(Dot(v, v));
    }

    Double3 ApplyLinear(const Double3 (&columns)[3], const Vector3& v)
    {
        return {
            columns[0].x * v.x + columns[1].x * v.y + columns[2].x * v.z,
            columns[0].y * v.x + columns[1].y * v.y + columns[2].y * v.z,
            columns[0].z * v.x + columns[1].z * v.y + columns[2].z * v.z};
    }

    float RoundUp(double value)
    {
        constexpr float infinity = std::numeric_limits<float>::infinity();
        if (std::abs(value) > FLT_MAX)
        {
            return value < 0.0 ? -infinity : infinity;
        }
        const float rounded = static_cast<float>(value);
        return rounded < value ? std::nextafter(rounded, infinity) : rounded;
    }

    float RoundDown(double value)
    {
        return -RoundUp(-value);
    }

    // 点 p を direction へ射影するときの、倍精度の丸め誤差の上限。
    double ProjectionError(const Double3& p, const Double3& direction)
    {
        return 4.0 * DBL_EPSILON
            * (std::abs(p.x * direction.x) + std::abs(p.y * direction.y) + std::abs(p.z * direction.z));
    }

    struct Projection
    {
        double Min;
        double Max;
        double MaxError;

        bool HasThickness() const
        {
            return Max - Min > 2.0 * MaxError;
        }
    };

    Projection Project(const ConvexHull& hull, const Double3& normal)
    {
        const Double3 firstVertex = ToDouble(hull.GetVertex(0));
        const double first = Dot(normal, firstVertex);
        Projection range{first, first, ProjectionError(firstVertex, normal)};
        for (uint32_t i = 1; i < hull.GetVertexCount(); ++i)
        {
            const Double3 vertex = ToDouble(hull.GetVertex(i));
            const double value = Dot(normal, vertex);
            range.Min = std::min(range.Min, value);
            range.Max = std::max(range.Max, value);
            range.MaxError = std::max(range.MaxError, ProjectionError(vertex, normal));
        }
        return range;
    }

    uint32_t SupportIndex(const ConvexHull& hull, const Double3& normal)
    {
        uint32_t best = 0;
        double maximum = Dot(normal, ToDouble(hull.GetVertex(0)));
        for (uint32_t i = 1; i < hull.GetVertexCount(); ++i)
        {
            const double value = Dot(normal, ToDouble(hull.GetVertex(i)));
            if (value > maximum)
            {
                best = i;
                maximum = value;
            }
        }
        return best;
    }

    bool ValidatePlane(const ConvexHull& hull, const Plane& plane, double maxCoordinate)
    {
        if (!IsFinite(plane.Normal) || !std::isfinite(plane.Distance))
        {
            return false;
        }
        const Double3 normal = ToDouble(plane.Normal);
        if (std::abs(Length(normal) - 1.0) > 1e-3)
        {
            return false;
        }

        const double tolerance = maxCoordinate * 1e-4 + 1e-6;
        const Projection range = Project(hull, normal);
        if (std::abs(range.Max - plane.Distance) > tolerance || !range.HasThickness())
        {
            return false;
        }

        uint32_t touching = 0;
        for (uint32_t i = 0; i < hull.GetVertexCount(); ++i)
        {
            if (range.Max - Dot(normal, ToDouble(hull.GetVertex(i))) <= tolerance)
            {
                ++touching;
                if (touching == 3)
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool MakePlane(const ConvexHull& hull, const Double3& normal, Plane& out)
    {
        const double length = Length(normal);
        if (length == 0.0 || !std::isfinite(length))
        {
            return false;
        }

        // Plane のコンストラクタによる単精度の再正規化を避け、保存する法線で支持値を求める。
        if (!ToFloat({normal.x / length, normal.y / length, normal.z / length}, out.Normal))
        {
            return false;
        }
        const Projection range = Project(hull, ToDouble(out.Normal));
        out.Distance = RoundUp(range.Max);
        return range.HasThickness() && std::isfinite(out.Distance);
    }
} // namespace

void ConvexHull::AddVertex(const Vector3& vertex)
{
    if (m_VertexCount == 0)
    {
        m_LocalBounds = AABB(vertex, vertex);
    }
    else
    {
        m_LocalBounds.Expand(vertex);
    }
    m_Vertices[m_VertexCount++] = vertex;
}

bool ConvexHull::Create(const Vector3* vertices, uint32_t vertexCount,
                        const Plane* planes, uint32_t planeCount, ConvexHull& out)
{
    if (!vertices || !planes || vertexCount < 4 || vertexCount > MaxVertexCount
        || planeCount < 4 || planeCount > MaxPlaneCount)
    {
        return false;
    }

    ConvexHull result;
    for (uint32_t i = 0; i < vertexCount; ++i)
    {
        if (!IsFinite(vertices[i]))
        {
            return false;
        }
        result.AddVertex(vertices[i]);
    }

    const double maxCoordinate = result.GetMaxExtent();
    for (uint32_t i = 0; i < planeCount; ++i)
    {
        if (!ValidatePlane(result, planes[i], maxCoordinate)
            || !MakePlane(result, ToDouble(planes[i].Normal), result.m_Planes[i]))
        {
            return false;
        }
    }
    result.m_PlaneCount = planeCount;
    out = result;
    return true;
}

bool ConvexHull::Transform(const ConvexHull& source, const Vector3& translation,
                           const Vector3 (&axes)[3], ConvexHull& out)
{
    if (!source.IsValid() || !IsFinite(translation)
        || !IsFinite(axes[0]) || !IsFinite(axes[1]) || !IsFinite(axes[2]))
    {
        return false;
    }

    const Double3 a[3] = {ToDouble(axes[0]), ToDouble(axes[1]), ToDouble(axes[2])};
    const Double3 cofactors[3] = {Cross(a[1], a[2]), Cross(a[2], a[0]), Cross(a[0], a[1])};

    ConvexHull result;
    const Double3 center = ApplyLinear(a, source.m_Center);
    if (!ToFloat({center.x + translation.x, center.y + translation.y, center.z + translation.z}, result.m_Center))
    {
        return false;
    }
    for (uint32_t i = 0; i < source.m_VertexCount; ++i)
    {
        Vector3 vertex;
        if (!ToFloat(ApplyLinear(a, source.m_Vertices[i]), vertex))
        {
            return false;
        }
        result.AddVertex(vertex);
    }
    const AABB bounds = result.GetBounds();
    if (!IsFinite(bounds.Min) || !IsFinite(bounds.Max))
    {
        return false;
    }

    for (uint32_t i = 0; i < source.m_PlaneCount; ++i)
    {
        const Vector3& sourceNormal = source.m_Planes[i].Normal;
        const uint32_t index = SupportIndex(source, ToDouble(sourceNormal));
        Double3 normal = ApplyLinear(cofactors, sourceNormal);
        const Projection range = Project(result, normal);
        const double value = Dot(normal, ToDouble(result.GetVertex(index)));

        // 余因子行列には行列式の符号が掛かるため、元の面に触れていた頂点が変換後も触れる側を外向きとする。
        // 鏡映の場合も、行列式が丸め誤差に埋もれる場合も、この頂点から向きを決められる。
        if (range.Max - value > value - range.Min)
        {
            normal = {-normal.x, -normal.y, -normal.z};
        }
        if (!MakePlane(result, normal, result.m_Planes[i]))
        {
            return false;
        }
    }
    result.m_PlaneCount = source.m_PlaneCount;
    out = result;
    return true;
}

AABB ConvexHull::GetBounds() const
{
    const Double3 center = ToDouble(m_Center);
    const Vector3& lower = m_LocalBounds.Min;
    const Vector3& upper = m_LocalBounds.Max;
    return AABB(
        Vector3(RoundDown(center.x + lower.x), RoundDown(center.y + lower.y), RoundDown(center.z + lower.z)),
        Vector3(RoundUp(center.x + upper.x), RoundUp(center.y + upper.y), RoundUp(center.z + upper.z)));
}

float ConvexHull::GetMaxExtent() const
{
    const Vector3& lower = m_LocalBounds.Min;
    const Vector3& upper = m_LocalBounds.Max;
    return std::max({-lower.x, -lower.y, -lower.z, upper.x, upper.y, upper.z});
}

bool RayIntersectsConvexHull(const Ray& ray, const ConvexHull& hull, double& outDistance, Vector3& outNormal)
{
    if (!hull.IsValid() || !IsFinite(ray.Origin) || !IsFinite(ray.Direction))
    {
        return false;
    }

    const Double3 center = ToDouble(hull.GetCenter());
    const Double3 origin{ray.Origin.x - center.x, ray.Origin.y - center.y, ray.Origin.z - center.z};
    const Double3 direction = ToDouble(ray.Direction);
    double tNear = 0.0;
    double tFar = std::numeric_limits<double>::infinity();
    Vector3 entryNormal;
    for (uint32_t i = 0; i < hull.GetPlaneCount(); ++i)
    {
        const Plane& plane = hull.GetPlane(i);
        const Double3 normal = ToDouble(plane.Normal);
        const double offset = plane.Distance - Dot(normal, origin);
        const double delta = Dot(normal, direction);
        if (delta == 0.0)
        {
            if (offset < 0.0)
            {
                return false;
            }
            continue;
        }

        // 内側の条件は t * delta <= offset。入る面は下限、出る面は上限を決める。
        const double t = offset / delta;
        if (delta < 0.0)
        {
            if (t > tNear)
            {
                tNear = t;
                entryNormal = plane.Normal;
            }
        }
        else
        {
            tFar = std::min(tFar, t);
        }
        if (tNear > tFar)
        {
            return false;
        }
    }

    outDistance = tNear;
    outNormal = entryNormal;
    return true;
}

namespace
{
    Double3 operator+(const Double3& a, const Double3& b)
    {
        return {a.x + b.x, a.y + b.y, a.z + b.z};
    }

    Double3 operator-(const Double3& a, const Double3& b)
    {
        return {a.x - b.x, a.y - b.y, a.z - b.z};
    }

    Double3 operator*(const Double3& v, double factor)
    {
        return {v.x * factor, v.y * factor, v.z * factor};
    }

    Double3 operator/(const Double3& v, double divisor)
    {
        return {v.x / divisor, v.y / divisor, v.z / divisor};
    }

    double MaxComponentMagnitude(const Double3& v)
    {
        return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    }

    // すべての点は対象の凸包の中心を原点とする。
    struct CoreShape
    {
        Double3 m_Points[ConvexHull::MaxVertexCount];
        uint32_t m_Count;
        double m_Radius;
        double m_Error; // 点の組み立てで生じる、座標の大きさに比例しない誤差の上限。
    };

    CoreShape MakeCore(const Capsule& capsule, const Double3& origin)
    {
        const Double3 a = ToDouble(capsule.PointA) - origin;
        const Double3 b = ToDouble(capsule.PointB) - origin;
        const bool bPoint = a.x == b.x && a.y == b.y && a.z == b.z;
        return {{a, b}, bPoint ? 1u : 2u, capsule.Radius, 0.0};
    }

    CoreShape MakeCore(const Sphere& sphere, const Double3& origin)
    {
        return {{ToDouble(sphere.Center) - origin}, 1, sphere.Radius, 0.0};
    }

    CoreShape MakeCore(const OBB& box, const Double3& origin)
    {
        const Double3 center = ToDouble(box.Center) - origin;
        const Double3 x = ToDouble(box.Axes[0]) * box.HalfExtents.x;
        const Double3 y = ToDouble(box.Axes[1]) * box.HalfExtents.y;
        const Double3 z = ToDouble(box.Axes[2]) * box.HalfExtents.z;
        CoreShape shape{};
        shape.m_Count = 8;
        shape.m_Error = 4.0 * DBL_EPSILON
            * (MaxComponentMagnitude(center) + box.HalfExtents.x + box.HalfExtents.y + box.HalfExtents.z);
        for (uint32_t i = 0; i < shape.m_Count; ++i)
        {
            shape.m_Points[i] = center + x * ((i & 1) ? 1.0 : -1.0)
                + y * ((i & 2) ? 1.0 : -1.0) + z * ((i & 4) ? 1.0 : -1.0);
        }
        return shape;
    }

    CoreShape MakeCore(const ConvexHull& hull, const Double3& origin)
    {
        const Double3 offset = ToDouble(hull.GetCenter()) - origin;
        CoreShape shape{};
        shape.m_Count = hull.GetVertexCount();
        shape.m_Error = DBL_EPSILON * MaxComponentMagnitude(offset);
        for (uint32_t i = 0; i < shape.m_Count; ++i)
        {
            shape.m_Points[i] = offset + ToDouble(hull.GetVertex(i));
        }
        return shape;
    }

    double CoreScale(const CoreShape& shape)
    {
        double scale = 1e-3;
        for (uint32_t i = 0; i < shape.m_Count; ++i)
        {
            scale = std::max(scale, MaxComponentMagnitude(shape.m_Points[i]));
        }
        return scale;
    }

    double ProjectionError(const CoreShape& shape, const Double3& p, const Double3& direction)
    {
        const double magnitude = std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z);
        return ProjectionError(p, direction) + shape.m_Error * magnitude;
    }

    // a が b から direction の正の側へ離れていることを、丸め誤差の上限を差し引いて確かめる。
    bool IsSeparated(const CoreShape& a, const CoreShape& b, const Double3& direction)
    {
        double minA = DBL_MAX;
        for (uint32_t i = 0; i < a.m_Count; ++i)
        {
            const Double3& p = a.m_Points[i];
            minA = std::min(minA, Dot(p, direction) - ProjectionError(a, p, direction));
        }
        double maxB = -DBL_MAX;
        for (uint32_t i = 0; i < b.m_Count; ++i)
        {
            const Double3& p = b.m_Points[i];
            maxB = std::max(maxB, Dot(p, direction) + ProjectionError(b, p, direction));
        }
        return minA > maxB;
    }

    uint32_t SupportIndex(const CoreShape& shape, const Double3& direction)
    {
        uint32_t best = 0;
        for (uint32_t i = 1; i < shape.m_Count; ++i)
        {
            if (Dot(shape.m_Points[i] - shape.m_Points[best], direction) > 0.0)
            {
                best = i;
            }
        }
        return best;
    }

    struct SupportPoint
    {
        Double3 m_V;
        uint32_t m_IndexA;
        uint32_t m_IndexB;
    };

    SupportPoint Support(const CoreShape& a, const CoreShape& b, const Double3& direction)
    {
        const uint32_t i = SupportIndex(a, direction);
        const uint32_t j = SupportIndex(b, direction * -1.0);
        return {a.m_Points[i] - b.m_Points[j], i, j};
    }

    // 原点を含まない単体の最近点は高々三つの頂点で表せる。
    struct ClosestFeature
    {
        Double3 m_V;
        SupportPoint m_Points[3];
        double m_Weights[3];
        uint32_t m_Count;
    };

    ClosestFeature ClosestOnSegment(const SupportPoint& a, const SupportPoint& b)
    {
        const Double3 edge = b.m_V - a.m_V;
        const double projection = -Dot(a.m_V, edge);
        if (projection <= 0.0)
        {
            return {a.m_V, {a}, {1.0}, 1};
        }
        const double squared = Dot(edge, edge);
        if (projection >= squared)
        {
            return {b.m_V, {b}, {1.0}, 1};
        }
        const double t = projection / squared;
        Double3 v = a.m_V + edge * t;
        // 辺が長く隙間が小さいと、丸めで最近点の向きが辺と直交せず、端が手前に見えるため補正する。
        v = v - edge * (Dot(v, edge) / squared);
        return {v, {a, b}, {1.0 - t, t}, 2};
    }

    void KeepClosest(ClosestFeature& best, const ClosestFeature& candidate)
    {
        if (best.m_Count == 0 || Dot(candidate.m_V, candidate.m_V) < Dot(best.m_V, best.m_V))
        {
            best = candidate;
        }
    }

    ClosestFeature ClosestOnTriangle(const SupportPoint& a, const SupportPoint& b, const SupportPoint& c)
    {
        const Double3 ab = b.m_V - a.m_V;
        const Double3 ac = c.m_V - a.m_V;
        const Double3 normal = Cross(ab, ac);
        // 原点の射影が三辺の内側にあれば、符号付き面積の比がそのまま重みになる。
        const double wa = Dot(Cross(b.m_V - c.m_V, c.m_V), normal);
        const double wb = Dot(Cross(ac, a.m_V), normal);
        const double wc = Dot(Cross(a.m_V, ab), normal);
        if (wa > 0.0 && wb > 0.0 && wc > 0.0)
        {
            const double sum = wa + wb + wc;
            const Double3 unit = normal / Length(normal);
            const Double3 projected = unit * Dot(unit, a.m_V);
            return {projected, {a, b, c}, {wa / sum, wb / sum, wc / sum}, 3};
        }

        // 射影が外側か辺上にある場合と、面積が 0 の場合は三辺の端点も含めて比べる。
        ClosestFeature best = ClosestOnSegment(a, b);
        KeepClosest(best, ClosestOnSegment(b, c));
        KeepClosest(best, ClosestOnSegment(c, a));
        return best;
    }

    bool ContainsOrigin(const ClosestFeature& triangle, const SupportPoint& w, ClosestFeature& closest)
    {
        const SupportPoint points[] = {triangle.m_Points[0], triangle.m_Points[1], triangle.m_Points[2], w};
        for (uint32_t i = 0; i < 4; ++i)
        {
            const SupportPoint& a = points[i];
            const SupportPoint& b = points[(i + 1) % 4];
            const SupportPoint& c = points[(i + 2) % 4];
            const SupportPoint& opposite = points[(i + 3) % 4];
            const Double3 normal = Cross(b.m_V - a.m_V, c.m_V - a.m_V);
            const double side = Dot(normal, opposite.m_V - a.m_V);
            const double origin = -Dot(normal, a.m_V);
            // 対頂点と原点が面の反対側なら候補。体積が 0 のときも面を調べる。
            if (side == 0.0 || (side > 0.0 ? origin < 0.0 : origin > 0.0))
            {
                KeepClosest(closest, ClosestOnTriangle(a, b, c));
            }
        }
        return closest.m_Count == 0;
    }

    ClosestFeature FindClosest(const CoreShape& a, const CoreShape& b)
    {
        const SupportPoint first = Support(a, b, {1.0, 0.0, 0.0});
        ClosestFeature best{first.m_V, {first}, {1.0}, 1};
        for (uint32_t iteration = 0; iteration < 64; ++iteration)
        {
            const double squared = Dot(best.m_V, best.m_V);
            if (squared == 0.0)
            {
                return best;
            }

            const SupportPoint w = Support(a, b, best.m_V * -1.0);
            if (squared - Dot(best.m_V, w.m_V) <= 1e-12 * squared)
            {
                return best;
            }
            for (uint32_t i = 0; i < best.m_Count; ++i)
            {
                if (best.m_Points[i].m_IndexA == w.m_IndexA && best.m_Points[i].m_IndexB == w.m_IndexB)
                {
                    return best;
                }
            }

            ClosestFeature next{};
            if (best.m_Count == 1)
            {
                next = ClosestOnSegment(best.m_Points[0], w);
            }
            else if (best.m_Count == 2)
            {
                next = ClosestOnTriangle(best.m_Points[0], best.m_Points[1], w);
            }
            else if (ContainsOrigin(best, w, next))
            {
                return best;
            }
            if (Dot(next.m_V, next.m_V) >= squared)
            {
                return best;
            }
            best = next;
        }
        return best;
    }

    struct Separation
    {
        double m_Distance;
        Double3 m_Normal;
        Double3 m_PointA;
        Double3 m_PointB;
        double m_RawDistance = 0.0; // 丸め誤差の範囲内として 0 に直す前の距離。
    };

    Separation FromFeature(const CoreShape& a, const CoreShape& b, const ClosestFeature& feature,
                           double distance, const Double3& normal)
    {
        Separation result{distance, normal, {}, {}};
        for (uint32_t i = 0; i < feature.m_Count; ++i)
        {
            const SupportPoint& point = feature.m_Points[i];
            result.m_PointA = result.m_PointA + a.m_Points[point.m_IndexA] * feature.m_Weights[i];
            result.m_PointB = result.m_PointB + b.m_Points[point.m_IndexB] * feature.m_Weights[i];
        }
        return result;
    }

    Separation PlanePenetration(const CoreShape& a, const CoreShape& b, const ConvexHull& hull)
    {
        Separation best{-DBL_MAX, {}, {}, {}};
        for (uint32_t i = 0; i < hull.GetPlaneCount(); ++i)
        {
            const Plane& plane = hull.GetPlane(i);
            const Double3 outward = ToDouble(plane.Normal);
            const double length = Length(outward);
            const Double3 normal = outward / -length;
            if (a.m_Count == 1)
            {
                const Double3 point = a.m_Points[0];
                const double depth = (plane.Distance - Dot(outward, point)) / length;
                if (-depth > best.m_Distance)
                {
                    best = {-depth, normal, point, point - normal * depth};
                }
            }
            else
            {
                const SupportPoint w = Support(a, b, normal);
                const double depth = Dot(normal, w.m_V);
                if (-depth > best.m_Distance)
                {
                    best = {-depth, normal, a.m_Points[w.m_IndexA], b.m_Points[w.m_IndexB]};
                }
            }
        }
        return best;
    }

    bool SeedTetrahedron(const CoreShape& a, const CoreShape& b, SupportPoint* vertices)
    {
        constexpr Double3 axes[] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
        double longest = 0.0;
        for (const Double3& direction : axes)
        {
            const SupportPoint high = Support(a, b, direction);
            const SupportPoint low = Support(a, b, direction * -1.0);
            const Double3 edge = high.m_V - low.m_V;
            const double squared = Dot(edge, edge);
            if (squared > longest)
            {
                vertices[0] = high;
                vertices[1] = low;
                longest = squared;
            }
        }
        if (longest == 0.0)
        {
            return false;
        }
        const Double3 start = vertices[0].m_V;
        const Double3 axis = vertices[1].m_V - start;

        // 直線から最も遠い頂点差は、直線からその点へ向かう方向の支持点でもある。
        // 直線までの距離の比較には共通の軸長を掛けたままの外積を使う。
        double farthest = 0.0;
        for (uint32_t i = 0; i < a.m_Count; ++i)
        {
            for (uint32_t j = 0; j < b.m_Count; ++j)
            {
                const Double3 v = a.m_Points[i] - b.m_Points[j];
                const Double3 cross = Cross(axis, v - start);
                const double squared = Dot(cross, cross);
                if (squared > farthest)
                {
                    vertices[2] = {v, i, j};
                    farthest = squared;
                }
            }
        }
        if (farthest == 0.0)
        {
            return false;
        }

        const Double3 normal = Cross(axis, vertices[2].m_V - start);
        const SupportPoint positive = Support(a, b, normal);
        const SupportPoint negative = Support(a, b, normal * -1.0);
        const double above = Dot(normal, positive.m_V - start);
        const double below = Dot(normal, start - negative.m_V);
        vertices[3] = above > below ? positive : negative;
        return std::max(above, below) > 0.0;
    }

    struct EpaFace
    {
        uint32_t m_Indices[3];
        Double3 m_Normal;
        double m_Distance;
    };

    bool MakeFace(const SupportPoint* vertices, uint32_t i, uint32_t j, uint32_t k, EpaFace& face)
    {
        const Double3 origin = vertices[i].m_V;
        const Double3 cross = Cross(vertices[j].m_V - origin, vertices[k].m_V - origin);
        const double length = Length(cross);
        if (length == 0.0)
        {
            return false;
        }
        const Double3 normal = cross / length;
        face = {{i, j, k}, normal, Dot(normal, origin)};
        return true;
    }

    constexpr uint32_t EpaIterations = 128;
    constexpr uint32_t EpaVertexLimit = 4 + EpaIterations;
    constexpr uint32_t EpaFaceLimit = 2 * EpaVertexLimit - 4;

    struct Edge
    {
        uint32_t m_From;
        uint32_t m_To;
    };

    // 隣り合う可視面が共有する辺は逆向きで二度現れるので消す。
    bool AddBoundaryEdge(Edge* edges, uint32_t& count, uint32_t from, uint32_t to)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            if (edges[i].m_From == to && edges[i].m_To == from)
            {
                edges[i] = edges[--count];
                return true;
            }
        }
        if (count == EpaFaceLimit)
        {
            return false;
        }
        edges[count++] = {from, to};
        return true;
    }

    bool ExpandPolytope(const SupportPoint* vertices, uint32_t index, EpaFace* faces, uint32_t& faceCount,
                        double scale)
    {
        Edge edges[EpaFaceLimit];
        uint32_t edgeCount = 0;
        uint32_t kept = 0;
        for (uint32_t i = 0; i < faceCount; ++i)
        {
            const EpaFace& face = faces[i];
            const uint32_t* ids = face.m_Indices;
            // 同一平面上の点を内積の丸めだけで可視と判定しない。
            if (Dot(face.m_Normal, vertices[index].m_V - vertices[ids[0]].m_V) <= 16.0 * DBL_EPSILON * scale)
            {
                faces[kept++] = face;
                continue;
            }
            for (uint32_t j = 0; j < 3; ++j)
            {
                if (!AddBoundaryEdge(edges, edgeCount, ids[j], ids[(j + 1) % 3]))
                {
                    return false;
                }
            }
        }
        if (edgeCount < 3 || kept + edgeCount > EpaFaceLimit)
        {
            return false;
        }

        // 境界が一周で閉じることを確かめる。消した面の辺の向きは残った面と逆なので、
        // その順に両端、新しい支持点を並べると新しい面も外向きになる。
        for (uint32_t i = 0; i < edgeCount; ++i)
        {
            if (i > 0)
            {
                const uint32_t next = edges[i - 1].m_To;
                uint32_t j = i;
                while (j < edgeCount && edges[j].m_From != next)
                {
                    ++j;
                }
                if (j == edgeCount || next == edges[0].m_From)
                {
                    return false;
                }
                std::swap(edges[i], edges[j]);
            }
            if (!MakeFace(vertices, edges[i].m_From, edges[i].m_To, index, faces[kept++]))
            {
                return false;
            }
        }
        faceCount = kept;
        return edges[edgeCount - 1].m_To == edges[0].m_From;
    }

    Separation EpaPenetration(const CoreShape& a, const CoreShape& b, const ConvexHull& hull, double scale)
    {
        SupportPoint vertices[EpaVertexLimit];
        EpaFace faces[EpaFaceLimit];
        if (!SeedTetrahedron(a, b, vertices))
        {
            return PlanePenetration(a, b, hull);
        }

        uint32_t faceCount = 4;
        for (uint32_t i = 0; i < faceCount; ++i)
        {
            const uint32_t j = (i + 1) % 4;
            const uint32_t k = (i + 2) % 4;
            const Double3 opposite = vertices[(i + 3) % 4].m_V - vertices[i].m_V;
            EpaFace& face = faces[i];
            if (!MakeFace(vertices, i, j, k, face))
            {
                return PlanePenetration(a, b, hull);
            }
            if (Dot(face.m_Normal, opposite) > 0.0)
            {
                std::swap(face.m_Indices[1], face.m_Indices[2]);
                face.m_Normal = face.m_Normal * -1.0;
                face.m_Distance = -face.m_Distance;
            }
        }

        const double tolerance = 1e-10 * scale;
        Separation best{-DBL_MAX, {}, {}, {}};
        for (uint32_t iteration = 0; iteration < EpaIterations; ++iteration)
        {
            // 原点が最初の四面体の外でも、原点から見える面の符号付き距離は負になる。
            // 最小の面を広げれば、原点が外にある間はそのような面が先に選ばれる。
            uint32_t nearest = 0;
            for (uint32_t i = 1; i < faceCount; ++i)
            {
                if (faces[i].m_Distance < faces[nearest].m_Distance)
                {
                    nearest = i;
                }
            }

            const EpaFace& face = faces[nearest];
            const SupportPoint w = Support(a, b, face.m_Normal);
            const double height = Dot(w.m_V, face.m_Normal);
            if (height < 0.0 && IsSeparated(a, b, face.m_Normal * -1.0))
            {
                return {-height, face.m_Normal, a.m_Points[w.m_IndexA], b.m_Points[w.m_IndexB]};
            }
            // A を法線の逆向きに支持値だけ動かせば、差の全点の法線方向の成分は 0 以下になる。
            // 反復や配列の上限、面や境界の退化で止まっても、最小の支持値で引き離せる。
            if (-height > best.m_Distance)
            {
                best = {-height, face.m_Normal, a.m_Points[w.m_IndexA], b.m_Points[w.m_IndexB]};
            }
            if (height - face.m_Distance <= tolerance)
            {
                // 同じ平面が複数の三角形に分かれていても、射影を含む三角形から証人点を取る。
                ClosestFeature closest{};
                uint32_t selected = nearest;
                for (uint32_t i = 0; i < faceCount; ++i)
                {
                    if (faces[i].m_Distance - face.m_Distance > tolerance)
                    {
                        continue;
                    }
                    // 原点が稜や頂点にあると、まだ広がる別の面も距離 0 になり得る。
                    const Double3& normal = faces[i].m_Normal;
                    if (i != nearest && Dot(Support(a, b, normal).m_V, normal) - faces[i].m_Distance > tolerance)
                    {
                        continue;
                    }
                    const uint32_t* ids = faces[i].m_Indices;
                    const ClosestFeature candidate = ClosestOnTriangle(
                        vertices[ids[0]], vertices[ids[1]], vertices[ids[2]]);
                    if (closest.m_Count == 0 || Dot(candidate.m_V, candidate.m_V) < Dot(closest.m_V, closest.m_V))
                    {
                        closest = candidate;
                        selected = i;
                    }
                }
                return FromFeature(a, b, closest, -std::max(0.0, faces[selected].m_Distance), faces[selected].m_Normal);
            }

            const uint32_t index = 4 + iteration;
            vertices[index] = w;
            if (!ExpandPolytope(vertices, index, faces, faceCount, scale))
            {
                break;
            }
        }
        return best;
    }

    Separation FindPenetration(const CoreShape& a, const CoreShape& b, const ConvexHull& hull, double scale)
    {
        if (a.m_Count == 1)
        {
            // 平面は単精度に丸めてあり、表面近くでは誤差が隙間を上回るため、深い点にだけ使う。
            const Separation plane = PlanePenetration(a, b, hull);
            if (plane.m_Distance < -1e-6 * scale)
            {
                return plane;
            }
        }
        return EpaPenetration(a, b, hull, scale);
    }

    Separation Query(const CoreShape& a, const CoreShape& b, const ConvexHull& hull)
    {
        const ClosestFeature closest = FindClosest(a, b);
        Separation result;
        if (IsSeparated(a, b, closest.m_V))
        {
            const double distance = Length(closest.m_V);
            result = FromFeature(a, b, closest, distance, closest.m_V / -distance);
        }
        else
        {
            const double scale = std::max(CoreScale(a), CoreScale(b));
            result = FindPenetration(a, b, hull, scale);
            if (result.m_Distance > 0.0)
            {
                if (IsSeparated(a, b, result.m_Normal * -1.0))
                {
                    result = FromFeature(a, b, closest, result.m_Distance, result.m_Normal);
                }
                else
                {
                    result.m_Distance = 0.0;
                }
            }
        }
        result.m_Distance -= a.m_Radius;
        result.m_RawDistance = result.m_Distance;
        if (a.m_Radius > 0.0)
        {
            // 半径を引いた残りが射影の丸め誤差の範囲内なら、正負を問わず接触（距離 0）とする。
            const SupportPoint support = Support(a, b, result.m_Normal);
            const double error = ProjectionError(a, a.m_Points[support.m_IndexA], result.m_Normal)
                + ProjectionError(b, b.m_Points[support.m_IndexB], result.m_Normal)
                + 4.0 * DBL_EPSILON * a.m_Radius;
            if (std::abs(result.m_Distance) <= error)
            {
                result.m_Distance = 0.0;
            }
        }
        result.m_PointA = result.m_PointA + result.m_Normal * a.m_Radius;
        return result;
    }

    Vector3 ToVector(const Double3& v)
    {
        return Vector3(static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z));
    }

    template<typename Shape>
    bool HullContact(const Shape& a, const ConvexHull& b, GeometryContact& outContact)
    {
        const Double3 origin = ToDouble(b.GetCenter());
        const Separation result = Query(MakeCore(a, origin), MakeCore(b, origin), b);
        if (result.m_Distance > 0.0)
        {
            return false;
        }
        outContact.Normal = ToVector(result.m_Normal);
        outContact.Depth = static_cast<float>(std::max(0.0, -result.m_Distance));
        outContact.Point = ToVector(origin + (result.m_PointA + result.m_PointB) * 0.5);
        return true;
    }

    template<typename Shape>
    GeometrySeparation HullSeparation(const Shape& a, const ConvexHull& b)
    {
        const Double3 origin = ToDouble(b.GetCenter());
        const Separation result = Query(MakeCore(a, origin), MakeCore(b, origin), b);
        return {static_cast<float>(result.m_Distance), ToVector(result.m_Normal),
                ToVector(origin + result.m_PointA), ToVector(origin + result.m_PointB), result.m_Distance <= 0.0};
    }

    GeometrySweepHit SweepResult(EGeometrySweepResult status, double distance, const Separation& separation,
                                 const Double3& origin, bool bInitial = false)
    {
        GeometrySweepHit hit;
        hit.Result = status;
        hit.Distance = RoundDown(distance);
        const double depth = bInitial ? std::max(0.0, -separation.m_Distance) : 0.0;
        if (depth > FLT_MAX || !ToFloat(origin + separation.m_PointB, hit.Point))
        {
            hit.Result = EGeometrySweepResult::InvalidArgument;
            return hit;
        }
        hit.Normal = ToVector(separation.m_Normal * -1.0);
        hit.bStartPenetrating = bInitial;
        hit.Depth = static_cast<float>(depth);
        return hit;
    }
} // namespace

bool ComputeContact(const Sphere& a, const ConvexHull& b, GeometryContact& outContact)
{
    return HullContact(a, b, outContact);
}

bool ComputeContact(const OBB& a, const ConvexHull& b, GeometryContact& outContact)
{
    return HullContact(a, b, outContact);
}

bool ComputeContact(const Capsule& a, const ConvexHull& b, GeometryContact& outContact)
{
    return HullContact(a, b, outContact);
}

bool ComputeContact(const ConvexHull& a, const ConvexHull& b, GeometryContact& outContact)
{
    return HullContact(a, b, outContact);
}

GeometrySeparation ComputeSeparation(const Sphere& a, const ConvexHull& b)
{
    return HullSeparation(a, b);
}

GeometrySeparation ComputeSeparation(const OBB& a, const ConvexHull& b)
{
    return HullSeparation(a, b);
}

GeometrySeparation ComputeSeparation(const Capsule& a, const ConvexHull& b)
{
    return HullSeparation(a, b);
}

GeometrySeparation ComputeSeparation(const ConvexHull& a, const ConvexHull& b)
{
    return HullSeparation(a, b);
}

GeometrySweepHit SweepSphere(const Sphere& a, const ConvexHull& b, const Vector3& direction,
                            float maxDistance, const GeometrySweepSettings& settings)
{
    return SweepCapsule(Capsule(a.Center, a.Center, a.Radius), b, direction, maxDistance, settings);
}

GeometrySweepHit SweepCapsule(const Capsule& a, const ConvexHull& b, const Vector3& direction,
                             float maxDistance, const GeometrySweepSettings& settings)
{
    GeometrySweepHit invalid;
    invalid.Result = EGeometrySweepResult::InvalidArgument;
    if (!b.IsValid() || !IsFinite(a.PointA) || !IsFinite(a.PointB) || !IsFinite(direction)
        || !std::isfinite(a.Radius) || a.Radius < 0.0f
        || !std::isfinite(maxDistance) || maxDistance < 0.0f
        || !std::isfinite(settings.DistanceTolerance) || settings.DistanceTolerance < 0.0f
        || !std::isfinite(settings.RelativeTolerance) || settings.RelativeTolerance < 0.0f
        || settings.MaxIterations == 0)
    {
        return invalid;
    }
    const Double3 delta = ToDouble(direction);
    const double length = Length(delta);
    if (maxDistance > 0.0f && length == 0.0)
    {
        return invalid;
    }

    const Double3 unit = length > 0.0 ? delta / length : Double3{};
    const Double3 origin = ToDouble(b.GetCenter());
    const CoreShape start = MakeCore(a, origin);
    const CoreShape target = MakeCore(b, origin);

    // 丸めで別の最近点が選ばれると、その座標から求めた許容幅が広がりすぎることがある。
    // そこで、凸包のどの表面点でも座標の絶対値の最大成分が下回らない値を使う。
    const AABB bounds = b.GetBounds();
    const double minScale = std::max<double>({0.0, bounds.Min.x, bounds.Min.y, bounds.Min.z,
                                             -bounds.Max.x, -bounds.Max.y, -bounds.Max.z});
    const double tolerance = std::max(static_cast<double>(settings.DistanceTolerance),
                                      settings.RelativeTolerance * minScale);
    const double targetScaleWithRadius = CoreScale(target) + a.Radius;
    CoreShape moved = start;
    const auto queryAt = [&](double distance, bool& bWithinTolerance)
    {
        for (uint32_t i = 0; i < moved.m_Count; ++i)
        {
            moved.m_Points[i] = start.m_Points[i] + unit * distance;
        }
        moved.m_Error = start.m_Error + DBL_EPSILON * distance;
        Separation result = Query(moved, target, b);
        if (result.m_RawDistance > tolerance)
        {
            result.m_Distance = result.m_RawDistance;
        }
        const double error = 16.0 * DBL_EPSILON * (CoreScale(moved) + targetScaleWithRadius + distance);
        bWithinTolerance = result.m_RawDistance + error <= tolerance;
        return result;
    };

    double distance = 0.0;
    double previousDistance = 0.0;
    Separation previous{};
    bool bPreviousWithinTolerance = false;
    for (uint32_t iteration = 0; iteration < settings.MaxIterations; ++iteration)
    {
        bool bWithinTolerance;
        const Separation separation = queryAt(distance, bWithinTolerance);
        if (separation.m_Distance <= 0.0 && !bWithinTolerance)
        {
            // 許容幅が計算誤差より小さく、接触を確定できない。
            return SweepResult(EGeometrySweepResult::IterationLimit, distance, separation, origin);
        }
        if (iteration == 0 && separation.m_Distance <= 0.0)
        {
            return settings.bReportStartOverlap
                ? SweepResult(EGeometrySweepResult::Hit, 0.0, separation, origin, true)
                : GeometrySweepHit{};
        }
        if (maxDistance == 0.0f)
        {
            return {};
        }

        if (separation.m_Distance == 0.0)
        {
            return SweepResult(EGeometrySweepResult::Hit, distance, separation, origin);
        }
        if (separation.m_Distance < 0.0)
        {
            // 接線の根は接触位置を越えないので、距離が負になるのは丸めの分だけ。
            // 離れている側の隙間が許容幅に収まるまで、区間を二分して接触位置を絞り込む。
            while (distance - previousDistance > 1e-6 || !bPreviousWithinTolerance)
            {
                const double midpoint = (previousDistance + distance) * 0.5;
                if (midpoint == previousDistance || midpoint == distance)
                {
                    return SweepResult(EGeometrySweepResult::IterationLimit, previousDistance, previous, origin);
                }
                bool bMiddleWithinTolerance;
                const Separation middle = queryAt(midpoint, bMiddleWithinTolerance);
                if (middle.m_Distance > 0.0)
                {
                    previousDistance = midpoint;
                    previous = middle;
                    bPreviousWithinTolerance = bMiddleWithinTolerance;
                }
                else
                {
                    distance = midpoint;
                }
            }
            return SweepResult(EGeometrySweepResult::Hit, previousDistance, previous, origin);
        }
        const double approach = Dot(unit, separation.m_Normal);
        if (approach <= 0.0)
        {
            return bPreviousWithinTolerance
                ? SweepResult(EGeometrySweepResult::Hit, previousDistance, previous, origin)
                : GeometrySweepHit{};
        }

        // 並進する凸形状の距離は移動量の凸関数で、接線の傾きは近づく速さの符号を反転した値。
        // 接線の根まで進んでも接触を越えない。浅い角度では許容内に入った後も距離を詰める。
        // 許容幅は掃引の間変わらない。Hit を返せるかは返す位置の隙間で決める。
        const double step = separation.m_Distance / approach;
        const double next = std::min(static_cast<double>(maxDistance), distance + step);
        if (bWithinTolerance && (step <= 1e-6 || next <= distance || iteration + 1 == settings.MaxIterations))
        {
            return SweepResult(EGeometrySweepResult::Hit, distance, separation, origin);
        }
        if (distance >= maxDistance)
        {
            return {};
        }
        if (next <= distance || iteration + 1 == settings.MaxIterations)
        {
            return SweepResult(EGeometrySweepResult::IterationLimit, distance, separation, origin);
        }
        previous = separation;
        previousDistance = distance;
        bPreviousWithinTolerance = bWithinTolerance;
        distance = next;
    }
    return invalid;
}

} // namespace NorvesLib::Math
