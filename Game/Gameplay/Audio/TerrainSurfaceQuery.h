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
        float ProbeUp = 0.25f;  ///< 足元から照会の始点までの高さ（m）。
        float ProbeDown = 1.0f; ///< 足元から下に地面を探す距離（m）。
    };

    /// GameThread 専用。持ち主は照会元を破棄するまで Engine の寿命を保証する。
    /// QueryGround で地形と静的なコライダー（トリガーを除く）から接地点を探す。
    /// QuerySurface で接地点の表面を調べる。接地点がなければ元の位置を使う。
    /// Query は主な表面（Primary）の登録名を小文字で返す。表面が見つからなければ名前は空にする。
    /// AppendFallbackNames は、その表面から親へ順に足音の候補名を追加する。
    class TerrainSurfaceQuery final : public AudioModule::ISurfaceQuery, public AudioModule::IFootstepSurfaceFallback
    {
    public:
        explicit TerrainSurfaceQuery(const NorvesLib::Core::Engine::Engine& engine, TerrainSurfaceQuerySettings settings = {});
        [[nodiscard]] AudioModule::SurfaceQueryResult Query(const NorvesLib::Math::Vector3& position) const override;
        void AppendFallbackNames(NorvesLib::Core::Container::StringView surface,
                                 NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& outNames) const override;

    private:
        const NorvesLib::Core::Engine::Engine& m_Engine;
        TerrainSurfaceQuerySettings m_Settings;
    };
} // 名前空間 Game::Gameplay::Audio
