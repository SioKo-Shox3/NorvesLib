// 草の密度と地形の材質表から足音用の地表名を求める型を定義する。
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
    /// 草の密度が GrassSurfaceDensity 以上なら grass を返す。それ以外で有効な地面がなければ名前は空にする。
    /// TerrainSurfaceProvider は周囲の 4 頂点から各層の重みを双線形補間し、最も重い層を選ぶ。
    /// 高さ場に材質表があればその層の表面名を、なければ層名から決めた仮の表面名を登録簿で引く。
    /// 登録名は小文字にする。未登録の表面名は登録簿が Default として扱うため、足音には default を返す。
    /// 提供元が表面を返せないときだけ、最寄りの頂点の層名から仮の対応表で地表名を求める。
    class TerrainSurfaceQuery final : public AudioModule::ISurfaceQuery
    {
    public:
        explicit TerrainSurfaceQuery(const NorvesLib::Core::Engine::Engine& engine, TerrainSurfaceQuerySettings settings = {});
        [[nodiscard]] AudioModule::SurfaceQueryResult Query(const NorvesLib::Math::Vector3& position) const override;

    private:
        const NorvesLib::Core::Engine::Engine& m_Engine;
        TerrainSurfaceQuerySettings m_Settings;
    };
} // 名前空間 Game::Gameplay::Audio
