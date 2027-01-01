// 地形の全体格子から 1 タイル分の線形 NVTEX を作る。
#pragma once

#include "Asset/CookedTextureFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Tools::AssetCook
{
    struct TerrainLayerTile
    {
        uint32_t TileX = 0;
        uint32_t TileZ = 0;
        uint32_t TileCells = 0;
        uint32_t GridWidth = 0;  // 全体の x 方向の標本数。
        uint32_t GridHeight = 0; // 全体の z 方向の標本数。
        float HeightMinM = 0.0f; // ファイル全体で高さの量子化に使う下限 [m]。
        float HeightMaxM = 0.0f; // 同じく上限 [m]。
    };

    // 標本は z 行ごとに x 昇順で、R8・RG8・RGBA8 のいずれかに詰めて渡す。
    [[nodiscard]] bool CutTerrainLayerTile8(const TerrainLayerTile& tile, Core::Container::Span<const uint8_t> pixels,
                                           Core::Asset::CookedTexturePixelFormat format, Core::Container::VariableArray<uint8_t>& outBytes,
                                           Core::Container::AnsiString& error);

    // 0 と 255 の印を R8 に切り出し、縮小元に 255 が一つでもあれば印を残す。
    [[nodiscard]] bool CutTerrainHoleTile(const TerrainLayerTile& tile, Core::Container::Span<const uint8_t> pixels,
                                          Core::Container::VariableArray<uint8_t>& outBytes, Core::Container::AnsiString& error);

    // 量子化済みの R16 を精度を保ったまま切り出す。
    [[nodiscard]] bool CutTerrainLayerTile16(const TerrainLayerTile& tile, Core::Container::Span<const uint16_t> samples,
                                            Core::Container::VariableArray<uint8_t>& outBytes, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
