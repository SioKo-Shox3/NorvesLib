// 足元の接地点と表面を照会し、足音の選択と混合に使う地表の状態を求める。
#include "TerrainSurfaceQuery.h"

#include "Engine/Engine.h"
#include "Scene/SceneQuery.h"
#include "Scene/SurfaceRegistry.h"

#include <algorithm>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace Scene = NorvesLib::Core::Scene;

    namespace
    {
        Core::Container::String FootstepSurfaceName(const Scene::SurfaceRegistry& registry, Scene::SurfaceId primary)
        {
            const auto id = registry.ResolveFallback(primary, [](const Scene::SurfaceDesc& desc)
            {
                return !desc.Audio.FootstepSet.empty();
            });
            const auto& footstepSet = registry.GetDesc(id).Audio.FootstepSet;
            const auto& surfaceName = footstepSet.empty() ? registry.GetName(primary) : footstepSet;
            Core::Container::String name;
            for (const char c : surfaceName)
            {
                name.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c);
            }
            return name;
        }
    } // 無名名前空間

    TerrainSurfaceQuery::TerrainSurfaceQuery(const Core::Engine::Engine& engine, TerrainSurfaceQuerySettings settings)
        : m_Engine(engine), m_Settings(settings)
    {
    }

    AudioModule::SurfaceQueryResult TerrainSurfaceQuery::Query(const NorvesLib::Math::Vector3& position) const
    {
        const auto& sceneQuery = m_Engine.GetSceneQuery();
        Scene::PhysicsQueryFilter filter;
        filter.TriggerPolicy = Scene::EPhysicsQueryTriggerPolicy::Exclude;
        filter.MobilityPolicy = Scene::EPhysicsQueryMobilityPolicy::StaticOnly;

        Scene::GroundQueryHit hit;
        const auto ground = sceneQuery.QueryGround(
            position + NorvesLib::Math::Vector3(0.0f, m_Settings.ProbeUp, 0.0f),
            m_Settings.ProbeUp + m_Settings.ProbeDown, hit, filter);

        Scene::SurfaceQuery query;
        if (ground == Scene::EPhysicsSceneQueryResult::Success && hit.bHit)
        {
            query.Position = hit.Point;
            query.Normal = hit.Normal;
            query.Collider = hit.Collider;
        }
        else
        {
            query.Position = position;
        }

        Scene::SurfaceSample sample;
        const auto status = sceneQuery.QuerySurface(query, sample);
        if (status != Scene::EPhysicsSceneQueryResult::Success && status != Scene::EPhysicsSceneQueryResult::NoHit)
        {
            return {};
        }

        AudioModule::SurfaceQueryResult result;
        result.Wetness = std::isfinite(sample.Wetness01) ? std::clamp(sample.Wetness01, 0.0f, 1.0f) : 0.0f;
        result.PuddleDepth = std::isfinite(sample.PuddleDepthM) ? std::max(sample.PuddleDepthM, 0.0f) : 0.0f;
        if (!sample.Collider.IsValid() && sample.VegetationDensity01 >= m_Settings.GrassSurfaceDensity)
        {
            result.SurfaceName = _T("grass");
        }
        else if (status == Scene::EPhysicsSceneQueryResult::Success)
        {
            result.SurfaceName = FootstepSurfaceName(m_Engine.GetSurfaceRegistry(), sample.Primary);
        }
        return result;
    }
} // 名前空間 Game::Gameplay::Audio
