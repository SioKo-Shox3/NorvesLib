// 毎フレーム登録する UI 部品のフォーカス、ホバー、押下、決定を扱う。
#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "UI/UiInputTypes.h"

namespace NorvesLib::Core::UI
{
    struct UiWidgetState
    {
        bool bEnabled = true;
        bool bHovered = false;
        bool bFocused = false;
        bool bPressed = false;   ///< ポインタで押している間。
        bool bActivated = false; ///< 決定されたとき（クリックの離し・Confirm）。
        int32_t ValueSteps = 0;  ///< 左右の方向の段（Slider）。
        bool bPointerOperated = false; ///< この入力のフレームでポインタで押していた(離した後も次の入力のフレームまで)
    };

    struct UiScrollTarget
    {
        UiWidgetId Id = kInvalidUiWidgetId;
        UiRect ViewRectPx; ///< 親の当たり判定の窓で切った表示領域。
        uint32_t Scope = 0;
    };

    /// GameThread 専用。部品は毎フレーム Register し、入力は UiSystem::Tick が反映する。
    /// 決定と値の段は BeginInputFrame から次の BeginInputFrame まで Register に返す。
    class UiInteraction
    {
    public:
        // 部品の側
        UiWidgetState Register(const UiFocusable& item);
        void SetScope(uint32_t scope);
        /// 偽の間に Register・RegisterScrollTarget した部品はフォーカスの候補・当たり判定・ホイールの受け先に載せない。EndFrame で真に戻る。
        void SetScopeAcceptsInput(bool bAccepts);
        uint32_t GetScope() const;
        void PushHitClip(const UiRect& rectPx);
        void PopHitClip();
        float GetPointerX() const;
        float GetPointerY() const;
        float GetPointerOperationX() const;
        float GetPointerOperationY() const;
        bool IsPointerDown() const;
        UiWidgetId GetPressedId() const;
        /// 現在のスコープと当たり判定の窓でホイールの受け先を登録する。
        void RegisterScrollTarget(UiWidgetId id, const UiRect& viewPx);
        /// 現在のスコープが入力を受け付け、受け先のスコープと ID がともに一致するときだけ、溜まったホイールの量（段）を返して 0 にする。
        /// それ以外は量を残したまま 0 を返す。
        float ConsumeScroll(UiWidgetId id);
        size_t GetCurrentCount() const;
        Container::Span<const UiFocusable> GetCurrentFocusables() const;

        // 入力の側（UiSystem::Tick）
        void BeginInputFrame();
        void SetPointerPosition(float x, float y);
        void SetPointerDown(bool bDown, UiWidgetId pressedId);
        void SetHovered(UiWidgetId id);
        UiWidgetId GetHovered() const;
        void SetFocus(UiWidgetId id, bool bFromPointer = false);
        UiWidgetId GetFocus() const;
        bool IsFocusFromPointer() const;
        /// フォーカスのある項目が見えるように自動でスクロールするかを返す。
        bool IsFocusFollowEnabled() const;
        void Activate(UiWidgetId id);
        void AddValueSteps(UiWidgetId id, int32_t steps);
        /// イベントの位置を含む最前面の受け先にホイールの量を加える。
        /// 受け先の ID かスコープが変わったら、加える前にそれまでの量を 0 に戻す。
        /// 受け先に量を加えたら true、受け先がなければ false を返す。
        bool AddScroll(float delta, float x, float y);
        void SetInputScopeFloor(uint32_t floor);
        uint32_t GetInputScopeFloor() const;
        /// 直前に描き終えたフレームの登録。入力の解釈と配送を止める判定に使う。
        Container::Span<const UiFocusable> GetCompletedFocusables() const;
        Container::Span<const UiScrollTarget> GetCompletedScrollTargets() const;
        void EndFrame();
        void Reset();

    private:
        struct ValueStepEntry
        {
            UiWidgetId Id;
            int32_t Steps;
        };

        Container::VariableArray<UiFocusable> m_Current;
        Container::VariableArray<UiFocusable> m_Completed;
        Container::VariableArray<UiScrollTarget> m_CurrentScrollTargets;
        Container::VariableArray<UiScrollTarget> m_CompletedScrollTargets;
        Container::VariableArray<UiRect> m_HitClips;
        Container::VariableArray<UiWidgetId> m_Activated;
        Container::VariableArray<ValueStepEntry> m_ValueSteps;
        uint32_t m_Scope = 0;
        uint32_t m_InputScopeFloor = 0;
        float m_PointerX = 0.0f;
        float m_PointerY = 0.0f;
        float m_PointerOpX = 0.0f;
        float m_PointerOpY = 0.0f;
        UiWidgetId m_PointerOpId = kInvalidUiWidgetId;
        UiWidgetId m_ScrollTargetId = kInvalidUiWidgetId;
        uint32_t m_ScrollTargetScope = 0;
        float m_Scroll = 0.0f;
        UiWidgetId m_PressedId = kInvalidUiWidgetId;
        UiWidgetId m_Hovered = kInvalidUiWidgetId;
        UiWidgetId m_Focus = kInvalidUiWidgetId;
        bool m_bScopeAcceptsInput = true;
        bool m_bPointerDown = false;
        bool m_bFocusFromPointer = false;
        bool m_bFocusFollowPaused = false;
#ifdef _DEBUG
        bool m_bWarnedDuplicate = false;
#endif
    };
} // namespace NorvesLib::Core::UI
