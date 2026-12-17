// エンディング画面を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "EndingScreen.h"
#include "FlowScreenLayout.h"

namespace Game::UI
{
    using namespace NorvesLib::Core::literals;
    using namespace NorvesLib::Core::UI;

    EndingScreen::EndingScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = false;
    }

    EndingScreen::EChoice EndingScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void EndingScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void EndingScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::Ending,
            .Heading = "ending.title"_id,
            .Body = "ending.body"_id,
        };
        const FlowButton buttons[]{
            {"ending.to_title"_id, static_cast<uint32_t>(EChoice::ToTitle)},
        };
        const int selected = DrawFlowScreen(context, layout, buttons, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_Choice = static_cast<EChoice>(selected);
        }
    }

    bool EndingScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Confirm)
        {
            return false;
        }
        if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::ToTitle;
        }
        return true;
    }
} // namespace Game::UI
