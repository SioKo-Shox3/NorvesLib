// タイトルとポーズから開く画面と、ロード結果を受け取る操作を定義する。
#pragma once

#include "UI/Screens/CreditsScreen.h"
#include "UI/Screens/SaveLoadScreen.h"
#include "UI/Screens/SettingsScreen.h"

namespace NorvesLib::Core::UI
{
    class UiScreenStack;
} // namespace NorvesLib::Core::UI

namespace Game::GameModes
{
    struct FlowMenuServices
    {
        Input::GameInputSettings* InputSettings = nullptr;
        UI::SaveLoadScreenConfig SaveLoad{};
    };

    class FlowMenuScreens
    {
    public:
        enum class EScreen : uint8_t { None, Save, Load, Settings, Credits };

        FlowMenuScreens(Session::GameSession& session, const FlowMenuServices& services);
        void Open(NorvesLib::Core::UI::UiScreenStack& stack, EScreen screen);
        bool IsOpen() const { return m_pOpenScreen != nullptr; }
        void Tick(NorvesLib::Core::UI::UiScreenStack& stack);
        bool ConsumeLoaded();
        void CloseNow(NorvesLib::Core::UI::UiScreenStack& stack);

    private:
        Session::GameSession& m_Session;
        FlowMenuServices m_Services;
        UI::SaveLoadScreen m_SaveLoad;
        UI::SettingsScreen m_Settings;
        UI::CreditsScreen m_Credits;
        NorvesLib::Core::UI::UiScreen* m_pOpenScreen = nullptr;
        bool m_bLoaded = false;
    };
} // namespace Game::GameModes
