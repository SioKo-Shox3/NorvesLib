// 地図のタイル目録と、表示倍率や表示範囲に応じてタイルを選ぶ操作を定義する。
#pragma once

#include "Container/VariableArray.h"
#include "UI/Map/MapProjection.h"
#include <cstdint>

namespace Game::UI::Map
{
    struct MapTileLevel
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t TilesX = 0;
        uint32_t TilesY = 0;
        uint32_t FirstTile = 0; // 全段を通した先頭タイルの番号。
        uint32_t TileCount = 0;
    };

    struct MapTile
    {
        uint32_t X = 0;
        uint32_t Y = 0;
        Container::String LogicalPath;
        MapUVRect UV; // 地図全体に占める範囲。左上が原点で、下が V の正方向。
        uint32_t ContentWidth = 0;
        uint32_t ContentHeight = 0;
    };

    // GameThread で使う。段の添字が段番号で、0 が原寸。各段のタイルは上の行から左詰めで並ぶ。
    class MapTilePyramid
    {
    public:
        // 読み込みに失敗したときは目録を空にする。段が空の目録も読み込める。
        bool LoadFromJsonText(const Container::String& text, Container::String* outError = nullptr);
        void Clear();
        bool HasLevels() const { return !m_Levels.empty(); }

        const Container::VariableArray<MapTileLevel>& GetLevels() const { return m_Levels; }
        const Container::VariableArray<MapTile>& GetTiles() const { return m_Tiles; }
        uint32_t GetTileSize() const { return m_TileSize; }
        uint32_t GetBaseWidth() const { return m_BaseWidth; }
        uint32_t GetBaseHeight() const { return m_BaseHeight; }
        const Container::String& GetBaseLogicalPath() const { return m_BaseLogicalPath; }
        const Container::String& GetRegion() const { return m_Region; }

        // 地図全体を描く幅に足りる最も粗い段を返す。縮小版だけを使うときは -1。
        int32_t SelectLevel(double screenPxPerU) const;

        // 表示範囲に重なるタイルの通し番号を、表示範囲の中心に近い順に書き込む。
        void CollectVisibleTiles(int32_t levelIndex, const MapUVRect& visible,
                                 Container::VariableArray<uint32_t>& out) const;

        // 地図全体の矩形をタイル内に切り詰め、余白を除いた画像の UV に写す。重なりがなければ面積は 0。
        MapUVRect GetTileUVRect(uint32_t tileIndex, const MapUVRect& globalRect) const;

    private:
        Container::String m_Region;
        Container::String m_BaseLogicalPath;
        uint32_t m_BaseWidth = 0;
        uint32_t m_BaseHeight = 0;
        uint32_t m_TileSize = 0;
        Container::VariableArray<MapTileLevel> m_Levels;
        Container::VariableArray<MapTile> m_Tiles;
    };
} // namespace Game::UI::Map
