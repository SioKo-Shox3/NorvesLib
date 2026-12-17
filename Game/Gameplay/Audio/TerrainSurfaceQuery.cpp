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
        char LowerAscii(char c)
        {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
        }

        Core::Container::String LowercaseName(Core::Container::String name)
        {
            std::transform(name.begin(), name.end(), name.begin(), LowerAscii);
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
        if (status == Scene::EPhysicsSceneQueryResult::Success)
        {
            result.SurfaceName = LowercaseName(m_Engine.GetSurfaceRegistry().GetName(sample.Primary));
        }
        return result;
    }

    void TerrainSurfaceQuery::AppendFallbackNames(Core::Container::StringView surface,
                                                  Core::Container::VariableArray<Core::Container::String>& outNames) const
    {
        const auto& registry = m_Engine.GetSurfaceRegistry();
        const size_t count = registry.GetSurfaceCount();
        for (size_t i = 0; i < count; ++i)
        {
            const Scene::SurfaceId candidate(static_cast<uint16_t>(i));
            const auto& name = registry.GetName(candidate);
            if (!std::equal(name.begin(), name.end(), surface.begin(), surface.end(),
                            [](char c, char lower) { return LowerAscii(c) == lower; }))
            {
                continue;
            }

            // 廃止した表面も登録名は残るので、現在有効な添字と照合する。
            Scene::SurfaceId id;
            if (!registry.TryFindByName(name, id) || id != candidate)
            {
                continue;
            }
            for (size_t visited = 0; visited < count; ++visited)
            {
                const auto& desc = registry.GetDesc(id);
                if (!desc.Audio.FootstepSet.empty())
                {
                    outNames.push_back(LowercaseName(desc.Audio.FootstepSet));
                }
                if (id.IsDefault())
                {
                    break;
                }
                id = desc.Parent;
            }
            return;
        }
    }
} // 名前空間 Game::Gameplay::Audio
