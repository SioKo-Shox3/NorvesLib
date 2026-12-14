// ワールドの地形を匂いの痕跡の高さ取得に使う。
#pragma once

#include "AI/Ports/INavTerrainSource.h"

namespace NorvesLib::Core::Rendering::Terrain
{
    class TerrainSystem;
}

namespace Game::Gameplay::Scent
{
    class ScentWorldTerrainSource final : public NorvesLib::Modules::AI::INavTerrainSource
    {
    public:
        explicit ScentWorldTerrainSource(const NorvesLib::Core::Rendering::Terrain::TerrainSystem& terrain);
        float SampleHeight(float x, float z) const override;
        bool IsHeightAvailable(float x, float z) const override;

    private:
        const NorvesLib::Core::Rendering::Terrain::TerrainSystem& m_Terrain;
    };
}
