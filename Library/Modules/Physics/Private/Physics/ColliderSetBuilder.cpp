#include "Physics/ColliderSetBuilder.h"

#include "Asset/CollisionAsset.h"
#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"
#include "Logging/LogMacros.h"
#include "Math/ConvexGeometry.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"
#include "Physics/ColliderShapeTransform.h"
#include "Physics/RigidBodyComponent.h"

#include <algorithm>
#include <cmath>
#include <utility>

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
            Core::Container::TSharedPtr<const Math::ConvexHull> Convex;
        };

        bool IsFiniteVector(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool NormalizeRotation(Math::Quaternion& q)
        {
            const double length = std::sqrt(double(q.x) * q.x + double(q.y) * q.y +
                                            double(q.z) * q.z + double(q.w) * q.w);
            if (!std::isfinite(length) || length == 0)
            {
                return false;
            }
            q = {static_cast<float>(q.x / length), static_cast<float>(q.y / length),
                 static_cast<float>(q.z / length), static_cast<float>(q.w / length)};
            return true;
        }

        bool PrepareLocalShape(const CollisionAssetResource& asset, const CookedCollisionShape& source,
                               PreparedShape& shape, Math::Transform& pose, bool bWarnOnConvexLimit)
        {
            shape.Pose.position = source.Position;
            shape.Pose.rotation = source.Rotation;
            if (!NormalizeRotation(shape.Pose.rotation))
            {
                return false;
            }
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
            {
                const auto vertices = asset.GetConvexVertices(source);
                const auto planes = asset.GetConvexPlanes(source);
                if (vertices.size() > Math::ConvexHull::MaxVertexCount || planes.size() > Math::ConvexHull::MaxPlaneCount)
                {
                    if (bWarnOnConvexLimit)
                    {
                        NORVES_LOG_WARNING("Physics", "COLLISION_CONVEX_LIMIT_EXCEEDED path=%s vertices=%zu planes=%zu "
                                           "maxVertices=%u maxPlanes=%u "
                                           "取り込みの設定で凸包の頂点数を %u 以下にして焼き直してください。",
                                           asset.GetResourcePath().c_str(), vertices.size(), planes.size(),
                                           Math::ConvexHull::MaxVertexCount, Math::ConvexHull::MaxPlaneCount,
                                           Math::ConvexHull::MaxVertexCount);
                    }
                    return false;
                }

                Math::Plane localPlanes[Math::ConvexHull::MaxPlaneCount];
                for (size_t i = 0; i < planes.size(); ++i)
                {
                    // 資産の内側は n・p + w <= 0。凸包では n・p <= Distance と表す。
                    const auto& plane = planes[i];
                    localPlanes[i].Normal = {plane.x, plane.y, plane.z};
                    localPlanes[i].Distance = -plane.w;
                }
                auto hull = Core::Container::MakeShared<Math::ConvexHull>();
                if (!Math::ConvexHull::Create(vertices.data(), static_cast<uint32_t>(vertices.size()),
                                              localPlanes, static_cast<uint32_t>(planes.size()), *hull))
                {
                    return false;
                }
                shape.Kind = EPhysicsProxyShape::Convex;
                shape.Convex = std::move(hull);
                break;
            }
            default:
                return false;
            }

            // SetLocalPose に渡す姿勢を保ち、検査には SetLocalPose と同じ補正を施した姿勢を使う。
            return PrepareColliderLocalPose(shape.Pose, pose);
        }

        bool CanBuildWorldShape(const PreparedShape& shape, const Math::Transform& owner, const Math::Transform& pose)
        {
            PhysicsShapeProxy proxy;
            if (shape.Kind == EPhysicsProxyShape::Convex)
            {
                return BuildConvexWorldShape(shape.Convex, owner, pose, proxy);
            }
            return IsFiniteVector(owner.TransformPoint(pose.position)) &&
                   BuildColliderWorldShape(shape.Kind, shape.Dimensions.x, shape.Dimensions.y,
                                           shape.Dimensions, owner, pose, proxy);
        }

        bool BuildStaticDesc(const CollisionAssetResource& asset, const CookedCollisionShape& source,
                             const Math::Transform& instance, StaticColliderDesc& desc)
        {
            PreparedShape shape;
            Math::Transform pose;
            if (!PrepareLocalShape(asset, source, shape, pose, false))
            {
                return false;
            }
            desc.WorldTransform = instance * pose;
            if (!NormalizeRotation(desc.WorldTransform.rotation))
            {
                return false;
            }

            // 半高がゼロのカプセルは両端が重なるため、同じ半径の球として登録する。
            if (shape.Kind == EPhysicsProxyShape::Capsule && shape.Dimensions.y == 0.0f)
            {
                shape.Kind = EPhysicsProxyShape::Sphere;
            }
            PhysicsShapeProxy proxy;
            switch (shape.Kind)
            {
            case EPhysicsProxyShape::Sphere:
                desc.Shape = EStaticColliderShape::Sphere;
                desc.Radius = shape.Dimensions.x;
                break;
            case EPhysicsProxyShape::Box:
                desc.Shape = EStaticColliderShape::Box;
                desc.HalfExtents = shape.Dimensions;
                break;
            case EPhysicsProxyShape::Capsule:
                desc.Shape = EStaticColliderShape::Capsule;
                desc.Radius = shape.Dimensions.x;
                desc.CapsuleHalfHeight = shape.Dimensions.y;
                if (!std::isfinite(desc.CapsuleHalfHeight) || desc.CapsuleHalfHeight <= 0.0f)
                {
                    return false;
                }
                break;
            case EPhysicsProxyShape::Convex:
                desc.Shape = EStaticColliderShape::Convex;
                desc.Convex = std::move(shape.Convex);
                return BuildConvexWorldShape(desc.Convex, desc.WorldTransform, Math::Transform(), proxy);
            default:
                return false;
            }
            return BuildColliderWorldShape(shape.Kind, desc.Radius, desc.CapsuleHalfHeight, desc.HalfExtents,
                                           desc.WorldTransform, Math::Transform(), proxy);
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
            case EPhysicsProxyShape::Convex:
                result = collider.SetConvex(shape.Convex);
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

    bool BuildStaticColliderDescs(const CollisionAssetResource& asset, const Math::Transform& instanceWorld,
                                  Core::Scene::PhysicsCollisionMask layer, Core::Scene::PhysicsCollisionMask mask,
                                  uint64_t userData, VariableArray<StaticColliderDesc>& out)
    {
        if (!asset.IsValid())
        {
            return false;
        }
        const auto shapes = asset.GetShapes();
        Math::Transform instance = instanceWorld;
        const auto& scale = instance.scale;
        if (shapes.empty() || !IsFiniteVector(instance.position) || !IsFiniteVector(scale) ||
            scale.x <= 0.0f || scale.y <= 0.0f || scale.z <= 0.0f ||
            std::max({scale.x, scale.y, scale.z}) - std::min({scale.x, scale.y, scale.z}) > scale.x * 1e-4f ||
            !NormalizeRotation(instance.rotation))
        {
            return false;
        }

        const size_t originalSize = out.size();
        for (const auto& source : shapes)
        {
            auto& desc = out.emplace_back();
            if (!BuildStaticDesc(asset, source, instance, desc))
            {
                out.resize(originalSize);
                return false;
            }
            desc.Layer = layer;
            desc.Mask = mask;
            desc.UserData = userData;
        }
        return true;
    }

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
        for (size_t i = 0; i < shapes.size(); ++i)
        {
            Math::Transform pose;
            if (!PrepareLocalShape(asset, shapes[i], prepared[i], pose, true) ||
                !CanBuildWorldShape(prepared[i], owner, pose))
            {
                return {Status::InvalidShape};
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

        return {Status::Success, EPhysicsResult::Success, static_cast<uint32_t>(created.size())};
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
