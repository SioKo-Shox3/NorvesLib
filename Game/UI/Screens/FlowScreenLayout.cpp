// ゲームの進行に使う画面の背景、文字、ボタンを描き、上下の移動先を決める。
#include "FlowScreenLayout.h"
#include "Engine/Engine.h"
#include "Text/StringTable.h"
#include "Text/Utf8.h"
#include "UI/UiControls.h"
#include "UI/UiDrawList.h"
#include "UI/UiScaleModel.h"
#include "UI/UiTextStyles.h"

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    namespace
    {
        void DrawHeading(const UiWidgetContext& widgets, const UiRect& box, Container::AnsiStringView text,
                         UiLabelParams params)
        {
            // 見出し用の文字集合に含まれない訳文（ending.title など）は本文の字形で補う。
            const auto* atlas = widgets.TextStyles ? widgets.TextStyles->GetAtlas(params.Style) : nullptr;
            bool bMissing = false;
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
            if (!bMissing)
            {
                DrawLabel(widgets, box, text, params);
                return;
            }

            const auto bodyPx = widgets.TextStyles->GetEffectivePx("body");
            if (bodyPx > 0)
            {
                UiScaleModel scale = widgets.Scale;
                const float ratio = static_cast<float>(widgets.TextStyles->GetEffectivePx(params.Style)) / bodyPx;
                scale.SetUserScale(scale.GetUserScale() * ratio);
                params.Style = "body";
                DrawLabel({widgets.DrawList, scale, widgets.Atlas, widgets.TextStyles}, box, text, params);
            }
        }
    } // namespace

    int DrawFlowScreen(const UiScreenTickContext& context, const FlowScreenLayout& layout,
                       Container::Span<const FlowButton> buttons, bool& bNeedsInitialFocus)
    {
        const auto& widgets = context.Widgets;
        const auto& scale = widgets.Scale;
        const auto& strings = Engine::GEngine->GetStringTable();
        const bool bTitle = layout.Screen == EFlowScreen::Title;
        const bool bDialog = layout.Screen == EFlowScreen::ConfirmQuit || layout.Screen == EFlowScreen::TravelConfirm
                             || layout.Screen == EFlowScreen::RestPoint;
        const bool bHasBody = !layout.BodyText.empty() || layout.Body.IsValid();
        const bool bDim = bDialog || layout.Screen == EFlowScreen::Pause;
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(bDialog ? UiLayer::Popup : UiLayer::Screen);
        DrawPanel(widgets, scale.GetViewportRect(), bDim ? NorvesLib::Math::Vector4{0, 0, 0, 0.6f}
                                                        : NorvesLib::Math::Vector4{0.012f, 0.018f, 0.032f, 1});

        constexpr float spacing = 12.0f;
        constexpr float buttonHeight = 56.0f;
        constexpr float bodyHeight = 44.0f;
        constexpr float captionHeight = 32.0f;
        const float headingHeight = bTitle ? 92.0f : 60.0f;
        const float requiredHeight = headingHeight + (bHasBody ? bodyHeight + spacing : 0.0f)
                                     + (layout.Caption.IsValid() ? captionHeight + spacing : 0.0f)
                                     + buttons.size() * (buttonHeight + spacing);
        const float availableHeight = scale.GetViewportRect().Height / scale.GetUiScale();
        const float ratio = requiredHeight > availableHeight ? availableHeight / requiredHeight : 1.0f;
        const float height = requiredHeight * ratio;
        const auto center = [&](float widthDp, float heightDp)
        {
            return scale.ResolveAnchor(UiAnchor::At({0.5f, 0.5f}, {0.5f, 0.5f}, {}, {widthDp, heightDp}));
        };
        if (bDialog)
        {
            // 選択肢の後ろに下の画面の文字が透けないようにする。
            DrawPanel(widgets, center(560.0f, height + 64.0f), {0.025f, 0.032f, 0.05f, 1.0f});
        }
        auto rows = MakeVStack(scale, center(bDialog ? 512.0f : 800.0f, height),
                               {.SpacingDp = spacing * ratio, .CrossAlign = 0.5f});
        UiLabelParams label;
        label.Align = TextAlign::Center;
        label.VerticalAlign = 0.5f;
        label.Style = bTitle ? "title" : "heading";
        const auto heading = layout.HeadingText.empty() ? strings.Get(layout.Heading) : layout.HeadingText;
        DrawHeading(widgets, rows.Next(headingHeight * ratio), heading, label);
        if (bHasBody)
        {
            label.Style = "body";
            const auto body = layout.BodyText.empty() ? strings.Get(layout.Body) : layout.BodyText;
            DrawLabel(widgets, rows.Next(bodyHeight * ratio), body, label);
        }
        if (layout.Caption.IsValid())
        {
            label.Style = "caption";
            DrawLabel(widgets, rows.Next(captionHeight * ratio), strings.Get(layout.Caption), label);
        }

        const auto firstId = static_cast<UiWidgetId>(layout.Screen);
        const auto buttonId = [firstId](const FlowButton& button)
        {
            return firstId + button.Slot;
        };
        const int count = static_cast<int>(buttons.size());
        const auto findEnabled = [&](int start, int step) -> UiWidgetId
        {
            for (int i = start; i >= 0 && i < count; i += step)
            {
                if (buttons[i].bEnabled)
                {
                    return buttonId(buttons[i]);
                }
            }
            return kInvalidUiWidgetId;
        };
        // Core は描画後にフォーカスが無効な場合だけ先頭を選ぶ。初回は描く前に指定する。
        if (context.bIsTop && bNeedsInitialFocus)
        {
            auto focus = findEnabled(0, 1);
            for (const auto& button : buttons)
            {
                if (button.bEnabled && button.Slot == layout.InitialFocusSlot)
                {
                    focus = buttonId(button);
                    break;
                }
            }
            if (context.Interaction.GetFocus() != focus)
            {
                context.Interaction.SetFocus(focus);
            }
            bNeedsInitialFocus = false;
        }

        int selected = -1;
        for (int i = 0; i < count; ++i)
        {
            UiControlDesc desc;
            desc.Id = buttonId(buttons[i]);
            desc.RectPx = rows.Next(buttonHeight * ratio, 420.0f);
            desc.bEnabled = buttons[i].bEnabled;
            desc.NavUp = findEnabled(i - 1, -1);
            desc.NavDown = findEnabled(i + 1, 1);
            if (DrawButton(widgets, context.Interaction, desc, strings.Get(buttons[i].Key)) && context.bIsTop)
            {
                selected = static_cast<int>(buttons[i].Slot);
            }
        }
        widgets.DrawList.SetLayer(previousLayer);
        return selected;
    }
} // namespace Game::UI
