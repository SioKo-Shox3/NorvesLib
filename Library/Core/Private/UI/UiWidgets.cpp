// UI の面、画像、文字、ゲージを描画リストの四角形に展開する。
#include "UI/UiWidgets.h"

#include "Resource/FontAtlas.h"
#include "UI/UiAtlas.h"
#include "UI/UiColor.h"
#include "UI/UiDrawList.h"
#include "UI/UiScaleModel.h"
#include "UI/UiTextStyles.h"
#include <algorithm>

namespace NorvesLib::Core::UI
{
    namespace
    {
        // 代替文字が必要になったところで初めて原文をコピーする。画像と未解決の記法は組版に残す。
        Container::AnsiStringView ExpandIconFallbacks(Container::AnsiStringView text, const IUiInlineIconSource& source,
                                                     Container::AnsiString& expanded)
        {
            size_t copiedUntil = 0;
            size_t start = text.find(TextLayout::IconPrefix);
            while (start != Container::AnsiStringView::npos)
            {
                const auto action = TextLayout::ReadInlineIconAction(text.substr(start));
                size_t next = start + TextLayout::IconPrefix.size();
                if (!action.empty())
                {
                    next += action.size() + 1;
                    UiInlineIcon icon;
                    if (source.ResolveInlineIcon(action, icon) && !icon.Texture.IsValid())
                    {
                        expanded.append(text.data() + copiedUntil, start - copiedUntil);
                        expanded += icon.FallbackText;
                        copiedUntil = next;
                    }
                }
                start = text.find(TextLayout::IconPrefix, next);
            }
            if (copiedUntil == 0)
            {
                return text;
            }
            expanded.append(text.data() + copiedUntil, text.size() - copiedUntil);
            return expanded;
        }

        struct SliceAxis
        {
            float EdgesPx[4];
            float EdgesUV[4];
        };

        SliceAxis MakeSliceAxis(float start, float size, float scale, float first, float last,
                                float sourceSize, float uv, float uvSize)
        {
            const float firstPx = UiScaleModel::SnapPx(first * scale);
            const float lastPx = UiScaleModel::SnapPx(last * scale);
            const float end = start + size;
            SliceAxis axis{{start, start + firstPx, end - lastPx, end}, {}};
            if (firstPx + lastPx > size)
            {
                // 二つの枠で同じ境界を使い、縮小後の丸めによる隙間や重なりを防ぐ。
                axis.EdgesPx[1] = start + UiScaleModel::SnapPx(size * firstPx / (firstPx + lastPx));
                axis.EdgesPx[2] = axis.EdgesPx[1];
            }

            // 元画像の枠の合計が寸法を超えていても、UV の境界が逆転しないようにする。
            const float span = std::max(sourceSize, first + last);
            axis.EdgesUV[0] = uv;
            axis.EdgesUV[1] = uv + uvSize * (first / span);
            axis.EdgesUV[2] = uv + uvSize * ((span - last) / span);
            axis.EdgesUV[3] = uv + uvSize;
            return axis;
        }
    }

    void DrawPanel(const UiWidgetContext& ctx, const UiRect& rectPx, const Math::Vector4& colorLinear,
                   UiDrawCategory category)
    {
        ctx.DrawList.AddQuad({.RectPx = rectPx, .Texture = ctx.Atlas.GetTexture(),
                              .UVRect = ctx.Atlas.GetWhiteRegion().UVRect, .ColorLinear = colorLinear,
                              .Category = category});
    }

    bool DrawNineSlice(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region,
                       const Math::Vector4& colorLinear, UiDrawCategory category)
    {
        const UiAtlasRegion* tile = ctx.Atlas.FindRegion(region);
        if (!tile)
        {
            return false;
        }
        if (rectPx.IsEmpty())
        {
            return true;
        }

        const UiInsets& border = tile->BorderPx;
        const Math::Vector4& uv = tile->UVRect;
        const float scale = ctx.Scale.GetUiScale();
        const SliceAxis x = MakeSliceAxis(rectPx.X, rectPx.Width, scale, border.Left, border.Right,
                                          tile->SourcePx.Width, uv.x, uv.z);
        const SliceAxis y = MakeSliceAxis(rectPx.Y, rectPx.Height, scale, border.Top, border.Bottom,
                                          tile->SourcePx.Height, uv.y, uv.w);
        UiQuad quad;
        quad.Texture = ctx.Atlas.GetTexture();
        quad.ColorLinear = colorLinear;
        quad.Category = category;
        for (int row = 0; row < 3; ++row)
        {
            for (int col = 0; col < 3; ++col)
            {
                quad.RectPx = UiRect::FromEdges(x.EdgesPx[col], y.EdgesPx[row], x.EdgesPx[col + 1], y.EdgesPx[row + 1]);
                if (quad.RectPx.IsEmpty())
                {
                    continue;
                }
                quad.UVRect = {x.EdgesUV[col], y.EdgesUV[row],
                               x.EdgesUV[col + 1] - x.EdgesUV[col], y.EdgesUV[row + 1] - y.EdgesUV[row]};
                ctx.DrawList.AddQuad(quad);
            }
        }
        return true;
    }

    UiRect GetNineSliceContentRect(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region)
    {
        const UiAtlasRegion* tile = ctx.Atlas.FindRegion(region);
        if (!tile)
        {
            return rectPx;
        }
        const UiInsets& padding = tile->PaddingPx;
        const float scale = ctx.Scale.GetUiScale();
        return rectPx.Inset({UiScaleModel::SnapPx(padding.Left * scale), UiScaleModel::SnapPx(padding.Top * scale),
                             UiScaleModel::SnapPx(padding.Right * scale), UiScaleModel::SnapPx(padding.Bottom * scale)});
    }

    bool DrawImage(const UiWidgetContext& ctx, const UiRect& rectPx, Container::AnsiStringView region,
                   const Math::Vector4& colorLinear)
    {
        const UiAtlasRegion* tile = ctx.Atlas.FindRegion(region);
        if (!tile)
        {
            return false;
        }
        DrawImage(ctx, rectPx, ctx.Atlas.GetTexture(), tile->UVRect, colorLinear);
        return true;
    }

    void DrawImage(const UiWidgetContext& ctx, const UiRect& rectPx, Rendering::TextureHandle texture,
                   const Math::Vector4& uvRect, const Math::Vector4& colorLinear, Rendering::BoardSampler sampler)
    {
        ctx.DrawList.AddQuad({.RectPx = rectPx, .Texture = texture, .UVRect = uvRect, .ColorLinear = colorLinear,
                              .Category = UiDrawCategory::Image, .Sampler = sampler});
    }

    UiRect DrawLabel(const UiWidgetContext& ctx, const UiRect& boxPx, Container::AnsiStringView utf8,
                     const UiLabelParams& params)
    {
        if (!ctx.TextStyles || boxPx.IsEmpty())
        {
            return {};
        }
        const FontAtlas* atlas = ctx.TextStyles->GetAtlas(params.Style);
        const auto texture = ctx.TextStyles->GetTextureHandle(params.Style);
        if (!atlas || !texture.IsValid())
        {
            return {};
        }

        const float bakedScale = ctx.TextStyles->GetBakedUiScale(params.Style);
        const float ratio = bakedScale > 0.0f ? ctx.Scale.GetUiScale() / bakedScale : 1.0f;
        TextLayoutSettings settings;
        settings.MaxWidthPx = params.bWrap ? boxPx.Width / ratio : 0.0f;
        settings.Align = params.Align;
        settings.MaxLines = params.MaxLines;
        settings.bEllipsis = params.bEllipsis;
        settings.LineSpacing = params.LineSpacing;
        // 色タグが取らない負のアルファをタグ外の印にし、ラベル色が異なっても同じ組版を再利用する。
        const Math::Vector4 untaggedColor{0.0f, 0.0f, 0.0f, -1.0f};
        settings.DefaultColor = untaggedColor;
        Container::AnsiString expanded;
        if (ctx.InlineIcons)
        {
            settings.InlineIconGeneration = ctx.InlineIcons->GetInlineIconGeneration();
            utf8 = ExpandIconFallbacks(utf8, *ctx.InlineIcons, expanded);
        }
        const TextLayoutResult* layout = ctx.TextStyles->Layout(params.Style, utf8, settings);
        if (!layout)
        {
            return {};
        }

        float originX = boxPx.X;
        if (!params.bWrap)
        {
            // 折り返さない組版は最長行の内側で揃うため、行のまとまりを箱の中で寄せる。
            const float extraWidth = boxPx.Width - layout->SizePx.x * ratio;
            if (params.Align == TextAlign::Center)
            {
                originX += extraWidth * 0.5f;
            }
            else if (params.Align == TextAlign::Right)
            {
                originX += extraWidth;
            }
        }
        const float originY = boxPx.Y + (boxPx.Height - layout->SizePx.y * ratio) * params.VerticalAlign;
        const bool nativeSize = ratio == 1.0f;
        UiQuad quad;
        if (!ctx.TextStyles->TryGetTextureClearSerial(params.Style, quad.TextureClearSerial))
        {
            return {};
        }
        quad.Texture = texture;
        quad.Category = UiDrawCategory::Text;
        quad.Sampler = nativeSize ? Rendering::BoardSampler::Point : Rendering::BoardSampler::LinearClamp;
        const bool clipped = ctx.DrawList.HasClipRect();
        const UiRect clip = ctx.DrawList.GetClipRect();
        UiRect bounds;
        const auto addLabelQuad = [&](const UiQuad& item)
        {
            if (ctx.DrawList.AddQuad(item))
            {
                const UiRect visible = clipped ? UiRect::Intersect(clip, item.RectPx) : item.RectPx;
                bounds = bounds.IsEmpty() ? visible :
                    UiRect::FromEdges(std::min(bounds.X, visible.X), std::min(bounds.Y, visible.Y),
                                      std::max(bounds.Right(), visible.Right()), std::max(bounds.Bottom(), visible.Bottom()));
            }
        };
        for (const TextLayoutGlyph& placed : layout->Glyphs)
        {
            if (placed.Codepoint == 0)
            {
                continue;
            }
            const FontAtlasGlyph& glyph = atlas->GetGlyph(placed.Codepoint);
            if (!glyph.bValid || glyph.SizePx.x <= 0.0f || glyph.SizePx.y <= 0.0f)
            {
                continue;
            }
            const float x = UiScaleModel::SnapPx(originX + (placed.PenPx.x + glyph.BearingPx.x) * ratio);
            const float y = UiScaleModel::SnapPx(originY + (placed.PenPx.y - glyph.BearingPx.y) * ratio);
            quad.RectPx = {x, y, glyph.SizePx.x * ratio, glyph.SizePx.y * ratio};
            quad.UVRect = glyph.UVRect;
            const auto& color = placed.Color;
            quad.ColorLinear = color.w < 0.0f ? params.ColorLinear
                : Math::Vector4{SrgbToLinear(color.x), SrgbToLinear(color.y), SrgbToLinear(color.z),
                                color.w * params.ColorLinear.w};
            addLabelQuad(quad);
        }
        if (ctx.InlineIcons && !layout->Icons.empty())
        {
            const auto* metrics = ctx.TextStyles->GetMetrics(params.Style);
            const float ascender = metrics->GetAscenderPx();
            const float size = (ascender + metrics->GetDescenderPx()) * ratio;
            for (const auto& placed : layout->Icons)
            {
                UiInlineIcon icon;
                if (!ctx.InlineIcons->ResolveInlineIcon(placed.Action, icon) || !icon.Texture.IsValid())
                {
                    continue;
                }
                const auto& pen = layout->Glyphs[placed.GlyphIndex].PenPx;
                const float x = UiScaleModel::SnapPx(originX + pen.x * ratio);
                const float y = UiScaleModel::SnapPx(originY + (pen.y - ascender) * ratio);
                addLabelQuad({.RectPx = {x, y, size, size}, .Texture = icon.Texture, .UVRect = icon.UVRect,
                              .ColorLinear = {1.0f, 1.0f, 1.0f, params.ColorLinear.w},
                              .Category = UiDrawCategory::Image, .Sampler = Rendering::BoardSampler::LinearClamp});
            }
        }
        return bounds;
    }

    void DrawGaugeBar(const UiWidgetContext& ctx, const UiRect& rectPx, float fill01, const UiGaugeBarParams& params)
    {
        if (params.TrackRegion.empty() || !DrawNineSlice(ctx, rectPx, params.TrackRegion, params.TrackColorLinear))
        {
            DrawPanel(ctx, rectPx, params.TrackColorLinear);
        }

        const float fill = std::clamp(fill01, 0.0f, 1.0f);
        float left = rectPx.X;
        float top = rectPx.Y;
        float right = rectPx.Right();
        float bottom = rectPx.Bottom();
        switch (params.Direction)
        {
        case UiGaugeFillDirection::LeftToRight:
            right = UiScaleModel::SnapPx(left + rectPx.Width * fill);
            break;
        case UiGaugeFillDirection::RightToLeft:
            left = UiScaleModel::SnapPx(right - rectPx.Width * fill);
            break;
        case UiGaugeFillDirection::BottomToTop:
            top = UiScaleModel::SnapPx(bottom - rectPx.Height * fill);
            break;
        case UiGaugeFillDirection::TopToBottom:
            bottom = UiScaleModel::SnapPx(top + rectPx.Height * fill);
            break;
        }
        const UiRect fillRect = UiRect::FromEdges(left, top, right, bottom);
        if (!fillRect.IsEmpty())
        {
            DrawPanel(ctx, fillRect, params.FillColorLinear, UiDrawCategory::Image);
        }
    }

    void DrawGaugeArc(const UiWidgetContext& ctx, const UiRect& rectPx, float fill01, const UiGaugeArcParams& params)
    {
        UiQuad quad;
        quad.RectPx = rectPx;
        quad.Texture = ctx.Atlas.GetTexture();
        quad.UVRect = ctx.Atlas.GetWhiteRegion().UVRect;
        quad.Category = UiDrawCategory::Image;
        quad.ShaderKind = Rendering::BoardShaderKind::RadialFill;
        quad.ShaderParams = {1.0f, params.StartTurns, std::clamp(params.InnerRadiusRatio, 0.0f, 1.0f),
                             params.bClockwise ? 1.0f : -1.0f};
        if (params.TrackColorLinear.w > 0.0f)
        {
            quad.ColorLinear = params.TrackColorLinear;
            ctx.DrawList.AddQuad(quad);
        }
        quad.ColorLinear = params.FillColorLinear;
        quad.ShaderParams.x = std::clamp(fill01, 0.0f, 1.0f);
        ctx.DrawList.AddQuad(quad);
    }
} // namespace NorvesLib::Core::UI
