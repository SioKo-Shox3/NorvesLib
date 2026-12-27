#include "Boot/AppLauncher.h"
#include "Boot/BootConfig.h"
#include "Engine/ApplicationProcessor.h"
#include "Debug/DebugConfig.h"
#include "Debug/Stats.h"
#include "Debug/ChromeTraceWriter.h"
#include "Diagnostics/BuildInfo.h"
#include "Diagnostics/CrashHandlers.h"
#include "Diagnostics/CrashSession.h"
#include "Logging/LoggingModule.h"
#include "Logging/LogMacros.h"
#if NORVES_ENABLE_LOGGING
#include "Diagnostics/LogRingSink.h"
#include "Logging/Logger.h"
#endif
#include "Engine/NorvesEngine.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformProcess.h"
#include "Platform/RuntimePaths.h"
#include "Platform/PlatformConsole.h"
#include "Platform/PlatformDialog.h"
#include "Container/Containers.h"

#if NORVES_ENABLE_STATS
#include <algorithm>
#endif
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace
{

#if NORVES_ENABLE_LOGGING
    /**
     * @brief クラッシュ報告用にログの末尾を静的なリングへ写す sink の登録を管理する。
     * 例外で抜けても ILogSink の契約に従い、sink の破棄と ShutdownLogging より前に登録を外す。
     */
    class LogRingSinkRegistration
    {
    public:
        LogRingSinkRegistration()
        {
            NorvesLib::Core::Logging::Logger::GetInstance().AddSink(&m_Sink);
        }

        ~LogRingSinkRegistration()
        {
            NorvesLib::Core::Logging::Logger::GetInstance().RemoveSink(&m_Sink);
        }

        LogRingSinkRegistration(const LogRingSinkRegistration&) = delete;
        LogRingSinkRegistration& operator=(const LogRingSinkRegistration&) = delete;
        LogRingSinkRegistration(LogRingSinkRegistration&&) = delete;
        LogRingSinkRegistration& operator=(LogRingSinkRegistration&&) = delete;

    private:
        NorvesLib::Core::Diagnostics::LogRingSink m_Sink;
    };
#endif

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
        // タイムライン(CPU の区間のリング)へ書くか(--perf-timeline=off で止めて重さを比べる)
        bool bTimelineEnabled = true;
        // 終了時に直近の範囲を Chrome trace へ書くか(--perf-trace=<path>[:秒数])
        bool bWritePerfTrace = false;
        NorvesLib::Core::Container::String PerfTracePath;
        double PerfTraceSeconds = 10.0;
    };

    constexpr double DefaultPerfTraceSeconds = 10.0;
    constexpr const TCHAR* DefaultPerfTracePath = TEXT("NorvesLib.perf.json");

    // --perf-trace の値をパスと秒数に分ける。最後の ':' の後ろが正の数のときだけ秒数とみなし、
    // ドライブの ':'(C:\ など)しか無いときと、後ろが数でないときは全体をパスにする
    void ParsePerfTraceValue(const NorvesLib::Core::Container::String& value, TraceLaunchOptions& options)
    {
        options.bWritePerfTrace = true;
        options.PerfTracePath = value;
        options.PerfTraceSeconds = DefaultPerfTraceSeconds;

        size_t colon = NorvesLib::Core::Container::String::npos;
        for (size_t index = value.size(); index-- > 0u;)
        {
            if (value[index] == TEXT(':'))
            {
                colon = index;
                break;
            }
        }

        const bool bDriveColon = colon == 1u && std::isalpha(static_cast<unsigned char>(value[0])) != 0;
        if (colon != NorvesLib::Core::Container::String::npos && !bDriveColon && colon + 1u < value.size())
        {
            const TCHAR* secondsText = value.c_str() + colon + 1u;
            TCHAR* parseEnd = nullptr;
            const double seconds = std::strtod(secondsText, &parseEnd);
            if (parseEnd != secondsText && parseEnd != nullptr && *parseEnd == TEXT('\0') && std::isfinite(seconds) && seconds > 0.0)
            {
                options.PerfTraceSeconds = seconds;
                options.PerfTracePath = value.substr(0, colon);
            }
        }

        if (options.PerfTracePath.empty())
        {
            options.PerfTracePath = DefaultPerfTracePath;
        }
    }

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
            else if (arg == TEXT("--perf-trace"))
            {
                ParsePerfTraceValue(NorvesLib::Core::Container::String{}, options);
            }
            else if (StartsWithStr(arg, TEXT("--perf-trace=")))
            {
                const size_t prefixLen = NorvesLib::Core::Container::String(TEXT("--perf-trace=")).size();
                ParsePerfTraceValue(NorvesLib::Core::Container::String(arg.c_str() + prefixLen), options);
            }
            else if (StartsWithStr(arg, TEXT("--perf-timeline=")))
            {
                const size_t prefixLen = NorvesLib::Core::Container::String(TEXT("--perf-timeline=")).size();
                const NorvesLib::Core::Container::String value(arg.c_str() + prefixLen);
                if (value == TEXT("off"))
                {
                    options.bTimelineEnabled = false;
                }
                else if (value == TEXT("on"))
                {
                    options.bTimelineEnabled = true;
                }
                else
                {
                    NORVES_LOG_WARNING("Trace", "--perf-timeline の値 '%s' は分かりません(on か off)。タイムラインは%sのままにします",
                                       value.c_str(), options.bTimelineEnabled ? "有効" : "無効");
                }
            }
        }

        if (options.TraceFilePath.empty())
        {
            options.TraceFilePath = TEXT("NorvesLib.trace.csv");
        }

        return options;
    }

    // 終了時に、直近の範囲のタイムラインを Chrome trace へ書く(--perf-trace)
    void WritePerfTraceOnExit(const TraceLaunchOptions& options)
    {
        if (!options.bWritePerfTrace)
        {
            return;
        }

        const NorvesLib::Debug::FrameTimeline& timeline = NorvesLib::Debug::StatsManager::Get().GetFrameTimeline();
        if (!timeline.IsEnabled())
        {
            NORVES_LOG_WARNING("Trace", "--perf-timeline=off なので --perf-trace の書き出しをしません: %s", options.PerfTracePath.c_str());
            return;
        }

        NorvesLib::Core::Container::String error;
        uint64_t eventCount = 0;
        if (NorvesLib::Debug::ChromeTraceWriter::ExportRecent(timeline, NorvesLib::Debug::FrameTimelineRange::LastSeconds(options.PerfTraceSeconds),
                                                              options.PerfTracePath, &error, &eventCount))
        {
            NORVES_LOG_INFO("Trace", "Chrome trace を書き出しました: %s(直近 %.3f 秒、区間 %llu 件)", options.PerfTracePath.c_str(),
                            std::min(options.PerfTraceSeconds, NorvesLib::Debug::FrameTimelineMaxRetentionSeconds),
                            static_cast<unsigned long long>(eventCount));
        }
        else
        {
            NORVES_LOG_WARNING("Trace", "Chrome trace を書き出せませんでした: %s", error.c_str());
        }
    }
#endif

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
            NORVES_LOG_WARNING("AppLauncher", "実行ファイルのディレクトリを取得できません。現在の作業ディレクトリで続行します。");
        }
        else
        {
            uint32_t error;
            if (!NorvesLib::Core::Platform::SetWorkingDirectory(execDir, error))
            {
                NORVES_LOG_ERROR("AppLauncher", "作業ディレクトリを設定できません: path=%s error=%lu",
                                 execDir.c_str(), static_cast<unsigned long>(error));
                return false;
            }
        }

        return true;
    }

    /**
     * @brief 実行ファイルの名前から拡張子を除いた部分を返す（Game.exe なら Game）。取れなければ NorvesLib。
     */
    NorvesLib::Core::Container::String GetApplicationName()
    {
        const NorvesLib::Core::Container::String executablePath = NorvesLib::Core::Platform::GetExecutablePath();
        size_t start = 0;
        for (size_t index = 0; index < executablePath.size(); ++index)
        {
            if (executablePath[index] == '\\' || executablePath[index] == '/')
            {
                start = index + 1;
            }
        }
        size_t end = executablePath.size();
        for (size_t index = start; index < executablePath.size(); ++index)
        {
            if (executablePath[index] == '.')
            {
                end = index;
            }
        }
        if (end <= start)
        {
            return NorvesLib::Core::Container::String("NorvesLib");
        }
        return executablePath.Substring(start, end - start);
    }

    /**
     * @brief 起動引数・環境変数・実行ファイルのディレクトリから実行時の場所を決め、GEngine に入れてログに残す。
     */
    void ResolveRuntimePaths(const NorvesLib::Core::Boot::BootConfig& config)
    {
        namespace Platform = NorvesLib::Core::Platform;
        const NorvesLib::Core::Container::String appName = NorvesLib::Core::Boot::ResolveUserDataFolderName(config);
        const Platform::RuntimePathInputs inputs = Platform::RuntimePaths::CollectProcessInputs(config.Arguments, appName);
        const Platform::RuntimePaths paths = Platform::RuntimePaths::Resolve(inputs);

        // 引数・環境変数で渡された場所は無いことがあるので作っておく。
        if (!paths.GetUserDataDirectory().empty())
        {
            const Platform::FileOperationResult created = Platform::CreateDirectories(paths.GetUserDataDirectory());
            if (!created.bSuccess)
            {
                NORVES_LOG_WARNING("AppLauncher", "ユーザーデータのディレクトリを作れません: path=%s error=%lu",
                                   paths.GetUserDataDirectory().c_str(), static_cast<unsigned long>(created.NativeError));
            }
        }

        NorvesLib::Core::GEngine.SetRuntimePaths(paths);

        NORVES_LOG_INFO("AppLauncher",
                        "RUNTIME_PATHS asset_root=\"%s\" asset_source=%s shader_root=\"%s\" shader_source=%s "
                        "cooked_root=\"%s\" cooked_manifest=\"%s\" cooked_source=%s user_data=\"%s\" user_data_source=%s",
                        paths.GetAssetRoot().c_str(), Platform::ToString(paths.GetAssetRootSource()),
                        paths.GetShaderRoot().c_str(), Platform::ToString(paths.GetShaderRootSource()),
                        paths.GetCookedAssetRoot().c_str(), paths.GetCookedManifestPath().c_str(),
                        Platform::ToString(paths.GetCookedAssetRootSource()),
                        paths.GetUserDataDirectory().c_str(), Platform::ToString(paths.GetUserDataDirectorySource()));
        if (paths.GetAssetRoot().empty())
        {
            NORVES_LOG_WARNING("AppLauncher", "資産のルートが決まりません。--asset-root か実行ファイルの隣の Assets が要ります。");
        }
        if (paths.GetShaderRoot().empty())
        {
            NORVES_LOG_WARNING("AppLauncher", "シェーダーのルートが決まりません。--shader-root か実行ファイルの隣の Shaders が要ります。");
        }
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

    Container::String ResolveUserDataFolderName(const BootConfig& config)
    {
        return config.UserDataFolderName.empty() ? GetApplicationName() : config.UserDataFolderName;
    }

    bool ShouldSuppressFatalErrorDialog(const BootConfig& config)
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

        const auto reportStartupFailure = [&config, &logFullPath](const char* reason, bool hasFatalError)
        {
            Diagnostics::ReportStartupFailure(reason);
            if (hasFatalError)
            {
                // 致命的なエラーの詳細を示す窓だけを出す。
                return;
            }

            const bool suppressDialog = ShouldSuppressFatalErrorDialog(config);
            NORVES_LOG_ERROR("AppLauncher", "STARTUP_FAILURE_EXIT reason=%s dialog=%s exit_code=%d",
                             reason, suppressDialog ? "suppressed" : "shown", -1);
            if (!suppressDialog)
            {
                Container::String message = reinterpret_cast<const char*>(u8"起動に失敗したため終了します。");
                if (!logFullPath.empty())
                {
                    message += reinterpret_cast<const char*>(u8"\nログ: ");
                    message += logFullPath;
                }
                Diagnostics::ShowFatalErrorDialogWithReport(reinterpret_cast<const char*>(u8"エラー"), message.c_str());
            }
        };

        // プラットフォーム初期化（作業ディレクトリ設定）
        if (!InitializePlatform(config))
        {
            reportStartupFailure("platform_initialize_failed", false);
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

        // 資産・シェーダー・ユーザーデータの場所を、描画・資産の初期化より前に決める。
        ResolveRuntimePaths(effectiveConfig);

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

        Diagnostics::BeginStartupPhase();
        const bool bInitialized = processor.Initialize(effectiveConfig);
        Diagnostics::EndStartupPhase(bInitialized);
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

        if (!bInitialized)
        {
            reportStartupFailure("application_initialize_failed", hasFatalError);
        }
        else if (exitCode == -1 && !hasFatalError)
        {
            reportStartupFailure("application_run_failed", false);
        }

        if (hasFatalError)
        {
            const bool noSuitableGpu = fatalError.Kind == Engine::FatalErrorKind::NoSuitableGpu;
            // 適合する GPU が無いときは 3 で終える。自動の台本が「起動できた（0）」「落ちた（1）」と取り違えないよう、別の値にする。
            const int fatalExitCode = noSuitableGpu ? 3 : 1;
            const bool suppressDialog = ShouldSuppressFatalErrorDialog(config);
            NORVES_LOG_ERROR("AppLauncher", "FATAL_ERROR_EXIT kind=%s dialog=%s log=\"%s\" exit_code=%d",
                             Engine::ToString(fatalError.Kind), suppressDialog ? "suppressed" : "shown", logFullPath.c_str(),
                             fatalExitCode);

            if (!suppressDialog)
            {
                Container::String message;
                if (noSuitableGpu)
                {
                    // 必要な環境と検出した GPU を並べ、利用者が自分の機体で動かない理由を分かるようにする。
                    message = reinterpret_cast<const char*>(u8"このゲームを動かせる GPU が見つからないため終了します。\n"
                                                            u8"必要な環境: Vulkan 1.2 に対応した GPU\n"
                                                            u8"検出した GPU: ");
                    if (fatalError.DetectedGpuNames.empty())
                    {
                        message += reinterpret_cast<const char*>(u8"なし");
                    }
                    else
                    {
                        for (size_t nameIndex = 0; nameIndex < fatalError.DetectedGpuNames.size(); ++nameIndex)
                        {
                            if (nameIndex > 0)
                            {
                                message += reinterpret_cast<const char*>(u8"、");
                            }
                            message += fatalError.DetectedGpuNames[nameIndex];
                        }
                    }
                }
                else
                {
                    const bool gpuError = fatalError.Kind == Engine::FatalErrorKind::GpuDeviceLost ||
                                          fatalError.Kind == Engine::FatalErrorKind::GpuOutOfMemory;
                    const char8_t* messageText = gpuError
                                                     ? u8"GPU ドライバーのエラーでゲームを終了します。"
                                                     : u8"予期しないエラーでゲームを終了します。";
                    message = reinterpret_cast<const char*>(messageText);
                }
                if (!logFullPath.empty())
                {
                    message += reinterpret_cast<const char*>(u8"\nログ: ");
                    message += logFullPath;
                }
                Diagnostics::ShowFatalErrorDialogWithReport(reinterpret_cast<const char*>(u8"エラー"), message.c_str());
            }

            return fatalExitCode;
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

        int result;
        {
#if NORVES_ENABLE_LOGGING
            LogRingSinkRegistration logRingSinkRegistration;
#endif

#if NORVES_BUILD_DEVELOPMENT
            // ログの先頭の行にビルド ID を出す(ログとビルドを突き合わせるため)
            {
                const Diagnostics::BuildInfo& buildInfo = Diagnostics::GetBuildInfo();
                NORVES_LOG_INFO("AppLauncher", "BUILD_INFO id=%s git=%s dirty=%d git_time=%s config=%s",
                                Diagnostics::GetBuildIdString(),
                                buildInfo.GitHash,
                                buildInfo.bDirty ? 1 : 0,
                                buildInfo.GitTime,
                                buildInfo.Config);

                const auto& previous = Diagnostics::GetPreviousCrashSession();
                if (previous.State == Diagnostics::PreviousSessionState::Running)
                {
                    NORVES_LOG_WARNING("AppLauncher", "PREVIOUS_SESSION_UNKNOWN_EXIT pid=%u build=%s copy=\"%s\" log_copied=%d",
                                       previous.ProcessId, previous.BuildId, previous.UnknownExitDirectory, previous.bCopiedLog ? 1 : 0);
                }
                if (Diagnostics::AreCrashHandlersInstalled() && !Diagnostics::IsCrashSessionRecorded())
                {
                    NORVES_LOG_WARNING("AppLauncher", "CRASH_SESSION_NOT_RECORDED 今回の起動状態を .session に記録できませんでした");
                }
            }
#endif

#if NORVES_ENABLE_STATS
            TraceLaunchOptions traceOptions = ParseTraceLaunchOptions(config);
            Debug::FrameTimeline& timeline = Debug::StatsManager::Get().GetFrameTimeline();
            if (traceOptions.bWritePerfTrace)
            {
                if (traceOptions.PerfTraceSeconds > Debug::FrameTimelineMaxRetentionSeconds)
                {
                    NORVES_LOG_WARNING("Trace", "--perf-trace の秒数 %.3f は上限を超えています。直近 %.3f 秒までに切り詰めます",
                                       traceOptions.PerfTraceSeconds, Debug::FrameTimelineMaxRetentionSeconds);
                }
                timeline.SetRetentionSeconds(traceOptions.PerfTraceSeconds);
            }
            timeline.SetEnabled(traceOptions.bTimelineEnabled);
            if (traceOptions.bEnableTrace &&
                !Debug::StatsManager::Get().StartTrace(traceOptions.TraceFilePath))
            {
                NORVES_LOG_WARNING("Trace", "トレースのファイルを開けなかった: %s", traceOptions.TraceFilePath.c_str());
            }
#endif

            LOG_INFO("AppLauncher::LaunchApplication() - アプリケーションを開始する");

            // アプリケーション実行
            result = RunApplication(config);

#if NORVES_ENABLE_STATS
            // RenderThread・JobSystem は止まっている(終わったスレッドのリングは中身を残している)
            WritePerfTraceOnExit(traceOptions);
            Debug::StatsManager::Get().StopTrace();
#endif

            LOG_INFO("AppLauncher::LaunchApplication() - アプリケーションが終了した");
        }

        // ロガー終了
        Logging::ShutdownLogging();

        return result;
    }

} // namespace NorvesLib::Core::Boot
