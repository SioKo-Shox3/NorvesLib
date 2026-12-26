// Esc と Start の押下をポーズ要求に変え、押し続けている間の再要求を防ぐ。
#include "GameModes/Flow/FlowPauseInput.h"

#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core::Input;

    bool FlowPauseInput::ConsumeRequest()
    {
        return std::exchange(m_bRequested, false);
    }

    void FlowPauseInput::Reset()
    {
        m_bRequested = false;
        m_StartLatchedMask = 0;
    }

    bool FlowPauseInput::OnKey(const KeyEvent& event)
    {
        if (event.Code != KeyCode::Escape || event.Action != InputAction::Pressed)
        {
            return false;
        }

        m_bRequested = true;
        return true;
    }

    bool FlowPauseInput::OnGamepadButton(const GamepadButtonEvent& event)
    {
        if (event.Button != GamepadButton::Start || event.Slot >= GamepadSlotCount)
        {
            return false;
        }

        const auto bit = static_cast<uint8_t>(1u << event.Slot);
        if (event.Action == InputAction::Released)
        {
            m_StartLatchedMask &= ~bit;
        }
        if (event.Action != InputAction::Pressed)
        {
            return false;
        }

        if ((m_StartLatchedMask & bit) == 0)
        {
            m_StartLatchedMask |= bit;
            m_bRequested = true;
        }
        return true;
    }

    void FlowPauseInput::OnInputReset()
    {
        // 入力状態の破棄で Start が再押下に見えるので、離したことを確認するまで印は残す。
        m_bRequested = false;
    }

    bool FlowPauseInput::OnGamepadSample(const GamepadSampleEvent& event)
    {
        // 入力のリセットで Released が届かない場合も、実際に離したら次の押下を受け付ける。
        if (event.Slot < GamepadSlotCount &&
            (!event.State.Connected || (event.State.Buttons & static_cast<uint16_t>(GamepadButton::Start)) == 0))
        {
            m_StartLatchedMask &= ~(1u << event.Slot);
        }
        return false;
    }
} // namespace Game::GameModes
