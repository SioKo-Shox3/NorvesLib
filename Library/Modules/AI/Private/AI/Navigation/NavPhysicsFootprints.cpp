// 物理が登録するワールド衝突形状を作り、焼き込み用の回転箱で覆う。
#include "AI/Navigation/NavPhysicsFootprints.h"

#include "Physics/ColliderShapeTransform.h"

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
            const float yaw = length <= kMinProjectedLength ? 0.0f : static_cast<float>(std::atan2(dx, dz));
            // 保存した中心と角度の丸め誤差も幅に含め、両端の円盤を覆う。
            const double sine = std::sin(double(yaw));
            const double cosine = std::cos(double(yaw));
            const double ax = double(a.x) - center.x, az = double(a.z) - center.z;
            const double bx = double(b.x) - center.x, bz = double(b.z) - center.z;
            return AppendBox(center, yaw,
                std::max(std::abs(ax * cosine - az * sine), std::abs(bx * cosine - bz * sine)) + radius,
                std::max(std::abs(ax * sine + az * cosine), std::abs(bx * sine + bz * cosine)) + radius, out);
        }

        bool AppendBoxCorners(const Math::OBB& box, VariableArray<NavObstacleFootprint>& out)
        {
            const Vector3& z = box.Axes[2];
            const Vector3& axis = std::hypot(z.x, z.z) <= kMinProjectedLength ? box.Axes[0] : z;
            const float yaw = std::atan2(axis.x, axis.z);
            const double cosine = std::cos(double(yaw)), sine = std::sin(double(yaw));
            double halfX = 0.0, halfZ = 0.0;
            // 3 本の半辺の投影を足すと、同符号になる隅が各方向の最大幅を与える。
            // 中心からの相対幅で計算し、遠方にある箱の小さな半辺も保つ。
            const double extents[] = {box.HalfExtents.x, box.HalfExtents.y, box.HalfExtents.z};
            for (unsigned i = 0; i < 3; ++i)
            {
                const Vector3& edgeAxis = box.Axes[i];
                halfX += extents[i] * std::abs(edgeAxis.x * cosine - edgeAxis.z * sine);
                halfZ += extents[i] * std::abs(edgeAxis.x * sine + edgeAxis.z * cosine);
            }
            return AppendBox(box.Center, yaw, halfX, halfZ, out);
        }
    } // namespace

    bool BuildNavColliderWorldShape(const NavStaticCollider& collider, Physics::PhysicsShapeProxy& out)
    {
        using Physics::EPhysicsProxyShape;
        EPhysicsProxyShape shape;
        switch (collider.Shape)
        {
        case ENavStaticShape::Sphere:
            shape = EPhysicsProxyShape::Sphere;
            break;
        case ENavStaticShape::Capsule:
            if (!std::isfinite(collider.CapsuleHalfHeight) || collider.CapsuleHalfHeight < 0.0f ||
                (!collider.bHasEntity && collider.CapsuleHalfHeight == 0.0f))
            {
                return false;
            }
            shape = EPhysicsProxyShape::Capsule;
            break;
        case ENavStaticShape::Box:
            if (!IsPositive(collider.HalfExtents.x) || !IsPositive(collider.HalfExtents.y) ||
                !IsPositive(collider.HalfExtents.z))
            {
                return false;
            }
            shape = EPhysicsProxyShape::Box;
            break;
        default:
            return false;
        }
        if (shape != EPhysicsProxyShape::Box && !IsPositive(collider.Radius))
        {
            return false;
        }
        return Physics::BuildColliderWorldShape(shape, collider.Radius, collider.CapsuleHalfHeight, collider.HalfExtents,
                                                collider.WorldTransform, collider.LocalPose, out);
    }

    bool AppendNavColliderFootprint(const NavStaticCollider& collider, VariableArray<NavObstacleFootprint>& out)
    {
        Physics::PhysicsShapeProxy proxy;
        if (!BuildNavColliderWorldShape(collider, proxy))
        {
            return false;
        }
        switch (proxy.Shape)
        {
        case Physics::EPhysicsProxyShape::Sphere:
            return AppendBox(proxy.Sphere.Center, 0.0f, proxy.Sphere.Radius, proxy.Sphere.Radius, out);
        case Physics::EPhysicsProxyShape::Capsule:
            return AppendCapsule(proxy.Capsule.PointA, proxy.Capsule.PointB, proxy.Capsule.Radius, out);
        case Physics::EPhysicsProxyShape::Box:
            return AppendBoxCorners(proxy.Box, out);
        default:
            return false;
        }
    }
} // namespace NorvesLib::Modules::AI
