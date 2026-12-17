// タイトル画面を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "TitleScreen.h"
#include "FlowScreenLayout.h"

namespace Game::UI
{
    using namespace NorvesLib::Core::literals;
    using namespace NorvesLib::Core::UI;

    TitleScreen::TitleScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = false;
    }

    void TitleScreen::SetContinueEnabled(bool bEnabled)
    {
        m_bContinueEnabled = bEnabled;
    }

    TitleScreen::EChoice TitleScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void TitleScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void TitleScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::Title,
            .Heading = "title.main"_id,
        };
        const FlowButton buttons[]{
            {"title.new_game"_id},
            {"title.continue"_id, m_bContinueEnabled},
            {"title.quit"_id},
        };
        const int selected = DrawFlowScreen(context, layout, buttons, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            constexpr EChoice choices[]{EChoice::NewGame, EChoice::Continue, EChoice::Quit};
            m_Choice = choices[selected];
        }
    }

    bool TitleScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Confirm)
        {
            return false;
        }
        if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::NewGame;
        }
        return true;
    }
} // namespace Game::UI
