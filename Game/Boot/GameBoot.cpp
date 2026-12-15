#include "GameBoot.h"
#include "GameApplicationHandler.h"
#include "Core/Public/Boot/EntryPoint.h"
#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/RuntimePaths.h"
#include "Core/Public/Save/SettingsStore.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;
using namespace NorvesLib::Core::Boot;
using namespace NorvesLib::Core::Application;

namespace Game::Boot
{

    TSharedPtr<IApplicationHandler> CreateGameHandler()
    {
        return MakeShared<Game::GameApplicationHandler>();
    }

    // 製品の UI を使う起動（ゲームの流れ・UI の見本のシーン・UI を載せた撮影）のときだけ Canvas を作る。
    // 既定の起動とランチャーでは作らない。
    static void ConfigureBootFromArguments(BootConfig &config)
    {
        for (const auto &argument : config.Arguments)
        {
            if (argument == TEXT("--game-flow") || argument == TEXT("--scene=ui-gallery") || argument == TEXT("--capture-ui"))
            {
                config.bEnableCanvasView = true;
                return;
            }
        }
    }

    static void LoadDisplaySettings(NorvesLib::Core::Engine::DisplaySettings& display)
    {
        namespace Save = NorvesLib::Core::Save;
        using NorvesLib::Core::Engine::WindowMode;

        const auto directory = NorvesLib::Core::GEngine.GetRuntimePaths().GetUserDataDirectory();
        if (directory.empty())
        {
            return;
        }

        Save::SettingsStore store(directory + "settings.json");
        const auto status = store.Load().Status;
        if (status != Save::SettingsLoadStatus::Loaded && status != Save::SettingsLoadStatus::LoadedFromBackup)
        {
            return;
        }

        const auto& settings = store.Get();
        const bool bUseResolution = settings.ResolutionWidth > 0 && settings.ResolutionWidth <= INT32_MAX &&
                                    settings.ResolutionHeight > 0 && settings.ResolutionHeight <= INT32_MAX;
        if (bUseResolution)
        {
            display.ClientWidth = static_cast<int32_t>(settings.ResolutionWidth);
            display.ClientHeight = static_cast<int32_t>(settings.ResolutionHeight);
        }

        // fullscreen が真なら、解像度にかかわらずボーダレスにする。
        // fullscreen の欄がない場合も偽が返るので、保存した解像度が有効なときだけ
        // 偽をウィンドウ表示の指定とみなす。偽で解像度も使えないときは起動時のモードを保つ。
        const bool bUseSavedMode = settings.bFullscreen || bUseResolution;
        if (bUseSavedMode)
        {
            display.Mode = settings.bFullscreen ? WindowMode::Borderless : WindowMode::Windowed;
        }
        LOG_INFO("保存された表示設定を読み込んだ source=%s mode=%s mode_source=%s resolution_source=%s width=%d height=%d",
                 status == Save::SettingsLoadStatus::LoadedFromBackup ? "backup" : "settings",
                 display.Mode == WindowMode::Borderless ? "borderless" : "windowed",
                 bUseSavedMode ? "saved" : "boot", bUseResolution ? "saved" : "boot",
                 display.ClientWidth, display.ClientHeight);
    }

    BootConfig GetBootConfig()
    {
        BootConfig config;

        // ウィンドウ設定
        config.WindowTitle = TEXT("NorvesLib Game");
        config.Display.Mode = NorvesLib::Core::Engine::WindowMode::Windowed;
        config.Display.ClientWidth = 1280;
        config.Display.ClientHeight = 720;
        config.Display.bVSync = true;
        config.bResizable = true;

        // ここではユーザーデータの場所がまだ決まっていないため、主窓の作成前に保存値を読む関数を登録する。
        config.LoadDisplaySettings = &LoadDisplaySettings;

        // エンジン設定
        config.TargetFrameRate = 60.0f;
        config.bEnableDebugConsole = true;

        // 起動画面の太陽の影は VSM（--shadow-method=csm で CSM へ戻せる）
        config.DefaultSunShadowMethod = NorvesLib::Core::Rendering::ShadowMethod::Vsm;

        // 起動画面の点光源の影も VSM（--point-shadow-method=cube でキューブへ戻せる）
        config.DefaultPointShadowMethod = NorvesLib::Core::Rendering::PointShadowMethod::Vsm;

        config.ConfigureFromArguments = &ConfigureBootFromArguments;

        // ハンドラ作成関数
        config.CreateHandler = &CreateGameHandler;

        return config;
    }

} // namespace Game::Boot

namespace NorvesLib::Core::Boot
{
    /**
     * @brief ゲーム固有の BootConfig を構築する（エンジン EntryPoint から呼ばれる）
     *
     * Arguments フィールドはエンジン側エントリポイントが設定するため、
     * ここでは設定しません。
     *
     * @return ゲーム固有の起動設定
     */
    BootConfig CreateApplicationBootConfig()
    {
        return Game::Boot::GetBootConfig();
    }
} // namespace NorvesLib::Core::Boot
