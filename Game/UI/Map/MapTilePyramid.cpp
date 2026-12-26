// 地図のタイル目録を検証し、表示する段とタイル、画像内の描画範囲を求める。
#include "UI/Map/MapTilePyramid.h"

#include "Text/JsonDocument.h"
#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        using NorvesLib::Core::JsonDocument;
        using NorvesLib::Core::JsonValue;

        bool ReadPositive(const JsonValue& value, uint32_t& out)
        {
            out = value.AsUInt32();
            return out != 0 && value.AsNumber() == out;
        }

        uint32_t DivideRoundUp(uint32_t pixels, uint32_t divisor)
        {
            return 1 + (pixels - 1) / divisor;
        }

        bool ReadTileUV(const JsonValue& uv, const MapTileLevel& level, uint32_t tileSize, MapTile& tile)
        {
            if (uv.GetArraySize() != 4)
            {
                return false;
            }
            tile.UV = {uv.GetArrayElement(0).AsNumber(-1.0), uv.GetArrayElement(1).AsNumber(-1.0),
                       uv.GetArrayElement(2).AsNumber(-1.0), uv.GetArrayElement(3).AsNumber(-1.0)};
            const auto& rect = tile.UV;
            if (!(0.0 <= rect.MinU && rect.MinU < rect.MaxU && rect.MaxU <= 1.0 &&
                  0.0 <= rect.MinV && rect.MinV < rect.MaxV && rect.MaxV <= 1.0))
            {
                return false;
            }

            // 表示範囲から行と列を直接求められるよう、目録の UV が画素の区切りと合うことも確認する。
            const uint32_t left = tile.X * tileSize;
            const uint32_t top = tile.Y * tileSize;
            constexpr double tolerance = 1e-6; // UV を画素に戻す際の丸め誤差（画素単位）。
            return std::abs(rect.MinU * level.Width - left) <= tolerance &&
                   std::abs(rect.MinV * level.Height - top) <= tolerance &&
                   std::abs(rect.MaxU * level.Width - (left + tile.ContentWidth)) <= tolerance &&
                   std::abs(rect.MaxV * level.Height - (top + tile.ContentHeight)) <= tolerance;
        }

        struct TileRange
        {
            uint32_t Begin;
            uint32_t End;
        };

        TileRange CandidateRange(double minimum, double maximum, uint32_t pixels, uint32_t tileSize, uint32_t count)
        {
            // 境界付近の丸めで漏れないよう、両側に 1 枚ずつ余裕を持たせ、後で UV の重なりを調べる。
            const double scale = static_cast<double>(pixels) / tileSize;
            const double begin = std::floor(minimum * scale) - 1.0;
            const double end = std::ceil(maximum * scale) + 1.0;
            return {static_cast<uint32_t>(std::clamp(begin, 0.0, static_cast<double>(count))),
                    static_cast<uint32_t>(std::clamp(end, 0.0, static_cast<double>(count)))};
        }
    }

    void MapTilePyramid::Clear()
    {
        *this = MapTilePyramid{};
    }

    bool MapTilePyramid::LoadFromJsonText(const Container::String& text, Container::String* outError)
    {
        const auto fail = [this, outError](const char* message)
        {
            Clear();
            if (outError)
            {
                *outError = message;
            }
            return false;
        };

        JsonDocument document;
        const bool bHasBom = text.size() >= 3 && text[0] == '\xEF' && text[1] == '\xBB' && text[2] == '\xBF';
        const bool bParsed = bHasBom ? JsonDocument::TryParse(text.substr(3), document)
                                     : JsonDocument::TryParse(text, document);
        if (!bParsed)
        {
            return fail("地図のタイル目録の JSON が不正です。");
        }
        Clear();
        const auto root = document.GetRoot();
        if (root.FindMember("version").AsNumber() != 1.0)
        {
            return fail("地図のタイル目録の version は 1 にしてください。");
        }
        m_Region = root.FindMember("region").AsString();
        if (m_Region.empty())
        {
            return fail("地図のタイル目録に地域名がありません。");
        }
        if (!ReadPositive(root.FindMember("tile_size"), m_TileSize) || m_TileSize < 4)
        {
            return fail("タイルの一辺は 4 画素以上の整数にしてください。");
        }
        const auto base = root.FindMember("base");
        m_BaseLogicalPath = base.FindMember("logical_path").AsString();
        if (m_BaseLogicalPath.empty() || !ReadPositive(base.FindMember("width"), m_BaseWidth) ||
            !ReadPositive(base.FindMember("height"), m_BaseHeight))
        {
            return fail("地図の縮小版の論理パス、幅または高さが不正です。");
        }
        uint32_t width = 0;
        uint32_t height = 0;
        if (!ReadPositive(root.FindMember("source_width"), width) ||
            !ReadPositive(root.FindMember("source_height"), height))
        {
            return fail("原寸の地図の幅と高さは正の整数にしてください。");
        }

        const auto levels = root.FindMember("levels");
        if (!levels.IsArray())
        {
            return fail("地図のタイル目録の levels は配列にしてください。");
        }
        for (size_t z = 0; z < levels.GetArraySize(); ++z)
        {
            const auto entry = levels.GetArrayElement(z);
            if ((!m_Levels.empty() && m_Levels.back().Width == 1 && m_Levels.back().Height == 1) ||
                entry.FindMember("level").AsNumber(-1.0) != static_cast<double>(z) ||
                entry.FindMember("width").AsNumber() != width || entry.FindMember("height").AsNumber() != height)
            {
                return fail("地図の段は z0 の原寸から順に並べ、幅と高さを半分にして端数を切り上げてください。");
            }

            MapTileLevel level;
            level.Width = width;
            level.Height = height;
            level.TilesX = DivideRoundUp(width, m_TileSize);
            level.TilesY = DivideRoundUp(height, m_TileSize);
            level.FirstTile = static_cast<uint32_t>(m_Tiles.size());
            const auto tiles = entry.FindMember("tiles");
            if (entry.FindMember("tiles_x").AsNumber() != level.TilesX ||
                entry.FindMember("tiles_y").AsNumber() != level.TilesY ||
                !ReadPositive(entry.FindMember("tile_count"), level.TileCount) ||
                level.TileCount != static_cast<uint64_t>(level.TilesX) * level.TilesY ||
                level.TileCount != tiles.GetArraySize() || level.TileCount > UINT32_MAX - level.FirstTile)
            {
                return fail("地図の段の寸法とタイルの列数、行数、枚数が一致しないか、総枚数が上限を超えています。");
            }

            for (uint32_t i = 0; i < level.TileCount; ++i)
            {
                const auto item = tiles.GetArrayElement(i);
                auto& tile = m_Tiles.emplace_back();
                tile.X = i % level.TilesX;
                tile.Y = i / level.TilesX;
                if (item.FindMember("x").AsNumber(-1.0) != tile.X || item.FindMember("y").AsNumber(-1.0) != tile.Y)
                {
                    return fail("タイルは上の行から順に、各行は左から右に並べてください。");
                }
                tile.LogicalPath = item.FindMember("logical_path").AsString();
                if (tile.LogicalPath.empty())
                {
                    return fail("地図のタイルに論理パスがありません。");
                }
                const auto content = item.FindMember("content");
                tile.ContentWidth = (std::min)(m_TileSize, width - tile.X * m_TileSize);
                tile.ContentHeight = (std::min)(m_TileSize, height - tile.Y * m_TileSize);
                if (content.GetArraySize() != 2 || content.GetArrayElement(0).AsNumber() != tile.ContentWidth ||
                    content.GetArrayElement(1).AsNumber() != tile.ContentHeight)
                {
                    return fail("タイルの有効な幅または高さが地図の寸法と一致しません。");
                }
                if (!ReadTileUV(item.FindMember("uv"), level, m_TileSize, tile))
                {
                    return fail("タイルの UV の範囲が不正か、地図上の位置と一致しません。");
                }
            }
            m_Levels.push_back(level);
            width = DivideRoundUp(width, 2);
            height = DivideRoundUp(height, 2);
        }
        if (outError)
        {
            outError->clear();
        }
        return true;
    }

    int32_t MapTilePyramid::SelectLevel(double screenPxPerU) const
    {
        if (!HasLevels() || !std::isfinite(screenPxPerU) || screenPxPerU <= m_BaseWidth)
        {
            return -1;
        }
        // 幅が画面上の幅以上なら密度は 1 以上。どの段でも足りないときは原寸を使う。
        for (size_t i = m_Levels.size(); i > 1; --i)
        {
            if (m_Levels[i - 1].Width >= screenPxPerU)
            {
                return static_cast<int32_t>(i - 1);
            }
        }
        return 0;
    }

    void MapTilePyramid::CollectVisibleTiles(int32_t levelIndex, const MapUVRect& visible,
                                            Container::VariableArray<uint32_t>& out) const
    {
        out.clear();
        if (levelIndex < 0 || static_cast<size_t>(levelIndex) >= m_Levels.size() ||
            !(visible.MinU < visible.MaxU && visible.MinV < visible.MaxV) ||
            visible.MaxU <= 0.0 || visible.MaxV <= 0.0 || visible.MinU >= 1.0 || visible.MinV >= 1.0)
        {
            return;
        }

        const auto& level = m_Levels[levelIndex];
        const auto columns = CandidateRange(visible.MinU, visible.MaxU, level.Width, m_TileSize, level.TilesX);
        const auto rows = CandidateRange(visible.MinV, visible.MaxV, level.Height, m_TileSize, level.TilesY);
        for (uint32_t y = rows.Begin; y < rows.End; ++y)
        {
            for (uint32_t x = columns.Begin; x < columns.End; ++x)
            {
                const uint32_t index = level.FirstTile + y * level.TilesX + x;
                const auto& uv = m_Tiles[index].UV;
                if (uv.MinU < visible.MaxU && uv.MaxU > visible.MinU &&
                    uv.MinV < visible.MaxV && uv.MaxV > visible.MinV)
                {
                    out.push_back(index);
                }
            }
        }

        const double centerU = (visible.MinU + visible.MaxU) * 0.5;
        const double centerV = (visible.MinV + visible.MaxV) * 0.5;
        const auto distanceSquared = [&](uint32_t index)
        {
            const auto& uv = m_Tiles[index].UV;
            const double du = (uv.MinU + uv.MaxU) * 0.5 - centerU;
            const double dv = (uv.MinV + uv.MaxV) * 0.5 - centerV;
            return du * du + dv * dv;
        };
        std::sort(out.begin(), out.end(), [&](uint32_t a, uint32_t b)
        {
            const double da = distanceSquared(a);
            const double db = distanceSquared(b);
            return da == db ? a < b : da < db;
        });
    }

    MapUVRect MapTilePyramid::GetTileUVRect(uint32_t tileIndex, const MapUVRect& globalRect) const
    {
        if (tileIndex >= m_Tiles.size() || !(globalRect.MinU < globalRect.MaxU && globalRect.MinV < globalRect.MaxV))
        {
            return {0.0, 0.0, 0.0, 0.0};
        }
        const auto& tile = m_Tiles[tileIndex];
        const auto& uv = tile.UV;
        const double maxU = static_cast<double>(tile.ContentWidth) / m_TileSize;
        const double maxV = static_cast<double>(tile.ContentHeight) / m_TileSize;
        const auto toU = [&](double u)
        {
            return std::clamp((u - uv.MinU) / (uv.MaxU - uv.MinU), 0.0, 1.0) * maxU;
        };
        const auto toV = [&](double v)
        {
            return std::clamp((v - uv.MinV) / (uv.MaxV - uv.MinV), 0.0, 1.0) * maxV;
        };
        return {toU(globalRect.MinU), toV(globalRect.MinV), toU(globalRect.MaxU), toV(globalRect.MaxV)};
    }
} // namespace Game::UI::Map
