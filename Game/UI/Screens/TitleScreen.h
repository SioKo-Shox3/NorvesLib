// タイトル画面の選択肢と、選択結果を受け取る操作を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class TitleScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            NewGame = 1,
            Continue = 2,
            Quit = 3,
            Load = 4,
            Settings = 5,
            Credits = 6
        };

        TitleScreen();
        void SetContinueEnabled(bool bEnabled);
        void SetCoveredByMenu(bool bCovered);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "TitleScreen"; }

    private:
        EChoice m_Choice = EChoice::None;
        bool m_bContinueEnabled = false;
        uint32_t m_FocusSlot = 0;
        bool m_bCoveredByMenu = false;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
