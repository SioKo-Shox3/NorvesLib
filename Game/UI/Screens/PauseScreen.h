// ポーズ画面の選択肢と、選択結果を受け取る操作を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class PauseScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Resume = 1,
            ReturnToTitle = 2,
            Quit = 3,
            ReturnToLauncher = 4,
            Save = 5,
            Load = 6,
            Settings = 7
        };

        PauseScreen();
        void SetShowLauncherItem(bool bShow);
        void SetShowSaveItem(bool bShow);
        void SetCoveredByMenu(bool bCovered);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "PauseScreen"; }

    private:
        EChoice m_Choice = EChoice::None;
        bool m_bShowLauncherItem = false;
        bool m_bShowSaveItem = true;
        uint32_t m_FocusSlot = 0;
        bool m_bCoveredByMenu = false;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
