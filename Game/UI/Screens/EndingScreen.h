// エンディング画面の選択肢と、選択結果を受け取る操作を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class EndingScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            ToTitle = 1
        };

        EndingScreen();
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "EndingScreen"; }

    private:
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
