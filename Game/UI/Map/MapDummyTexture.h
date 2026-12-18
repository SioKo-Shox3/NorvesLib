// 地図画像がないシーンで使う格子地図の設定と作成関数を定義する。
#pragma once

#include "Delegate/Delegate.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Rendering/RenderTypes.h"
#include "Scene/MapTransform.h"
#include <cstdint>

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;

    struct MapDummyDesc
    {
        uint32_t SizePx = 512;           // 正方形の一辺。0 は 1 として扱う。
        double CenterX = 0.0;            // 世界座標での地図の中心。
        double CenterZ = 0.0;
        double HalfExtentMeters = 256.0; // 中心から端までの距離。正の値を指定する。
        uint32_t GridSpacingPx = 32;     // 細い線の間隔。
        uint32_t MajorGridEvery = 4;     // この本数ごとに太い線を引く。
    };

    // 中心から各辺までを HalfExtentMeters とし、上が +Z、右が -X の変換を返す。
    NorvesLib::Core::Scene::MapTransform MakeDummyMapTransform(const MapDummyDesc& desc);

    // 上の行から順に並べた sRGB の RGBA8 画素で out を置き換える。
    // GridSpacingPx と MajorGridEvery のどちらかが 0 なら格子を描かない。
    void BuildDummyMapPixels(const MapDummyDesc& desc, Container::VariableArray<uint8_t>& out);

    // 全段のミップを持つテクスチャを非同期で要求し、受け付けなければ 0 を返す。
    // onReady で受け取った有効なハンドルは、所有者が ReleaseTexture で手放す。
    uint32_t RequestDummyMapTexture(NorvesLib::Core::Rendering::TextureResources& textures, const MapDummyDesc& desc,
                                    NorvesLib::Core::Delegate<void, NorvesLib::Core::Rendering::TextureHandle> onReady);
}
