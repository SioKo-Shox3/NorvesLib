// UI の優先度で物理入力を受け、配送を止めるかを判定してイベントをキューに積む。
#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Input/IInputController.h"
#include "Input/InputRouter.h"
#include "Input/InputBindingTypes.h"
#include "Text/IdentityPool.h"
#include "UI/UiInputTypes.h"

namespace NorvesLib::Core::Input
{
    class InputBindingSet;
}

namespace NorvesLib::Core::UI
{
    /// パッドの方向入力のリピート設定。既定値は仮の値で、設定で変更できる。
    struct UiNavRepeatSettings
    {
        float InitialDelaySeconds = 0.4f; ///< 押してから最初のリピートまで（仮）。
        float IntervalSeconds = 0.1f;     ///< 以後の間隔（仮）。
        float StickThreshold = 0.5f;      ///< 左スティックを方向とみなす倒し量（仮）。
    };

    class UiNavRepeatTimer
    {
    public:
        void Press(UiNavDirection direction);
        void Release(UiNavDirection direction);
        void Reset();
        bool IsHeld() const;
        UiNavDirection GetDirection() const;
        /// 経過を進め、このフレームで出すリピートの回数（0 か 1）を返す。
        uint32_t Advance(float realDeltaSeconds, const UiNavRepeatSettings& settings);
    private:
        UiNavDirection m_Direction = UiNavDirection::Up;
        double m_ElapsedSeconds = 0.0;
        bool m_bHeld = false;
        bool m_bRepeating = false;
    };

    struct UiActionBindingSource
    {
        UiAction Action = UiAction::None;
        Identity ActionId;
    };

    /// 物理入力から UiAction への表。Key・MouseButton・GamepadButton の束縛だけを使う。
    /// パッドの束縛はスロットの一致を求め、修飾キーはすべての種類で照合する。
    class UiInputBindings
    {
    public:
        UiInputBindings();
        void SetDefaults();
        void SetBindings(UiAction action, Container::Span<const Input::InputBinding> bindings);
        Container::Span<const Input::InputBinding> GetBindings(UiAction action) const;
        /// 入力設定の文脈（GR03 の Menu）から指定の操作の束縛を写す。見つかった操作だけ置き換え、その数を返す。
        size_t LoadFromContext(const Input::InputBindingSet& set, Identity context, Container::Span<const UiActionBindingSource> sources);
        UiAction FindKeyAction(Input::KeyCode code, Input::InputModifierMask modifiers) const;
        UiAction FindMouseAction(Input::MouseButton button, Input::InputModifierMask modifiers) const;
        UiAction FindGamepadAction(uint8_t slot, Input::GamepadButton button, Input::InputModifierMask modifiers) const;
    private:
        UiAction FindAction(Input::InputPhysicalSource source, Input::InputModifierMask modifiers) const;
        Container::VariableArray<Input::InputBinding> m_Bindings[static_cast<size_t>(UiAction::Count)];
    };

    /// GameThread 専用。配送を止めるかは、直前に描き終えたフレームの状態
    /// （SetModalOpen・SetPointerActive・SetInteractiveRects）を使って配送時に決める。
    /// 非モーダルでポインタが無効な間（カーソルを出す画面がない間）は、キー・パッドのボタン・スティック・ポインタのどれも取り込まない。
    /// 非モーダルでポインタが有効なとき、UI 操作に束縛したキーとパッドのボタンは有効な部品の当たり矩形の上だけで取り込む。
    /// マウスのボタンとホイールは、部品の当たり矩形の上でもスクロールの表示領域の上でも取り込む。
    /// マウスの移動はモーダル中と、UI が押下を取り込んだボタンを押している間だけ取り込む。
    /// 文字とスティックはモーダル中だけ取り込み、解放は押下時の配送先に従う。
    class UiInputController final : public Input::IInputController
    {
    public:
        UiInputController();
        ~UiInputController() override;
        UiInputController(const UiInputController&) = delete;
        UiInputController& operator=(const UiInputController&) = delete;

        void Attach(Input::InputRouter& router, int32_t priority = Input::InputRouter::PriorityUI);
        void Detach();
        bool IsAttached() const;

        void SetModalOpen(bool bModalOpen);
        bool IsModalOpen() const;
        /// ポインタが画面の上で使われている（UI の画面がカーソルを出している）か。
        /// false の間は、ポインタの位置で配送を止めない。
        void SetPointerActive(bool bActive);
        bool IsPointerActive() const;
        void SetInteractiveRects(Container::Span<const UiRect> widgetRectsPx, Container::Span<const UiRect> scrollViewRectsPx);

        UiInputBindings& GetBindings();
        const UiInputBindings& GetBindings() const;
        UiNavRepeatSettings& GetRepeatSettings();
        const UiNavRepeatSettings& GetRepeatSettings() const;
        UiInputDevice GetLastDevice() const;

        /// UiSystem::Tick から呼ぶ。積んだイベントとパッドのリピートを発生順に out の末尾へ移し、キューを空にする。
        void Drain(float realDeltaSeconds, Container::VariableArray<UiInputEvent>& out);

        bool OnKey(const Input::KeyEvent& event) override;
        bool OnChar(const Input::CharEvent& event) override;
        bool OnMouseButton(const Input::MouseButtonEvent& event) override;
        bool OnMouseMove(const Input::MouseMoveEvent& event) override;
        bool OnMouseScroll(const Input::MouseScrollEvent& event) override;
        bool OnMouseRawMove(const Input::MouseRawMoveEvent& event) override;
        bool OnGamepadButton(const Input::GamepadButtonEvent& event) override;
        bool OnGamepadSample(const Input::GamepadSampleEvent& event) override;
        void OnGamepadConnection(const Input::GamepadConnectionEvent& event) override;
        void OnInputReset() override;
        void OnInputFocusChanged(bool bFocused) override;
        const char* DebugName() const override { return "UiInputController"; }

    private:
        bool IsPointerOverAnyRect(Container::Span<const UiRect> rectsPx) const;
        bool IsPointerOverWidget() const;
        bool IsCapturingPointerInput() const;
        bool ShouldConsumeMouseMove() const;
        Input::InputModifierMask UpdateModifiers(const Input::KeyEvent& event);
        void QueueEvent(const UiInputEvent& event) noexcept;

        Input::InputRouter* m_Router = nullptr;
        int32_t m_Priority = Input::InputRouter::PriorityUI;
        bool m_bModalOpen = false;
        bool m_bPointerActive = false;
        Container::VariableArray<UiRect> m_WidgetHitRects;
        Container::VariableArray<UiRect> m_ScrollViewRects;
        UiInputBindings m_Bindings;
        UiNavRepeatSettings m_RepeatSettings;
        UiInputDevice m_LastDevice = UiInputDevice::KeyboardMouse;
        static constexpr size_t kMaxQueuedEvents = 256;
        Container::VariableArray<UiInputEvent> m_Queue;
        uint32_t m_DroppedEvents = 0;
        bool m_ConsumedKeys[static_cast<size_t>(Input::KeyCode::Count)]{};
        bool m_ConsumedMouseButtons[static_cast<size_t>(Input::MouseButton::Count)]{};
        uint16_t m_ConsumedPadButtons[Input::GamepadSlotCount]{};
        uint16_t m_PhysicalPadButtons[Input::GamepadSlotCount]{};
        uint16_t m_SuppressedPadButtons[Input::GamepadSlotCount]{};
        // 修飾キーが途中で変わっても、リピートと解放には押下時の操作を使う。
        UiAction m_KeyPressActions[static_cast<size_t>(Input::KeyCode::Count)]{};
        UiAction m_MousePressActions[static_cast<size_t>(Input::MouseButton::Count)]{};
        UiAction m_PadPressActions[Input::GamepadSlotCount][16]{};
        Input::InputModifierMask m_LeftModifiers = 0;
        Input::InputModifierMask m_RightModifiers = 0;
        float m_PointerX = 0.0f;
        float m_PointerY = 0.0f;
        UiNavRepeatTimer m_DpadRepeat[Input::GamepadSlotCount];
        UiNavRepeatTimer m_StickRepeat[Input::GamepadSlotCount];
        UiAction m_StickDirection[Input::GamepadSlotCount]{}; ///< 方向がないときは UiAction::None。
        bool m_bWaitForStickNeutral[Input::GamepadSlotCount]{};
    };
} // namespace NorvesLib::Core::UI
