// 全画面の地図と小地図で使うマーカーの板とラベルの配置を定義する。
#pragma once

#include "UI/Map/MapMarkerTypes.h"
#include "UI/Map/MapProjection.h"
#include "Container/Span.h"
#include "UI/UiAtlas.h"
#include "UI/UiDrawList.h"

namespace Game::UI::Map
{
    struct MapMarkerStyle
    {
        float IconSizePx = 24.0f;        // 正確な位置のアイコンの一辺。
        float PlayerIconSizePx = 28.0f;  // プレイヤーの矢印の一辺。
        float FocusScale = 1.3f;         // フォーカス中のアイコンの拡大率。
        float ApproximateAlpha = 0.55f;  // 概略の円の不透明度。
        double LabelZoomThreshold = 3.0; // この倍率以上で全マーカーのラベルを出す。
        float LabelWidthPx = 260.0f;
        float LabelHeightPx = 28.0f;
        float Alpha = 1.0f;              // 小地図のフェードなどで全体に掛ける不透明度。
    };

    struct MapMarkerLabel
    {
        NorvesLib::Core::UI::UiRect BoxPx; // アイコンの右に置く文字の箱。
        Container::String LabelKey;
        int32_t MarkerIndex = -1;          // markers の添字。
    };

    // 指定名の領域を優先し、代わりの領域も使えないときは nullptr を返す。
    const NorvesLib::Core::UI::UiAtlasRegion* ResolveMapIcon(const NorvesLib::Core::UI::UiAtlas& atlas,
                                                             Container::AnsiStringView iconName);
    // カテゴリの既定の線形色を返す。未知のカテゴリは白。
    NorvesLib::Math::Vector4 GetMapMarkerColor(const Container::String& category);
    // 世界の向きは 0 度が +Z、90 度が +X。
    // 画面の右を 0、反時計回りを正とする角度（ラジアン）に直す。
    float WorldYawToScreenRadians(const MapProjection& projection, const MapWindow& window,
                                  double worldX, double worldZ, double yawDegrees);
    // 中心と角度からプレイヤーの矢印の板を作る。矢印の領域がなければ false を返す。
    bool MakePlayerArrowQuad(const NorvesLib::Core::UI::UiAtlas& atlas, float centerXPx, float centerYPx,
                             float sizePx, float screenRadians, const NorvesLib::Math::Vector4& colorLinear,
                             NorvesLib::Core::UI::UiQuad& out);
    // 表示域内の可視マーカーの板を入力順に out の末尾へ足し、追加枚数を返す。
    // 回転した矢印は外接円が表示域に収まるときだけ出す。
    // focusedIndex は markers の添字。フォーカスがなければ -1。
    uint32_t BuildMapMarkerQuads(const MapProjection& projection, const MapWindow& window,
                                 const NorvesLib::Core::UI::UiAtlas& atlas,
                                 Container::Span<const MapMarkerView> markers, int32_t focusedIndex,
                                 const MapMarkerStyle& style,
                                 Container::VariableArray<NorvesLib::Core::UI::UiQuad>& out);
    // out を空にして、フォーカスとズームに応じて表示するラベルの箱とキーを入れる。
    void CollectMapMarkerLabels(const MapProjection& projection, const MapWindow& window,
                                Container::Span<const MapMarkerView> markers, int32_t focusedIndex,
                                const MapMarkerStyle& style, Container::VariableArray<MapMarkerLabel>& out);
}
