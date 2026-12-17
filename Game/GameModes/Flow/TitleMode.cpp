// タイトル画面の選択に応じてプレイを始めるか、アプリを終了する。
#include "TitleMode.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Logging/LogMacros.h"
#include "GameModes/GameModeIds.h"
#include "Pause/PauseMenu.h"
#include "Session/GameSession.h"

namespace Game::GameModes
{
    using namespace NorvesLib::Core::GameMode;

    TitleMode::TitleMode(Game::Session::GameSession& session, Game::Pause::PauseMenu* devPauseMenu)
        : m_Session(session)
        , m_pDevPauseMenu(devPauseMenu)
    {
    }

    GameModeEnterResult TitleMode::Enter(GameModeContext& ctx)
    {
        if (m_pDevPauseMenu != nullptr)
        {
            m_pDevPauseMenu->SetEnabled(false);
        }
        m_bLeaving = false;
        m_Session.SetStage(Session::EGameFlowStage::Title);
        m_Session.SetConfirmPushPending(false);
        m_Screen.SetContinueEnabled(m_Session.RefreshContinueAvailability(
            NorvesLib::Core::GEngine.GetSaveService(), NorvesLib::Core::GEngine.GetGameStateStore()));

        ctx.EngineRef.GetUiSystem().GetScreenStack().RequestPush(m_Screen);
        return GameModeEnterResult::Succeeded;
    }

    void TitleMode::Tick(GameModeContext& ctx, float)
    {
        if (m_bLeaving)
        {
            return;
        }

        using EChoice = UI::TitleScreen::EChoice;
        switch (m_Screen.ConsumeChoice())
        {
        case EChoice::None:
            return;

        case EChoice::NewGame:
            LOG_INFO("GAME_FLOW action=new_game");
            m_Session.BeginNewGame();
            break;

        case EChoice::Continue:
            LOG_INFO("GAME_FLOW action=continue");
            if (!m_Session.BeginContinue(NorvesLib::Core::GEngine.GetSaveService()))
            {
                m_Screen.SetContinueEnabled(false);
                return;
            }
            break;

        case EChoice::Quit:
            LOG_INFO("GAME_FLOW action=quit");
            m_bLeaving = true;
            ctx.EngineRef.RequestExit(0);
            return;
        }

        m_bLeaving = true;
        ctx.ControllerRef.RequestChange(InGame);
    }

    void TitleMode::Leave(GameModeContext& ctx, GameModeExitReason)
    {
        ctx.EngineRef.GetUiSystem().GetScreenStack().RemoveNow(m_Screen);
    }
} // namespace Game::GameModes
