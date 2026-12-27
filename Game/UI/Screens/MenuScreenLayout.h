// メニュー画面に共通する配置と操作を定義する。
#pragma once

#include "Container/Span.h"
#include "Text/IdentityPool.h"
#include "UI/UiScaleModel.h"
#include "UI/UiScreen.h"

namespace Game::UI
{
    enum class EMenuScreen : NorvesLib::Core::UI::UiWidgetId
    {
        Settings = 0x5000,
        SaveLoad = 0x6000,
        Credits = 0x7000,
        Map = 0x8000,
        HdrCalibration = 0xB000
    };

    // 0x001〜0x7FE は行と部品、0x7FF は戻るボタン、0x800〜0xFFF は確認の小窓に使う。
    inline constexpr uint32_t kMenuBackSlot = 0x7FF;
    constexpr NorvesLib::Core::UI::UiWidgetId MakeMenuId(EMenuScreen screen, uint32_t slot)
    {
        return slot > 0 && slot <= 0xFFF ? static_cast<NorvesLib::Core::UI::UiWidgetId>(screen) + slot
                                         : NorvesLib::Core::UI::kInvalidUiWidgetId;
    }

    inline constexpr float kMenuRowHeightDp = 52.0f;

    struct MenuFrame
    {
        NorvesLib::Core::UI::UiRect HeadingPx;
        NorvesLib::Core::UI::UiRect ViewPx;
        NorvesLib::Core::UI::UiRect FooterPx;
        NorvesLib::Core::UI::UiWidgetId BackId;
        float RowHeightPx;
        float SpacingPx;
    };

    /// 背景と見出しを描いて元の層に戻す。呼び出し側は中身を描く間も Screen の層を選ぶ。
    MenuFrame DrawMenuFrame(const NorvesLib::Core::UI::UiScreenTickContext& context, EMenuScreen screen,
                            NorvesLib::Core::Identity headingKey, bool bDim);

    /// Next(heightDp) は窓の左上を原点とする矩形を返す。UiScrollListScope::ContentToScreen に渡して使う。
    /// GetUsedMainPx() は末尾の間隔を除いた合計の高さを丸めずに返す。
    NorvesLib::Core::UI::UiStack MakeMenuRows(const NorvesLib::Core::UI::UiScaleModel& scale,
                                             const NorvesLib::Core::UI::UiRect& viewPx);

    /// 描画と同じ行高の列から、UiScrollListScope を作る前に ContentHeightPx を求める。
    float MeasureMenuRowsPx(const NorvesLib::Core::UI::UiScaleModel& scale,
                            NorvesLib::Core::Container::Span<const float> heightsDp);

    /// 部品を描く前に呼ぶ。選べない部品は列から省くか、無効な ID を渡す。
    /// 最前面の画面で初回だけ preferredId に合わせる。候補になければ先頭の有効な ID を使う。
    void SetMenuInitialFocus(const NorvesLib::Core::UI::UiScreenTickContext& context,
                             NorvesLib::Core::Container::Span<const NorvesLib::Core::UI::UiWidgetId> ids,
                             NorvesLib::Core::UI::UiWidgetId preferredId, bool& bNeedsInitialFocus);

    /// 小窓を開くたびにフラグを立てる。表示中は DrawMenuFrame の直後にこの関数を呼び、
    /// 一覧と戻るボタンを描画・登録せずに OnTick を終える。
    /// 初回は「いいえ」に合わせる。はいなら 1、いいえなら 0、決定がなければ -1 を返す。
    int DrawMenuConfirm(const NorvesLib::Core::UI::UiScreenTickContext& context, EMenuScreen screen,
                        NorvesLib::Core::Identity bodyKey, bool& bNeedsInitialFocus);

    /// UiScrollListScope を抜けてから描く。navUp には選べる行のうち最後の ID を渡す。
    bool DrawMenuBack(const NorvesLib::Core::UI::UiScreenTickContext& context, const MenuFrame& frame,
                      NorvesLib::Core::UI::UiWidgetId navUp = NorvesLib::Core::UI::kInvalidUiWidgetId);
} // namespace Game::UI
