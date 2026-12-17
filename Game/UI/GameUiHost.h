// Game の UI が要求する入力文脈、ポーズ、カーソル表示を管理する。
#pragma once

#include "Core/Public/UI/IUiHost.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::Input
{
    class InputMapper;
    class InputSystem;
} // namespace NorvesLib::Core::Input

namespace Game::UI
{
    /// Game の UI のホスト。GameApplicationHandler が値で持ち、UiScreenStack::SetHost で渡す。GameThread 専用。
    class GameUiHost final : public NorvesLib::Core::UI::IUiHost
    {
    public:
        GameUiHost() = default;
        GameUiHost(const GameUiHost&) = delete;
        GameUiHost& operator=(const GameUiHost&) = delete;

        /// エンジンの入力の部品を借りる（InputMapper・InputSystem）。
        void Attach(NorvesLib::Core::Engine::Engine& engine);
        /// 自分が積んだ Menu の文脈があれば外し、借用を外す。何度呼んでもよい。
        void Detach();

        bool IsModalOpen() const { return m_bModal; }
        bool IsSimulationPauseRequested() const { return m_bPaused; }
        bool IsCursorRequested() const { return m_bCursorVisible; }

        void OnInputContextChanged(bool bModal) override;
        void OnSimulationPauseChanged(bool bPaused) override;
        void OnCursorRequestChanged(bool bVisible) override;

    private:
        void ApplyModalInput(bool bModal);
        void LogState() const;

        NorvesLib::Core::Input::InputMapper* m_InputMapper = nullptr;
        NorvesLib::Core::Input::InputSystem* m_InputSystem = nullptr;
        bool m_bPushedMenuContext = false;
        bool m_bModal = false;
        bool m_bPaused = false;
        bool m_bCursorVisible = false;
    };
} // namespace Game::UI
