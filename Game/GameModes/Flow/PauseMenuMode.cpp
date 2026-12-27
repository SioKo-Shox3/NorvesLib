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

    PauseMenuMode::PauseMenuMode(Session::GameSession& session, bool bShowLauncherItem,
                                 const FlowMenuServices& services)
        : m_Session(session)
        , m_bShowLauncherItem(bShowLauncherItem)
        , m_bShowSaveItem(services.SaveLoad.bManualSaveAllowed)
        , m_Menus(session, services)
    {
    }

    GameModeEnterResult PauseMenuMode::Enter(GameModeContext& ctx)
    {
        m_PreviousStage = m_Session.GetStage();
        m_Session.SetStage(EGameFlowStage::PauseMenu);
        m_Transition = ETransition::None;
        m_Screen.SetShowLauncherItem(m_bShowLauncherItem);
        m_Screen.SetShowSaveItem(m_bShowSaveItem);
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

        auto& stack = ctx.EngineRef.GetUiSystem().GetScreenStack();
        using EChoice = UI::PauseScreen::EChoice;
        auto choice = m_Screen.ConsumeChoice();
        if (m_Menus.IsOpen())
        {
            choice = EChoice::None;
            m_Menus.Tick(stack);
            m_Screen.SetCoveredByMenu(m_Menus.IsOpen());
        }
        // 終了確認から戻ったときはロード画面が既に閉じている。
        if (m_Menus.ConsumeLoaded())
        {
            LOG_INFO("GAME_FLOW action=load");
            m_Transition = ETransition::Leaving;
            ctx.ControllerRef.RequestReset(InGame);
            return;
        }

        using EScreen = FlowMenuScreens::EScreen;
        const auto openMenu = [&](EScreen screen)
        {
            m_Menus.Open(stack, screen);
            m_Screen.SetCoveredByMenu(m_Menus.IsOpen());
        };
        switch (choice)
        {
        case EChoice::None:
            return;
        case EChoice::Resume:
            LOG_INFO("GAME_FLOW action=resume");
            m_Transition = ETransition::Leaving;
            ctx.ControllerRef.RequestPop();
            return;
        case EChoice::Save:
            LOG_INFO("GAME_FLOW action=open_save");
            openMenu(EScreen::Save);
            return;
        case EChoice::Load:
            LOG_INFO("GAME_FLOW action=open_load");
            openMenu(EScreen::Load);
            return;
        case EChoice::Settings:
            LOG_INFO("GAME_FLOW action=open_settings");
            openMenu(EScreen::Settings);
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

    void PauseMenuMode::Suspend(GameModeContext& ctx)
    {
        // 終了確認にロードの確認やキー割り当ての入力待ちを重ねない。
        m_Menus.CloseNow(ctx.EngineRef.GetUiSystem().GetScreenStack());
        m_Screen.SetCoveredByMenu(m_Menus.IsOpen());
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
        auto& stack = ctx.EngineRef.GetUiSystem().GetScreenStack();
        m_Menus.CloseNow(stack);
        stack.RemoveNow(m_Screen);
        if (reason == GameModeExitReason::Pop)
        {
            m_Session.SetStage(m_PreviousStage);
        }
    }
} // namespace Game::GameModes
