// 表示域に合わせて地図の板を作り、発見済みの範囲に同じ地図を通常の明るさで重ねる。
#include "UI/Map/MapFogBoards.h"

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
        const UiRect mapRect = RoundedRect({viewport.X, viewport.Y},
                                           {viewport.X + viewport.Width, viewport.Y + viewport.Height});
        const auto uv = projection.VisibleUVRect(window);
        const MapUVRect visible{std::clamp(uv.MinU, 0.0, 1.0), std::clamp(uv.MinV, 0.0, 1.0),
                                std::clamp(uv.MaxU, 0.0, 1.0), std::clamp(uv.MaxV, 0.0, 1.0)};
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

            // 丸めて切り詰めた後の画素の境界から、地図上の対応する範囲を求め直す。
            const auto start = projection.WindowToUV({rect.X, rect.Y}, window);
            const auto end = projection.WindowToUV({rect.Right(), rect.Bottom()}, window);
            quad.RectPx = rect;
            quad.UVRect = TextureRect({start.U, start.V, end.U, end.V});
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
}
