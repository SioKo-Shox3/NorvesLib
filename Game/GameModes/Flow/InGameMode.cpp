// シーンに InGame の実行環境をそのまま渡し、プレイ中の入力と遷移を扱う。
#include "GameModes/Flow/InGameMode.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Input/InputMapper.h"
#include "Core/Public/Input/InputRouter.h"
#include "Core/Public/Logging/LogMacros.h"
#include "GameModes/GameModeIds.h"
#include "Input/GameInputActions.h"
#include "Pause/PauseMenu.h"
#include "Session/GameSession.h"

#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core::GameMode;
    using NorvesLib::Core::Input::InputRouter;

    InGameMode::InGameMode(Game::Session::GameSession& session,
                           const GameModeRegistry& registry,
                           GameModeId sceneMode,
                           GameModeParams sceneParams,
                           Game::Pause::PauseMenu* devPauseMenu)
        : m_Session(session),
          m_Registry(registry),
          m_SceneMode(sceneMode),
          m_SceneParams(std::move(sceneParams)),
          m_pDevPauseMenu(devPauseMenu)
    {
    }

    GameModeEnterResult InGameMode::Enter(GameModeContext& ctx)
    {
        // シーンが Enter で積む入力の文脈を Gameplay より優先する。
        m_bPushedGameplayContext = ctx.EngineRef.GetInputMapper().PushContext(Game::InputActions::GameplayContext);
        m_Scene = m_Registry.Create(m_SceneMode, m_SceneParams);
        if (NorvesLib::Core::Container::IsNull(m_Scene))
        {
            LOG_ERROR("InGame のシーンを生成できませんでした。");
            ReleaseGameplayContext(ctx);
            return GameModeEnterResult::Failed;
        }

        if (m_Scene->Enter(ctx) == GameModeEnterResult::Failed)
        {
            m_Scene.reset();
            ReleaseGameplayContext(ctx);
            return GameModeEnterResult::Failed;
        }

        // シーンが Enter で有効にした開発用メニューもここで無効にする。
        if (m_pDevPauseMenu)
        {
            m_pDevPauseMenu->SetEnabled(false);
        }
        m_Transition = ETransition::None;
        RegisterPauseInput(ctx);
        m_Session.SetStage(Game::Session::EGameFlowStage::InGame);
        m_Session.ArmEndingTrigger(NorvesLib::Core::GEngine.GetGameStateStore());
        return GameModeEnterResult::Succeeded;
    }

    void InGameMode::Tick(GameModeContext& ctx, float deltaTime)
    {
        m_Scene->Tick(ctx, deltaTime);
        if (m_Transition != ETransition::None)
        {
            return;
        }

        m_Session.PollEndingTrigger(NorvesLib::Core::GEngine.GetGameStateStore());

        // 終了確認を開く途中のポーズ要求は消費して捨てる。
        if (m_PauseInput.ConsumeRequest() && !m_Session.IsConfirmPushPending())
        {
            m_Transition = ETransition::Pause;
            LOG_INFO("GAME_FLOW action=pause");
            ctx.ControllerRef.RequestPush(PauseMenu);
            // 同時に届いたエンディングの要求は再開後の Tick で受け取る。
            return;
        }

        if (m_Session.ConsumeEndingRequest())
        {
            m_Transition = ETransition::Ending;
            LOG_INFO("GAME_FLOW action=ending");
            ctx.ControllerRef.RequestChange(Ending);
        }
    }

    void InGameMode::Suspend(GameModeContext& ctx)
    {
        UnregisterPauseInput(ctx);
        m_Scene->Suspend(ctx);
    }

    void InGameMode::Resume(GameModeContext& ctx)
    {
        m_Scene->Resume(ctx);
        if (m_Transition == ETransition::Pause)
        {
            m_Transition = ETransition::None;
        }
        RegisterPauseInput(ctx);
        m_Session.SetStage(Game::Session::EGameFlowStage::InGame);
    }

    void InGameMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        UnregisterPauseInput(ctx);
        m_Scene->Leave(ctx, reason);
        m_Scene.reset();
        ReleaseGameplayContext(ctx);
    }

    void InGameMode::ReleaseGameplayContext(GameModeContext& ctx)
    {
        if (m_bPushedGameplayContext)
        {
            (void)ctx.EngineRef.GetInputMapper().RemoveContext(Game::InputActions::GameplayContext);
            m_bPushedGameplayContext = false;
        }
    }

    void InGameMode::RegisterPauseInput(GameModeContext& ctx)
    {
        m_PauseInput.Reset();
        ctx.EngineRef.GetInputRouter().RegisterController(&m_PauseInput, InputRouter::PriorityGame + 200);
        m_bPauseInputRegistered = true;
    }

    void InGameMode::UnregisterPauseInput(GameModeContext& ctx)
    {
        if (m_bPauseInputRegistered)
        {
            ctx.EngineRef.GetInputRouter().UnregisterController(&m_PauseInput);
            m_bPauseInputRegistered = false;
        }
    }
} // namespace Game::GameModes
