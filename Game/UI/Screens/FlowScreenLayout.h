// ゲームの進行に使う画面の見出し、説明、選択肢を中央に並べる。
#pragma once

#include "Container/Span.h"
#include "Container/StringView.h"
#include "Text/IdentityPool.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    // 画面ごとにボタンの ID の先頭を分ける。
    enum class EFlowScreen : NorvesLib::Core::UI::UiWidgetId
    {
        Title = 0x1000,
        Pause = 0x2000,
        ConfirmQuit = 0x3000,
        Ending = 0x4000,
        TravelConfirm = 0x9000,
        RestPoint = 0xA000
    };

    struct FlowButton
    {
        NorvesLib::Core::Identity Key;
        uint32_t Slot; ///< 画面内で選択肢ごとに固定する番号（1〜0xFFF）。
        bool bEnabled = true;
    };

    struct FlowScreenLayout
    {
        EFlowScreen Screen;
        NorvesLib::Core::Identity Heading;
        NorvesLib::Core::Identity Body;
        NorvesLib::Core::Identity Caption;
        // 空でなければ、対応するキーの訳文に優先して表示する。
        NorvesLib::Core::Container::AnsiStringView HeadingText;
        NorvesLib::Core::Container::AnsiStringView BodyText;
        uint32_t InitialFocusSlot = 0; ///< 0 または指定のボタンが選べないときは、先頭の有効なボタンに合わせる。
    };

    /// 決定したボタンの固定番号（Slot）を返す。決定がなければ -1。
    int DrawFlowScreen(const NorvesLib::Core::UI::UiScreenTickContext& context, const FlowScreenLayout& layout,
                       NorvesLib::Core::Container::Span<const FlowButton> buttons, bool& bNeedsInitialFocus);
} // namespace Game::UI
