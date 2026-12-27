#include "GameBoot.h"
#include "GameApplicationHandler.h"
#include "Core/Public/Boot/EntryPoint.h"
#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/RuntimePaths.h"
#include "Core/Public/Save/SettingsStore.h"
#include <cstdint>
#if defined(NORVES_GAME_STORE)
#include "Store/StorePreflight.h"
#endif

using namespace NorvesLib::Core::Container;
using namespace NorvesLib::Core::Boot;
using namespace NorvesLib::Core::Application;

namespace Game::Boot
{

    TSharedPtr<IApplicationHandler> CreateGameHandler()
    {
        return MakeShared<Game::GameApplicationHandler>();
    }

    // ゲームの流れ・UI の見本のシーン・UI を載せた撮影・開発時の地図の動作確認で Canvas を作る。
    // 既定の起動とランチャーでは作らない。
    static void ConfigureBootFromArguments(BootConfig &config)
    {
        for (const auto &argument : config.Arguments)
        {
            if (argument == TEXT("--game-flow") || argument == TEXT("--scene=ui-gallery") ||
#if NORVES_BUILD_DEVELOPMENT
                argument == TEXT("--map-smoke") ||
#endif
                argument == TEXT("--capture-ui"))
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
        const bool bUseResolution = settings.ResolutionWidth > 0 && settings.ResolutionHeight > 0;
        if (bUseResolution)
        {
            const auto clampDimension = [](uint32_t value, uint32_t maximum)
            {
                return static_cast<int32_t>(value > maximum ? maximum : value);
            };
            display.ClientWidth = clampDimension(settings.ResolutionWidth, NorvesLib::Core::Engine::MaxClientWidth);
            display.ClientHeight = clampDimension(settings.ResolutionHeight, NorvesLib::Core::Engine::MaxClientHeight);
        }

        // fullscreen が真なら、解像度にかかわらずボーダレスにする。
        // fullscreen は未指定でも偽になる。偽のときは保存した幅と高さがともに正なら
        // ウィンドウ表示にし、どちらかが 0 なら起動時のモードを保つ。
        const bool bUseSavedMode = settings.bFullscreen || bUseResolution;
        if (bUseSavedMode)
        {
            display.Mode = settings.bFullscreen ? WindowMode::Borderless : WindowMode::Windowed;
        }
        display.bVSync = settings.bVSync;
        display.HdrMode = settings.HdrMode;
        display.PaperWhiteNits = settings.PaperWhiteNits;
        display.PeakNits = settings.PeakNits;
        display.FrameRateLimit = settings.FrameRateLimit > NorvesLib::Core::Engine::MaxFrameRateLimit
            ? NorvesLib::Core::Engine::MaxFrameRateLimit : settings.FrameRateLimit;
        if (!settings.MonitorDeviceName.empty())
        {
            display.SetMonitorDeviceName(settings.MonitorDeviceName.c_str());
        }
        LOG_INFO("保存された表示設定を読み込んだ source=%s mode=%s mode_source=%s resolution_source=%s width=%d height=%d vsync=%d frame_limit=%u monitor=%s",
                 status == Save::SettingsLoadStatus::LoadedFromBackup ? "backup" : "settings",
                 display.Mode == WindowMode::Borderless ? "borderless" : "windowed",
                 bUseSavedMode ? "saved" : "boot", bUseResolution ? "saved" : "boot",
                 display.ClientWidth, display.ClientHeight, display.bVSync ? 1 : 0, display.FrameRateLimit,
                 display.HasMonitorDeviceName() ? display.MonitorDeviceName : "primary");
    }

    BootConfig GetBootConfig()
    {
        BootConfig config;

        // セーブ・設定・クラッシュ報告の置き場所を変えないように、従来の実行ファイル名と同じフォルダ名を使う。
        config.UserDataFolderName = "Game";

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
        config.bEnableDebugConsole = true;

        // 起動画面の太陽の影は VSM（--shadow-method=csm で CSM へ戻せる）
        config.DefaultSunShadowMethod = NorvesLib::Core::Rendering::ShadowMethod::Vsm;

        // 起動画面の点光源の影も VSM（--point-shadow-method=cube でキューブへ戻せる）
        config.DefaultPointShadowMethod = NorvesLib::Core::Rendering::PointShadowMethod::Vsm;

        config.ConfigureFromArguments = &ConfigureBootFromArguments;
#if defined(NORVES_GAME_STORE)
        // 頒布先のストアの起動の前の確かめ。開発ビルドでは --no-store で飛ばせる。
        config.PreflightCheck = &NorvesLib::Modules::Store::RunStorePreflight;
#endif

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
