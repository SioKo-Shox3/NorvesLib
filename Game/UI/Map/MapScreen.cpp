// 地図画面の見出しと未発見の表示を描き、戻る操作を受け取る。
#include "MapScreen.h"
#include "UI/Screens/MenuScreenLayout.h"
#include "Engine/Engine.h"
#include "Text/StringTable.h"
#include "UI/UiDrawList.h"

namespace Game::UI::Map
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::UI;

    MapScreen::MapScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    MapScreen::EChoice MapScreen::ConsumeChoice()
    {
        const EChoice choice = m_Choice;
        m_Choice = EChoice::None;
        return choice;
    }

    void MapScreen::OnEnter()
    {
        m_Choice = EChoice::None;
        m_bNeedsInitialFocus = true;
    }

    void MapScreen::OnTick(const UiScreenTickContext& context)
    {
        const auto frame = DrawMenuFrame(context, EMenuScreen::Map, "map.title"_id, false);
        const auto& widgets = context.Widgets;
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);
        UiLabelParams label;
        label.Align = TextAlign::Center;
        label.VerticalAlign = 0.5f;
        label.MaxLines = 1;
        DrawLabel(widgets, frame.ViewPx, Engine::GEngine->GetStringTable().Get("map.undiscovered"_id), label);
        widgets.DrawList.SetLayer(previousLayer);

        const UiWidgetId ids[]{frame.BackId};
        SetMenuInitialFocus(context, ids, frame.BackId, m_bNeedsInitialFocus);
        if (DrawMenuBack(context, frame))
        {
            m_Choice = EChoice::Back;
        }
    }

    bool MapScreen::OnAction(UiAction action)
    {
        if (action != UiAction::Cancel)
        {
            return false;
        }
        m_Choice = EChoice::Back;
        return true;
    }
} // namespace Game::UI::Map
