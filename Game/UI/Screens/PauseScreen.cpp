// ポーズ画面を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "PauseScreen.h"
#include "FlowScreenLayout.h"

namespace Game::UI
{
    using namespace NorvesLib::Core::literals;
    using namespace NorvesLib::Core::UI;

    PauseScreen::PauseScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void PauseScreen::SetShowLauncherItem(bool bShow)
    {
        m_bShowLauncherItem = bShow;
    }

    void PauseScreen::SetShowSaveItem(bool bShow)
    {
        m_bShowSaveItem = bShow;
    }

    void PauseScreen::SetCoveredByMenu(bool bCovered)
    {
        m_bCoveredByMenu = bCovered;
    }

    PauseScreen::EChoice PauseScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void PauseScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_FocusSlot = 0;
        m_bCoveredByMenu = false;
        m_bNeedsInitialFocus = true;
    }

    void PauseScreen::OnTick(const UiScreenTickContext& context)
    {
        if (m_bCoveredByMenu)
        {
            m_bNeedsInitialFocus = true;
            return;
        }

        const FlowScreenLayout layout{
            .Screen = EFlowScreen::Pause,
            .Heading = "pause.title"_id,
            .InitialFocusSlot = m_FocusSlot,
        };
        constexpr size_t maxButtons = 7;
        FlowButton buttons[maxButtons]{};
        size_t count = 0;
        buttons[count++] = {"pause.resume"_id, static_cast<uint32_t>(EChoice::Resume)};
        if (m_bShowSaveItem)
        {
            buttons[count++] = {"pause.save"_id, static_cast<uint32_t>(EChoice::Save)};
        }
        buttons[count++] = {"pause.load"_id, static_cast<uint32_t>(EChoice::Load)};
        buttons[count++] = {"pause.settings"_id, static_cast<uint32_t>(EChoice::Settings)};
        buttons[count++] = {"pause.to_title"_id, static_cast<uint32_t>(EChoice::ReturnToTitle)};
        buttons[count++] = {"pause.quit"_id, static_cast<uint32_t>(EChoice::Quit)};
        if (m_bShowLauncherItem)
        {
            buttons[count++] = {"pause.to_launcher"_id, static_cast<uint32_t>(EChoice::ReturnToLauncher)};
        }

        const NorvesLib::Core::Container::Span<const FlowButton> visible(buttons, count);
        const int selected = DrawFlowScreen(context, layout, visible, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_FocusSlot = static_cast<uint32_t>(selected);
            m_Choice = static_cast<EChoice>(selected);
        }
    }

    bool PauseScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Confirm && action != UiAction::Cancel)
        {
            return false;
        }
        if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::Resume;
        }
        return true;
    }
} // namespace Game::UI
