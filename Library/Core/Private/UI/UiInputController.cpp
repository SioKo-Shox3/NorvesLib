// UI の優先度で物理入力を受け、配送を止めるかを判定してイベントをキューに積む。
#include "UI/UiInputController.h"
#include "Input/InputBindingSet.h"
#include "Logging/LogMacros.h"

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
            m_Bindings[static_cast<size_t>(action)].push_back({
                .Source = {EInputBindingSource::GamepadButton, static_cast<uint16_t>(button)}});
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
        UiAction best = UiAction::None;
        int bestCount = -1;
        for (size_t i = 1; i < static_cast<size_t>(UiAction::Count); ++i)
        {
            for (const auto& binding : m_Bindings[i])
            {
                const auto required = binding.RequiredModifiers;
                if (binding.Source.Kind != EInputBindingSource::Key ||
                    binding.Source.Code != static_cast<uint16_t>(code) || (modifiers & required) != required)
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

    UiAction UiInputBindings::FindGamepadAction(GamepadButton button) const
    {
        for (size_t i = 1; i < static_cast<size_t>(UiAction::Count); ++i)
        {
            for (const auto& binding : m_Bindings[i])
            {
                if (binding.Source.Kind == EInputBindingSource::GamepadButton &&
                    binding.Source.Code == static_cast<uint16_t>(button))
                {
                    return static_cast<UiAction>(i);
                }
            }
        }
        return UiAction::None;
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
        if (!bModalOpen)
        {
            m_DpadRepeat.Reset();
            m_StickRepeat.Reset();
        }
    }

    bool UiInputController::IsModalOpen() const
    {
        return m_bModalOpen;
    }

    void UiInputController::SetInteractiveRects(Container::Span<const UiRect> rectsPx)
    {
        m_InteractiveRects.assign(rectsPx.begin(), rectsPx.end());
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

    bool UiInputController::IsOverInteractiveRect(float x, float y) const
    {
        for (const UiRect& rect : m_InteractiveRects)
        {
            if (rect.Contains(x, y))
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
        bool& held = m_ConsumedKeys[static_cast<size_t>(event.Code)];
        bool consume = held;
        switch (event.Action)
        {
        case InputAction::Pressed:
            held = consume = m_bModalOpen;
            if (consume)
            {
                m_LastDevice = UiInputDevice::KeyboardMouse;
            }
            break;
        case InputAction::Repeat:
            consume = held || m_bModalOpen;
            break;
        case InputAction::Released:
            held = false;
            break;
        default:
            return false;
        }
        if (consume)
        {
            const UiAction action = m_Bindings.FindKeyAction(event.Code, modifiers);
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
        return m_bModalOpen;
    }

    bool UiInputController::OnMouseRawMove(const Input::MouseRawMoveEvent&)
    {
        return m_bModalOpen;
    }

    bool UiInputController::OnMouseButton(const Input::MouseButtonEvent& event)
    {
        if (event.Button >= Input::MouseButton::Count)
        {
            return false;
        }
        m_PointerX = event.PositionX;
        m_PointerY = event.PositionY;
        bool& held = m_ConsumedMouseButtons[static_cast<size_t>(event.Button)];
        if (event.Action == InputAction::Pressed)
        {
            held = m_bModalOpen || IsOverInteractiveRect(m_PointerX, m_PointerY);
            if (held && event.Button == Input::MouseButton::Left)
            {
                m_LastDevice = UiInputDevice::KeyboardMouse;
                QueueEvent({.Type = UiInputEventType::PointerDown, .X = m_PointerX, .Y = m_PointerY});
            }
            return held;
        }
        const bool consume = held;
        if (event.Action == InputAction::Released)
        {
            held = false;
            if (consume && event.Button == Input::MouseButton::Left)
            {
                QueueEvent({.Type = UiInputEventType::PointerUp, .X = m_PointerX, .Y = m_PointerY});
            }
        }
        return consume;
    }

    bool UiInputController::OnMouseScroll(const Input::MouseScrollEvent& event)
    {
        const bool consume = m_bModalOpen || IsOverInteractiveRect(m_PointerX, m_PointerY);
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
        bool consume = (held & button) != 0;
        if (event.Action == InputAction::Pressed)
        {
            consume = m_bModalOpen;
            if (consume)
            {
                held |= button;
                m_LastDevice = UiInputDevice::Gamepad;
            }
            else
            {
                held &= ~button;
            }
        }
        else if (event.Action == InputAction::Released)
        {
            held &= ~button;
        }
        else
        {
            return consume;
        }
        if (consume)
        {
            const UiAction action = m_Bindings.FindGamepadAction(event.Button);
            UiNavDirection direction;
            if (TryGetNavDirection(action, direction))
            {
                if (event.Action == InputAction::Pressed)
                {
                    m_DpadRepeat.Press(direction);
                }
                else
                {
                    m_DpadRepeat.Release(direction);
                }
            }
            if (action != UiAction::None)
            {
                QueueEvent(ActionEvent(action, event.Action, UiInputDevice::Gamepad));
            }
        }
        return consume;
    }

    bool UiInputController::OnGamepadSample(const Input::GamepadSampleEvent& event)
    {
        if (!m_bModalOpen)
        {
            m_StickRepeat.Reset();
            return false;
        }
        if (event.Mode != Input::EGamepadSampleMode::Live)
        {
            return true;
        }
        const float x = event.State.Axes[static_cast<size_t>(Input::GamepadAxis::LeftX)];
        const float y = event.State.Axes[static_cast<size_t>(Input::GamepadAxis::LeftY)];
        const bool horizontal = std::abs(x) >= std::abs(y);
        const float magnitude = horizontal ? std::abs(x) : std::abs(y);
        if (magnitude < m_RepeatSettings.StickThreshold * 0.8f)
        {
            m_StickRepeat.Reset();
        }
        else if (magnitude >= m_RepeatSettings.StickThreshold)
        {
            // XInput の正規化は Y の符号を保つ。スティックを上に倒すと正になる。
            const auto direction = horizontal ? (x >= 0.0f ? UiNavDirection::Right : UiNavDirection::Left)
                                              : (y >= 0.0f ? UiNavDirection::Up : UiNavDirection::Down);
            if (!m_StickRepeat.IsHeld() || m_StickRepeat.GetDirection() != direction)
            {
                m_StickRepeat.Press(direction);
                m_LastDevice = UiInputDevice::Gamepad;
                QueueEvent(ActionEvent(DirectionAction(direction), InputAction::Pressed, UiInputDevice::Gamepad));
            }
        }
        return true;
    }

    void UiInputController::OnGamepadConnection(const Input::GamepadConnectionEvent& event)
    {
        if (!event.Connected && event.Slot < Input::GamepadSlotCount)
        {
            m_ConsumedPadButtons[event.Slot] = 0;
            m_DpadRepeat.Reset();
            m_StickRepeat.Reset();
        }
    }

    void UiInputController::OnInputReset()
    {
        m_Queue.clear();
        m_DroppedEvents = 0;
        m_LeftModifiers = 0;
        m_RightModifiers = 0;
        for (auto& buttons : m_ConsumedPadButtons)
        {
            buttons = 0;
        }
        m_DpadRepeat.Reset();
        m_StickRepeat.Reset();
        // ReleaseAll は Released を合成しない。後で届く物理的な解放をゲームへ漏らさないよう、
        // UI が押下を消費したキーとマウスボタンの印は、その解放まで保持する。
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
        if (!m_bModalOpen)
        {
            m_DpadRepeat.Reset();
            m_StickRepeat.Reset();
            return;
        }
        const auto appendRepeat = [&](UiNavRepeatTimer& timer)
        {
            if (timer.Advance(realDeltaSeconds, m_RepeatSettings))
            {
                out.push_back(ActionEvent(DirectionAction(timer.GetDirection()), InputAction::Repeat, UiInputDevice::Gamepad));
            }
        };
        appendRepeat(m_DpadRepeat);
        appendRepeat(m_StickRepeat);
    }
}
