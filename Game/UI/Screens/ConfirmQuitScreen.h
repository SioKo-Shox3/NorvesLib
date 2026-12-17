// 終了確認画面の選択肢と、選択結果を受け取る操作を定義する。
#pragma once

#include "UI/UiScreen.h"

namespace Game::UI
{
    class ConfirmQuitScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Yes = 1,
            No = 2
        };

        enum class EBody : uint8_t
        {
            QuitGame, ReturnToTitle
        };

        ConfirmQuitScreen();
        void SetBody(EBody body);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "ConfirmQuitScreen"; }

    private:
        EChoice m_Choice = EChoice::None;
        EBody m_Body = EBody::QuitGame;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
