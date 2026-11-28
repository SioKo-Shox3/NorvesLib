// コライダーと復号した散布個体の衝突形状を、焼き込み用の回転箱で覆う。
#include "AI/Navigation/NavStaticFootprints.h"

#include "Asset/CookedScatterFormat.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Container::VariableArray;
        using Math::Vector3;
        constexpr double kMinProjectedLength = 1.0e-6;

        bool IsFinite(const Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool IsPositive(double value)
        {
            return std::isfinite(value) && value > 0.0;
        }

        // 焼き込みが使う float に幅を戻すとき、丸めで障害物の端を切り落とさない。
        float RoundExtentUp(double extent)
        {
            const float rounded = static_cast<float>(extent);
            return rounded < extent ? std::nextafter(rounded, std::numeric_limits<float>::infinity()) : rounded;
        }

        bool AppendBox(const Vector3& center, float yaw, double halfX, double halfZ,
                       VariableArray<NavObstacleFootprint>& out)
        {
            constexpr double maxExtent = std::numeric_limits<float>::max();
            if (!IsFinite(center) || !std::isfinite(yaw) || !IsPositive(halfX) || !IsPositive(halfZ) ||
                halfX > maxExtent || halfZ > maxExtent)
            {
                return false;
            }
            out.push_back({center.x, center.z, RoundExtentUp(halfX), RoundExtentUp(halfZ), yaw});
            return true;
        }

        bool AppendCapsule(const Vector3& a, const Vector3& b, double radius, VariableArray<NavObstacleFootprint>& out)
        {
            if (!IsFinite(a) || !IsFinite(b) || !IsPositive(radius))
            {
                return false;
            }
            const Vector3 center(static_cast<float>((double(a.x) + b.x) * 0.5), 0.0f,
                                 static_cast<float>((double(a.z) + b.z) * 0.5));
            const double dx = double(b.x) - a.x;
            const double dz = double(b.z) - a.z;
            const double length = std::hypot(dx, dz);
            if (length <= kMinProjectedLength)
            {
                return AppendBox(center, 0.0f, radius, radius, out);
            }

            const float yaw = static_cast<float>(std::atan2(dx, dz));
            // 保存した中心と角度の丸め誤差も幅に含め、両端の円盤を覆う。
            const double sine = std::sin(double(yaw));
            const double cosine = std::cos(double(yaw));
            const double ax = double(a.x) - center.x, az = double(a.z) - center.z;
            const double bx = double(b.x) - center.x, bz = double(b.z) - center.z;
            return AppendBox(center, yaw,
                std::max(std::abs(ax * cosine - az * sine), std::abs(bx * cosine - bz * sine)) + radius,
                std::max(std::abs(ax * sine + az * cosine), std::abs(bx * sine + bz * cosine)) + radius, out);
        }

        bool AppendBoxCorners(const Math::Transform& transform, const Vector3& half,
                              VariableArray<NavObstacleFootprint>& out)
        {
            if (!IsFinite(half) || half.x <= 0 || half.y <= 0 || half.z <= 0 ||
                transform.scale.x == 0 || transform.scale.y == 0 || transform.scale.z == 0)
            {
                return false;
            }
            Vector3 axis = transform.TransformDirection(Vector3::UnitZ);
            if (std::hypot(axis.x, axis.z) <= kMinProjectedLength)
            {
                axis = transform.TransformDirection(Vector3::UnitX);
            }
            const float yaw = std::atan2(axis.x, axis.z);
            const double cosine = std::cos(double(yaw));
            const double sine = std::sin(double(yaw));
            double halfX = 0.0, halfZ = 0.0;
            // 対角の隅は中心対称なので、最小値は最大値の負で中心は箱の位置に一致する。
            // ワールド中心からの差のまま投影し、遠方の小さな箱でも幅を保つ。
            for (int i = 0; i < 8; ++i)
            {
                const Vector3 corner((i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y,
                                     (i & 4) ? half.z : -half.z);
                const Vector3 delta = transform.TransformVector(corner);
                if (!IsFinite(transform.position + delta))
                {
                    return false;
                }
                halfX = std::max(halfX, std::abs(delta.x * cosine - delta.z * sine));
                halfZ = std::max(halfZ, std::abs(delta.x * sine + delta.z * cosine));
            }
            return AppendBox(transform.position, yaw, halfX, halfZ, out);
        }

        Math::Quaternion InstanceRotation(const Core::Asset::ScatterInstanceValue& value, float slopeFollow)
        {
            // ScatterSystem と同じく、Y 軸まわりに回してから地表の法線へ傾ける。
            const Vector3 normal = Vector3(value.Normal[0], value.Normal[1], value.Normal[2]).Normalized();
            const float angle = std::acos(std::clamp(normal.y, -1.0f, 1.0f));
            Vector3 axis(normal.z, 0.0f, -normal.x);
            if (axis.x * axis.x + axis.z * axis.z < 1.0e-12f)
            {
                axis = Vector3::UnitX;
            }
            const Math::Quaternion tilt(axis, angle * std::clamp(slopeFollow, 0.0f, 1.0f));
            return tilt * Math::Quaternion(Vector3::UnitY, value.YawRadians);
        }

        bool AppendScatterShape(const Core::Asset::CookedScatterCollisionShape& shape, const Math::Transform& instance,
                                VariableArray<NavObstacleFootprint>& out)
        {
            const Vector3 a = instance.TransformPoint({shape.A[0], shape.A[1], shape.A[2]});
            const Vector3 b(shape.B[0], shape.B[1], shape.B[2]);
            const double radius = double(shape.Radius) * instance.scale.x;
            switch (shape.Type)
            {
            case Core::Asset::ScatterCollisionShapeType::Sphere:
                return AppendBox(a, 0.0f, radius, radius, out);
            case Core::Asset::ScatterCollisionShapeType::Capsule:
                return AppendCapsule(a, instance.TransformPoint(b), radius, out);
            case Core::Asset::ScatterCollisionShapeType::Box:
                return AppendBoxCorners({a, instance.rotation, instance.scale}, b, out);
            default:
                return false;
            }
        }
    } // namespace

    bool AppendNavColliderFootprint(const NavStaticCollider& collider, VariableArray<NavObstacleFootprint>& out)
    {
        const auto& transform = collider.WorldTransform;
        const auto& q = transform.rotation;
        if (!IsFinite(transform.position) || !IsFinite(transform.scale) ||
            !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w) ||
            (q.x == 0 && q.y == 0 && q.z == 0 && q.w == 0))
        {
            return false;
        }
        const double radius = double(collider.Radius) * std::max({std::abs(transform.scale.x),
            std::abs(transform.scale.y), std::abs(transform.scale.z)});
        switch (collider.Shape)
        {
        case ENavStaticShape::Sphere:
            return AppendBox(transform.position, 0.0f, radius, radius, out);
        case ENavStaticShape::Capsule:
        {
            const float h = collider.CapsuleHalfHeight;
            if (!IsPositive(h))
            {
                return false;
            }
            return AppendCapsule(transform.TransformPoint({0, -h, 0}), transform.TransformPoint({0, h, 0}), radius, out);
        }
        case ENavStaticShape::Box:
            return AppendBoxCorners(transform, collider.HalfExtents, out);
        default:
            return false;
        }
    }

    uint32_t AppendNavScatterFootprints(const Core::Asset::CookedScatterData& scatter, VariableArray<NavObstacleFootprint>& out)
    {
        using namespace Core::Asset;
        uint32_t appended = 0;
        for (uint32_t speciesIndex = 0; speciesIndex < scatter.Species.size(); ++speciesIndex)
        {
            const auto shapes = scatter.GetCollisionShapes(speciesIndex);
            if (shapes.empty())
            {
                continue;
            }
            const auto& species = scatter.Species[speciesIndex];
            for (uint32_t chunkIndex = 0; chunkIndex < scatter.Chunks.size(); ++chunkIndex)
            {
                const auto bytes = scatter.GetInstances(chunkIndex, speciesIndex);
                constexpr size_t recordSize = sizeof(InstanceRecord16);
                for (size_t i = 0; i < bytes.size() / recordSize; ++i)
                {
                    InstanceRecord16 record;
                    ScatterInstanceValue value;
                    if (!ReadScatterInstance(bytes.subspan(i * recordSize, recordSize), record) ||
                        !DecodeScatterInstance(record, scatter.Chunks[chunkIndex], species, scatter.ChunkSizeMeters,
                                               scatter.OriginX, scatter.OriginZ, value) || !IsPositive(value.Scale))
                    {
                        continue;
                    }
                    const Vector3 position(static_cast<float>(value.PositionX), static_cast<float>(value.PositionY),
                                           static_cast<float>(value.PositionZ));
                    const Math::Transform instance(position, InstanceRotation(value, species.SlopeFollow),
                                                   {value.Scale, value.Scale, value.Scale});
                    for (const auto& shape : shapes)
                    {
                        if (AppendScatterShape(shape, instance, out) && ++appended == UINT32_MAX)
                        {
                            return appended;
                        }
                    }
                }
            }
        }
        return appended;
    }
} // namespace NorvesLib::Modules::AI
