// UI のモーダル状態を入力に反映し、画面からの要求の変化を記録する。
#include "GameUiHost.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Input/InputMapper.h"
#include "Core/Public/Input/InputSystem.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Module/ModuleRegistry.h"
#include "Core/Public/UI/UiSystem.h"
#include "Gameplay/IGameplayModule.h"
#include "Gameplay/World/InteractionService.h"
#include "Input/GameInputActions.h"
#include "Input/GameInputSettings.h"

namespace Game::UI
{
    void GameUiHost::Attach(NorvesLib::Core::Engine::Engine& engine, Game::Input::GameInputSettings& inputSettings)
    {
        if (m_InputMapper == &engine.GetInputMapper())
        {
            return;
        }

        Detach();
        m_InputMapper = &engine.GetInputMapper();
        m_InputSystem = &engine.GetInputSystem();
        ApplyModalInput(m_bModal);

        auto& ui = engine.GetUiSystem();
        ui.AttachInputGlyphs(*m_InputSystem, *m_InputMapper, &inputSettings.GetConfiguration().Current);
        inputSettings.SetGlyphResolver(&ui.GetInputGlyphResolver());
#if NORVES_BUILD_DEVELOPMENT
        if (m_bForceInputDevice)
        {
            ui.SetForcedInputDevice(m_ForcedDevice);
        }
#endif
        m_UiSystem = &ui;
        m_InputSettings = &inputSettings;

        if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(
                NorvesLib::Core::Module::GetModuleRegistry()))
        {
            m_InteractionPromptHud.Attach(gameplay->GetInteractionService(), engine.GetStringTable());
        }
    }

    void GameUiHost::Detach()
    {
        m_InteractionPromptHud.Detach();
        if (m_InputSettings)
        {
            m_InputSettings->SetGlyphResolver(nullptr);
        }
        if (m_UiSystem)
        {
            m_UiSystem->DetachInputGlyphs();
#if NORVES_BUILD_DEVELOPMENT
            m_UiSystem->ClearForcedInputDevice();
#endif
        }
        m_InputSettings = nullptr;
        m_UiSystem = nullptr;

        ApplyModalInput(false);
        m_InputMapper = nullptr;
        m_InputSystem = nullptr;
    }

#if NORVES_BUILD_DEVELOPMENT
    void GameUiHost::SetForcedInputDevice(NorvesLib::Core::Input::EInputDeviceKind kind)
    {
        m_ForcedDevice = kind;
        m_bForceInputDevice = true;
        if (m_UiSystem)
        {
            m_UiSystem->SetForcedInputDevice(kind);
        }
    }
#endif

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

    void GameUiHost::OnDrawHud(NorvesLib::Core::UI::UiSystem& ui)
    {
        m_InteractionPromptHud.Draw(ui);
    }

    void GameUiHost::LogState() const
    {
        LOG_INFO("UI_HOST modal=%d pause=%d cursor=%d", m_bModal, m_bPaused, m_bCursorVisible);
    }
} // namespace Game::UI
