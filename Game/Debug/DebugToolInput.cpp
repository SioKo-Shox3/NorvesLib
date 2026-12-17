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
        using NorvesLib::Core::Container::Span;

        using NorvesLib::Core::Input::EInputBindingSource;
        using NorvesLib::Core::Input::EGamepadSampleMode;
        using NorvesLib::Core::Input::InputActionDefinition;
        using NorvesLib::Core::Input::InputBinding;
        using NorvesLib::Core::Input::InputState;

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
            case DebugToolInput::ETool::ReloadShaders:
                return DebugToolActions::ReloadShaders;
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
        for (size_t index = 0; index < static_cast<size_t>(ETool::Count); ++index)
        {
            ToolState& tool = m_Tools[index];
            const auto* action = FindAction(static_cast<ETool>(index));
            tool.bConfigured = action != nullptr && tool.Runtime.Configure(action->Settings);
        }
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
        ResetInputState();
        m_RegisteredEngine = nullptr;
        m_Bindings = nullptr;
    }

    bool DebugToolInput::ConsumePressed(ETool tool)
    {
        const size_t index = static_cast<size_t>(tool);
        if (m_RegisteredEngine == nullptr || index >= static_cast<size_t>(ETool::Count))
        {
            return false;
        }
        const bool bPressed = m_Tools[index].bPressed;
        m_Tools[index].bPressed = false;
        return bPressed;
    }

    void DebugToolInput::Update()
    {
        if (!CanReceiveInput())
        {
            ResetInputState();
            return;
        }
        const auto& raw = m_RegisteredEngine->GetInputSystem().GetState();
        m_Armed.Reconcile(raw);
        SyncButtons(raw, false);
    }

    bool DebugToolInput::OnKey(const NorvesLib::Core::Input::KeyEvent& event)
    {
        if (CanReceiveInput())
        {
            const auto& raw = m_RegisteredEngine->GetInputSystem().GetState();
            m_Armed.OnKey(event, raw);
            SyncButtons(raw, true);
        }
        return false;
    }

    bool DebugToolInput::OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event)
    {
        if (CanReceiveInput())
        {
            const auto& raw = m_RegisteredEngine->GetInputSystem().GetState();
            m_Armed.OnMouseButton(event, raw);
            SyncButtons(raw, true);
        }
        return false;
    }

    bool DebugToolInput::OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event)
    {
        if (CanReceiveInput())
        {
            const auto& raw = m_RegisteredEngine->GetInputSystem().GetState();
            m_Armed.OnGamepadButton(event, raw);
            SyncButtons(raw, true);
        }
        return false;
    }

    bool DebugToolInput::OnGamepadSample(const NorvesLib::Core::Input::GamepadSampleEvent& event)
    {
        if (event.Mode == EGamepadSampleMode::Live && CanReceiveInput())
        {
            SyncButtons(m_RegisteredEngine->GetInputSystem().GetState(), true);
        }
        return false;
    }

    bool DebugToolInput::OnMouseRawMove(const NorvesLib::Core::Input::MouseRawMoveEvent& event)
    {
        AccumulateRelative(EInputBindingSource::MouseDelta, event.DeltaX, event.DeltaY);
        return false;
    }

    bool DebugToolInput::OnMouseScroll(const NorvesLib::Core::Input::MouseScrollEvent& event)
    {
        AccumulateRelative(EInputBindingSource::MouseWheel, event.Delta, event.HorizontalDelta);
        return false;
    }

    void DebugToolInput::OnGamepadConnection(const NorvesLib::Core::Input::GamepadConnectionEvent& event)
    {
        if (m_RegisteredEngine == nullptr || event.Connected)
        {
            return;
        }
        m_Armed.ResetGamepad(event.Slot);
        if (CanReceiveInput())
        {
            SyncButtons(m_RegisteredEngine->GetInputSystem().GetState(), true);
        }
    }

    DebugToolInput::ScopedPreserveStateOnReset::ScopedPreserveStateOnReset(DebugToolInput* input)
        : m_Input(input)
    {
        if (m_Input != nullptr)
        {
            ++m_Input->m_PreserveStateOnResetDepth;
        }
    }

    DebugToolInput::ScopedPreserveStateOnReset::~ScopedPreserveStateOnReset()
    {
        if (m_Input != nullptr)
        {
            --m_Input->m_PreserveStateOnResetDepth;
        }
    }

    void DebugToolInput::OnInputReset()
    {
        if (m_PreserveStateOnResetDepth == 0)
        {
            ResetInputState();
        }
    }

    void DebugToolInput::ResetInputState()
    {
        if (m_RegisteredEngine == nullptr)
        {
            return;
        }
        m_Armed.Reset();
        for (ToolState& tool : m_Tools)
        {
            tool.Runtime.Cancel();
            tool.bPressed = false;
        }
    }

    void DebugToolInput::OnInputFocusChanged(bool)
    {
        ResetInputState();
    }

    bool DebugToolInput::CanReceiveInput() const
    {
        if (m_RegisteredEngine == nullptr)
        {
            return false;
        }
        const auto& mapper = m_RegisteredEngine->GetInputMapper();
        return mapper.IsFocused() && !mapper.IsInputSuppressed();
    }

    const InputActionDefinition* DebugToolInput::FindAction(ETool tool) const
    {
        return m_Bindings != nullptr
            ? m_Bindings->FindAction(Game::InputActions::DebugContext, GetToolActionId(tool))
            : nullptr;
    }

    void DebugToolInput::ToolState::FinishEvaluation(bool bRecordPressed)
    {
        if (bRecordPressed && Runtime.GetButton().Pressed)
        {
            bPressed = true;
        }
        (void)Runtime.BeginFrame(Runtime.GetTime());
    }

    void DebugToolInput::SyncButtons(const InputState& raw, bool bRecordPressed)
    {
        for (size_t index = 0; index < static_cast<size_t>(ETool::Count); ++index)
        {
            ToolState& tool = m_Tools[index];
            if (!tool.bConfigured)
            {
                continue;
            }
            const auto* action = FindAction(static_cast<ETool>(index));
            if (action == nullptr ||
                !tool.Runtime.SyncButtons({action->Bindings.data(), action->Bindings.size()}, raw, m_Armed))
            {
                tool.Runtime.Cancel();
            }
            tool.FinishEvaluation(bRecordPressed);
        }
    }

    void DebugToolInput::AccumulateRelative(EInputBindingSource kind, float x, float y)
    {
        if (!CanReceiveInput())
        {
            return;
        }
        const auto& raw = m_RegisteredEngine->GetInputSystem().GetState();
        for (size_t index = 0; index < static_cast<size_t>(ETool::Count); ++index)
        {
            ToolState& tool = m_Tools[index];
            if (!tool.bConfigured)
            {
                continue;
            }
            const auto* action = FindAction(static_cast<ETool>(index));
            const auto bindings = action != nullptr
                ? Span<const InputBinding>{action->Bindings.data(), action->Bindings.size()}
                : Span<const InputBinding>{};
            if (action == nullptr ||
                !tool.Runtime.AccumulateRelative(kind, 0, x, bindings, raw, m_Armed) ||
                !tool.Runtime.AccumulateRelative(kind, 1, y, bindings, raw, m_Armed))
            {
                tool.Runtime.Cancel();
            }
            tool.FinishEvaluation(true);
        }
    }
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT
