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
        if (m_bContinueEnabled != bEnabled)
        {
            m_bContinueEnabled = bEnabled;
            // ボタンの ID は表示順で決まるため、並びが変わったら先頭に戻す。
            m_bNeedsInitialFocus = true;
        }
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
        constexpr size_t maxButtons = 3;
        FlowButton buttons[maxButtons]{};
        EChoice choices[maxButtons]{};
        size_t count = 0;
        const auto addButton = [&](NorvesLib::Core::Identity key, EChoice choice)
        {
            buttons[count] = {key};
            choices[count] = choice;
            ++count;
        };

        addButton("title.new_game"_id, EChoice::NewGame);
        if (m_bContinueEnabled)
        {
            addButton("title.continue"_id, EChoice::Continue);
        }
        addButton("title.quit"_id, EChoice::Quit);

        const NorvesLib::Core::Container::Span<const FlowButton> visible(buttons, count);
        const int selected = DrawFlowScreen(context, layout, visible, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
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
