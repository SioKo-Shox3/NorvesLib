// Game の UI が要求する入力文脈、ポーズ、カーソル表示を管理する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/UI/IUiHost.h"
#include "InteractionPromptHud.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Input/ActiveDeviceKind.h"
#endif

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::Input
{
    class InputMapper;
    class InputSystem;
} // namespace NorvesLib::Core::Input

namespace NorvesLib::Core::UI
{
    class UiSystem;
} // namespace NorvesLib::Core::UI

namespace Game::Input
{
    class GameInputSettings;
} // namespace Game::Input

namespace Game::UI
{
    /// Game の UI のホスト。GameApplicationHandler が値で持ち、UiScreenStack::SetHost で渡す。GameThread 専用。
    class GameUiHost final : public NorvesLib::Core::UI::IUiHost
    {
    public:
        GameUiHost() = default;
        GameUiHost(const GameUiHost&) = delete;
        GameUiHost& operator=(const GameUiHost&) = delete;

        /// エンジンの入力とゲームの割当を UI に結び付ける。
        void Attach(NorvesLib::Core::Engine::Engine& engine, Game::Input::GameInputSettings& inputSettings);
        /// 自分が積んだ Menu の文脈があれば外し、借用を外す。何度呼んでもよい。
        void Detach();
#if NORVES_BUILD_DEVELOPMENT
        /// UI のグリフに使う装置を固定する。Attach の前にも指定できる。
        void SetForcedInputDevice(NorvesLib::Core::Input::EInputDeviceKind kind);
#endif

        bool IsModalOpen() const { return m_bModal; }
        bool IsSimulationPauseRequested() const { return m_bPaused; }
        bool IsCursorRequested() const { return m_bCursorVisible; }

        void OnInputContextChanged(bool bModal) override;
        void OnSimulationPauseChanged(bool bPaused) override;
        void OnCursorRequestChanged(bool bVisible) override;
        void OnDrawHud(NorvesLib::Core::UI::UiSystem& ui) override;

    private:
        void ApplyModalInput(bool bModal);
        void LogState() const;

        InteractionPromptHud m_InteractionPromptHud;
        NorvesLib::Core::Input::InputMapper* m_InputMapper = nullptr;
        NorvesLib::Core::Input::InputSystem* m_InputSystem = nullptr;
        NorvesLib::Core::UI::UiSystem* m_UiSystem = nullptr;
        Game::Input::GameInputSettings* m_InputSettings = nullptr;
#if NORVES_BUILD_DEVELOPMENT
        NorvesLib::Core::Input::EInputDeviceKind m_ForcedDevice = NorvesLib::Core::Input::EInputDeviceKind::KeyboardMouse;
        bool m_bForceInputDevice = false;
#endif
        bool m_bPushedMenuContext = false;
        bool m_bModal = false;
        bool m_bPaused = false;
        bool m_bCursorVisible = false;
    };
} // namespace Game::UI
