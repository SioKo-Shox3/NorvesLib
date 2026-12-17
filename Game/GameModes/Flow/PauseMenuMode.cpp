// ポーズ画面の選択に応じて遷移を要求し、再開時に元の段階へ戻す。
#include "GameModes/Flow/PauseMenuMode.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Logging/LogMacros.h"
#include "GameModes/GameModeIds.h"

namespace Game::GameModes
{
    using namespace NorvesLib::Core::GameMode;
    using Session::EGameFlowConfirm;
    using Session::EGameFlowStage;

    PauseMenuMode::PauseMenuMode(Session::GameSession& session, bool bShowLauncherItem)
        : m_Session(session)
        , m_bShowLauncherItem(bShowLauncherItem)
    {
    }

    GameModeEnterResult PauseMenuMode::Enter(GameModeContext& ctx)
    {
        m_PreviousStage = m_Session.GetStage();
        m_Session.SetStage(EGameFlowStage::PauseMenu);
        m_Transition = ETransition::None;
        m_Screen.SetShowLauncherItem(m_bShowLauncherItem);
        ctx.EngineRef.GetUiSystem().GetScreenStack().RequestPush(m_Screen);
        return GameModeEnterResult::Succeeded;
    }

    void PauseMenuMode::Tick(GameModeContext& ctx, float)
    {
        // 窓を閉じる操作で確認画面が要求済みの場合も、選択を受け付けない。
        if (m_Transition != ETransition::None || m_Session.IsConfirmPushPending())
        {
            return;
        }

        using EChoice = UI::PauseScreen::EChoice;
        switch (m_Screen.ConsumeChoice())
        {
        case EChoice::None:
            return;
        case EChoice::Resume:
            LOG_INFO("GAME_FLOW action=resume");
            m_Transition = ETransition::Leaving;
            ctx.ControllerRef.RequestPop();
            return;
        case EChoice::ReturnToTitle:
            LOG_INFO("GAME_FLOW action=to_title");
            m_Session.SetPendingConfirm(EGameFlowConfirm::ReturnToTitle);
            break;
        case EChoice::Quit:
            LOG_INFO("GAME_FLOW action=quit");
            m_Session.SetPendingConfirm(EGameFlowConfirm::QuitGame);
            break;
        case EChoice::ReturnToLauncher:
            LOG_INFO("GAME_FLOW action=to_launcher");
            m_Transition = ETransition::Leaving;
            m_Session.SetStage(EGameFlowStage::None);
            ctx.ControllerRef.RequestReset(Launcher);
            return;
        }

        m_Transition = ETransition::WaitingForConfirm;
        m_Session.SetConfirmPushPending(true);
        ctx.ControllerRef.RequestPush(ConfirmQuit);
    }

    void PauseMenuMode::Suspend(GameModeContext&)
    {
        // ポーズ画面は残し、上に重なる確認画面が入力を受け取る。
    }

    void PauseMenuMode::Resume(GameModeContext&)
    {
        if (m_Transition == ETransition::Leaving)
        {
            return;
        }

        m_Session.SetStage(EGameFlowStage::PauseMenu);
        m_Session.SetConfirmPushPending(false);
        m_Transition = ETransition::None;
        // 確認画面が開く直前に届いた選択を復帰後に持ち越さない。
        m_Screen.ConsumeChoice();
    }

    void PauseMenuMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        ctx.EngineRef.GetUiSystem().GetScreenStack().RemoveNow(m_Screen);
        if (reason == GameModeExitReason::Pop)
        {
            m_Session.SetStage(m_PreviousStage);
        }
    }
} // namespace Game::GameModes
