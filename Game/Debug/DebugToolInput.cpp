#include "Debug/DebugToolInput.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Input/InputBindingSet.h"
#include "Core/Public/Input/InputMapper.h"
#include "Core/Public/Input/InputSystem.h"
#include "Debug/DebugToolActions.h"
#include "Input/GameInputActions.h"

namespace Game::Debug
{
    namespace
    {
        using NorvesLib::Core::Input::EInputBindingSource;
        using NorvesLib::Core::Input::InputAction;
        using NorvesLib::Core::Input::InputModifierAlt;
        using NorvesLib::Core::Input::InputModifierCtrl;
        using NorvesLib::Core::Input::InputModifierMask;
        using NorvesLib::Core::Input::InputModifierShift;
        using NorvesLib::Core::Input::InputPhysicalSource;

        /// 道具ごとの Debug の文脈のアクションの ID
        NorvesLib::Core::Identity GetToolActionId(DebugToolInput::ETool tool)
        {
            switch (tool)
            {
            case DebugToolInput::ETool::Pause:
                return DebugToolActions::DebugPause;
            case DebugToolInput::ETool::Step:
                return DebugToolActions::DebugStep;
            case DebugToolInput::ETool::FreeCamera:
                return DebugToolActions::DebugFreeCamera;
            default:
                return NorvesLib::Core::Identity{};
            }
        }
    } // namespace

    DebugToolInput::~DebugToolInput()
    {
        Unregister();
    }

    void DebugToolInput::Register(NorvesLib::Core::Engine::Engine& engine,
                                  const NorvesLib::Core::Input::InputBindingSet* bindings)
    {
        Unregister();
        m_Bindings = bindings;
        OnInputReset();
        engine.GetInputRouter().RegisterController(this, kInputPriority);
        m_RegisteredEngine = &engine;
    }

    void DebugToolInput::Unregister()
    {
        if (m_RegisteredEngine == nullptr)
        {
            return;
        }
        // 登録したときのエンジンが今も生きているときだけ外す（終了の後に呼ばれても壊れた参照を触らない）
        if (m_RegisteredEngine == NorvesLib::Core::Engine::GEngine)
        {
            m_RegisteredEngine->GetInputRouter().UnregisterController(this);
        }
        m_RegisteredEngine = nullptr;
        m_Bindings = nullptr;
    }

    bool DebugToolInput::ConsumePressed(ETool tool)
    {
        const size_t index = static_cast<size_t>(tool);
        if (index >= static_cast<size_t>(ETool::Count))
        {
            return false;
        }
        const bool bPressed = m_bPressed[index];
        m_bPressed[index] = false;
        return bPressed;
    }

    bool DebugToolInput::OnKey(const NorvesLib::Core::Input::KeyEvent& event)
    {
        if (CanReceiveInput())
        {
            // 対応表と同じ順序で更新し、修飾キー自体の押下も、その修飾を求める割り当てに使えるようにする。
            m_ArmedKeys.OnKey(event, m_RegisteredEngine->GetInputSystem().GetState());
            if (event.Action == InputAction::Pressed)
            {
                RecordPressed({EInputBindingSource::Key, static_cast<uint16_t>(event.Code)});
            }
        }
        return false;
    }

    bool DebugToolInput::OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event)
    {
        if (event.Action == InputAction::Pressed && CanReceiveInput())
        {
            RecordPressed({EInputBindingSource::MouseButton, static_cast<uint16_t>(event.Button)});
        }
        return false;
    }

    bool DebugToolInput::OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event)
    {
        if (event.Action == InputAction::Pressed && CanReceiveInput())
        {
            RecordPressed({EInputBindingSource::GamepadButton, static_cast<uint16_t>(event.Button), event.Slot});
        }
        return false;
    }

    bool DebugToolInput::CanReceiveInput() const
    {
        // 割り当ての捕捉や入力のデバッグの窓が入力を止めている間は受け取らない。
        return m_RegisteredEngine != nullptr && !m_RegisteredEngine->GetInputMapper().IsInputSuppressed();
    }

    void DebugToolInput::RecordPressed(const InputPhysicalSource& source)
    {
        const auto& state = m_RegisteredEngine->GetInputSystem().GetState();
        const InputModifierMask modifiers =
            (m_ArmedKeys.IsShiftArmed(state) ? InputModifierShift : 0) |
            (m_ArmedKeys.IsCtrlArmed(state) ? InputModifierCtrl : 0) |
            (m_ArmedKeys.IsAltArmed(state) ? InputModifierAlt : 0);
        for (size_t index = 0; index < static_cast<size_t>(ETool::Count); ++index)
        {
            if (MatchesBinding(static_cast<ETool>(index), source, modifiers))
            {
                m_bPressed[index] = true;
            }
        }
    }

    void DebugToolInput::OnInputReset()
    {
        m_ArmedKeys.Reset();
        for (bool& bPressed : m_bPressed)
        {
            bPressed = false;
        }
    }

    bool DebugToolInput::MatchesBinding(ETool tool, const InputPhysicalSource& source, InputModifierMask modifiers) const
    {
        if (m_Bindings == nullptr)
        {
            return false;
        }
        const NorvesLib::Core::Input::InputActionDefinition* action =
            m_Bindings->FindAction(Game::InputActions::DebugContext, GetToolActionId(tool));
        if (action == nullptr)
        {
            return false;
        }
        for (const NorvesLib::Core::Input::InputBinding& binding : action->Bindings)
        {
            // キーとボタンの押下値は 1。対応表と同じく倍率と反転を適用してからしきい値を判定する。
            const float value = binding.Invert ? -binding.Scale : binding.Scale;
            if (binding.Source.Kind == source.Kind && binding.Source.Code == source.Code &&
                binding.Source.Slot == source.Slot && (modifiers & binding.RequiredModifiers) == binding.RequiredModifiers &&
                value > 0 && value >= binding.ButtonThreshold)
            {
                return true;
            }
        }
        return false;
    }
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT
