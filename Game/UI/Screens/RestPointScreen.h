// 寝床で選べる操作と、操作できない理由を受け取る画面を定義する。
#pragma once

#include "Text/IdentityPool.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    class RestPointScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Rest = 1,
            Travel = 2,
            Cancel = 3
        };

        struct Options
        {
            NorvesLib::Core::Container::String NameKey;
            bool bCanRest = false;
            bool bCanTravel = false;
            NorvesLib::Core::Container::String BlockedReasonKey;
        };

        RestPointScreen();
        void SetOptions(const Options& options);
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "RestPointScreen"; }

    private:
        NorvesLib::Core::Identity m_NameKey;
        NorvesLib::Core::Identity m_BlockedReasonKey;
        bool m_bCanRest = false;
        bool m_bCanTravel = false;
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
