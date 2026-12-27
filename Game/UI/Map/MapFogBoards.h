// 地図と発見済みの範囲を重ねて描く板の設定と作成関数を定義する。
#pragma once

#include "Container/Span.h"
#include "UI/Map/DiscoveredGrid.h"
#include "UI/Map/MapProjection.h"
#include "UI/UiDrawList.h"
#include <cstdint>

namespace Game::UI::Map
{
    class MapTilePyramid;

    // 地図の板に使うテクスチャと、登録時の資源の消去番号。
    struct MapBoardTexture
    {
        NorvesLib::Core::Rendering::TextureHandle Texture = NorvesLib::Core::Rendering::TextureHandle::Invalid();
        uint64_t TextureClearSerial = NorvesLib::Core::UI::kUiUntrackedTextureClearSerial;
    };

    struct MapFogStyle
    {
        float UndiscoveredTint = 0.35f; // 未発見の範囲の RGB に掛ける倍率。
        float Alpha = 1.0f;
    };

    // 暗い地図と、行ごとに連続する発見済みの範囲を描画順に out の末尾へ足し、足した枚数を返す。
    // 格子が未初期化なら通常の明るさの地図だけを足す。表示域が空なら何も足さない。
    // scratchRuns は作業用に上書きする。
    uint32_t BuildMapFogQuads(const MapProjection& projection, const MapWindow& window, const DiscoveredGrid& grid,
                              const MapBoardTexture& texture, const MapFogStyle& style,
                              Container::VariableArray<DiscoveredGridRun>& scratchRuns,
                              Container::VariableArray<NorvesLib::Core::UI::UiQuad>& out);

    // scratchQuads に縮小版の下地と発見済みの板を描画順に残す。
    // 呼び出し側が SetLayer で選んだ層に板を積み、AddQuad が受け付けた枚数を返す。
    uint32_t AppendMapFogBoards(NorvesLib::Core::UI::UiDrawList& drawList, const MapProjection& projection,
                                const MapWindow& window, const DiscoveredGrid& grid, const MapBoardTexture& texture,
                                const MapFogStyle& style, Container::VariableArray<DiscoveredGridRun>& scratchRuns,
                                Container::VariableArray<NorvesLib::Core::UI::UiQuad>& scratchQuads);

    // 同じ窓で AppendMapFogBoards が残した板のうち、指定したタイルと重なる部分をタイル画像で描く。
    uint32_t AppendMapTileFogBoards(NorvesLib::Core::UI::UiDrawList& drawList, const MapProjection& projection,
                                    const MapWindow& window, const MapTilePyramid& tiles, uint32_t tileIndex,
                                    const MapBoardTexture& texture,
                                    Container::Span<const NorvesLib::Core::UI::UiQuad> baseQuads);
}
