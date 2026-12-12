// UI の優先度で物理入力を受け、配送を止めるかを判定してイベントをキューに積む。
#include "UI/UiInputController.h"
#include "Input/InputBindingSet.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace NorvesLib::Core::UI
{
    namespace
    {
        using Input::EInputBindingSource;
        using Input::GamepadButton;
        using Input::InputAction;
        using Input::KeyCode;

        bool IsBindableAction(UiAction action)
        {
            return action > UiAction::None && action < UiAction::Count;
        }

        UiAction DirectionAction(UiNavDirection direction)
        {
            switch (direction)
            {
            case UiNavDirection::Up:    return UiAction::NavUp;
            case UiNavDirection::Down:  return UiAction::NavDown;
            case UiNavDirection::Left:  return UiAction::NavLeft;
            case UiNavDirection::Right: return UiAction::NavRight;
            }
            return UiAction::None;
        }

        UiInputEvent ActionEvent(UiAction action, InputAction phase, UiInputDevice device)
        {
            return {.Type = UiInputEventType::Action, .Action = action, .Phase = phase, .Device = device};
        }

        void ClearPadPress(UiAction& pressAction, UiNavRepeatTimer& repeat)
        {
            UiNavDirection direction;
            if (TryGetNavDirection(pressAction, direction))
            {
                repeat.Release(direction);
            }
            pressAction = UiAction::None;
        }
    }

    void UiNavRepeatTimer::Press(UiNavDirection direction)
    {
        m_Direction = direction;
        m_ElapsedSeconds = 0.0;
        m_bHeld = true;
        m_bRepeating = false;
    }

    void UiNavRepeatTimer::Release(UiNavDirection direction)
    {
        if (m_Direction == direction)
        {
            Reset();
        }
    }

    void UiNavRepeatTimer::Reset()
    {
        m_bHeld = false;
        m_bRepeating = false;
        m_ElapsedSeconds = 0.0;
    }

    bool UiNavRepeatTimer::IsHeld() const
    {
        return m_bHeld;
    }

    UiNavDirection UiNavRepeatTimer::GetDirection() const
    {
        return m_Direction;
    }

    uint32_t UiNavRepeatTimer::Advance(float realDeltaSeconds, const UiNavRepeatSettings& settings)
    {
        if (!m_bHeld)
        {
            return 0;
        }
        if (std::isfinite(realDeltaSeconds) && realDeltaSeconds > 0.0f)
        {
            m_ElapsedSeconds += realDeltaSeconds;
        }
        const double interval = settings.IntervalSeconds > 0.0f ? settings.IntervalSeconds : 0.01f;
        const double delay = m_bRepeating ? interval : settings.InitialDelaySeconds;
        if (m_ElapsedSeconds < delay)
        {
            return 0;
        }
        // 途中で複数の間隔を越えた場合も、端数だけを次のフレームへ持ち越す。
        m_ElapsedSeconds = m_bRepeating ? std::fmod(m_ElapsedSeconds - interval, interval) : 0.0;
        m_bRepeating = true;
        return 1;
    }

    UiInputBindings::UiInputBindings()
    {
        SetDefaults();
    }

    void UiInputBindings::SetDefaults()
    {
        for (auto& bindings : m_Bindings)
        {
            bindings.clear();
        }
        const auto addKey = [this](UiAction action, KeyCode code, Input::InputModifierMask modifiers = 0)
        {
            m_Bindings[static_cast<size_t>(action)].push_back({
                .Source = {EInputBindingSource::Key, static_cast<uint16_t>(code)}, .RequiredModifiers = modifiers});
        };
        const auto addPad = [this](UiAction action, GamepadButton button)
        {
            for (uint8_t slot = 0; slot < Input::GamepadSlotCount; ++slot)
            {
                m_Bindings[static_cast<size_t>(action)].push_back({
                    .Source = {EInputBindingSource::GamepadButton, static_cast<uint16_t>(button), slot}});
            }
        };
        addKey(UiAction::Confirm, KeyCode::Enter);
        addKey(UiAction::Confirm, KeyCode::NumpadEnter);
        addKey(UiAction::Confirm, KeyCode::Space);
        addPad(UiAction::Confirm, GamepadButton::A);
        addKey(UiAction::Cancel, KeyCode::Escape);
        addKey(UiAction::Cancel, KeyCode::Backspace);
        addPad(UiAction::Cancel, GamepadButton::B);
        addKey(UiAction::NavUp, KeyCode::Up);
        addPad(UiAction::NavUp, GamepadButton::DpadUp);
        addKey(UiAction::NavDown, KeyCode::Down);
        addPad(UiAction::NavDown, GamepadButton::DpadDown);
        addKey(UiAction::NavLeft, KeyCode::Left);
        addPad(UiAction::NavLeft, GamepadButton::DpadLeft);
        addKey(UiAction::NavRight, KeyCode::Right);
        addPad(UiAction::NavRight, GamepadButton::DpadRight);
        addKey(UiAction::FocusNext, KeyCode::Tab);
        addKey(UiAction::FocusPrev, KeyCode::Tab, Input::InputModifierShift);
        addPad(UiAction::TabPrev, GamepadButton::LeftShoulder);
        addKey(UiAction::TabPrev, KeyCode::PageUp);
        addPad(UiAction::TabNext, GamepadButton::RightShoulder);
        addKey(UiAction::TabNext, KeyCode::PageDown);
    }

    void UiInputBindings::SetBindings(UiAction action, Container::Span<const Input::InputBinding> bindings)
    {
        if (IsBindableAction(action))
        {
            // GetBindings で借りた同じ列の一部も指定できるよう、先にコピーする。
            Container::VariableArray<Input::InputBinding> replacement(bindings.begin(), bindings.end());
            m_Bindings[static_cast<size_t>(action)].swap(replacement);
        }
    }

    Container::Span<const Input::InputBinding> UiInputBindings::GetBindings(UiAction action) const
    {
        if (!IsBindableAction(action))
        {
            return {};
        }
        return m_Bindings[static_cast<size_t>(action)];
    }

    size_t UiInputBindings::LoadFromContext(const Input::InputBindingSet& set, Identity context,
                                           Container::Span<const UiActionBindingSource> sources)
    {
        size_t count = 0;
        for (const auto& source : sources)
        {
            const auto* definition = set.FindAction(context, source.ActionId);
            if (!definition || !IsBindableAction(source.Action))
            {
                continue;
            }
            Container::VariableArray<Input::InputBinding> replacement;
            for (const auto& binding : definition->Bindings)
            {
                const auto kind = binding.Source.Kind;
                if (kind == EInputBindingSource::Key || kind == EInputBindingSource::MouseButton ||
                    kind == EInputBindingSource::GamepadButton)
                {
                    replacement.push_back(binding);
                }
            }
            m_Bindings[static_cast<size_t>(source.Action)].swap(replacement);
            ++count;
        }
        return count;
    }

    UiAction UiInputBindings::FindKeyAction(KeyCode code, Input::InputModifierMask modifiers) const
    {
        return FindAction({EInputBindingSource::Key, static_cast<uint16_t>(code)}, modifiers);
    }

    UiAction UiInputBindings::FindMouseAction(Input::MouseButton button, Input::InputModifierMask modifiers) const
    {
        return FindAction({EInputBindingSource::MouseButton, static_cast<uint16_t>(button)}, modifiers);
    }

    UiAction UiInputBindings::FindGamepadAction(uint8_t slot, GamepadButton button, Input::InputModifierMask modifiers) const
    {
        return FindAction({EInputBindingSource::GamepadButton, static_cast<uint16_t>(button), slot}, modifiers);
    }

    UiAction UiInputBindings::FindAction(Input::InputPhysicalSource source, Input::InputModifierMask modifiers) const
    {
        UiAction best = UiAction::None;
        int bestCount = -1;
        for (size_t i = 1; i < static_cast<size_t>(UiAction::Count); ++i)
        {
            for (const auto& binding : m_Bindings[i])
            {
                const auto required = binding.RequiredModifiers;
                if (binding.Source.Kind != source.Kind || binding.Source.Code != source.Code ||
                    (source.Kind == EInputBindingSource::GamepadButton && binding.Source.Slot != source.Slot) ||
                    (modifiers & required) != required)
                {
                    continue;
                }
                const int count = std::popcount(required);
                if (count > bestCount)
                {
                    best = static_cast<UiAction>(i);
                    bestCount = count;
                }
            }
        }
        return best;
    }

    UiInputController::UiInputController()
    {
        m_Queue.reserve(kMaxQueuedEvents);
    }

    UiInputController::~UiInputController()
    {
        Detach();
    }

    void UiInputController::Attach(Input::InputRouter& router, int32_t priority)
    {
        if (m_Router != &router)
        {
            Detach();
        }
        router.RegisterController(this, priority);
        m_Router = &router;
        m_Priority = priority;
    }

    void UiInputController::Detach()
    {
        if (m_Router)
        {
            m_Router->UnregisterController(this);
            m_Router = nullptr;
        }
    }

    bool UiInputController::IsAttached() const
    {
        return m_Router != nullptr;
    }

    void UiInputController::SetModalOpen(bool bModalOpen)
    {
        m_bModalOpen = bModalOpen;
    }

    bool UiInputController::IsModalOpen() const
    {
        return m_bModalOpen;
    }

    void UiInputController::SetPointerActive(bool bActive)
    {
        m_bPointerActive = bActive;
    }

    bool UiInputController::IsPointerActive() const
    {
        return m_bPointerActive;
    }

    void UiInputController::SetInteractiveRects(Container::Span<const UiRect> widgetRectsPx, Container::Span<const UiRect> scrollViewRectsPx)
    {
        m_WidgetHitRects.assign(widgetRectsPx.begin(), widgetRectsPx.end());
        m_ScrollViewRects.assign(scrollViewRectsPx.begin(), scrollViewRectsPx.end());
    }

    UiInputBindings& UiInputController::GetBindings()
    {
        return m_Bindings;
    }

    const UiInputBindings& UiInputController::GetBindings() const
    {
        return m_Bindings;
    }

    UiNavRepeatSettings& UiInputController::GetRepeatSettings()
    {
        return m_RepeatSettings;
    }

    const UiNavRepeatSettings& UiInputController::GetRepeatSettings() const
    {
        return m_RepeatSettings;
    }

    UiInputDevice UiInputController::GetLastDevice() const
    {
        return m_LastDevice;
    }

    bool UiInputController::IsPointerOverAnyRect(Container::Span<const UiRect> rectsPx) const
    {
        if (!m_bPointerActive)
        {
            return false;
        }
        for (const UiRect& rect : rectsPx)
        {
            if (rect.Contains(m_PointerX, m_PointerY))
            {
                return true;
            }
        }
        return false;
    }

    bool UiInputController::IsPointerOverWidget() const
    {
        return IsPointerOverAnyRect(m_WidgetHitRects);
    }

    bool UiInputController::IsCapturingPointerInput() const
    {
        return m_bModalOpen || IsPointerOverWidget() || IsPointerOverAnyRect(m_ScrollViewRects);
    }

    bool UiInputController::ShouldConsumeMouseMove() const
    {
        if (m_bModalOpen)
        {
            return true;
        }
        for (bool consumed : m_ConsumedMouseButtons)
        {
            if (consumed)
            {
                return true;
            }
        }
        return false;
    }

    Input::InputModifierMask UiInputController::UpdateModifiers(const Input::KeyEvent& event)
    {
        const auto update = [&](Input::InputModifierMask& side, Input::InputModifierMask bit)
        {
            if (event.Action == InputAction::Released)
            {
                side &= ~bit;
            }
            else
            {
                side |= bit;
            }
        };
        switch (event.Code)
        {
        case KeyCode::LeftShift:  update(m_LeftModifiers, Input::InputModifierShift); break;
        case KeyCode::RightShift: update(m_RightModifiers, Input::InputModifierShift); break;
        case KeyCode::LeftCtrl:   update(m_LeftModifiers, Input::InputModifierCtrl); break;
        case KeyCode::RightCtrl:  update(m_RightModifiers, Input::InputModifierCtrl); break;
        case KeyCode::LeftAlt:    update(m_LeftModifiers, Input::InputModifierAlt); break;
        case KeyCode::RightAlt:   update(m_RightModifiers, Input::InputModifierAlt); break;
        default: break;
        }
        return m_LeftModifiers | m_RightModifiers;
    }

    void UiInputController::QueueEvent(const UiInputEvent& event) noexcept
    {
        if (m_Queue.size() >= kMaxQueuedEvents)
        {
            if (m_DroppedEvents < UINT32_MAX)
            {
                ++m_DroppedEvents;
            }
            return;
        }
        m_Queue.push_back(event);
    }

    bool UiInputController::OnKey(const Input::KeyEvent& event)
    {
        if (event.Code <= KeyCode::None || event.Code >= KeyCode::Count)
        {
            return false;
        }
        const auto modifiers = UpdateModifiers(event);
        const auto index = static_cast<size_t>(event.Code);
        bool& held = m_ConsumedKeys[index];
        UiAction action = m_KeyPressActions[index];
        bool consume = held;
        switch (event.Action)
        {
        case InputAction::Pressed:
            action = m_Bindings.FindKeyAction(event.Code, modifiers);
            held = consume = m_bModalOpen || (action != UiAction::None && IsPointerOverWidget());
            m_KeyPressActions[index] = consume ? action : UiAction::None;
            if (consume)
            {
                m_LastDevice = UiInputDevice::KeyboardMouse;
            }
            break;
        case InputAction::Repeat:
            if (!held)
            {
                // モーダルを開く前から押されていたキーでは操作を始めない。
                return m_bModalOpen;
            }
            break;
        case InputAction::Released:
            held = false;
            m_KeyPressActions[index] = UiAction::None;
            break;
        default:
            return false;
        }
        if (consume)
        {
            UiNavDirection direction;
            if (action != UiAction::None &&
                (event.Action != InputAction::Repeat || TryGetNavDirection(action, direction) ||
                 action == UiAction::FocusNext || action == UiAction::FocusPrev))
            {
                QueueEvent(ActionEvent(action, event.Action, UiInputDevice::KeyboardMouse));
            }
        }
        return consume;
    }

    bool UiInputController::OnChar(const Input::CharEvent&)
    {
        return m_bModalOpen;
    }

    bool UiInputController::OnMouseMove(const Input::MouseMoveEvent& event)
    {
        m_PointerX = event.PositionX;
        m_PointerY = event.PositionY;
        UiInputEvent move{.Type = UiInputEventType::PointerMove, .X = m_PointerX, .Y = m_PointerY};
        if (!m_Queue.empty() && m_Queue.back().Type == UiInputEventType::PointerMove)
        {
            m_Queue.back() = move;
        }
        else
        {
            QueueEvent(move);
        }
        return ShouldConsumeMouseMove();
    }

    bool UiInputController::OnMouseRawMove(const Input::MouseRawMoveEvent&)
    {
        return ShouldConsumeMouseMove();
    }

    bool UiInputController::OnMouseButton(const Input::MouseButtonEvent& event)
    {
        if (event.Button >= Input::MouseButton::Count)
        {
            return false;
        }
        m_PointerX = event.PositionX;
        m_PointerY = event.PositionY;
        const auto index = static_cast<size_t>(event.Button);
        bool& held = m_ConsumedMouseButtons[index];
        UiAction action = m_MousePressActions[index];
        bool consume = held;
        const bool pressed = event.Action == InputAction::Pressed;
        if (pressed)
        {
            held = consume = IsCapturingPointerInput();
            action = consume ? m_Bindings.FindMouseAction(event.Button, m_LeftModifiers | m_RightModifiers) : UiAction::None;
            m_MousePressActions[index] = action;
        }
        else if (event.Action == InputAction::Released)
        {
            held = false;
            m_MousePressActions[index] = UiAction::None;
        }
        else
        {
            return consume;
        }
        if (consume)
        {
            const bool left = event.Button == Input::MouseButton::Left;
            if (pressed && (left || action != UiAction::None))
            {
                m_LastDevice = UiInputDevice::KeyboardMouse;
            }
            if (left)
            {
                QueueEvent({.Type = pressed ? UiInputEventType::PointerDown : UiInputEventType::PointerUp,
                            .Action = action, .Phase = event.Action, .X = m_PointerX, .Y = m_PointerY});
            }
            else if (action != UiAction::None)
            {
                QueueEvent(ActionEvent(action, event.Action, UiInputDevice::KeyboardMouse));
            }
        }
        return consume;
    }

    bool UiInputController::OnMouseScroll(const Input::MouseScrollEvent& event)
    {
        const bool consume = IsCapturingPointerInput();
        if (consume)
        {
            QueueEvent({.Type = UiInputEventType::Scroll, .X = m_PointerX, .Y = m_PointerY, .ScrollDelta = event.Delta});
        }
        return consume;
    }

    bool UiInputController::OnGamepadButton(const Input::GamepadButtonEvent& event)
    {
        const auto button = static_cast<uint16_t>(event.Button);
        if (event.Slot >= Input::GamepadSlotCount || !Input::IsValidGamepadButton(button))
        {
            return false;
        }
        auto& held = m_ConsumedPadButtons[event.Slot];
        auto& physical = m_PhysicalPadButtons[event.Slot];
        auto& suppressed = m_SuppressedPadButtons[event.Slot];
        bool consume = (held & button) != 0;
        if (event.Action != InputAction::Pressed && event.Action != InputAction::Released)
        {
            return consume;
        }

        auto& pressAction = m_PadPressActions[event.Slot][std::countr_zero(button)];
        auto& repeat = m_DpadRepeat[event.Slot];
        if (event.Action == InputAction::Pressed)
        {
            // 押したまま復帰したときは、モーダル中でも解放の配送先を変えない。
            const bool bRepress = (physical & button) != 0 || (suppressed & button) != 0;
            if (bRepress)
            {
                ClearPadPress(pressAction, repeat);
                suppressed |= button;
                consume = consume || m_bModalOpen;
            }
            else
            {
                const UiAction action = m_Bindings.FindGamepadAction(event.Slot, event.Button, m_LeftModifiers | m_RightModifiers);
                consume = m_bModalOpen || (action != UiAction::None && IsPointerOverWidget());
                pressAction = consume ? action : UiAction::None;
                held &= ~button;
                suppressed &= ~button;
                if (consume)
                {
                    held |= button;
                    m_LastDevice = UiInputDevice::Gamepad;
                    UiNavDirection direction;
                    if (TryGetNavDirection(action, direction))
                    {
                        repeat.Press(direction);
                    }
                    if (action != UiAction::None)
                    {
                        QueueEvent(ActionEvent(action, event.Action, UiInputDevice::Gamepad));
                    }
                }
            }
            physical |= button;
        }
        else
        {
            const UiAction action = pressAction;
            ClearPadPress(pressAction, repeat);
            if (consume && action != UiAction::None)
            {
                QueueEvent(ActionEvent(action, event.Action, UiInputDevice::Gamepad));
            }
            held &= ~button;
            suppressed &= ~button;
            physical &= ~button;
        }
        return consume;
    }

    bool UiInputController::OnGamepadSample(const Input::GamepadSampleEvent& event)
    {
        const auto slot = event.Slot;
        if (slot >= Input::GamepadSlotCount)
        {
            return false;
        }
        m_PhysicalPadButtons[slot] = event.State.Buttons;
        // リセット直後やバックグラウンドで Released が届かずに離れたボタンを片付ける。
        auto& held = m_ConsumedPadButtons[slot];
        auto& suppressed = m_SuppressedPadButtons[slot];
        auto released = static_cast<uint16_t>((held | suppressed) & ~event.State.Buttons);
        held &= event.State.Buttons;
        suppressed &= event.State.Buttons;
        while (released != 0)
        {
            ClearPadPress(m_PadPressActions[slot][std::countr_zero(released)], m_DpadRepeat[slot]);
            released &= released - 1;
        }
        if (event.Mode != Input::EGamepadSampleMode::Live)
        {
            return m_bModalOpen;
        }
        const float x = event.State.Axes[static_cast<size_t>(Input::GamepadAxis::LeftX)];
        const float y = event.State.Axes[static_cast<size_t>(Input::GamepadAxis::LeftY)];
        const bool horizontal = std::abs(x) >= std::abs(y);
        const float magnitude = horizontal ? std::abs(x) : std::abs(y);
        const float neutralThreshold = m_RepeatSettings.StickThreshold * 0.8f;
        auto& repeat = m_StickRepeat[slot];
        auto& current = m_StickDirection[slot];
        auto& waitForNeutral = m_bWaitForStickNeutral[slot];
        if (!m_bModalOpen)
        {
            current = UiAction::None;
            repeat.Reset();
            waitForNeutral = magnitude >= neutralThreshold;
            return false;
        }
        if (waitForNeutral)
        {
            waitForNeutral = magnitude >= neutralThreshold;
            return true;
        }

        UiAction next = current;
        if (magnitude < neutralThreshold)
        {
            next = UiAction::None;
        }
        else if (magnitude >= m_RepeatSettings.StickThreshold)
        {
            // XInput の正規化は Y の符号を保つ。スティックを上に倒すと正になる。
            next = horizontal ? (x >= 0.0f ? UiAction::NavRight : UiAction::NavLeft)
                              : (y >= 0.0f ? UiAction::NavUp : UiAction::NavDown);
        }
        if (next != current)
        {
            UiNavDirection direction;
            if (TryGetNavDirection(current, direction))
            {
                repeat.Release(direction);
            }
            current = next;
            if (TryGetNavDirection(current, direction))
            {
                repeat.Press(direction);
                m_LastDevice = UiInputDevice::Gamepad;
                QueueEvent(ActionEvent(current, InputAction::Pressed, UiInputDevice::Gamepad));
            }
        }
        return true;
    }

    void UiInputController::OnGamepadConnection(const Input::GamepadConnectionEvent& event)
    {
        const auto slot = event.Slot;
        if (slot >= Input::GamepadSlotCount)
        {
            return;
        }
        m_PhysicalPadButtons[slot] = 0;
        m_DpadRepeat[slot].Reset();
        m_StickRepeat[slot].Reset();
        m_StickDirection[slot] = UiAction::None;
        m_bWaitForStickNeutral[slot] = false;
        // 切断通知の後に Released が届くため、配送先、押下時の操作、抑止の印は解放まで残す。
        // 接続時は新しい機器として扱い、前の機器の印を引き継がない。
        if (event.Connected)
        {
            m_ConsumedPadButtons[slot] = 0;
            m_SuppressedPadButtons[slot] = 0;
            std::ranges::fill(m_PadPressActions[slot], UiAction::None);
        }
    }

    void UiInputController::OnInputReset()
    {
        m_Queue.clear();
        m_DroppedEvents = 0;
        m_LeftModifiers = 0;
        m_RightModifiers = 0;
        // キーとマウスは ReleaseAll 後も Released が届くので、押下時の配送先と操作を残す。
        // パッドは押したままのボタンの配送先を残し、再び届く Pressed では操作を始めない。
        for (uint8_t slot = 0; slot < Input::GamepadSlotCount; ++slot)
        {
            m_ConsumedPadButtons[slot] &= m_PhysicalPadButtons[slot];
            m_SuppressedPadButtons[slot] = m_PhysicalPadButtons[slot];
            std::ranges::fill(m_PadPressActions[slot], UiAction::None);
            m_DpadRepeat[slot].Reset();
            m_StickRepeat[slot].Reset();
            m_StickDirection[slot] = UiAction::None;
            m_bWaitForStickNeutral[slot] = true;
        }
    }

    void UiInputController::OnInputFocusChanged(bool)
    {
        // フォーカス喪失時の入力取消は、先に届く OnInputReset で処理する。
    }

    void UiInputController::Drain(float realDeltaSeconds, Container::VariableArray<UiInputEvent>& out)
    {
        if (m_DroppedEvents > 0)
        {
            LOG_WARNING("UI の入力のキューが満ちたため %u 件を捨てました", m_DroppedEvents);
            m_DroppedEvents = 0;
        }
        out.insert(out.end(), m_Queue.begin(), m_Queue.end());
        m_Queue.clear();
        const auto appendRepeat = [&](UiNavRepeatTimer& timer, bool capturing)
        {
            if (!capturing)
            {
                timer.Reset();
            }
            else if (timer.Advance(realDeltaSeconds, m_RepeatSettings))
            {
                out.push_back(ActionEvent(DirectionAction(timer.GetDirection()), InputAction::Repeat, UiInputDevice::Gamepad));
            }
        };
        const bool captureDpad = m_bModalOpen || IsPointerOverWidget();
        for (uint8_t slot = 0; slot < Input::GamepadSlotCount; ++slot)
        {
            appendRepeat(m_DpadRepeat[slot], captureDpad);
            appendRepeat(m_StickRepeat[slot], m_bModalOpen);
        }
    }
}
