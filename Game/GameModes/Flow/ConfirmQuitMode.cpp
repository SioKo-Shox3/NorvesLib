// 確認画面の回答に応じてゲームの終了、タイトルへの復帰、または取り消しを要求する。
#include "GameModes/Flow/ConfirmQuitMode.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Logging/LogMacros.h"
#include "GameModes/GameModeIds.h"

namespace Game::GameModes
{
    using namespace NorvesLib::Core::GameMode;
    using Session::EGameFlowConfirm;
    using Session::EGameFlowStage;

    ConfirmQuitMode::ConfirmQuitMode(Session::GameSession& session)
        : m_Session(session)
    {
    }

    GameModeEnterResult ConfirmQuitMode::Enter(GameModeContext& ctx)
    {
        m_PreviousStage = m_Session.GetStage();
        m_Confirm = m_Session.GetPendingConfirm();
        m_Session.SetConfirmPushPending(false);
        m_Session.SetStage(EGameFlowStage::ConfirmQuit);
        m_bTransitionRequested = false;

        using EBody = UI::ConfirmQuitScreen::EBody;
        m_Screen.SetBody(m_Confirm == EGameFlowConfirm::QuitGame ? EBody::QuitGame : EBody::ReturnToTitle);
        ctx.EngineRef.GetUiSystem().GetScreenStack().RequestPush(m_Screen);
        return GameModeEnterResult::Succeeded;
    }

    void ConfirmQuitMode::Tick(GameModeContext& ctx, float)
    {
        if (m_bTransitionRequested)
        {
            return;
        }

        using EChoice = UI::ConfirmQuitScreen::EChoice;
        switch (m_Screen.ConsumeChoice())
        {
        case EChoice::None:
            return;
        case EChoice::Yes:
            m_bTransitionRequested = true;
            if (m_Confirm == EGameFlowConfirm::QuitGame)
            {
                LOG_INFO("GAME_FLOW action=quit_confirmed");
                ctx.EngineRef.RequestExit(0);
            }
            else
            {
                LOG_INFO("GAME_FLOW action=to_title_confirmed");
                ctx.ControllerRef.RequestReset(Title);
            }
            return;
        case EChoice::No:
            LOG_INFO("GAME_FLOW action=confirm_cancelled");
            m_bTransitionRequested = true;
            ctx.ControllerRef.RequestPop();
            return;
        }
    }

    void ConfirmQuitMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        ctx.EngineRef.GetUiSystem().GetScreenStack().RemoveNow(m_Screen);
        if (reason == GameModeExitReason::Pop)
        {
            m_Session.SetStage(m_PreviousStage);
        }
    }
} // namespace Game::GameModes
