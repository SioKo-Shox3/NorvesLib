// 高さ場と同じ位置に標本を持つ地形の層を集め、指定した位置の四隅を求める。
#pragma once

#include "Asset/CookedTerrainFormat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

namespace NorvesLib::Core::Vegetation::TerrainLayerSamples
{
    struct LayerFormat
    {
        Asset::AssetPackageFourCC FourCC;
        Asset::CookedTexturePixelFormat PixelFormat;
        const char* Semantic;
        size_t BytesPerPixel = Asset::GetCookedTextureBytesPerPixel(PixelFormat);
    };

    inline constexpr LayerFormat Protection{Asset::CookedTerrainFormatV0::ProtectionLayerFourCC,
                                            Asset::CookedTexturePixelFormat::R8UNorm,
                                            Asset::CookedTerrainFormatV0::ProtectionSemantic};
    inline constexpr LayerFormat Trail{Asset::CookedTerrainFormatV0::TrailLayerFourCC,
                                       Asset::CookedTexturePixelFormat::RG8UNorm,
                                       Asset::CookedTerrainFormatV0::TrailSemantic};

    struct Corners
    {
        const uint8_t* TopLeft;
        const uint8_t* TopRight;
        const uint8_t* BottomLeft;
        const uint8_t* BottomRight;
        double WeightX;
        double WeightZ;

        float Interpolate(size_t channel) const
        {
            const double a = TopLeft[channel];
            const double b = TopRight[channel];
            const double c = BottomLeft[channel];
            const double d = BottomRight[channel];
            // 差で補間すると、四隅がすべて 255 のときは両方向とも差が 0 になり厳密に 1 が残る。
            const double top = a + (b - a) * WeightX;
            const double bottom = c + (d - c) * WeightX;
            return static_cast<float>((top + (bottom - top) * WeightZ) / 255.0);
        }
    };

    template<typename Grid>
    bool FindCorners(const Grid& grid, double x, double z, size_t bytesPerPixel, Corners& out)
    {
        const uint64_t count = static_cast<uint64_t>(grid.Columns) * grid.Rows;
        if (count == 0 || grid.Samples.size() / bytesPerPixel != count || grid.Samples.size() % bytesPerPixel != 0 ||
            !std::isfinite(grid.Spacing) || grid.Spacing <= 0)
        {
            return false;
        }

        // 端の標本を割り算の丸めで範囲外にしないよう、ワールド座標で先に判定する。
        const double lastX = grid.OriginX + (grid.Columns - 1) * grid.Spacing;
        const double lastZ = grid.OriginZ + (grid.Rows - 1) * grid.Spacing;
        if (!(x >= grid.OriginX && x <= lastX && z >= grid.OriginZ && z <= lastZ) ||
            !std::isfinite(x) || !std::isfinite(z))
        {
            return false;
        }
        const double u = x == lastX && x != grid.OriginX ? grid.Columns - 1 :
                         std::min<double>((x - grid.OriginX) / grid.Spacing, grid.Columns - 1);
        const double v = z == lastZ && z != grid.OriginZ ? grid.Rows - 1 :
                         std::min<double>((z - grid.OriginZ) / grid.Spacing, grid.Rows - 1);
        const size_t x0 = static_cast<size_t>(u);
        const size_t z0 = static_cast<size_t>(v);
        const size_t x1 = std::min<size_t>(x0 + 1, grid.Columns - 1);
        const size_t z1 = std::min<size_t>(z0 + 1, grid.Rows - 1);
        const auto* top = grid.Samples.data() + z0 * grid.Columns * bytesPerPixel;
        const auto* bottom = grid.Samples.data() + z1 * grid.Columns * bytesPerPixel;
        out.TopLeft = top + x0 * bytesPerPixel;
        out.TopRight = top + x1 * bytesPerPixel;
        out.BottomLeft = bottom + x0 * bytesPerPixel;
        out.BottomRight = bottom + x1 * bytesPerPixel;
        out.WeightX = u - static_cast<double>(x0);
        out.WeightZ = v - static_cast<double>(z0);
        return true;
    }

    template<typename Grid>
    bool BuildGrid(const Asset::CookedTerrainData& terrain, const LayerFormat& format, Grid& out, const char*& outError)
    {
        out.OriginX = out.OriginZ = out.Spacing = 0;
        out.Columns = out.Rows = 0;
        out.Samples.clear();
        outError = nullptr;
        const int32_t index = terrain.FindLayer(format.FourCC);
        if (index < 0)
        {
            return true;
        }
        const bool bTrail = format.FourCC == Trail.FourCC;
        const size_t bytesPerPixel = format.BytesPerPixel;
        const auto layerIndex = static_cast<uint32_t>(index);
        const auto& layer = terrain.Layers[layerIndex];
        if (layer.Encoding != Asset::CookedTerrainFormatV0::LayerEncodingEmbeddedNvtex ||
            layer.PixelFormat != format.PixelFormat ||
            layer.ColorSpace != Asset::CookedTextureColorSpace::Linear ||
            layer.Semantic != format.Semantic)
        {
            outError = bTrail
                ? "TRL0 の格納方法、画素形式、色空間、意味の文字列のいずれかが正しくありません"
                : "PRT0 の格納方法、画素形式、色空間、意味の文字列のいずれかが正しくありません";
            return false;
        }

        // 端の標本を加えても各辺が 32 ビットに収まれば、標本数は 64 ビットで計算できる。
        const uint64_t tileCount = static_cast<uint64_t>(terrain.TileCountX) * terrain.TileCountZ;
        if (terrain.TileCells == 0 || tileCount == 0 || tileCount > UINT32_MAX || terrain.Tiles.size() != tileCount ||
            terrain.CellCountX == UINT32_MAX || terrain.CellCountZ == UINT32_MAX ||
            static_cast<uint64_t>(terrain.TileCountX) * terrain.TileCells != terrain.CellCountX ||
            static_cast<uint64_t>(terrain.TileCountZ) * terrain.TileCells != terrain.CellCountZ ||
            !std::isfinite(terrain.OriginX) || !std::isfinite(terrain.OriginZ) ||
            !std::isfinite(terrain.CellSizeM) || terrain.CellSizeM <= 0)
        {
            outError = bTrail
                ? "TRL0 の格子の寸法、原点、標本間隔またはタイル数が正しくありません"
                : "PRT0 の格子の寸法、原点、標本間隔またはタイル数が正しくありません";
            return false;
        }
        const uint32_t columns = terrain.CellCountX + 1;
        const uint32_t rows = terrain.CellCountZ + 1;
        const uint64_t count = static_cast<uint64_t>(columns) * rows;
        if (count > out.Samples.max_size() / bytesPerPixel)
        {
            outError = bTrail
                ? "TRL0 の標本数が配列の上限を超えています"
                : "PRT0 の標本数が配列の上限を超えています";
            return false;
        }

        try
        {
            const size_t side = terrain.TileCells + 1;
            const size_t rowBytes = side * bytesPerPixel;
            Container::VariableArray<uint8_t> samples(static_cast<size_t>(count) * bytesPerPixel);
            for (uint32_t i = 0; i < tileCount; ++i)
            {
                const auto& tile = terrain.Tiles[i];
                if (tile.TileX >= terrain.TileCountX || tile.TileZ >= terrain.TileCountZ)
                {
                    outError = bTrail
                        ? "TRL0 のタイル座標が格子の範囲外です"
                        : "PRT0 のタイル座標が格子の範囲外です";
                    return false;
                }
                const auto parsed = Asset::ParseCookedTexture(terrain.GetLayerBlob(i, layerIndex), true);
                const auto& texture = parsed.Texture;
                if (!parsed.Succeeded() || texture.PixelFormat != format.PixelFormat ||
                    texture.ColorSpace != Asset::CookedTextureColorSpace::Linear || texture.LayerCount != 1 ||
                    texture.Width != side || texture.Height != side)
                {
                    outError = bTrail
                        ? "TRL0 のタイルには高さと同じ標本数で線形の RG8UNorm を 1 層持つ NVTEX が必要です"
                        : "PRT0 のタイルには高さと同じ標本数で線形の R8UNorm を 1 層持つ NVTEX が必要です";
                    return false;
                }
                const auto bytes = texture.GetMipBytes(0);
                if (bytes.size() != side * rowBytes)
                {
                    outError = bTrail
                        ? "TRL0 の mip0 のバイト数がタイルの標本数と一致しません"
                        : "PRT0 の mip0 のバイト数がタイルの標本数と一致しません";
                    return false;
                }
                // 共有辺では後で読むタイルの標本を使う。
                const size_t column = tile.TileX * terrain.TileCells;
                const size_t row = tile.TileZ * terrain.TileCells;
                for (size_t z = 0; z < side; ++z)
                {
                    std::memcpy(samples.data() + ((row + z) * columns + column) * bytesPerPixel,
                                bytes.data() + z * rowBytes, rowBytes);
                }
            }
            out.Samples = std::move(samples);
        }
        catch (const std::bad_alloc&)
        {
            outError = bTrail
                ? "TRL0 の格子を作るメモリを確保できません"
                : "PRT0 の格子を作るメモリを確保できません";
            return false;
        }
        catch (const std::length_error&)
        {
            outError = bTrail
                ? "TRL0 の配列が格納上限を超えています"
                : "PRT0 の配列が格納上限を超えています";
            return false;
        }
        out.Columns = columns;
        out.Rows = rows;
        out.OriginX = terrain.OriginX;
        out.OriginZ = terrain.OriginZ;
        out.Spacing = terrain.CellSizeM;
        return true;
    }
} // namespace NorvesLib::Core::Vegetation::TerrainLayerSamples
