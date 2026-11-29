#include "AI/Perception/VisibleWithoutCollisionAudit.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "Component/MeshComponent.h"
#include "Container/VariableArray.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/ColliderComponent.h"
#include "Scene/PhysicsQueryTypes.h"
#include "Scene/SceneQuery.h"

namespace NorvesLib::Modules::AI::Perception
{
    uint32_t AuditVisibleWithoutCollision(const Core::World& world, const Core::Scene::SceneQuery& query, float minBoundingRadiusMeters)
    {
        using namespace Core::Scene;
        constexpr uint32_t maxDetailLines = 64;
        uint32_t meshCount = 0;
        uint32_t entityCount = 0;
        bool bQueried = false;
        bool bQueryFailed = false;

        PhysicsQueryDesc desc{};
        desc.Kind = EPhysicsQueryKind::OverlapSphere;
        desc.Filter.TriggerPolicy = EPhysicsQueryTriggerPolicy::Exclude;
        desc.Filter.bExcludeHeightFields = true;
        desc.MaxHits = 1;
        Core::Container::VariableArray<PhysicsQueryHit> hits;
        auto pending = world.GetRootEntities();
        while (!pending.empty())
        {
            const auto* entity = pending.back();
            pending.pop_back();
            const auto children = entity->GetChildEntities();
            pending.insert(pending.end(), children.begin(), children.end());

            const bool bHasCollider = entity->GetComponent<Physics::ColliderComponent>() != nullptr;
            bool bListed = false;
            for (const auto* component : entity->GetComponents())
            {
                const auto* mesh = Core::CastTo<Core::Component::MeshComponent>(component);
                if (!mesh)
                {
                    continue;
                }
                ++meshCount;
                if (bHasCollider || bListed || !mesh->IsVisible())
                {
                    continue;
                }
                const auto& bounds = mesh->GetWorldBounds();
                if (!bounds.IsValid() || !(bounds.Radius >= minBoundingRadiusMeters))
                {
                    continue;
                }

                desc.Sphere = {{bounds.CenterX, bounds.CenterY, bounds.CenterZ}, bounds.Radius * 0.5f};
                bQueried = true;
                const auto result = query.ExecuteQuery(desc, hits);
                if (result == EPhysicsSceneQueryResult::Success && !hits.empty())
                {
                    continue;
                }
                if (result != EPhysicsSceneQueryResult::Success && result != EPhysicsSceneQueryResult::NoHit)
                {
                    bQueryFailed = true;
                }

                bListed = true;
                ++entityCount;
                if (entityCount <= maxDetailLines)
                {
                    NORVES_LOG_WARNING("AI", "視線を遮る衝突形状が見つかりません。ObjectId=%llu 中心=(%.2f, %.2f, %.2f) 半径=%.2f m",
                                       entity->GetObjectId(), bounds.CenterX, bounds.CenterY, bounds.CenterZ, bounds.Radius);
                }
            }
        }

        const char* queryStatus = bQueried ? "照会済み" : "対象なし";
        if (bQueryFailed)
        {
            queryStatus = "物理を照会できず、該当箇所で Entity の無いコライダーは確かめていません";
        }
        const uint32_t omitted = entityCount > maxDetailLines ? entityCount - maxDetailLines : 0;
        NORVES_LOG_INFO("AI", "視線を遮る衝突形状の確認：調べたメッシュ=%u 件、一覧=%u 件（詳細省略=%u 件）、下限半径=%.2f m、物理照会=%s",
                        meshCount, entityCount, omitted, minBoundingRadiusMeters, queryStatus);
        return entityCount;
    }
}
#endif
