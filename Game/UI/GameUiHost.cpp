// UI のモーダル状態を入力に反映し、画面からの要求の変化を記録する。
#include "GameUiHost.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Input/InputMapper.h"
#include "Core/Public/Input/InputSystem.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Input/GameInputActions.h"

namespace Game::UI
{
    void GameUiHost::Attach(NorvesLib::Core::Engine::Engine& engine)
    {
        if (m_InputMapper == &engine.GetInputMapper())
        {
            return;
        }

        Detach();
        m_InputMapper = &engine.GetInputMapper();
        m_InputSystem = &engine.GetInputSystem();
        ApplyModalInput(m_bModal);
    }

    void GameUiHost::Detach()
    {
        ApplyModalInput(false);
        m_InputMapper = nullptr;
        m_InputSystem = nullptr;
    }

    void GameUiHost::ApplyModalInput(bool bModal)
    {
        if (!m_InputMapper)
        {
            return;
        }

        if (bModal)
        {
            // ほかのメニューが既に積んでいた場合も、押し続けているキーは離す。
            m_bPushedMenuContext = m_InputMapper->PushContext(Game::InputActions::MenuContext);
            m_InputSystem->ReleaseAll();
        }
        else if (m_bPushedMenuContext)
        {
            (void)m_InputMapper->RemoveContext(Game::InputActions::MenuContext);
            m_bPushedMenuContext = false;
        }
    }

    void GameUiHost::OnInputContextChanged(bool bModal)
    {
        if (m_bModal != bModal)
        {
            m_bModal = bModal;
            ApplyModalInput(bModal);
            LogState();
        }
    }

    void GameUiHost::OnSimulationPauseChanged(bool bPaused)
    {
        // ワールドのポーズ理由 Menu は UiScreenStack が管理する。
        if (m_bPaused != bPaused)
        {
            m_bPaused = bPaused;
            LogState();
        }
    }

    void GameUiHost::OnCursorRequestChanged(bool bVisible)
    {
        if (m_bCursorVisible != bVisible)
        {
            m_bCursorVisible = bVisible;
            LogState();
        }
    }

    void GameUiHost::LogState() const
    {
        LOG_INFO("UI_HOST modal=%d pause=%d cursor=%d", m_bModal, m_bPaused, m_bCursorVisible);
    }
} // namespace Game::UI
