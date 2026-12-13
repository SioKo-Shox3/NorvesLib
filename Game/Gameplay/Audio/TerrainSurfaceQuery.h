// 草の密度と地形の層から足音用の地表を照会する型を定義する。
#pragma once

#include "Audio/FootstepSystem.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    struct TerrainSurfaceQuerySettings
    {
        float GrassSurfaceDensity = 0.35f; ///< 草とみなす密度の下限（仮）。
    };

    /// GameThread 専用。持ち主は照会元を破棄するまで Engine の寿命を保証する。
    class TerrainSurfaceQuery final : public AudioModule::ISurfaceQuery
    {
    public:
        explicit TerrainSurfaceQuery(const NorvesLib::Core::Engine::Engine& engine, TerrainSurfaceQuerySettings settings = {});
        [[nodiscard]] AudioModule::SurfaceQueryResult Query(const NorvesLib::Math::Vector3& position) const override;

    private:
        const NorvesLib::Core::Engine::Engine& m_Engine;
        TerrainSurfaceQuerySettings m_Settings;
    };
} // namespace Game::Gameplay::Audio
