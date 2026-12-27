#include "AI/Flight/EngineNavTerrainSource.h"

#include "Engine/Engine.h"
#include "Rendering/Terrain/TerrainSystem.h"

#include <cmath>

namespace NorvesLib::Modules::AI
{
    void EngineFlightTerrainSource::Bind(Core::Engine::Engine* engine)
    {
        m_Engine = engine;
    }

    float EngineFlightTerrainSource::SampleHeight(float x, float z) const
    {
        if (!m_Engine || !std::isfinite(x) || !std::isfinite(z))
        {
            return m_FallbackHeight;
        }

        Core::Rendering::Terrain::GroundSample sample;
        return m_Engine->GetTerrainSystem().SampleGround(x, z, sample) && std::isfinite(sample.Height)
                   ? sample.Height : m_FallbackHeight;
    }
}
