// 行き先の名前を受け取り、移動するかどうかを選ぶ画面を定義する。
#pragma once

#include "Text/IdentityPool.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    class TravelConfirmScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Go = 1,
            Cancel = 2
        };

        TravelConfirmScreen();
        void SetDestinationNameKey(const NorvesLib::Core::Container::String& nameKey);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "TravelConfirmScreen"; }

    private:
        void RebuildText();

        NorvesLib::Core::Identity m_DestinationNameKey;
        NorvesLib::Core::Container::AnsiString m_BodyText;
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
