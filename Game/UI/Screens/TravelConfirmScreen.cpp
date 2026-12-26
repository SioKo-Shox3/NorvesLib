// 行き先を確認する小窓を描き、呼び出し側が受け取るまで選択結果を保持する。
#include "TravelConfirmScreen.h"
#include "FlowScreenLayout.h"
#include "Engine/Engine.h"
#include "Text/StringTable.h"

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    TravelConfirmScreen::TravelConfirmScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void TravelConfirmScreen::SetDestinationNameKey(const Container::String& nameKey)
    {
        m_DestinationNameKey = Identity(nameKey);
        RebuildText();
    }

    void TravelConfirmScreen::RebuildText()
    {
        const auto& strings = Engine::GEngine->GetStringTable();
        if (!m_DestinationNameKey.IsValid())
        {
            m_BodyText = strings.Get("travel.confirm.body_unnamed"_id);
            return;
        }
        const TextFormatArg args[]{{"name", strings.Get(m_DestinationNameKey)}};
        m_BodyText = strings.Format("travel.confirm.body"_id, args);
    }

    TravelConfirmScreen::EChoice TravelConfirmScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void TravelConfirmScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
        RebuildText();
    }

    void TravelConfirmScreen::OnTick(const UiScreenTickContext& context)
    {
        const FlowScreenLayout layout{
            .Screen = EFlowScreen::TravelConfirm,
            .Heading = "travel.title"_id,
            .BodyText = m_BodyText,
            .InitialFocusSlot = static_cast<uint32_t>(EChoice::Go),
        };
        const FlowButton buttons[]{
            {"travel.go"_id, static_cast<uint32_t>(EChoice::Go)},
            {"travel.cancel"_id, static_cast<uint32_t>(EChoice::Cancel)},
        };
        const int selected = DrawFlowScreen(context, layout, buttons, m_bNeedsInitialFocus);
        if (selected >= 0 && m_Choice == EChoice::None)
        {
            m_Choice = static_cast<EChoice>(selected);
        }
    }

    bool TravelConfirmScreen::OnAction(UiAction action)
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
