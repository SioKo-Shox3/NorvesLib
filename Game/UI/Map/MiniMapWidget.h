// HUD に表示する小地図の設定と描画の窓口を定義する。
#pragma once

#include "Container/StringView.h"

namespace NorvesLib::Core::UI
{
    class UiHudChannels;
    struct UiWidgetContext;
}

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;

    class MapProjection;
    struct MapBoardTexture;
    struct MapPlayerPose;

    struct MiniMapSettings
    {
        Container::AnsiStringView Channel = "minimap"; // HUD のチャンネル名。
        float SizeDp = 200.0f;       // アンカーがないときの一辺。
        float MarginDp = 24.0f;      // アンカーがないときの右上からの余白。
        bool bCircle = true;         // 円形のマスクを使う。
        double MetersAcross = 160.0; // 小窓の一辺に映す世界の幅（m）。
        float PlayerIconSizeDp = 18.0f;
    };

    // GameThread 専用。地図の実行時の持ち主が値で保持し、毎フレーム Draw を呼ぶ。
    class MiniMapWidget
    {
    public:
        // 小地図に使う不透明度を返す。HUD の方針にチャンネルの登録がなければ 0（既定は無効）。
        // 登録があれば、チャンネルと HUD 全体の不透明度の積を返す。
        static float GetVisibleAlpha(const NorvesLib::Core::UI::UiHudChannels& channels, const MiniMapSettings& settings);

        // HUD に地図を描いたら true。HUD の方針にチャンネルの登録がない場合、不透明度が 0 の場合、
        // 地図またはテクスチャが無効な場合は描かない。
        // player が nullptr なら地図の中心を映し、矢印は描かない。
        bool Draw(const NorvesLib::Core::UI::UiWidgetContext& widgets, const NorvesLib::Core::UI::UiHudChannels& channels,
                  const MapProjection& projection, const MapBoardTexture& texture, const MapPlayerPose* player,
                  const MiniMapSettings& settings);
    };
}
