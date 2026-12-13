// 足音の位置で草を優先して地表名を選び、環境と地形と草から濡れ具合を求める。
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
        Core::Container::String FootstepSurfaceName(Core::Container::AnsiStringView layerName)
        {
            Core::Container::String name;
            for (const char c : Terrain::GetProvisionalSurfaceName(layerName))
            {
                name.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c);
            }
            return name;
        }
    } // namespace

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
        const auto field = terrain.FindTerrain(x, z);
        if (field && ground.SurfaceId < field->GetSplatLayerCount())
        {
            result.SurfaceName = FootstepSurfaceName(field->GetSplatLayerName(ground.SurfaceId));
        }
        return result;
    }
} // namespace Game::Gameplay::Audio
