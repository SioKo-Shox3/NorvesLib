// 操作対象と言語の変更を受け取り、HUD の表示設定に従って操作案内を描く。
#include "InteractionPromptHud.h"
#include "Core/Public/Text/StringTable.h"
#include "Core/Public/UI/UiSystem.h"
#include "Core/Public/UI/UiWidgets.h"
#include "Gameplay/World/InteractionService.h"
#include "Settings/AccessibilityController.h"
#include "Settings/AccessibilitySettings.h"
#include <algorithm>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    void InteractionPromptHud::Attach(NorvesLib::Modules::Gameplay::World::InteractionService& service, StringTable& strings)
    {
        Detach();
        m_Service = &service;
        m_Strings = &strings;
        service.OnPromptChanged.Add(this, &InteractionPromptHud::OnPromptChanged);
        strings.OnLanguageChanged.Add(this, &InteractionPromptHud::OnLanguageChanged);
        OnPromptChanged({}, service.GetCurrentPrompt());
    }

    void InteractionPromptHud::Detach()
    {
        if (m_Service)
        {
            m_Service->OnPromptChanged.Remove(this, &InteractionPromptHud::OnPromptChanged);
            m_Service = nullptr;
        }
        if (m_Strings)
        {
            m_Strings->OnLanguageChanged.Remove(this, &InteractionPromptHud::OnLanguageChanged);
            m_Strings = nullptr;
        }
        ClearPrompt();
    }

    void InteractionPromptHud::OnPromptChanged(const InteractionPrompt&, const InteractionPrompt& next)
    {
        if (!next.IsValid())
        {
            ClearPrompt();
            return;
        }
        m_Interactable = next.Interactable;
        m_PromptTextKey = next.PromptTextKey;
        RebuildText();
    }

    void InteractionPromptHud::OnLanguageChanged(Container::AnsiStringView)
    {
        if (m_Interactable.IsValid())
        {
            RebuildText();
        }
    }

    void InteractionPromptHud::RebuildText()
    {
        const Identity key = m_PromptTextKey.empty() ? "input.action.interact"_id : Identity(m_PromptTextKey);
        const TextFormatArg args[]{{{}, m_Strings->Get(key)}};
        m_Text = m_Strings->Format("hud.interaction_prompt"_id, args);
    }

    void InteractionPromptHud::ClearPrompt()
    {
        m_Interactable = EntityHandle::Invalid();
        m_PromptTextKey.clear();
        m_Text.clear();
    }

    void InteractionPromptHud::Draw(UiSystem& ui)
    {
        if (!m_Service || !m_Interactable.IsValid())
        {
            return;
        }
        // InteractionService::Reset は対象を消しても通知しない。
        if (!m_Service->GetCurrentPrompt().IsValid())
        {
            ClearPrompt();
            return;
        }

        constexpr char channel[] = "interaction_prompt";
        const auto& channels = ui.GetHudChannels();
        if (!channels.FindPolicy(channel) || !channels.IsVisible(channel))
        {
            return;
        }
        const float alpha = channels.GetAlpha(channel);
        if (alpha <= 0.0f || m_Text.empty())
        {
            return;
        }

        const auto widgets = ui.MakeWidgetContext();
        const auto* anchor = channels.FindAnchor(channel);
        const UiRect box = widgets.Scale.ResolveAnchor(anchor ? *anchor :
            UiAnchor::At({0.5f, 1.0f}, {0.5f, 1.0f}, {0.0f, -96.0f}, {640.0f, 48.0f}));

        UiLabelParams label;
        label.Style = "body";
        label.ColorLinear = {1.0f, 1.0f, 1.0f, alpha};
        label.Align = TextAlign::Center;
        label.VerticalAlign = 0.5f;
        // DrawLabel に箱の幅を渡し、1 行に収まらない部分は折り返さずに省略する。
        label.bWrap = true;
        label.MaxLines = 1;
        label.bEllipsis = true;
        const UiRect bounds = DrawLabel(widgets, box, m_Text, label);
        if (!bounds.IsEmpty())
        {
            const float x = widgets.Scale.DpToPx(12.0f);
            const float y = widgets.Scale.DpToPx(6.0f);
            const UiRect panel = UiScaleModel::SnapRect(bounds.Inset({-x, -y, -x, -y}));
            const auto theme = Game::Settings::GetAppliedAccessibilitySettings().PromptTheme;
            if (theme != Game::Settings::EPromptTheme::HighContrast)
            {
                DrawPanel(widgets, panel, {0.0f, 0.0f, 0.0f, alpha * 0.5f});
                return;
            }

            DrawPanel(widgets, panel, {0.0f, 0.0f, 0.0f, alpha * 0.95f});
            // フェード中に縁が重ならないよう、板の外側に描き、四隅は上下の辺に含める。
            const float edge = std::max(1.0f, UiScaleModel::SnapPx(widgets.Scale.DpToPx(2.0f)));
            const UiRect outer = panel.Inset({-edge, -edge, -edge, -edge});
            DrawPanel(widgets, {outer.X, outer.Y, outer.Width, edge}, label.ColorLinear);
            DrawPanel(widgets, {outer.X, panel.Bottom(), outer.Width, edge}, label.ColorLinear);
            DrawPanel(widgets, {outer.X, panel.Y, edge, panel.Height}, label.ColorLinear);
            DrawPanel(widgets, {panel.Right(), panel.Y, edge, panel.Height}, label.ColorLinear);
        }
    }
} // namespace Game::UI
