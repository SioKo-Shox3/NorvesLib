// 地面の高さと、痕跡を吸着できるタイルの読み込み状態を返す。
#include "Gameplay/Scent/ScentWorldTerrainSource.h"

#include "Rendering/Terrain/TerrainSystem.h"
#include <limits>

namespace Game::Gameplay::Scent
{
    namespace Terrain = NorvesLib::Core::Rendering::Terrain;

    ScentWorldTerrainSource::ScentWorldTerrainSource(const Terrain::TerrainSystem& terrain)
        : m_Terrain(terrain)
    {
    }

    float ScentWorldTerrainSource::SampleHeight(float x, float z) const
    {
        Terrain::GroundSample sample;
        return m_Terrain.SampleGround(x, z, sample) ? sample.Height : std::numeric_limits<float>::quiet_NaN();
    }

    bool ScentWorldTerrainSource::IsHeightAvailable(float x, float z) const
    {
        Terrain::GroundSample sample;
        return m_Terrain.SampleGround(x, z, sample)
            && (sample.TileId == Terrain::kInvalidTerrainTileId || m_Terrain.IsTileResident(sample.TileId));
    }
}
