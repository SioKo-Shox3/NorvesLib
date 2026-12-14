// ボタン、スライダー、トグル、スクロールリストの操作と描画を扱う。
#include "UI/UiControls.h"

#include "UI/UiDrawList.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::UI
{
    namespace
    {
        UiWidgetState RegisterControl(UiInteraction& interaction, const UiControlDesc& desc,
                                      bool bCapturesHorizontal = false)
        {
            UiFocusable item;
            item.Id = desc.Id;
            item.RectPx = desc.RectPx;
            item.bEnabled = desc.bEnabled;
            item.bCapturesHorizontal = bCapturesHorizontal;
            item.NavUp = desc.NavUp;
            item.NavDown = desc.NavDown;
            item.NavLeft = desc.NavLeft;
            item.NavRight = desc.NavRight;
            return interaction.Register(item);
        }

        const UiControlStyle& ResolveStyle(const UiControlDesc& desc)
        {
            return desc.Style ? *desc.Style : GetDefaultUiControlStyle();
        }

        const Math::Vector4& BackgroundColor(const UiControlStyle& style, const UiWidgetState& state)
        {
            if (!state.bEnabled)
            {
                return style.DisabledColorLinear;
            }
            if (state.bPressed)
            {
                return style.PressedColorLinear;
            }
            return state.bHovered || state.bFocused ? style.HoverColorLinear : style.NormalColorLinear;
        }

        void DrawBackground(const UiWidgetContext& ctx, const UiRect& rect, const UiControlStyle& style,
                            const UiWidgetState& state)
        {
            const auto& color = BackgroundColor(style, state);
            if (style.FrameRegion.empty() || !DrawNineSlice(ctx, rect, style.FrameRegion, color))
            {
                DrawPanel(ctx, rect, color);
            }
        }

        void DrawFocus(const UiWidgetContext& ctx, const UiRect& rect, const UiControlStyle& style,
                       const UiWidgetState& state)
        {
            if (state.bFocused && !style.FocusRegion.empty())
            {
                DrawNineSlice(ctx, rect, style.FocusRegion, style.FocusColorLinear);
            }
        }

        void DrawControlLabel(const UiWidgetContext& ctx, const UiRect& rect, const UiControlStyle& style,
                              const UiWidgetState& state, Container::AnsiStringView label, TextAlign align)
        {
            UiLabelParams params;
            params.Style = style.TextStyle;
            params.ColorLinear = state.bEnabled ? style.TextColorLinear : style.DisabledTextColorLinear;
            params.Align = align;
            params.VerticalAlign = 0.5f;
            params.bWrap = false;
            params.MaxLines = 1;
            DrawLabel(ctx, rect, label, params);
        }
    }

    const UiControlStyle& GetDefaultUiControlStyle()
    {
        static const UiControlStyle style;
        return style;
    }

    bool DrawButton(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc,
                    Container::AnsiStringView labelUtf8)
    {
        const auto state = RegisterControl(interaction, desc);
        const auto& style = ResolveStyle(desc);
        DrawBackground(ctx, desc.RectPx, style, state);
        DrawFocus(ctx, desc.RectPx, style, state);
        DrawControlLabel(ctx, desc.RectPx, style, state, labelUtf8, TextAlign::Center);
        return state.bActivated;
    }

    bool DrawSlider(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc,
                    const UiSliderRange& range, float& inOutValue)
    {
        const auto state = RegisterControl(interaction, desc, true);
        const auto& style = ResolveStyle(desc);
        const UiRect& rect = desc.RectPx;
        const float inset = rect.Height * 0.3f;
        const UiRect track = rect.Inset(UiInsets::Uniform(inset));
        float fraction = 0.0f;
        bool changed = false;
        if (range.Min < range.Max)
        {
            const float extent = range.Max - range.Min;
            if (state.bEnabled)
            {
                float value = inOutValue;
                if (state.ValueSteps != 0)
                {
                    const float step = range.Step > 0.0f ? range.Step : extent / 10.0f;
                    value += static_cast<float>(state.ValueSteps) * step;
                }
                if (state.bPointerOperated && track.Width > 0.0f)
                {
                    const float x = interaction.GetPointerOperationX();
                    const float t = std::clamp((x - track.X) / track.Width, 0.0f, 1.0f);
                    value = range.Min + t * extent;
                    if (range.Step > 0.0f)
                    {
                        value = range.Min + std::round((value - range.Min) / range.Step) * range.Step;
                    }
                }
                value = std::clamp(value, range.Min, range.Max);
                changed = value != inOutValue;
                inOutValue = value;
            }
            fraction = std::clamp((inOutValue - range.Min) / extent, 0.0f, 1.0f);
        }

        DrawBackground(ctx, rect, style, state);
        auto trackColor = style.NormalColorLinear;
        trackColor.w *= 0.6f;
        DrawPanel(ctx, track, trackColor);
        const float fillWidth = track.Width * fraction;
        DrawPanel(ctx, {track.X, track.Y, fillWidth, track.Height}, style.AccentColorLinear);
        const float size = rect.Height * 0.6f;
        DrawPanel(ctx, {track.X + fillWidth - size * 0.5f, rect.Y + (rect.Height - size) * 0.5f, size, size},
                  style.TextColorLinear);
        DrawFocus(ctx, rect, style, state);
        return changed;
    }

    bool DrawToggle(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc,
                    Container::AnsiStringView labelUtf8, bool& inOutValue)
    {
        const auto state = RegisterControl(interaction, desc);
        if (state.bActivated)
        {
            inOutValue = !inOutValue;
        }

        const auto& style = ResolveStyle(desc);
        const UiRect& rect = desc.RectPx;
        DrawBackground(ctx, rect, style, state);
        const float size = std::max(0.0f, rect.Height - 8.0f);
        const UiRect box{rect.X + 4.0f, rect.Y + 4.0f, size, size};
        if (!DrawNineSlice(ctx, box, "panel_frame", style.TextColorLinear))
        {
            DrawPanel(ctx, box, style.TextColorLinear);
        }
        if (inOutValue && !DrawImage(ctx, box, "icon_check", style.AccentColorLinear))
        {
            DrawPanel(ctx, box.Inset(UiInsets::Uniform(size * 0.25f)), style.AccentColorLinear);
        }
        DrawFocus(ctx, rect, style, state);
        const UiRect labelRect = UiRect::FromEdges(box.Right() + 4.0f, rect.Y, rect.Right(), rect.Bottom());
        DrawControlLabel(ctx, labelRect, style, state, labelUtf8, TextAlign::Left);
        return state.bActivated;
    }

    UiScrollListScope::UiScrollListScope(const UiWidgetContext& ctx, UiInteraction& interaction,
                                         const UiScrollListDesc& desc, UiScrollListState& state)
        : m_Context(ctx), m_Interaction(interaction), m_Desc(desc), m_State(state)
    {
        m_Context.DrawList.PushClipRect(m_Desc.ViewRectPx);
        m_Interaction.RegisterScrollTarget(m_Desc.Id, m_Desc.ViewRectPx);
        m_Interaction.PushHitClip(m_Desc.ViewRectPx);
        m_FirstItem = m_Interaction.GetCurrentCount();
    }

    UiRect UiScrollListScope::ContentToScreen(const UiRect& contentRectPx) const
    {
        return {m_Desc.ViewRectPx.X + contentRectPx.X, m_Desc.ViewRectPx.Y + contentRectPx.Y - m_State.OffsetPx,
                contentRectPx.Width, contentRectPx.Height};
    }

    UiScrollListScope::~UiScrollListScope()
    {
        m_Interaction.PopHitClip();
        m_Context.DrawList.PopClipRect();

        const auto& view = m_Desc.ViewRectPx;
        const float previousOffset = m_State.OffsetPx;
        float offset = previousOffset - m_Interaction.ConsumeScroll(m_Desc.Id) * m_Desc.WheelStepPx;
        const UiWidgetId focus = m_Interaction.GetFocus();
        if (focus != kInvalidUiWidgetId && m_Interaction.IsFocusFollowEnabled())
        {
            const auto items = m_Interaction.GetCurrentFocusables().subspan(m_FirstItem);
            const auto item = std::ranges::find(items, focus, &UiFocusable::Id);
            if (item != items.end())
            {
                // 登録時の座標から、上下端が窓に収まるオフセットの範囲を求める。
                // 窓より高い部品は上端に揃え、フレームごとに上下が入れ替わるのを防ぐ。
                const float alignTop = previousOffset + (item->RectPx.Y - view.Y);
                const float alignBottom = previousOffset + (item->RectPx.Bottom() - view.Bottom());
                offset = std::clamp(offset, std::min(alignBottom, alignTop), alignTop);
            }
        }
        m_State.OffsetPx = std::clamp(offset, 0.0f, std::max(0.0f, m_Desc.ContentHeightPx - view.Height));
    }
} // namespace NorvesLib::Core::UI
