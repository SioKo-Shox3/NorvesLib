// 共有する辺を含め、全体格子の同じ位置からタイルの標本を切り出す。
#include "TerrainLayerTiles.h"

#include "Asset/CookedTerrainFormat.h"
#include "TextureCooker.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Asset::CookedTexturePixelFormat;
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;

    namespace
    {
        bool ValidateTile(const TerrainLayerTile& tile, size_t length, size_t channels, AnsiString& error)
        {
            const uint32_t cells = tile.TileCells;
            if (cells < 8 || cells > 1024 || (cells & (cells - 1)) != 0)
            {
                error = "TileCells は 8..1024 の 2 の冪にしてください。";
                return false;
            }
            if (tile.GridWidth <= cells || tile.GridHeight <= cells ||
                (tile.GridWidth - 1) % cells != 0 || (tile.GridHeight - 1) % cells != 0)
            {
                error = "全体格子の幅と高さはタイルのセル数の正の倍数に 1 を足した標本数にしてください。";
                return false;
            }
            if (tile.TileX >= (tile.GridWidth - 1) / cells || tile.TileZ >= (tile.GridHeight - 1) / cells)
            {
                error = "タイルの番号が全体格子の範囲外です。";
                return false;
            }
            // 標本数にチャンネル数を掛けると桁あふれし得るので、配列の長さを割って比べる。
            const uint64_t count = static_cast<uint64_t>(tile.GridWidth) * tile.GridHeight;
            if (length % channels != 0 || length / channels != count)
            {
                error = "層の配列の大きさが全体格子の標本数と画素形式に合いません。";
                return false;
            }
            return true;
        }

        // 次のタイルはこのタイルの最後の標本から始まる。
        size_t RowStart(const TerrainLayerTile& tile, uint32_t z)
        {
            return static_cast<size_t>(tile.TileZ * tile.TileCells + z) * tile.GridWidth + tile.TileX * tile.TileCells;
        }
    } // namespace

    bool CutTerrainLayerTile8(const TerrainLayerTile& tile, Span<const uint8_t> pixels, CookedTexturePixelFormat format,
                              VariableArray<uint8_t>& outBytes, AnsiString& error)
    try
    {
        size_t channels;
        const char* name;
        switch (format)
        {
        case CookedTexturePixelFormat::R8UNorm:
            channels = 1;
            name = "nvtex.v0.r8.linear";
            break;
        case CookedTexturePixelFormat::RG8UNorm:
            channels = 2;
            name = "nvtex.v0.rg8.linear";
            break;
        case CookedTexturePixelFormat::RGBA8UNorm:
            channels = 4;
            name = "nvtex.v0.rgba8.linear";
            break;
        default:
            error = "8 ビットの層には R8・RG8・RGBA8 の UNorm を指定してください。";
            return false;
        }
        if (!ValidateTile(tile, pixels.data() ? pixels.size() : 0, channels, error))
        {
            return false;
        }

        const uint32_t side = tile.TileCells + 1;
        VariableArray<uint8_t> rgba(static_cast<size_t>(side) * side * 4);
        for (uint32_t z = 0; z < side; ++z)
        {
            const size_t start = RowStart(tile, z);
            for (uint32_t x = 0; x < side; ++x)
            {
                const size_t src = (start + x) * channels;
                const size_t dst = (static_cast<size_t>(z) * side + x) * 4;
                rgba[dst] = pixels[src];
                rgba[dst + 1] = channels >= 2 ? pixels[src + 1] : 0;
                rgba[dst + 2] = channels == 4 ? pixels[src + 2] : 0;
                rgba[dst + 3] = channels == 4 ? pixels[src + 3] : 255;
            }
        }
        TextureCookResult texture;
        if (!CookRgba8ToNvtex(rgba, side, side, name, texture, error))
        {
            error = "8 ビットのタイルを線形 NVTEX に変換できません。" + error;
            return false;
        }
        outBytes = std::move(texture.NvtexBytes);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "8 ビットのタイルを作るメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "8 ビットのタイルが配列の格納上限を超えました。";
        return false;
    }

    bool CutTerrainLayerTile16(const TerrainLayerTile& tile, Span<const uint16_t> samples,
                               VariableArray<uint8_t>& outBytes, AnsiString& error)
    try
    {
        if (!ValidateTile(tile, samples.data() ? samples.size() : 0, 1, error))
        {
            return false;
        }
        const uint32_t side = tile.TileCells + 1;
        VariableArray<uint16_t> values(static_cast<size_t>(side) * side);
        for (uint32_t z = 0; z < side; ++z)
        {
            std::copy_n(samples.data() + RowStart(tile, z), side, values.data() + static_cast<size_t>(z) * side);
        }
        if (!Core::Asset::BuildCookedTerrainLayerR16(values, side, outBytes))
        {
            error = "16 ビットのタイルを線形 R16 の NVTEX に変換できません。";
            return false;
        }
        return true;
    }
    catch (const std::bad_alloc&)
    {
        error = "16 ビットのタイルを作るメモリを確保できません。";
        return false;
    }
    catch (const std::length_error&)
    {
        error = "16 ビットのタイルが配列の格納上限を超えました。";
        return false;
    }
} // namespace NorvesLib::Tools::AssetCook
