// 終了確認画面を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "ConfirmQuitScreen.h"
#include "FlowScreenLayout.h"

namespace Game::UI
{
    using namespace NorvesLib::Core::literals;
    using namespace NorvesLib::Core::UI;

    ConfirmQuitScreen::ConfirmQuitScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void ConfirmQuitScreen::SetBody(EBody body)
    {
        m_Body = body;
    }

    ConfirmQuitScreen::EChoice ConfirmQuitScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void ConfirmQuitScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void ConfirmQuitScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::ConfirmQuit,
            .Heading = "confirm.quit.title"_id,
            .Body = m_Body == EBody::QuitGame ? "confirm.quit.body"_id : "confirm.to_title.body"_id,
            .Caption = "confirm.unsaved"_id,
            .InitialFocusSlot = static_cast<uint32_t>(EChoice::No),
        };
        const FlowButton buttons[]{
            {"confirm.yes"_id, static_cast<uint32_t>(EChoice::Yes)},
            {"confirm.no"_id, static_cast<uint32_t>(EChoice::No)},
        };
        const int selected = DrawFlowScreen(context, layout, buttons, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_Choice = static_cast<EChoice>(selected);
        }
    }

    bool ConfirmQuitScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Confirm && action != UiAction::Cancel)
        {
            return false;
        }
        if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::No;
        }
        return true;
    }
} // namespace Game::UI
