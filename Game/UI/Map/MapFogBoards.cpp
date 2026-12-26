// 表示域に合わせて地図の板を作り、発見済みの範囲に同じ地図を通常の明るさで重ねる。
#include "UI/Map/MapFogBoards.h"

#include "UI/Map/MapTilePyramid.h"
#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        namespace Rendering = NorvesLib::Core::Rendering;
        using NorvesLib::Core::UI::UiQuad;
        using NorvesLib::Core::UI::UiRect;

        float RoundPixel(double value)
        {
            return static_cast<float>(std::floor(value + 0.5));
        }

        UiRect RoundedRect(const MapWindowPoint& topLeft, const MapWindowPoint& bottomRight)
        {
            return UiRect::FromEdges(RoundPixel(topLeft.X), RoundPixel(topLeft.Y),
                                     RoundPixel(bottomRight.X), RoundPixel(bottomRight.Y));
        }

        // 下地と発見済みの板で同じ画素の UV がそろうよう、どちらも丸めた後の境界を WindowToUV で戻す。
        MapUVRect WindowRectToUV(const MapProjection& projection, const MapWindow& window, const UiRect& rect)
        {
            const auto start = projection.WindowToUV({rect.X, rect.Y}, window);
            const auto end = projection.WindowToUV({rect.Right(), rect.Bottom()}, window);
            return {std::clamp(start.U, 0.0, 1.0), std::clamp(start.V, 0.0, 1.0),
                    std::clamp(end.U, 0.0, 1.0), std::clamp(end.V, 0.0, 1.0)};
        }

        NorvesLib::Math::Vector4 TextureRect(const MapUVRect& uv)
        {
            return {static_cast<float>(uv.MinU), static_cast<float>(uv.MinV),
                    static_cast<float>(uv.MaxU - uv.MinU), static_cast<float>(uv.MaxV - uv.MinV)};
        }
    }

    uint32_t BuildMapFogQuads(const MapProjection& projection, const MapWindow& window, const DiscoveredGrid& grid,
                              const MapBoardTexture& texture, const MapFogStyle& style,
                              Container::VariableArray<DiscoveredGridRun>& scratchRuns,
                              Container::VariableArray<UiQuad>& out)
    {
        const auto viewport = projection.ViewportRect(window);
        constexpr double pixelTolerance = 1e-6;
        const UiRect mapRect = UiRect::FromEdges(
            static_cast<float>(std::ceil(viewport.X - pixelTolerance)),
            static_cast<float>(std::ceil(viewport.Y - pixelTolerance)),
            static_cast<float>(std::floor(viewport.X + viewport.Width + pixelTolerance)),
            static_cast<float>(std::floor(viewport.Y + viewport.Height + pixelTolerance)));
        const MapUVRect visible = WindowRectToUV(projection, window, mapRect);
        if (mapRect.IsEmpty() || visible.MinU >= visible.MaxU || visible.MinV >= visible.MaxV)
        {
            scratchRuns.clear();
            return 0;
        }

        const bool hasGrid = grid.IsInitialized();
        const float tint = hasGrid ? style.UndiscoveredTint : 1.0f;
        UiQuad quad;
        quad.RectPx = mapRect;
        quad.UVRect = TextureRect(visible);
        quad.ColorLinear = {tint, tint, tint, style.Alpha};
        quad.Category = NorvesLib::Core::UI::UiDrawCategory::Image;
        quad.Sampler = Rendering::BoardSampler::LinearMipClamp;
        quad.ShaderKind = Rendering::BoardShaderKind::Standard;
        quad.Blend = Rendering::BlendMode::Translucent;
        quad.RotationRadians = 0.0f;
        quad.Texture = texture.Texture;
        quad.TextureClearSerial = texture.TextureClearSerial;
        out.push_back(quad);

        if (!hasGrid)
        {
            scratchRuns.clear();
            return 1;
        }

        grid.BuildRuns(scratchRuns);
        const double width = grid.GetWidth();
        const double height = grid.GetHeight();
        quad.ColorLinear = {1.0f, 1.0f, 1.0f, style.Alpha};
        uint32_t count = 1;
        for (const auto& run : scratchRuns)
        {
            const double minU = (std::max)(visible.MinU, run.Start / width);
            const double minV = (std::max)(visible.MinV, run.Row / height);
            const double maxU = (std::min)(visible.MaxU, (run.Start + run.Length) / width);
            const double maxV = (std::min)(visible.MaxV, (run.Row + 1) / height);
            if (minU >= maxU || minV >= maxV)
            {
                continue;
            }

            const auto topLeft = projection.UVToWindow({minU, minV}, window);
            const auto bottomRight = projection.UVToWindow({maxU, maxV}, window);
            const UiRect rect = UiRect::Intersect(mapRect, RoundedRect(topLeft, bottomRight));
            if (rect.IsEmpty())
            {
                continue;
            }

            quad.RectPx = rect;
            quad.UVRect = TextureRect(WindowRectToUV(projection, window, rect));
            out.push_back(quad);
            ++count;
        }
        return count;
    }

    uint32_t AppendMapFogBoards(NorvesLib::Core::UI::UiDrawList& drawList, const MapProjection& projection,
                                const MapWindow& window, const DiscoveredGrid& grid, const MapBoardTexture& texture,
                                const MapFogStyle& style, Container::VariableArray<DiscoveredGridRun>& scratchRuns,
                                Container::VariableArray<UiQuad>& scratchQuads)
    {
        scratchQuads.clear();
        BuildMapFogQuads(projection, window, grid, texture, style, scratchRuns, scratchQuads);
        uint32_t count = 0;
        for (const auto& quad : scratchQuads)
        {
            if (drawList.AddQuad(quad))
            {
                ++count;
            }
        }
        return count;
    }

    uint32_t AppendMapTileFogBoards(NorvesLib::Core::UI::UiDrawList& drawList, const MapProjection& projection,
                                    const MapWindow& window, const MapTilePyramid& tiles, uint32_t tileIndex,
                                    const MapBoardTexture& texture, Container::Span<const UiQuad> baseQuads)
    {
        if (tileIndex >= tiles.GetTiles().size() || baseQuads.empty()) return 0;

        // 隣り合うタイルの境界は地図全体の同じ UV から丸める。
        const auto& uv = tiles.GetTiles()[tileIndex].UV;
        const auto topLeft = projection.UVToWindow({uv.MinU, uv.MinV}, window);
        const auto bottomRight = projection.UVToWindow({uv.MaxU, uv.MaxV}, window);
        const UiRect tileRect = RoundedRect(topLeft, bottomRight);
        if (tileRect.IsEmpty()) return 0;

        // 縮小版で表示域の内側に丸めた下地と、発見済みの各ランの位置と色をそのまま使う。
        uint32_t count = 0;
        for (const auto& base : baseQuads)
        {
            const UiRect rect = UiRect::Intersect(tileRect, base.RectPx);
            if (rect.IsEmpty()) continue;

            UiQuad quad = base;
            quad.RectPx = rect;
            quad.UVRect = TextureRect(tiles.GetTileUVRect(tileIndex, WindowRectToUV(projection, window, rect)));
            quad.Texture = texture.Texture;
            quad.TextureClearSerial = texture.TextureClearSerial;
            if (drawList.AddQuad(quad)) ++count;
        }
        return count;
    }
}
