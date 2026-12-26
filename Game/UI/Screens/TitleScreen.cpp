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
            // 一覧から外れた「つづきから」にフォーカスが残らないよう、先頭に戻す。
            m_FocusSlot = 0;
            m_bNeedsInitialFocus = true;
        }
    }

    void TitleScreen::SetCoveredByMenu(bool bCovered)
    {
        m_bCoveredByMenu = bCovered;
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
        m_FocusSlot = 0;
        m_bCoveredByMenu = false;
        m_bNeedsInitialFocus = true;
    }

    void TitleScreen::OnTick(const UiScreenTickContext& context)
    {
        if (m_bCoveredByMenu)
        {
            m_bNeedsInitialFocus = true;
            return;
        }

        const FlowScreenLayout layout{
            .Screen = EFlowScreen::Title,
            .Heading = "title.main"_id,
            .InitialFocusSlot = m_FocusSlot,
        };
        constexpr size_t maxButtons = 6;
        FlowButton buttons[maxButtons]{};
        size_t count = 0;
        buttons[count++] = {"title.new_game"_id, static_cast<uint32_t>(EChoice::NewGame)};
        if (m_bContinueEnabled)
        {
            buttons[count++] = {"title.continue"_id, static_cast<uint32_t>(EChoice::Continue)};
        }
        buttons[count++] = {"title.load"_id, static_cast<uint32_t>(EChoice::Load)};
        buttons[count++] = {"title.settings"_id, static_cast<uint32_t>(EChoice::Settings)};
        buttons[count++] = {"title.credits"_id, static_cast<uint32_t>(EChoice::Credits)};
        buttons[count++] = {"title.quit"_id, static_cast<uint32_t>(EChoice::Quit)};

        const NorvesLib::Core::Container::Span<const FlowButton> visible(buttons, count);
        const int selected = DrawFlowScreen(context, layout, visible, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_FocusSlot = static_cast<uint32_t>(selected);
            m_Choice = static_cast<EChoice>(selected);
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
