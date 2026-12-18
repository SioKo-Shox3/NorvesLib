// メニューの見出しとスクロール領域、戻るボタン、確認の小窓を配置して描く。
#include "MenuScreenLayout.h"
#include "Engine/Engine.h"
#include "Text/StringTable.h"
#include "Text/Utf8.h"
#include "UI/UiControls.h"
#include "UI/UiDrawList.h"
#include "UI/UiTextStyles.h"
#include <algorithm>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        constexpr float kMarginDp = 24.0f;
        constexpr float kSpacingDp = 12.0f;
        constexpr float kButtonHeightDp = 56.0f;

        void DrawHeading(const UiWidgetContext& widgets, const UiRect& box, Container::AnsiStringView text)
        {
            UiLabelParams label;
            label.Style = "heading";
            label.Align = TextAlign::Center;
            label.VerticalAlign = 0.5f;
            label.MaxLines = 1;

            // 見出しに必要な字形が一つでも欠けていたら、行全体を本文の字形で描く。
            const auto* atlas = widgets.TextStyles ? widgets.TextStyles->GetAtlas(label.Style) : nullptr;
            bool bMissing = !atlas;
            if (atlas)
            {
                const auto& fallback = atlas->GetGlyph(0x110000);
                ForEachUtf8Codepoint(text.as_span(), [&](uint32_t codepoint)
                {
                    if (codepoint != '?' && &atlas->GetGlyph(codepoint) == &fallback)
                    {
                        bMissing = true;
                    }
                });
            }
            UiScaleModel scale = widgets.Scale;
            if (bMissing && widgets.TextStyles)
            {
                const auto headingPx = widgets.TextStyles->GetEffectivePx(label.Style);
                const auto bodyPx = widgets.TextStyles->GetEffectivePx("body");
                if (headingPx && bodyPx)
                {
                    scale.SetUserScale(scale.GetUserScale() * static_cast<float>(headingPx) / bodyPx);
                }
                label.Style = "body";
            }
            DrawLabel({widgets.DrawList, scale, widgets.Atlas, widgets.TextStyles}, box, text, label);
        }
    } // namespace

    MenuFrame DrawMenuFrame(const UiScreenTickContext& context, EMenuScreen screen, Identity headingKey, bool bDim)
    {
        const auto& widgets = context.Widgets;
        const auto& scale = widgets.Scale;
        const auto viewport = scale.GetViewportRect();
        const float widthDp = std::clamp(viewport.Width / scale.GetUiScale() - 2 * kMarginDp, 0.0f, 880.0f);
        const float heightDp = viewport.Height / scale.GetUiScale() - 2 * kMarginDp;
        constexpr float headingHeightDp = 60.0f;
        const float viewHeightDp = heightDp - headingHeightDp - kButtonHeightDp - 2 * kSpacingDp;
        const auto bounds = scale.ResolveAnchor(UiAnchor::At({0.5f, 0.5f}, {0.5f, 0.5f}, {}, {widthDp, heightDp}));
        auto rows = MakeVStack(scale, bounds, {.SpacingDp = kSpacingDp});
        const MenuFrame frame{
            .HeadingPx = rows.Next(headingHeightDp),
            .ViewPx = rows.Next(std::max(0.0f, viewHeightDp)),
            .FooterPx = rows.Next(kButtonHeightDp),
            .BackId = MakeMenuId(screen, kMenuBackSlot),
            .RowHeightPx = scale.DpToPx(kMenuRowHeightDp),
            .SpacingPx = scale.DpToPx(kSpacingDp),
        };

        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);
        DrawPanel(widgets, viewport, bDim ? NorvesLib::Math::Vector4{0, 0, 0, 0.6f}
                                          : NorvesLib::Math::Vector4{0.012f, 0.018f, 0.032f, 1});
        DrawHeading(widgets, frame.HeadingPx, Engine::GEngine->GetStringTable().Get(headingKey));
        widgets.DrawList.SetLayer(previousLayer);
        return frame;
    }

    UiStack MakeMenuRows(const UiScaleModel& scale, const UiRect& viewPx)
    {
        return MakeVStack(scale, {0, 0, viewPx.Width, viewPx.Height}, {.SpacingDp = kSpacingDp});
    }

    float MeasureMenuRowsPx(const UiScaleModel& scale, Container::Span<const float> heightsDp)
    {
        // 描画時と同じ順で積み、合計を最後の行の下辺と同じ整数 px に丸める。
        auto rows = MakeMenuRows(scale, {});
        for (float heightDp : heightsDp)
        {
            rows.Next(heightDp);
        }
        return UiScaleModel::SnapPx(rows.GetUsedMainPx());
    }

    void SetMenuInitialFocus(const UiScreenTickContext& context, Container::Span<const UiWidgetId> ids,
                             UiWidgetId preferredId, bool& bNeedsInitialFocus)
    {
        if (!context.bIsTop || !bNeedsInitialFocus)
        {
            return;
        }
        UiWidgetId focus = kInvalidUiWidgetId;
        for (UiWidgetId id : ids)
        {
            if (id == kInvalidUiWidgetId)
            {
                continue;
            }
            if (id == preferredId)
            {
                focus = id;
                break;
            }
            if (focus == kInvalidUiWidgetId)
            {
                focus = id;
            }
        }
        if (context.Interaction.GetFocus() != focus)
        {
            context.Interaction.SetFocus(focus);
        }
        bNeedsInitialFocus = false;
    }

    int DrawMenuConfirm(const UiScreenTickContext& context, EMenuScreen screen, Identity bodyKey,
                        bool& bNeedsInitialFocus)
    {
        const auto& widgets = context.Widgets;
        const auto& scale = widgets.Scale;
        const auto& strings = Engine::GEngine->GetStringTable();
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Popup);
        DrawPanel(widgets, scale.GetViewportRect(), {0, 0, 0, 0.6f});
        constexpr float bodyHeightDp = 80.0f;
        constexpr float heightDp = bodyHeightDp + 2 * (kButtonHeightDp + kSpacingDp + kMarginDp);
        const auto panel = scale.ResolveAnchor(UiAnchor::At({0.5f, 0.5f}, {0.5f, 0.5f}, {}, {560.0f, heightDp}));
        DrawPanel(widgets, panel, {0.025f, 0.032f, 0.05f, 1.0f});
        auto rows = MakeVStack(scale, panel, {.SpacingDp = kSpacingDp, .PaddingDp = UiInsets::Uniform(kMarginDp),
                                             .CrossAlign = 0.5f});
        UiLabelParams label;
        label.Align = TextAlign::Center;
        label.VerticalAlign = 0.5f;
        label.MaxLines = 2;
        DrawLabel(widgets, rows.Next(bodyHeightDp), strings.Get(bodyKey), label);

        const UiWidgetId yes = MakeMenuId(screen, 0x800);
        const UiWidgetId no = MakeMenuId(screen, 0x801);
        const UiWidgetId ids[]{yes, no};
        SetMenuInitialFocus(context, ids, no, bNeedsInitialFocus);
        const UiControlDesc yesButton{.Id = yes, .RectPx = rows.Next(kButtonHeightDp, 420.0f), .NavDown = no};
        const UiControlDesc noButton{.Id = no, .RectPx = rows.Next(kButtonHeightDp, 420.0f), .NavUp = yes};
        const bool bYes = DrawButton(widgets, context.Interaction, yesButton, strings.Get("confirm.yes"_id));
        const bool bNo = DrawButton(widgets, context.Interaction, noButton, strings.Get("confirm.no"_id));
        widgets.DrawList.SetLayer(previousLayer);
        if (!context.bIsTop || (!bYes && !bNo))
        {
            return -1;
        }
        return bNo ? 0 : 1;
    }

    bool DrawMenuBack(const UiScreenTickContext& context, const MenuFrame& frame, UiWidgetId navUp)
    {
        const auto& widgets = context.Widgets;
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);
        const UiControlDesc button{.Id = frame.BackId, .RectPx = frame.FooterPx, .NavUp = navUp};
        const bool bBack = DrawButton(widgets, context.Interaction, button,
                                      Engine::GEngine->GetStringTable().Get("common.back"_id));
        widgets.DrawList.SetLayer(previousLayer);
        return context.bIsTop && bBack;
    }
} // namespace Game::UI
