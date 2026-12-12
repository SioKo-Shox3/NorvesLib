// 可視メッシュの描画境界と、その物体が所有する固体コライダーの重なりを調べる。
#include "AI/Perception/VisibleWithoutCollisionAudit.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "Component/MegaGeometryComponent.h"
#include "Component/MeshComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Container/VariableArray.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Scene/PhysicsQueryTypes.h"
#include "Scene/SceneQuery.h"
#include <algorithm>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        using namespace Core::Scene;
        using Core::Container::VariableArray;

        Core::Rendering::BoundingSphere GetDrawBounds(Core::Component::MegaGeometryComponent& mesh)
        {
            mesh.RefreshRenderTransformCache();
            Core::Rendering::MegaGeometryProxy proxy;
            if (!mesh.BuildMegaGeometryProxy(proxy))
            {
                return {};
            }
            return proxy.WorldBounds;
        }

        Core::Rendering::BoundingSphere GetDrawBounds(Core::Component::MeshComponent& mesh,
                                                      const Core::Rendering::MeshResources* meshes)
        {
            mesh.RefreshRenderTransformCache();
            Core::Rendering::MeshProxy proxy;
            if (!mesh.BuildMeshProxy(proxy, nullptr, meshes))
            {
                return {};
            }
            return proxy.WorldBounds;
        }

        Core::Rendering::BoundingSphere GetDrawBounds(Core::Component::SkinnedMeshComponent& mesh)
        {
            Core::Rendering::SkinnedMeshProxy proxy;
            Math::AABB worldBox;
            if (!mesh.BuildSkinnedMeshProxy(proxy) ||
                !Core::Rendering::ComputeSkinnedWorldBounds(proxy.AnimatedBounds, proxy.WorldTransform, worldBox))
            {
                return {};
            }
            const auto center = worldBox.Center();
            return {center.x, center.y, center.z, worldBox.HalfExtents().Length()};
        }

        // 自分と子孫、および祖先の Entity が直接持つコライダーを集める。
        void CollectRelatedColliders(const Core::Entity& root, VariableArray<ColliderHandle>& handles)
        {
            const auto collectCollider = [&handles](const Core::IUnknown* inner)
            {
                if (const auto* collider = Core::CastTo<Physics::ColliderComponent>(inner))
                {
                    const auto handle = collider->GetColliderHandle();
                    if (handle.IsValid())
                    {
                        handles.push_back(handle);
                    }
                }
            };

            VariableArray<const Core::Entity*> pending{&root};
            while (!pending.empty())
            {
                const auto* entity = pending.back();
                pending.pop_back();
                for (const auto* inner : entity->GetInners())
                {
                    if (const auto* child = Core::CastTo<Core::Entity>(inner))
                    {
                        pending.push_back(child);
                    }
                    else
                    {
                        collectCollider(inner);
                    }
                }
            }

            for (const auto* ancestor = root.GetParentEntity(); ancestor; ancestor = ancestor->GetParentEntity())
            {
                for (const auto* inner : ancestor->GetInners())
                {
                    collectCollider(inner);
                }
            }
        }

        enum class SolidOverlap { Found, Missing, QueryFailed, HitLimit };

        SolidOverlap CheckSolidOverlap(const SceneQuery& query, const Core::Rendering::BoundingSphere& bounds,
                                       const VariableArray<ColliderHandle>& handles, VariableArray<PhysicsQueryHit>& hits)
        {
            if (handles.empty())
            {
                return SolidOverlap::Missing;
            }

            PhysicsQueryDesc desc{};
            desc.Kind = EPhysicsQueryKind::OverlapSphere;
            desc.Sphere = {{bounds.CenterX, bounds.CenterY, bounds.CenterZ}, bounds.Radius};
            desc.Filter.TriggerPolicy = EPhysicsQueryTriggerPolicy::Exclude;
            desc.Filter.bExcludeHeightFields = true;
            desc.MaxHits = 256;
            const auto result = query.ExecuteQuery(desc, hits);
            if (result == EPhysicsSceneQueryResult::NoHit)
            {
                return SolidOverlap::Missing;
            }
            if (result != EPhysicsSceneQueryResult::Success)
            {
                return SolidOverlap::QueryFailed;
            }
            for (const auto& hit : hits)
            {
                if (std::find(handles.begin(), handles.end(), hit.Collider) != handles.end())
                {
                    return SolidOverlap::Found;
                }
            }
            return hits.size() >= desc.MaxHits ? SolidOverlap::HitLimit : SolidOverlap::Missing;
        }
    }

    uint32_t AuditVisibleWithoutCollision(const Core::World& world, const Core::Scene::SceneQuery& query, float minBoundingRadiusMeters)
    {
        constexpr uint32_t maxDetailLines = 64;
        uint32_t meshCount = 0;
        uint32_t entityCount = 0;
        uint32_t unconfirmedCount = 0;
        auto* engine = Core::Engine::GEngine;
        const auto* meshes = engine && &engine->GetWorld() == &world
            ? &engine->GetRenderResources().Meshes() : nullptr;
        VariableArray<ColliderHandle> handles;
        VariableArray<PhysicsQueryHit> hits;
        auto pending = world.GetRootEntities();
        while (!pending.empty())
        {
            const auto* entity = pending.back();
            pending.pop_back();
            if (entity->IsPendingDestroy() || !entity->IsActiveInHierarchy())
            {
                continue;
            }
            const auto children = entity->GetChildEntities();
            pending.insert(pending.end(), children.begin(), children.end());

            handles.clear();
            bool bCollected = false;
            for (auto* component : entity->GetComponents())
            {
                if (component->GetOwner() != entity)
                {
                    continue;
                }
                Core::Rendering::BoundingSphere bounds;
                if (auto* skinned = Core::CastTo<Core::Component::SkinnedMeshComponent>(component))
                {
                    if (!skinned->IsVisible())
                    {
                        continue;
                    }
                    bounds = GetDrawBounds(*skinned);
                }
                else if (auto* mega = Core::CastTo<Core::Component::MegaGeometryComponent>(component))
                {
                    if (!mega->IsVisible())
                    {
                        continue;
                    }
                    bounds = GetDrawBounds(*mega);
                }
                else if (auto* mesh = Core::CastTo<Core::Component::MeshComponent>(component))
                {
                    if (!mesh->IsVisible())
                    {
                        continue;
                    }
                    bounds = GetDrawBounds(*mesh, meshes);
                }
                else
                {
                    continue;
                }
                if (!bounds.IsValid() || !(bounds.Radius >= minBoundingRadiusMeters))
                {
                    continue;
                }
                if (!bCollected)
                {
                    CollectRelatedColliders(*entity, handles);
                    bCollected = true;
                }
                ++meshCount;
                const auto overlap = CheckSolidOverlap(query, bounds, handles, hits);
                if (overlap == SolidOverlap::Found)
                {
                    continue;
                }

                const char* status = "自分の固体形状との重なりなし";
                if (overlap != SolidOverlap::Missing)
                {
                    ++unconfirmedCount;
                    status = overlap == SolidOverlap::QueryFailed ? "物理を照会できず未確認" : "当たりが多く未確認";
                }
                ++entityCount;
                if (entityCount <= maxDetailLines)
                {
                    NORVES_LOG_WARNING("AI", "可視メッシュ：%s。ObjectId=%llu 中心=(%.2f, %.2f, %.2f) 半径=%.2f m",
                                       status, entity->GetObjectId(), bounds.CenterX, bounds.CenterY, bounds.CenterZ, bounds.Radius);
                }
                break;
            }
        }

        const uint32_t omitted = entityCount > maxDetailLines ? entityCount - maxDetailLines : 0;
        NORVES_LOG_INFO("AI", "視線を遮る衝突形状の確認：重なりを調べたメッシュ=%u 件、一覧=%u 件、未確認=%u 件、詳細省略=%u 件、下限半径=%.2f m",
                        meshCount, entityCount, unconfirmedCount, omitted, minBoundingRadiusMeters);
        return entityCount;
    }
}
#endif
