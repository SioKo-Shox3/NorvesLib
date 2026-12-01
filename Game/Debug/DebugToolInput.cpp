#include "Debug/DebugToolInput.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Input/InputBindingSet.h"
#include "Core/Public/Input/InputMapper.h"
#include "Debug/DebugToolActions.h"
#include "Input/GameInputActions.h"

namespace Game::Debug
{
    namespace
    {
        using NorvesLib::Core::Input::EInputBindingSource;
        using NorvesLib::Core::Input::InputAction;
        using NorvesLib::Core::Input::KeyCode;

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
        for (bool& bPressed : m_bPressed)
        {
            bPressed = false;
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
        // 押した瞬間だけ覚える（押し続けの連打は数えない）。消費しないので、下の受け手にもそのまま届く
        if (event.Action != InputAction::Pressed || m_RegisteredEngine == nullptr)
        {
            return false;
        }
        // 割り当ての捕捉・入力のデバッグの窓が入力を止めている間は、対応表と同じく受け取らない
        if (m_RegisteredEngine->GetInputMapper().IsInputSuppressed())
        {
            return false;
        }
        for (size_t index = 0; index < static_cast<size_t>(ETool::Count); ++index)
        {
            if (IsBoundKey(static_cast<ETool>(index), event.Code))
            {
                m_bPressed[index] = true;
            }
        }
        return false;
    }

    void DebugToolInput::OnInputReset()
    {
        for (bool& bPressed : m_bPressed)
        {
            bPressed = false;
        }
    }

    bool DebugToolInput::IsBoundKey(ETool tool, KeyCode code) const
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
            // 修飾キーを求める割り当ては、対応表の判定に任せる（ここでは素のキーだけを見る）
            if (binding.Source.Kind == EInputBindingSource::Key && binding.RequiredModifiers == 0 &&
                binding.Source.Code == static_cast<uint16_t>(code))
            {
                return true;
            }
        }
        return false;
    }
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT
