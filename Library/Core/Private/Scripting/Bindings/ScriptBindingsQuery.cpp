// レイキャスト、重なり、掃引とフィルタをスクリプトの Query 名前空間に公開する。
#include "Scripting/Bindings/ScriptBindingContext.h"
#include "Scripting/Bindings/ScriptMathTypes.h"

#include "Container/PointerTypes.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Scene/SceneQuery.h"
#include "Scripting/ScriptBindingRegistry.h"

#include <algorithm>
#include <new>

#include "scriptarray/scriptarray.h"

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        using QueryKind = Scene::EPhysicsQueryKind;
        using TriggerPolicy = Scene::EPhysicsQueryTriggerPolicy;
        using PhysicsHits = Container::VariableArray<Scene::PhysicsQueryHit>;

        struct ScriptQueryHit
        {
            ScriptEntityRef Entity;
            bool bHasEntity;
            ScriptVector3 Point;
            ScriptVector3 Normal;
            float Distance;
            float Depth;
            bool bStartPenetrating;
            uint8_t SurfaceId;
        };

        struct ScriptQueryFilter
        {
            uint32_t LayerMask;
            int32_t Trigger;
            ScriptEntityRef IgnoreEntity;
            bool bStaticOnly;
            bool bExcludeHeightFields;
        };

        void ConstructQueryHit(ScriptQueryHit* self)
        {
            new (self) ScriptQueryHit{};
        }

        void ConstructQueryFilter(ScriptQueryFilter* self)
        {
            new (self) ScriptQueryFilter{Scene::AllPhysicsLayers, static_cast<int32_t>(TriggerPolicy::Include), {}, false, false};
        }

        ScriptBindingContext* ExecuteQuery(Scene::PhysicsQueryDesc& query, const ScriptQueryFilter& filter, PhysicsHits& hits)
        try
        {
            auto* context = ScriptBindingContext::FromActiveContext();
            if (!context || !context->GetSceneQuery() || !context->GetWorld() ||
                filter.Trigger < static_cast<int32_t>(TriggerPolicy::Include) ||
                filter.Trigger > static_cast<int32_t>(TriggerPolicy::Only))
            {
                return nullptr;
            }

            query.Filter.LayerMask = filter.LayerMask;
            query.Filter.TriggerPolicy = static_cast<TriggerPolicy>(filter.Trigger);
            query.Filter.MobilityPolicy = filter.bStaticOnly
                ? Scene::EPhysicsQueryMobilityPolicy::StaticOnly : Scene::EPhysicsQueryMobilityPolicy::Any;
            query.Filter.bExcludeHeightFields = filter.bExcludeHeightFields;
            if (const Entity* ignored = context->ResolveEntity(filter.IgnoreEntity))
            {
                query.Filter.IgnoreEntity = context->GetWorld()->GetEntityHandle(*ignored);
            }

            const auto result = context->GetSceneQuery()->ExecuteQuery(query, hits);
            return result == Scene::EPhysicsSceneQueryResult::Success ? context : nullptr;
        }
        catch (...)
        {
            NORVES_LOG_ERROR("Scripting", "スクリプトの物理クエリで例外が発生しました。");
            return nullptr;
        }

        ScriptQueryHit MakeQueryHit(const Scene::PhysicsQueryHit& hit, ScriptBindingContext& context)
        {
            ScriptEntityRef entity{};
            bool bHasEntity = false;
            if (hit.bHasEntity)
            {
                entity = context.MakeEntityRef(context.GetWorld()->ResolveEntityHandle(hit.Entity));
                bHasEntity = context.ResolveEntity(entity) != nullptr;
            }

            return {
                bHasEntity ? entity : ScriptEntityRef{}, bHasEntity,
                MakeScriptVector3(hit.Point), MakeScriptVector3(hit.Normal),
                hit.Distance, hit.Depth, hit.bStartPenetrating, hit.SurfaceId};
        }

        bool ExecuteClosest(Scene::PhysicsQueryDesc& query, ScriptQueryHit& hit, const ScriptQueryFilter& filter)
        {
            hit = {};
            query.MaxHits = 1;
            try
            {
                PhysicsHits hits;
                auto* context = ExecuteQuery(query, filter, hits);
                if (!context || hits.empty())
                {
                    return false;
                }

                const auto closest = std::min_element(hits.begin(), hits.end(),
                    [](const Scene::PhysicsQueryHit& left, const Scene::PhysicsQueryHit& right)
                    {
                        return left.Distance < right.Distance;
                    });
                hit = MakeQueryHit(*closest, *context);
                return true;
            }
            catch (...)
            {
                NORVES_LOG_ERROR("Scripting", "物理クエリの結果を変換できませんでした。");
                return false;
            }
        }

        CScriptArray* ExecuteAll(Scene::PhysicsQueryDesc& query, const ScriptQueryFilter& filter)
        try
        {
            auto* active = asGetActiveContext();
            auto* arrayType = active ? active->GetEngine()->GetTypeInfoByDecl("array<QueryHit>") : nullptr;
            if (!arrayType)
            {
                return nullptr;
            }

            PhysicsHits hits;
            auto* context = ExecuteQuery(query, filter, hits);
            const asUINT count = context ? static_cast<asUINT>(hits.size()) : 0;
            const auto release = [](CScriptArray* array)
            {
                array->Release();
            };
            Container::TUniquePtr<CScriptArray, decltype(release)> array(CScriptArray::Create(arrayType, count), release);
            if (!array || active->GetState() == asEXECUTION_EXCEPTION)
            {
                return nullptr;
            }

            for (asUINT index = 0; index < count; ++index)
            {
                auto* element = static_cast<ScriptQueryHit*>(array->At(index));
                if (!element)
                {
                    return nullptr;
                }
                *element = MakeQueryHit(hits[index], *context);
            }
            return array.release();
        }
        catch (...)
        {
            NORVES_LOG_ERROR("Scripting", "物理クエリの結果配列を作れませんでした。");
            return nullptr;
        }

        bool Raycast(const ScriptVector3& origin, const ScriptVector3& direction, float maxDistance,
                     ScriptQueryHit& hit, const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::RaycastClosest;
            query.Ray = Math::Ray(MakeMathVector3(origin), MakeMathVector3(direction));
            query.MaxDistance = maxDistance;
            return ExecuteClosest(query, hit, filter);
        }

        CScriptArray* RaycastAll(const ScriptVector3& origin, const ScriptVector3& direction,
                                float maxDistance, const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::RaycastAll;
            query.Ray = Math::Ray(MakeMathVector3(origin), MakeMathVector3(direction));
            query.MaxDistance = maxDistance;
            return ExecuteAll(query, filter);
        }

        CScriptArray* OverlapSphere(const ScriptVector3& center, float radius, const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::OverlapSphere;
            query.Sphere = Math::Sphere(MakeMathVector3(center), radius);
            return ExecuteAll(query, filter);
        }

        CScriptArray* OverlapCapsule(const ScriptVector3& pointA, const ScriptVector3& pointB,
                                     float radius, const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::OverlapCapsule;
            query.Capsule = Math::Capsule(MakeMathVector3(pointA), MakeMathVector3(pointB), radius);
            return ExecuteAll(query, filter);
        }

        bool SweepSphere(const ScriptVector3& center, float radius, const ScriptVector3& direction,
                         float maxDistance, ScriptQueryHit& hit, const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::SweepSphere;
            query.Sphere = Math::Sphere(MakeMathVector3(center), radius);
            query.Direction = MakeMathVector3(direction);
            query.MaxDistance = maxDistance;
            return ExecuteClosest(query, hit, filter);
        }

        bool SweepCapsule(const ScriptVector3& pointA, const ScriptVector3& pointB, float radius,
                          const ScriptVector3& direction, float maxDistance, ScriptQueryHit& hit,
                          const ScriptQueryFilter& filter)
        {
            Scene::PhysicsQueryDesc query;
            query.Kind = QueryKind::SweepCapsule;
            query.Capsule = Math::Capsule(MakeMathVector3(pointA), MakeMathVector3(pointB), radius);
            query.Direction = MakeMathVector3(direction);
            query.MaxDistance = maxDistance;
            return ExecuteClosest(query, hit, filter);
        }

        bool RegisterQueryTypes(IScriptBindingRegistry& registry)
        {
            return registry.RegisterObjectType("QueryHit", sizeof(ScriptQueryHit),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptQueryHit>()) &&
                   registry.RegisterObjectBehaviour("QueryHit", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(ConstructQueryHit), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectProperty("QueryHit", "EntityRef entity", asOFFSET(ScriptQueryHit, Entity)) &&
                   registry.RegisterObjectProperty("QueryHit", "bool hasEntity", asOFFSET(ScriptQueryHit, bHasEntity)) &&
                   registry.RegisterObjectProperty("QueryHit", "Vector3 point", asOFFSET(ScriptQueryHit, Point)) &&
                   registry.RegisterObjectProperty("QueryHit", "Vector3 normal", asOFFSET(ScriptQueryHit, Normal)) &&
                   registry.RegisterObjectProperty("QueryHit", "float distance", asOFFSET(ScriptQueryHit, Distance)) &&
                   registry.RegisterObjectProperty("QueryHit", "float depth", asOFFSET(ScriptQueryHit, Depth)) &&
                   registry.RegisterObjectProperty("QueryHit", "bool startPenetrating", asOFFSET(ScriptQueryHit, bStartPenetrating)) &&
                   registry.RegisterObjectProperty("QueryHit", "uint8 surfaceId", asOFFSET(ScriptQueryHit, SurfaceId)) &&
                   registry.RegisterEnum("QueryTrigger") &&
                   registry.RegisterEnumValue("QueryTrigger", "Include", static_cast<int>(TriggerPolicy::Include)) &&
                   registry.RegisterEnumValue("QueryTrigger", "Exclude", static_cast<int>(TriggerPolicy::Exclude)) &&
                   registry.RegisterEnumValue("QueryTrigger", "Only", static_cast<int>(TriggerPolicy::Only)) &&
                   registry.RegisterObjectType("QueryFilter", sizeof(ScriptQueryFilter),
                                               asOBJ_VALUE | asOBJ_POD | asGetTypeTraits<ScriptQueryFilter>()) &&
                   registry.RegisterObjectBehaviour("QueryFilter", asBEHAVE_CONSTRUCT, "void f()",
                                                    asFUNCTION(ConstructQueryFilter), asCALL_CDECL_OBJLAST) &&
                   registry.RegisterObjectProperty("QueryFilter", "uint layerMask", asOFFSET(ScriptQueryFilter, LayerMask)) &&
                   registry.RegisterObjectProperty("QueryFilter", "QueryTrigger trigger", asOFFSET(ScriptQueryFilter, Trigger)) &&
                   registry.RegisterObjectProperty("QueryFilter", "EntityRef ignoreEntity", asOFFSET(ScriptQueryFilter, IgnoreEntity)) &&
                   registry.RegisterObjectProperty("QueryFilter", "bool staticOnly", asOFFSET(ScriptQueryFilter, bStaticOnly)) &&
                   registry.RegisterObjectProperty("QueryFilter", "bool excludeHeightFields", asOFFSET(ScriptQueryFilter, bExcludeHeightFields));
        }
    } // namespace

    bool RegisterScriptQueryBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        if (!registry.SetDefaultNamespace("") || !RegisterQueryTypes(registry) || !registry.SetDefaultNamespace("Query"))
        {
            return false;
        }

        const bool bRegistered =
            registry.RegisterGlobalFunction(
                "bool Raycast(const Vector3 &in origin, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(Raycast), asCALL_CDECL) &&
            registry.RegisterGlobalFunction(
                "array<QueryHit>@ RaycastAll(const Vector3 &in origin, const Vector3 &in direction, float maxDistance, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(RaycastAll), asCALL_CDECL) &&
            registry.RegisterGlobalFunction(
                "array<QueryHit>@ OverlapSphere(const Vector3 &in center, float radius, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(OverlapSphere), asCALL_CDECL) &&
            registry.RegisterGlobalFunction(
                "array<QueryHit>@ OverlapCapsule(const Vector3 &in pointA, const Vector3 &in pointB, float radius, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(OverlapCapsule), asCALL_CDECL) &&
            registry.RegisterGlobalFunction(
                "bool SweepSphere(const Vector3 &in center, float radius, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(SweepSphere), asCALL_CDECL) &&
            registry.RegisterGlobalFunction(
                "bool SweepCapsule(const Vector3 &in pointA, const Vector3 &in pointB, float radius, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())",
                asFUNCTION(SweepCapsule), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting
