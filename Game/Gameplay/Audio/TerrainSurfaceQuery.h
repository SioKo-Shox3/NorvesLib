// 足元の表面を照会し、足音に使う地表名と濡れ具合、水たまりの深さを返す。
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
        float ProbeUp = 0.25f;             ///< 足元から照会の始点までの高さ（m）。
        float ProbeDown = 1.0f;            ///< 足元から下に地面を探す距離（m）。
    };

    /// GameThread 専用。持ち主は照会元を破棄するまで Engine の寿命を保証する。
    /// QueryGround で地形と静的なコライダー（トリガーを除く）から接地点を探す。
    /// QuerySurface で接地点の表面を調べる。接地点がなければ元の位置を使う。
    /// コライダーの明示タグを優先し、タグがなく草の密度が GrassSurfaceDensity 以上なら grass を返す。
    /// 表面から親へ順に探して最初に見つかった FootstepSet を使い、なければ元の表面の登録名を使う。
    /// 名前は小文字で返す。草の条件を満たさず表面も決まらなければ、名前は空にする。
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
