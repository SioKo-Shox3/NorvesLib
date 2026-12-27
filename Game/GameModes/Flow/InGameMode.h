// プレイ中のシーンを保持し、ポーズとエンディングへの遷移を管理する。
#pragma once

#include "GameModes/Flow/FlowPauseInput.h"
#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/GameMode/GameModeRegistry.h"

namespace Game::Pause
{
    class PauseMenu;
} // namespace Game::Pause

namespace Game::Session
{
    class GameSession;
} // namespace Game::Session

namespace Game::GameModes
{
    class InGameMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        InGameMode(Game::Session::GameSession& session,
                   const NorvesLib::Core::GameMode::GameModeRegistry& registry,
                   NorvesLib::Core::GameMode::GameModeId sceneMode,
                   NorvesLib::Core::GameMode::GameModeParams sceneParams,
                   Game::Pause::PauseMenu* devPauseMenu);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override
        {
            return "InGame";
        }

    private:
        enum class ETransition
        {
            None,
            Pause,
            Ending
        };

        void ReleaseGameplayContext(NorvesLib::Core::GameMode::GameModeContext& ctx);
        void RegisterPauseInput(NorvesLib::Core::GameMode::GameModeContext& ctx);
        void UnregisterPauseInput(NorvesLib::Core::GameMode::GameModeContext& ctx);

        Game::Session::GameSession& m_Session;
        const NorvesLib::Core::GameMode::GameModeRegistry& m_Registry;
        NorvesLib::Core::GameMode::GameModeId m_SceneMode;
        NorvesLib::Core::GameMode::GameModeParams m_SceneParams;
        Game::Pause::PauseMenu* m_pDevPauseMenu;
        NorvesLib::Core::Container::TUniquePtr<NorvesLib::Core::GameMode::IGameMode> m_Scene;
        FlowPauseInput m_PauseInput;
        bool m_bPushedGameplayContext = false;
        bool m_bPauseInputRegistered = false;
        ETransition m_Transition = ETransition::None;
    };
} // namespace Game::GameModes
