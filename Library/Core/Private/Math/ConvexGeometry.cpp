#include "Math/ConvexGeometry.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>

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

    struct Projection
    {
        double Min;
        double Max;
    };

    Projection Project(const ConvexHull& hull, const Double3& normal)
    {
        const double first = Dot(normal, ToDouble(hull.GetVertex(0)));
        Projection range{first, first};
        for (uint32_t i = 1; i < hull.GetVertexCount(); ++i)
        {
            const double value = Dot(normal, ToDouble(hull.GetVertex(i)));
            range.Min = std::min(range.Min, value);
            range.Max = std::max(range.Max, value);
        }
        return range;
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
        if (std::abs(range.Max - plane.Distance) > tolerance || range.Max - range.Min <= maxCoordinate * 1e-7)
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
        return range.Max > range.Min && std::isfinite(out.Distance);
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
    const double determinant = Dot(a[0], cofactors[0]);
    if (std::abs(determinant) <= 1e-9 * Length(a[0]) * Length(a[1]) * Length(a[2]))
    {
        return false;
    }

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
        Double3 normal = ApplyLinear(cofactors, source.m_Planes[i].Normal);
        // 余因子行列には行列式の符号が掛かるため、鏡映時は法線を反転して外向きにする。
        if (determinant < 0.0)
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

} // namespace NorvesLib::Math
