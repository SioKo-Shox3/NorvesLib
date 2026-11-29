// 画面の倍率とアンカーを解決し、UI の要素を縦横に配置する。
#pragma once

#include "UI/UiTypes.h"

namespace NorvesLib::Core::UI
{
    /// 基準と範囲は ImGuiModule::GetDpiScale（Library/Modules/ImGui/Private/ImGuiModule/ImGuiModule.cpp:879）と同じ。
    /// 倍率の範囲は仮の値。
    inline constexpr float kUiReferenceHeightPx = 1080.0f;
    inline constexpr float kUiScaleMin = 0.5f;
    inline constexpr float kUiScaleMax = 2.5f;

    /// GameThread 専用。画面の高さと利用者の指定から dp 単位のレイアウトを px に変換する。
    class UiScaleModel
    {
    public:
        static float ComputeUiScale(uint32_t viewportHeightPx, float userScale);
        static float SnapPx(float value);
        static UiRect SnapRect(const UiRect& rect);

        void SetViewport(uint32_t widthPx, uint32_t heightPx);
        void SetUserScale(float userScale);

        float GetUserScale() const { return m_UserScale; }
        float GetUiScale() const { return m_UiScale; }
        uint32_t GetViewportWidth() const { return m_ViewportWidth; }
        uint32_t GetViewportHeight() const { return m_ViewportHeight; }
        UiRect GetViewportRect() const;

        float DpToPx(float dp) const { return dp * m_UiScale; }
        Math::Vector2 DpToPx(Math::Vector2 dp) const { return dp * m_UiScale; }

        /// 親矩形の中でアンカーを解決し、四辺を整数 px に丸める。
        /// 1920×1080（倍率 1）で Min=Max=(1,0)、Pivot=(1,0)、OffsetDp=(-24,24)、SizeDp=(200,50)
        /// の矩形は (1920-24-200, 24, 200, 50) = (1696, 24, 200, 50)。
        /// 3840×2160（倍率 2）では同じアンカーが (3840-48-400, 48, 400, 100) = (3392, 48, 400, 100) になる。
        UiRect ResolveAnchor(const UiRect& parentPx, const UiAnchor& anchor) const;
        UiRect ResolveAnchor(const UiAnchor& anchor) const;

    private:
        uint32_t m_ViewportWidth = 0;
        uint32_t m_ViewportHeight = 0;
        float m_UserScale = 1.0f;
        float m_UiScale = 1.0f;
    };

    enum class UiStackAxis : uint8_t
    {
        Vertical, Horizontal
    };

    struct UiStackLayout
    {
        float SpacingDp = 0.0f;
        UiInsets PaddingDp;
        /// 交差方向の寸法を指定したときの寄せ。0 は始め、0.5 は中央、1 は終わり。
        float CrossAlign = 0.0f;
    };

    class UiStack
    {
    public:
        UiStack(const UiScaleModel& scale, const UiRect& containerPx, UiStackAxis axis, const UiStackLayout& layout = {});

        /// 交差方向には余白の内側いっぱいに広げる。
        UiRect Next(float mainSizeDp);
        UiRect Next(float mainSizeDp, float crossSizeDp);
        /// 余白の内側の先頭から最後の要素の末端までを、丸める前の px で返す。
        float GetUsedMainPx() const { return m_UsedMainPx; }
        /// 次の要素に使える、間隔を差し引いた余白内の矩形を返す。
        UiRect GetRemaining() const;

    private:
        UiRect NextPx(float mainSizePx, float crossSizePx);

        UiStackAxis m_Axis;
        float m_Scale;
        UiRect m_ContentPx;
        float m_SpacingPx;
        float m_CrossAlign;
        float m_CursorPx = 0.0f;
        float m_UsedMainPx = 0.0f;
    };

    UiStack MakeVStack(const UiScaleModel& scale, const UiRect& containerPx, const UiStackLayout& layout = {});
    UiStack MakeHStack(const UiScaleModel& scale, const UiRect& containerPx, const UiStackLayout& layout = {});
} // namespace NorvesLib::Core::UI
