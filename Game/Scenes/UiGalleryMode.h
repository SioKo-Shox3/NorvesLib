// 開発用の UI ギャラリーで表示する画面と、画面に渡すサービスを定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/GameMode/IGameMode.h"
#include "Scenes/UiGalleryOptions.h"
#include "UI/Map/MapScreen.h"
#include "UI/Screens/ConfirmQuitScreen.h"
#include "UI/Screens/CreditsScreen.h"
#include "UI/Screens/EndingScreen.h"
#include "UI/Screens/PauseScreen.h"
#include "UI/Screens/SaveLoadScreen.h"
#include "UI/Screens/SettingsScreen.h"
#include "UI/Screens/TitleScreen.h"
#include "UI/UiScreen.h"

namespace Game::Scenes
{
    struct UiGalleryServices
    {
        Game::Input::GameInputSettings* InputSettings = nullptr;
        Game::Session::GameSession* Session = nullptr;
        NorvesLib::Core::Container::String SaveDirectory;
    };

    class UiGalleryMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        UiGalleryMode(const UiGalleryOptions& options, const UiGalleryServices& services);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        const char* GetDebugName() const override { return "UiGallery"; }

    private:
        // UiScreen の既定のまま、入力もカーソルも要求しない。
        class BackgroundScreen final : public NorvesLib::Core::UI::UiScreen
        {
        public:
            void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
            const char* DebugName() const override { return "UiGalleryBackground"; }
        };

        NorvesLib::Core::UI::UiScreen* PrepareScreen();

        UiGalleryOptions m_Options;
        UiGalleryServices m_Services;
        BackgroundScreen m_Background;
        Game::UI::TitleScreen m_Title;
        Game::UI::PauseScreen m_Pause;
        Game::UI::SettingsScreen m_Settings;
        Game::UI::SaveLoadScreen m_SaveLoad;
        Game::UI::CreditsScreen m_Credits;
        Game::UI::ConfirmQuitScreen m_ConfirmQuit;
        Game::UI::EndingScreen m_Ending;
        Game::UI::Map::MapScreen m_Map;
        NorvesLib::Core::UI::UiScreen* m_pScreen = nullptr;
        float m_PreviousUserScale = 1.0f;
        uint32_t m_StableFrames = 0;
    };
} // namespace Game::Scenes

#endif
