// タイトル画面でゲームの開始、再開、終了を受け付けるゲームモードを定義する。
#pragma once

#include "Core/Public/GameMode/IGameMode.h"
#include "FlowMenuScreens.h"
#include "UI/Screens/TitleScreen.h"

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
    class TitleMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        TitleMode(Game::Session::GameSession& session, Game::Pause::PauseMenu* devPauseMenu, const FlowMenuServices& services);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        const char* GetDebugName() const override
        {
            return "Title";
        }

    private:
        Game::Session::GameSession& m_Session;
        Game::Pause::PauseMenu* m_pDevPauseMenu;
        Game::UI::TitleScreen m_Screen;
        FlowMenuScreens m_Menus;
        bool m_bLeaving = false;
    };
} // namespace Game::GameModes
