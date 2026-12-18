// クレジット画面の操作と、フォントのライセンス表記の保持方法を定義する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "UI/UiControls.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    struct MenuFrame;

    class CreditsScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Back = 1
        };

        CreditsScreen();
        EChoice ConsumeChoice();

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "CreditsScreen"; }

    private:
        struct LicenseLine
        {
            NorvesLib::Core::Container::AnsiString Text;
            size_t WrappedRows = 1;
        };
        using License = NorvesLib::Core::Container::VariableArray<LicenseLine>;

        void LoadLicense(const char* path, License& lines);
        NorvesLib::Core::UI::UiWidgetId DrawCredits(const NorvesLib::Core::UI::UiScreenTickContext& context,
                                                   const MenuFrame& frame);

        License m_Licenses[2];
        float m_LayoutWidthPx = 0.0f;
        uint64_t m_FontGeneration = 0;
        NorvesLib::Core::UI::UiScrollListState m_Scroll;
        EChoice m_Choice = EChoice::None;
        bool m_bNeedsInitialFocus = false;
    };
} // namespace Game::UI
