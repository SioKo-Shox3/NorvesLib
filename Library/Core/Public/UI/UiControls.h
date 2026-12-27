// ボタン、スライダー、トグル、スクロールリストの操作と描画を扱う。
#pragma once

#include "UI/UiWidgets.h"
#include "UI/UiInteraction.h"

namespace NorvesLib::Core::UI
{
    struct UiControlStyle
    {
        Container::AnsiStringView FrameRegion = "button";      ///< 9 スライスの領域。空なら面で塗る。
        Container::AnsiStringView FocusRegion = "panel_frame"; ///< フォーカスの枠。空なら描かない。
        Container::AnsiStringView TextStyle = "body";
        Math::Vector4 NormalColorLinear{0.18f, 0.18f, 0.20f, 0.92f};
        Math::Vector4 HoverColorLinear{0.26f, 0.26f, 0.29f, 0.95f};
        Math::Vector4 PressedColorLinear{0.12f, 0.12f, 0.13f, 0.95f};
        Math::Vector4 DisabledColorLinear{0.10f, 0.10f, 0.10f, 0.60f};
        Math::Vector4 FocusColorLinear{0.95f, 0.85f, 0.55f, 1.0f};
        Math::Vector4 AccentColorLinear{0.85f, 0.75f, 0.45f, 1.0f}; ///< Slider の塗り・Toggle の印。
        Math::Vector4 TextColorLinear{1.0f, 1.0f, 1.0f, 1.0f};
        Math::Vector4 DisabledTextColorLinear{0.5f, 0.5f, 0.5f, 1.0f};
    };
    const UiControlStyle& GetDefaultUiControlStyle();

    struct UiControlDesc
    {
        UiWidgetId Id = kInvalidUiWidgetId;
        UiRect RectPx;
        bool bEnabled = true;
        UiWidgetId NavUp = kInvalidUiWidgetId;
        UiWidgetId NavDown = kInvalidUiWidgetId;
        UiWidgetId NavLeft = kInvalidUiWidgetId;
        UiWidgetId NavRight = kInvalidUiWidgetId;
        const UiControlStyle* Style = nullptr; ///< 省略すると既定の見た目。
    };

    /// 決定されたときに true。
    bool DrawButton(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc, Container::AnsiStringView labelUtf8);

    struct UiSliderRange
    {
        float Min = 0.0f;
        float Max = 1.0f;
        float Step = 0.1f;
    };
    /// 値が変わったときに true。左右の入力は Step ずつ、ポインタ操作は離した時点を含む最後の位置で決める。
    bool DrawSlider(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc,
                    const UiSliderRange& range, float& inOutValue);
    /// 決定で切り替わったときに true。
    bool DrawToggle(const UiWidgetContext& ctx, UiInteraction& interaction, const UiControlDesc& desc,
                    Container::AnsiStringView labelUtf8, bool& inOutValue);

    struct UiScrollListState
    {
        float OffsetPx = 0.0f;
    };
    struct UiScrollListDesc
    {
        UiWidgetId Id = kInvalidUiWidgetId; ///< ホイールの受け先の ID。無効の ID ならホイールを受けない
        UiRect ViewRectPx;
        float ContentHeightPx = 0.0f;
        float WheelStepPx = 48.0f;
    };
    /// 生成から破棄までに描いた部品を窓でクリップする（CPU のクリップ）。
    class UiScrollListScope
    {
    public:
        UiScrollListScope(const UiWidgetContext& ctx, UiInteraction& interaction, const UiScrollListDesc& desc, UiScrollListState& state);
        ~UiScrollListScope();
        UiScrollListScope(const UiScrollListScope&) = delete;
        UiScrollListScope& operator=(const UiScrollListScope&) = delete;
        /// 窓の左上を原点とする中身の矩形を、今のずらしを掛けた画面の矩形に変える。
        UiRect ContentToScreen(const UiRect& contentRectPx) const;
    private:
        const UiWidgetContext& m_Context;
        UiInteraction& m_Interaction;
        UiScrollListDesc m_Desc;
        UiScrollListState& m_State;
        size_t m_FirstItem = 0;
    };
} // namespace NorvesLib::Core::UI
