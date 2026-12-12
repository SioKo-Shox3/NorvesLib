#include "Boot/AppLauncher.h"
#include "Boot/BootConfig.h"
#include "Engine/ApplicationProcessor.h"
#include "Debug/DebugConfig.h"
#include "Debug/Stats.h"
#include "Logging/LoggingModule.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformProcess.h"
#include "Platform/PlatformConsole.h"
#include "Platform/PlatformDialog.h"
#include "Container/Containers.h"

namespace
{

    bool StartsWithStr(const NorvesLib::Core::Container::String& value, const TCHAR* prefix)
    {
        const NorvesLib::Core::Container::String prefixStr(prefix);
        if (value.size() < prefixStr.size())
        {
            return false;
        }
        return value.substr(0, prefixStr.size()).compare(prefixStr) == 0;
    }

#if NORVES_ENABLE_STATS
    struct TraceLaunchOptions
    {
        bool bEnableTrace = false;
        NorvesLib::Core::Container::String TraceFilePath = TEXT("NorvesLib.trace.csv");
    };

    TraceLaunchOptions ParseTraceLaunchOptions(const NorvesLib::Core::Boot::BootConfig& config)
    {
        TraceLaunchOptions options;

        const auto& args = config.Arguments;
        for (size_t i = 0; i < args.size(); ++i)
        {
            const NorvesLib::Core::Container::String& arg = args[i];
            if (arg == TEXT("--trace") || arg == TEXT("-trace") || arg == TEXT("/trace"))
            {
                options.bEnableTrace = true;
            }
            else if (StartsWithStr(arg, TEXT("--trace-file=")))
            {
                options.bEnableTrace = true;
                const size_t prefixLen = NorvesLib::Core::Container::String(TEXT("--trace-file=")).size();
                options.TraceFilePath = NorvesLib::Core::Container::String(arg.c_str() + prefixLen);
            }
            else if (StartsWithStr(arg, TEXT("-traceFile=")))
            {
                options.bEnableTrace = true;
                const size_t prefixLen = NorvesLib::Core::Container::String(TEXT("-traceFile=")).size();
                options.TraceFilePath = NorvesLib::Core::Container::String(arg.c_str() + prefixLen);
            }
            else if ((arg == TEXT("--trace-file") || arg == TEXT("-traceFile")) && i + 1 < args.size())
            {
                options.bEnableTrace = true;
                options.TraceFilePath = args[++i];
            }
        }

        if (options.TraceFilePath.empty())
        {
            options.TraceFilePath = TEXT("NorvesLib.trace.csv");
        }

        return options;
    }
#endif

    bool ShouldSuppressFatalErrorDialog(const NorvesLib::Core::Boot::BootConfig& config)
    {
        for (const auto& arg : config.Arguments)
        {
            if (arg == TEXT("--no-dialog") ||
                StartsWithStr(arg, TEXT("--exit-after-frames=")) ||
                StartsWithStr(arg, TEXT("--exit-after-rendered-frames=")) ||
                StartsWithStr(arg, TEXT("--capture-png=")))
            {
                return true;
            }
        }

        return NorvesLib::Core::Platform::IsDialogSuppressedByEnvironment();
    }

    // --window-background（自動の検証の起動）が付いているか。付いていれば、新しいコンソールの窓が前面に出て
    // 使っている人のフォーカスを奪わないように、デバッグ用のコンソールを開かない（ログはファイルへ出る）。
    bool HasWindowBackgroundArgument(const NorvesLib::Core::Boot::BootConfig& config)
    {
        for (size_t i = 0; i < config.Arguments.size(); ++i)
        {
            if (config.Arguments[i] == TEXT("--window-background"))
            {
                return true;
            }
        }
        return false;
    }

#if NORVES_BUILD_DEVELOPMENT
    // --validation-layer: Vulkan の検証レイヤーを入れる（値を取らない）。Debug は既定で入るので、RelWithDebInfo で
    // 検証レイヤーを使う回帰の撮影のための引数。開発ビルド（Debug・RelWithDebInfo）だけで効き、Release では受け付けない。
    bool HasValidationLayerArgument(const NorvesLib::Core::Boot::BootConfig& config)
    {
        for (size_t i = 0; i < config.Arguments.size(); ++i)
        {
            if (config.Arguments[i] == TEXT("--validation-layer"))
            {
                return true;
            }
        }
        return false;
    }
#endif

    /**
     * @brief プラットフォーム初期化（内部ヘルパ）
     *
     * 実行ファイルディレクトリを作業ディレクトリに設定する。
     * コンソール割当は LaunchApplication 冒頭で行うため、ここでは行わない。
     *
     * @param config 起動設定
     * @return 成功した場合 true
     */
    bool InitializePlatform(const NorvesLib::Core::Boot::BootConfig& config)
    {
        (void)config;

        // 実行ファイルのディレクトリを作業ディレクトリに設定
        NorvesLib::Core::Container::String execDir = NorvesLib::Core::Platform::GetExecutableDirectory();
        if (execDir.empty())
        {
            NORVES_LOG_WARNING("AppLauncher", "Failed to get executable directory. Working directory not changed.");
        }
        else
        {
            if (!NorvesLib::Core::Platform::SetWorkingDirectory(execDir))
            {
                NORVES_LOG_ERROR("AppLauncher", "Failed to set working directory to: %s", execDir.c_str());
                return false;
            }
        }

        return true;
    }

    /**
     * @brief プラットフォーム終了処理（内部ヘルパ）
     *
     * @param config 起動設定
     */
    void ShutdownPlatform(const NorvesLib::Core::Boot::BootConfig& config)
    {
        if (config.bEnableDebugConsole)
        {
            NorvesLib::Core::Platform::CloseDebugConsole();
        }
    }

} // namespace

namespace NorvesLib::Core::Boot
{

    int RunApplication(const BootConfig& config)
    {
        Container::String logFullPath;
#if NORVES_ENABLE_LOGGING
        const auto& logConfig = Logging::Logger::GetInstance().GetConfig();
        if (logConfig.outputType == Logging::LogOutput::File || logConfig.outputType == Logging::LogOutput::Both)
        {
            // ロガーがファイルを開いた時点の作業ディレクトリで絶対パスにする。
            logFullPath = Platform::ResolveFullPathForDisplay(logConfig.logFilePath);
        }
#endif

        // プラットフォーム初期化（作業ディレクトリ設定）
        if (!InitializePlatform(config))
        {
            return -1;
        }

        // 起動引数で変わる設定を写しへ入れる（--validation-layer は開発ビルドだけ）
        BootConfig effectiveConfig = config;
#if NORVES_BUILD_DEVELOPMENT
        if (HasValidationLayerArgument(config))
        {
            effectiveConfig.bEnableRHIValidation = true;
            LOG_INFO("VALIDATION_LAYER requested source=argument");
        }
#endif

        // エントリポイントが渡した起動引数を、アプリ固有の起動設定に反映する。
        if (effectiveConfig.ConfigureFromArguments)
        {
            effectiveConfig.ConfigureFromArguments(effectiveConfig);
        }

        if (effectiveConfig.PreflightCheck)
        {
            const PreflightOutcome outcome = effectiveConfig.PreflightCheck(effectiveConfig);
            switch (outcome.Result)
            {
            case PreflightResult::Continue:
                NORVES_LOG_INFO("AppLauncher", "PREFLIGHT result=continue");
                break;

            case PreflightResult::ExitSuccess:
                NORVES_LOG_INFO("AppLauncher", "PREFLIGHT result=exit_success");
                ShutdownPlatform(config);
                return 0;

            case PreflightResult::Fail:
            {
                const bool suppressDialog = ShouldSuppressFatalErrorDialog(config);
                NORVES_LOG_ERROR("AppLauncher", "PREFLIGHT result=fail reason=\"%s\" dialog=%s log=\"%s\"",
                                 outcome.Reason.c_str(), suppressDialog ? "suppressed" : "shown", logFullPath.c_str());

                if (!suppressDialog)
                {
                    Container::String message = outcome.Reason;
                    if (message.empty())
                    {
                        message = reinterpret_cast<const char*>(u8"起動の前の確かめに失敗しました。");
                    }
                    if (!logFullPath.empty())
                    {
                        message += reinterpret_cast<const char*>(u8"\nログ: ");
                        message += logFullPath;
                    }
                    Platform::ShowFatalErrorDialog(reinterpret_cast<const char*>(u8"エラー"), message.c_str());
                }

                ShutdownPlatform(config);
                return 1;
            }
            }
        }

        // ApplicationProcessor を使用
        auto& processor = Engine::ApplicationProcessor::GetInstance();

        const bool bInitialized = processor.Initialize(effectiveConfig);
        int exitCode = -1;
        if (bInitialized)
        {
            exitCode = processor.Run();
            processor.Shutdown();
        }

        Engine::FatalErrorInfo fatalError;
        const bool hasFatalError = processor.TryGetFatalErrorInfo(fatalError);
        Engine::ApplicationProcessor::DestroyInstance();

        ShutdownPlatform(config);

        if (hasFatalError)
        {
            const bool suppressDialog = ShouldSuppressFatalErrorDialog(config);
            NORVES_LOG_ERROR("AppLauncher", "FATAL_ERROR_EXIT kind=%s dialog=%s log=\"%s\"",
                             Engine::ToString(fatalError.Kind), suppressDialog ? "suppressed" : "shown", logFullPath.c_str());

            if (!suppressDialog)
            {
                const bool gpuError = fatalError.Kind == Engine::FatalErrorKind::GpuDeviceLost ||
                                      fatalError.Kind == Engine::FatalErrorKind::GpuOutOfMemory;
                const char8_t* messageText = gpuError
                                                 ? u8"GPU ドライバーのエラーでゲームを終了します。"
                                                 : u8"予期しないエラーでゲームを終了します。";
                Container::String message(reinterpret_cast<const char*>(messageText));
                if (!logFullPath.empty())
                {
                    message += reinterpret_cast<const char*>(u8"\nログ: ");
                    message += logFullPath;
                }
                Platform::ShowFatalErrorDialog(reinterpret_cast<const char*>(u8"エラー"), message.c_str());
            }

            return 1;
        }

        return exitCode;
    }

    int LaunchApplication(const BootConfig& config)
    {
        // コンソール割当（ロガー初期化より前に行う必要があるため LaunchApplication 冒頭で実施）
        if (config.bEnableDebugConsole && !HasWindowBackgroundArgument(config))
        {
            Platform::OpenDebugConsole();
        }

        // ロガー初期化
        Container::String logFileName = config.LogFileName.empty()
                                            ? Container::String(TEXT("Game.log"))
                                            : config.LogFileName;

        Logging::LogConfig logConfig = Logging::CreateLogConfig(
            Logging::LogLevel::Trace,
            config.bLogToStdout ? Logging::LogOutput::Both : Logging::LogOutput::File,
            logFileName,
            false);

        if (!Logging::InitializeLogging(logConfig))
        {
            return -1;
        }

#if NORVES_ENABLE_STATS
        TraceLaunchOptions traceOptions = ParseTraceLaunchOptions(config);
        if (traceOptions.bEnableTrace &&
            !Debug::StatsManager::Get().StartTrace(traceOptions.TraceFilePath))
        {
            NORVES_LOG_WARNING("Trace", "Failed to open trace file: %s", traceOptions.TraceFilePath.c_str());
        }
#endif

        LOG_INFO("AppLauncher::LaunchApplication() - Starting application...");

        // アプリケーション実行
        int result = RunApplication(config);

#if NORVES_ENABLE_STATS
        Debug::StatsManager::Get().StopTrace();
#endif

        LOG_INFO("AppLauncher::LaunchApplication() - Application finished");

        // ロガー終了
        Logging::ShutdownLogging();

        return result;
    }

} // namespace NorvesLib::Core::Boot
