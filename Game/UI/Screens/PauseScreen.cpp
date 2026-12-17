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

    PauseScreen::EChoice PauseScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void PauseScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void PauseScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::Pause,
            .Heading = "pause.title"_id,
        };
        const FlowButton buttons[]{
            {"pause.resume"_id, static_cast<uint32_t>(EChoice::Resume)},
            {"pause.to_title"_id, static_cast<uint32_t>(EChoice::ReturnToTitle)},
            {"pause.quit"_id, static_cast<uint32_t>(EChoice::Quit)},
            {"pause.to_launcher"_id, static_cast<uint32_t>(EChoice::ReturnToLauncher)},
        };
        const NorvesLib::Core::Container::Span<const FlowButton> visible(buttons, m_bShowLauncherItem ? 4 : 3);
        const int selected = DrawFlowScreen(context, layout, visible, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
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
