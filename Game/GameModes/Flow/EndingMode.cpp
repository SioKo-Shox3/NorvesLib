// エンディングへの到達を記録し、選択に応じてタイトルから始め直す。
#include "EndingMode.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Logging/LogMacros.h"
#include "GameModes/GameModeIds.h"
#include "Pause/PauseMenu.h"
#include "Session/GameSession.h"

namespace Game::GameModes
{
    using namespace NorvesLib::Core::GameMode;

    EndingMode::EndingMode(Game::Session::GameSession& session, Game::Pause::PauseMenu* devPauseMenu)
        : m_Session(session)
        , m_pDevPauseMenu(devPauseMenu)
    {
    }

    GameModeEnterResult EndingMode::Enter(GameModeContext& ctx)
    {
        if (m_pDevPauseMenu != nullptr)
        {
            m_pDevPauseMenu->SetEnabled(false);
        }
        m_bLeaving = false;
        m_Session.SetStage(Session::EGameFlowStage::Ending);
        m_Session.MarkEndingReached();

        ctx.EngineRef.GetUiSystem().GetScreenStack().RequestPush(m_Screen);
        return GameModeEnterResult::Succeeded;
    }

    void EndingMode::Tick(GameModeContext& ctx, float)
    {
        if (m_bLeaving || m_Screen.ConsumeChoice() != UI::EndingScreen::EChoice::ToTitle)
        {
            return;
        }

        LOG_INFO("GAME_FLOW action=ending_to_title");
        m_bLeaving = true;
        ctx.ControllerRef.RequestReset(Title);
    }

    void EndingMode::Leave(GameModeContext& ctx, GameModeExitReason)
    {
        ctx.EngineRef.GetUiSystem().GetScreenStack().RemoveNow(m_Screen);
    }
} // namespace Game::GameModes
