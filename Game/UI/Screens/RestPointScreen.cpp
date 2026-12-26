// 寝床の名前と選択肢を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "RestPointScreen.h"
#include "FlowScreenLayout.h"

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    RestPointScreen::RestPointScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void RestPointScreen::SetOptions(const Options& options)
    {
        m_NameKey = Identity(options.NameKey);
        m_BlockedReasonKey = Identity(options.BlockedReasonKey);
        m_bCanRest = options.bCanRest;
        m_bCanTravel = options.bCanTravel;
    }

    RestPointScreen::EChoice RestPointScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void RestPointScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void RestPointScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::RestPoint,
            .Heading = m_NameKey.IsValid() ? m_NameKey : "rest.title"_id,
            .Caption = m_BlockedReasonKey,
        };
        const FlowButton buttons[]{
            {"rest.sleep"_id, static_cast<uint32_t>(EChoice::Rest), m_bCanRest},
            {"travel.go"_id, static_cast<uint32_t>(EChoice::Travel), m_bCanTravel},
            {"travel.cancel"_id, static_cast<uint32_t>(EChoice::Cancel)},
        };
        const int selected = DrawFlowScreen(context, layout, buttons, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_Choice = static_cast<EChoice>(selected);
        }
    }

    bool RestPointScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Cancel)
        {
            return false;
        }
        if (m_Choice == EChoice::None)
        {
            m_Choice = EChoice::Cancel;
        }
        return true;
    }
} // namespace Game::UI
