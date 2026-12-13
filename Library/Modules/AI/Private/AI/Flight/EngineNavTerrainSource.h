#pragma once

#include "AI/Ports/INavTerrainSource.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Modules::AI
{
    /// エンジンに登録された地形から飛行用の地面の高さを取得する。
    class EngineFlightTerrainSource final : public INavTerrainSource
    {
    public:
        void Bind(Core::Engine::Engine* engine);
        float SampleHeight(float x, float z) const override;

    private:
        Core::Engine::Engine* m_Engine = nullptr;
        float m_FallbackHeight = 0.0f;
    };
}
