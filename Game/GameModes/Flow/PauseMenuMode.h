// ポーズ画面を表示し、再開や確認画面への遷移を受け付ける。
#pragma once

#include "Core/Public/GameMode/IGameMode.h"
#include "FlowMenuScreens.h"
#include "Session/GameSession.h"
#include "UI/Screens/PauseScreen.h"

namespace Game::GameModes
{
    class PauseMenuMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        /// 開発用の「ランチャーに戻る」を表示するかは登録時に指定する。
        PauseMenuMode(Session::GameSession& session, bool bShowLauncherItem, const FlowMenuServices& services);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override { return "PauseMenu"; }

    private:
        enum class ETransition
        {
            None,
            WaitingForConfirm,
            Leaving
        };

        Session::GameSession& m_Session;
        bool m_bShowLauncherItem;
        bool m_bShowSaveItem;
        UI::PauseScreen m_Screen;
        FlowMenuScreens m_Menus;
        Session::EGameFlowStage m_PreviousStage = Session::EGameFlowStage::None;
        ETransition m_Transition = ETransition::None;
    };
} // namespace Game::GameModes
