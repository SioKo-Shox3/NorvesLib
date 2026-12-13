// 足音では草を優先し、それ以外の地表名は地形の材質表を参照する提供元から取得する。
#include "TerrainSurfaceQuery.h"

#include "Engine/Engine.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Rendering/Terrain/TerrainMaterialDesc.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Scene/TerrainSurfaceProvider.h"
#include "Vegetation/GrassField.h"
#include "Vegetation/Vegetation.h"

#include <algorithm>

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace Terrain = NorvesLib::Core::Rendering::Terrain;

    namespace
    {
        Core::Container::String FootstepSurfaceName(Core::Container::AnsiStringView surfaceName)
        {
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
        const float x = position.x;
        const float z = position.z;
        const auto& terrain = m_Engine.GetTerrainSystem();
        const auto* grass = m_Engine.GetVegetation().GetGrassField();

        AudioModule::SurfaceQueryResult result;
        const float wetness = Core::Scene::ComputeGroundWetness01(m_Engine.GetEnvironment(), terrain, grass, x, z);
        result.Wetness = std::clamp(wetness, 0.0f, 1.0f);
        result.PuddleDepth = 0.0f; // 水たまりの深さを取得する仕組みは未実装。

        if (grass)
        {
            const auto sample = grass->Sample(x, z);
            if (sample.bValid && sample.Density >= m_Settings.GrassSurfaceDensity)
            {
                result.SurfaceName = _T("grass");
                return result;
            }
        }

        Terrain::GroundSample ground;
        if (!terrain.SampleGround(x, z, ground) || !ground.bValid || ground.SurfaceId == Terrain::kInvalidTerrainSurfaceId)
        {
            return result;
        }

        Core::Scene::SurfaceQuery query;
        query.Position = position;
        Core::Scene::SurfaceContribution contribution;
        const auto status = m_Engine.GetTerrainSurfaceProvider().SampleSurface(query, contribution);
        if (status == Core::Scene::EPhysicsSceneQueryResult::Success && contribution.bHasSurface)
        {
            result.SurfaceName = FootstepSurfaceName(m_Engine.GetSurfaceRegistry().GetName(contribution.Primary));
            return result;
        }

        const auto field = terrain.FindTerrain(x, z);
        if (field && ground.SurfaceId < field->GetSplatLayerCount())
        {
            const auto layerName = field->GetSplatLayerName(ground.SurfaceId);
            result.SurfaceName = FootstepSurfaceName(Terrain::GetProvisionalSurfaceName(layerName));
        }
        return result;
    }
} // 名前空間 Game::Gameplay::Audio
