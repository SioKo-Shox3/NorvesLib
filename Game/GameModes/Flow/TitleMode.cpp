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

    namespace
    {
        FlowMenuServices TitleMenuServices(FlowMenuServices services)
        {
            services.SaveLoad.bManualSaveAllowed = false;
            return services;
        }
    } // namespace

    TitleMode::TitleMode(Game::Session::GameSession& session, Game::Pause::PauseMenu* devPauseMenu,
                         const FlowMenuServices& services)
        : m_Session(session)
        , m_pDevPauseMenu(devPauseMenu)
        , m_Menus(session, TitleMenuServices(services))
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

        auto& stack = ctx.EngineRef.GetUiSystem().GetScreenStack();
        if (m_Menus.IsOpen())
        {
            m_Screen.ConsumeChoice();
            m_Menus.Tick(stack);
            m_Screen.SetCoveredByMenu(m_Menus.IsOpen());
            if (m_Menus.ConsumeLoaded())
            {
                LOG_INFO("GAME_FLOW action=load");
                m_bLeaving = true;
                ctx.ControllerRef.RequestChange(InGame);
            }
            return;
        }

        using EChoice = UI::TitleScreen::EChoice;
        using EScreen = FlowMenuScreens::EScreen;
        const auto openMenu = [&](EScreen screen)
        {
            m_Menus.Open(stack, screen);
            m_Screen.SetCoveredByMenu(m_Menus.IsOpen());
        };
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

        case EChoice::Load:
            LOG_INFO("GAME_FLOW action=open_load");
            openMenu(EScreen::Load);
            return;

        case EChoice::Settings:
            LOG_INFO("GAME_FLOW action=open_settings");
            openMenu(EScreen::Settings);
            return;

        case EChoice::Credits:
            LOG_INFO("GAME_FLOW action=open_credits");
            openMenu(EScreen::Credits);
            return;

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
        auto& stack = ctx.EngineRef.GetUiSystem().GetScreenStack();
        m_Menus.CloseNow(stack);
        stack.RemoveNow(m_Screen);
    }
} // namespace Game::GameModes
