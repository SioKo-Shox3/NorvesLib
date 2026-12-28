#include "Physics/ColliderSetBuilder.h"

#include "Asset/CollisionAsset.h"
#include "Container/VariableArray.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"
#include "Physics/ColliderShapeTransform.h"
#include "Physics/RigidBodyComponent.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::Physics
{
    namespace
    {
        using Core::Asset::CollisionAssetResource;
        using Core::Asset::CookedCollisionShape;
        using Core::Asset::CookedCollisionShapeKind;
        using Core::Container::VariableArray;

        // リフレクションでは通常の Entity として扱い、取り外すときだけ型で見分ける。
        class ColliderSetPartEntity final : public Core::Entity
        {
        };

        template <typename T>
        T* FindLiveComponent(Core::Entity& root)
        {
            for (auto* inner : root.GetInners())
            {
                if (auto* component = dynamic_cast<T*>(inner); component && !component->IsPendingDestroy())
                {
                    return component;
                }
            }
            return nullptr;
        }

        VariableArray<ColliderSetPartEntity*> CollectParts(Core::Entity& root)
        {
            VariableArray<ColliderSetPartEntity*> parts;
            for (auto* inner : root.GetInners())
            {
                if (auto* part = dynamic_cast<ColliderSetPartEntity*>(inner); part && !part->IsPendingDestroy())
                {
                    parts.push_back(part);
                }
            }
            return parts;
        }

        struct PreparedShape
        {
            EPhysicsProxyShape Kind = EPhysicsProxyShape::Sphere;
            Math::Vector3 Dimensions;
            Math::Transform Pose;
        };

        float RoundExtentUp(double value)
        {
            const float extent = static_cast<float>(value);
            if (extent < value)
            {
                return std::nextafter(extent, std::numeric_limits<float>::infinity());
            }
            return extent;
        }

        bool FitConvexBox(const CollisionAssetResource& asset, const CookedCollisionShape& source, PreparedShape& shape)
        {
            const auto vertices = asset.GetConvexVertices(source);
            if (vertices.empty())
            {
                return false;
            }

            Math::AABB bounds = Math::AABB::CreateInvalid();
            for (const auto& vertex : vertices)
            {
                bounds.Expand(vertex);
            }

            // 元の四元数から正規化した回転の各軸を倍精度で求め、箱の中心を資産空間に移す。
            const auto& q = source.Rotation;
            const double x = q.x, y = q.y, z = q.z, w = q.w;
            const double s = 2.0 / (x * x + y * y + z * z + w * w);
            const double axes[3][3] = {
                {1 - s * (y * y + z * z), s * (x * y + w * z), s * (x * z - w * y)},
                {s * (x * y - w * z), 1 - s * (x * x + z * z), s * (y * z + w * x)},
                {s * (x * z + w * y), s * (y * z - w * x), 1 - s * (x * x + y * y)},
            };
            const double low[] = {bounds.Min.x, bounds.Min.y, bounds.Min.z};
            const double high[] = {bounds.Max.x, bounds.Max.y, bounds.Max.z};
            const auto& position = source.Position;
            const double origin[] = {position.x, position.y, position.z};
            float center[3]{};
            for (unsigned i = 0; i < 3; ++i)
            {
                double offset = 0;
                for (unsigned j = 0; j < 3; ++j)
                {
                    offset += axes[j][i] * ((low[j] + high[j]) * 0.5);
                }
                center[i] = static_cast<float>(origin[i] + offset);
            }

            // 丸めた中心を局所軸に戻し、両端までの長い方を切り上げる。
            float extents[3]{};
            for (unsigned i = 0; i < 3; ++i)
            {
                double localCenter = 0;
                for (unsigned j = 0; j < 3; ++j)
                {
                    localCenter += axes[i][j] * (center[j] - origin[j]);
                }
                extents[i] = RoundExtentUp(std::max(localCenter - low[i], high[i] - localCenter));
            }
            shape.Pose.position = {center[0], center[1], center[2]};
            shape.Dimensions = {extents[0], extents[1], extents[2]};
            return true;
        }

        bool PrepareShape(const CollisionAssetResource& asset, const CookedCollisionShape& source,
                          const Math::Transform& owner, PreparedShape& shape)
        {
            const auto& q = source.Rotation;
            const double length = std::sqrt(double(q.x) * q.x + double(q.y) * q.y +
                                            double(q.z) * q.z + double(q.w) * q.w);
            if (!std::isfinite(length) || length == 0)
            {
                return false;
            }
            shape.Pose.position = source.Position;
            shape.Pose.rotation = {static_cast<float>(q.x / length), static_cast<float>(q.y / length),
                                   static_cast<float>(q.z / length), static_cast<float>(q.w / length)};
            shape.Dimensions = source.Dimensions;
            switch (source.Kind)
            {
            case CookedCollisionShapeKind::Sphere:
                shape.Kind = EPhysicsProxyShape::Sphere;
                break;
            case CookedCollisionShapeKind::Box:
                shape.Kind = EPhysicsProxyShape::Box;
                break;
            case CookedCollisionShapeKind::Capsule:
                shape.Kind = EPhysicsProxyShape::Capsule;
                break;
            case CookedCollisionShapeKind::Convex:
                shape.Kind = EPhysicsProxyShape::Box;
                if (!FitConvexBox(asset, source, shape))
                {
                    return false;
                }
                break;
            default:
                return false;
            }

            // SetLocalPose と同じ順で姿勢と中心を検査し、形を上書きする前に失敗を検出する。
            Math::Transform pose;
            if (!PrepareColliderLocalPose(shape.Pose, pose))
            {
                return false;
            }
            const auto center = owner.TransformPoint(pose.position);
            PhysicsShapeProxy proxy;
            return std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z) &&
                   BuildColliderWorldShape(shape.Kind, shape.Dimensions.x, shape.Dimensions.y,
                                           shape.Dimensions, owner, pose, proxy);
        }

        EPhysicsResult ConfigureCollider(ColliderComponent& collider, const PreparedShape& shape,
                                         const ColliderSetOptions& options)
        {
            EPhysicsResult result;
            switch (shape.Kind)
            {
            case EPhysicsProxyShape::Sphere:
                result = collider.SetSphere(shape.Dimensions.x);
                break;
            case EPhysicsProxyShape::Box:
                result = collider.SetBox(shape.Dimensions);
                break;
            case EPhysicsProxyShape::Capsule:
                result = collider.SetCapsule(shape.Dimensions.x, shape.Dimensions.y);
                break;
            default:
                return EPhysicsResult::InvalidArgument;
            }

            if (result == EPhysicsResult::Success)
            {
                result = collider.SetLocalPose(shape.Pose);
            }
            if (result == EPhysicsResult::Success)
            {
                result = collider.SetTrigger(false);
            }
            if (result == EPhysicsResult::Success)
            {
                result = collider.SetCollisionLayer(options.Layer);
            }
            if (result == EPhysicsResult::Success)
            {
                result = collider.SetCollisionMask(options.Mask);
            }
            if (result == EPhysicsResult::Success)
            {
                result = collider.SetUserData(options.UserData);
            }
            if (result == EPhysicsResult::Success)
            {
                collider.Enable();
            }
            return result;
        }

        EPhysicsResult CopySurface(const ColliderComponent& source, ColliderComponent& target)
        {
            const auto& name = *source.getSurfaceName();
            if (!name.empty())
            {
                // 名前が不正なら、新しいコライダーの表面は Default のままにする。
                const auto result = target.SetSurface(name);
                if (result != EPhysicsResult::Success && result != EPhysicsResult::InvalidArgument)
                {
                    return result;
                }
            }
            return target.SetSurfaceId(source.GetSurfaceId());
        }
    } // namespace

    ColliderSetResult ColliderSetBuilder::Apply(Core::Entity& root, const CollisionAssetResource& asset,
                                                 const ColliderSetOptions& options)
    {
        using Status = EColliderSetStatus;
        if (!asset.IsValid())
        {
            return {Status::AssetNotLoaded};
        }
        const auto shapes = asset.GetShapes();
        if (shapes.empty())
        {
            return {Status::NoShapes};
        }
        auto* world = root.GetWorld();
        if (!world)
        {
            return {Status::NotInWorld};
        }
        const auto* body = FindLiveComponent<RigidBodyComponent>(root);
        const auto bodyType = body ? body->GetBodyType() : EPhysicsBodyType::Static;
        if (bodyType == EPhysicsBodyType::Dynamic && shapes.size() > 1)
        {
            NORVES_LOG_WARNING("Physics", "COLLISION_DYNAMIC_COMPOUND_REJECTED path=%s count=%zu "
                               "動的な剛体には衝突形状を 1 つだけ載せられます。",
                               asset.GetResourcePath().c_str(), shapes.size());
            return {Status::DynamicCompound};
        }

        const auto owner = root.EvaluateWorldTransform();
        VariableArray<PreparedShape> prepared(shapes.size());
        uint32_t fallbackCount = 0;
        for (size_t i = 0; i < shapes.size(); ++i)
        {
            if (!PrepareShape(asset, shapes[i], owner, prepared[i]))
            {
                return {Status::InvalidShape};
            }
            if (shapes[i].Kind == CookedCollisionShapeKind::Convex)
            {
                ++fallbackCount;
            }
        }

        const auto previous = CollectParts(root);
        VariableArray<ColliderSetPartEntity*> created;
        created.reserve(shapes.size() - 1);
        auto* collider = FindLiveComponent<ColliderComponent>(root);
        const bool bNewCollider = !collider;
        if (bNewCollider)
        {
            collider = world->CreateComponent<ColliderComponent>(&root);
            if (!collider)
            {
                return {Status::SpawnFailed};
            }
        }
        const auto rollback = [&](Status status, EPhysicsResult reason = EPhysicsResult::Success)
        {
            for (auto* part : created)
            {
                world->RemoveEntity(part);
            }
            if (bNewCollider)
            {
                root.RemoveComponent(collider);
            }
            return ColliderSetResult{status, reason};
        };

        auto result = collider->SetCollisionLayer(collider->GetCollisionLayer());
        if (result != EPhysicsResult::Success)
        {
            return rollback(Status::PhysicsRejected, result);
        }

        for (size_t i = 1; i < prepared.size(); ++i)
        {
            // 子の局所変換は単位のままにする。姿勢をコライダーに持たせると、親の拡大が
            // 非一様でも、先頭の形と同じ計算で回転した箱やカプセルを包める。
            auto* part = world->SpawnEntity<ColliderSetPartEntity>(&root);
            if (!part)
            {
                return rollback(Status::SpawnFailed);
            }
            created.push_back(part);
            part->SetFlag(Core::OF_Transient, true);
            if (bodyType == EPhysicsBodyType::Kinematic)
            {
                auto* childBody = world->CreateComponent<RigidBodyComponent>(part);
                if (!childBody)
                {
                    return rollback(Status::SpawnFailed);
                }
                result = childBody->SetBodyType(EPhysicsBodyType::Kinematic);
                if (result != EPhysicsResult::Success)
                {
                    return rollback(Status::PhysicsRejected, result);
                }
            }
            auto* childCollider = world->CreateComponent<ColliderComponent>(part);
            if (!childCollider)
            {
                return rollback(Status::SpawnFailed);
            }
            result = CopySurface(*collider, *childCollider);
            if (result == EPhysicsResult::Success)
            {
                result = ConfigureCollider(*childCollider, prepared[i], options);
            }
            if (result != EPhysicsResult::Success)
            {
                return rollback(Status::PhysicsRejected, result);
            }
        }

        // 登録と姿勢は検査済み。子の作成がすべて成功してから root の形を上書きする。
        result = ConfigureCollider(*collider, prepared[0], options);
        if (result != EPhysicsResult::Success)
        {
            return rollback(Status::PhysicsRejected, result);
        }
        for (auto* part : previous)
        {
            world->RemoveEntity(part);
        }

#if NORVES_ENABLE_LOGGING
        static bool bWarned = false;
        if (fallbackCount > 0 && !bWarned)
        {
            bWarned = true;
            NORVES_LOG_WARNING("Physics", "COLLISION_CONVEX_FALLBACK path=%s "
                               "凸包の代わりに全頂点を包む箱を使いました。以後、同じ警告は表示しません。",
                               asset.GetResourcePath().c_str());
        }
#endif
        return {Status::Success, EPhysicsResult::Success, static_cast<uint32_t>(created.size()), fallbackCount};
    }

    bool ColliderSetBuilder::Remove(Core::Entity& root)
    {
        bool bChanged = false;
        if (auto* world = root.GetWorld())
        {
            for (auto* part : CollectParts(root))
            {
                if (world->RemoveEntity(part))
                {
                    bChanged = true;
                }
            }
        }

        // Tick 中に削除すると登録が後まで残り、直後の Apply が二重登録で失敗するため無効化にとどめる。
        if (auto* collider = FindLiveComponent<ColliderComponent>(root); collider && collider->IsEnabled())
        {
            collider->Disable();
            bChanged = true;
        }
        return bChanged;
    }
} // namespace NorvesLib::Modules::Physics
