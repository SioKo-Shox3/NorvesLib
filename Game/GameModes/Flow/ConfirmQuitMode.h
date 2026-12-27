// ゲームを終了するか、タイトルへ戻るかを確認するモードを定義する。
#pragma once

#include "Core/Public/GameMode/IGameMode.h"
#include "Session/GameSession.h"
#include "UI/Screens/ConfirmQuitScreen.h"

namespace Game::GameModes
{
    class ConfirmQuitMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        explicit ConfirmQuitMode(Session::GameSession& session);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        const char* GetDebugName() const override { return "ConfirmQuit"; }

    private:
        Session::GameSession& m_Session;
        UI::ConfirmQuitScreen m_Screen;
        Session::EGameFlowStage m_PreviousStage = Session::EGameFlowStage::None;
        Session::EGameFlowConfirm m_Confirm = Session::EGameFlowConfirm::QuitGame;
        bool m_bTransitionRequested = false;
    };
} // namespace Game::GameModes
