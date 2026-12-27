#include "Boot/AppLauncher.h"
#include "Boot/EntryPoint.h"
#include "Boot/BootConfig.h"
#include "Container/Containers.h"
#include "Container/StringView.h"
#include "Diagnostics/CrashHandlers.h"
#include "Diagnostics/CrashReporter.h"
#include "Diagnostics/CrashSession.h"
#include "Platform/PlatformCrash.h"
#include "Platform/PlatformDialog.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include <Windows.h>
#include <shellapi.h>
#include <utility>
#pragma comment(lib, "Shell32.lib")

namespace
{
#if NORVES_BUILD_DEVELOPMENT
    NorvesLib::Core::Container::String ResolveLogPath(const TCHAR *logFileName)
    {
        using namespace NorvesLib::Core;
#ifdef _UNICODE
        Container::String utf8;
        Platform::WideToUtf8(logFileName, utf8);
        return Platform::ResolveFullPathForDisplay(utf8);
#else
        return Platform::ResolveFullPathForDisplay(logFileName);
#endif
    }

    NorvesLib::Core::Container::String MakeAlternateLogName(const TCHAR *logFileName)
    {
        using namespace NorvesLib::Core::Container;
        const StringView path(logFileName);
        const size_t separator = path.find_last_of(TEXT("\\/:"));
        const size_t start = separator == StringView::npos ? 0 : separator + 1;
        const size_t dot = path.find_last_of(TEXT('.'));
        const size_t split = dot != StringView::npos && dot > start ? dot : path.size();
        TCHAR suffix[48]{};
        const auto startTime = NorvesLib::Core::Platform::GetCrashUtcFileTime();
        _stprintf_s(suffix, TEXT("-%lu-%llu"), GetCurrentProcessId(), static_cast<unsigned long long>(startTime));
        return String(path.substr(0, split)) + suffix + (logFileName + split);
    }
#endif

    void EnableProcessDpiAwareness()
    {
        // 表示倍率が 100% を超える環境で OS に引き伸ばされず、ウィンドウの寸法を物理 px で扱うため。
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }

    /**
     * @brief wchar_t 文字列を Container::String（TString<TCHAR>）に変換する
     *
     * TCHAR が wchar_t の場合は直接コピーし、
     * TCHAR が char（MBCS/UTF-8）の場合は WideCharToMultiByte で変換します。
     *
     * @param pWideText 変換元の wchar_t 文字列
     * @return 変換後の String
     */
    NorvesLib::Core::Container::String WideToString(const wchar_t *pWideText)
    {
        using namespace NorvesLib::Core::Container;

        if (!pWideText || pWideText[0] == L'\0')
        {
            return String{};
        }

#ifdef _UNICODE
        // Unicode ビルド: TCHAR = wchar_t なので直接コピー
        return String(pWideText);
#else
        // MBCS/UTF-8 ビルド: WideCharToMultiByte で UTF-8 変換
        const int requiredLength = WideCharToMultiByte(
            CP_UTF8,
            0,
            pWideText,
            -1,
            nullptr,
            0,
            nullptr,
            nullptr);
        if (requiredLength <= 1)
        {
            return String{};
        }

        // null 終端の分を含めた領域を確保して変換
        VariableArray<char> utf8(static_cast<size_t>(requiredLength));
        WideCharToMultiByte(
            CP_UTF8,
            0,
            pWideText,
            -1,
            utf8.data(),
            requiredLength,
            nullptr,
            nullptr);

        // String (TString<char>) へコピー
        return String(utf8.data());
#endif
    }

    /**
     * @brief Windows コマンドライン引数を BootConfig::Arguments に変換する
     *
     * CommandLineToArgvW で取得した LPWSTR 配列を
     * Container::String の VariableArray に変換します。
     * TCHAR が wchar_t の場合は直接コピー、char の場合は UTF-8 変換します。
     *
     * @return 変換済みの引数リスト
     */
    NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>
    ParseWindowsCommandLine()
    {
        using namespace NorvesLib::Core::Container;

        VariableArray<String> result;

        int argc = 0;
        LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!argv)
        {
            return result;
        }

        for (int i = 0; i < argc; ++i)
        {
            result.emplace_back(WideToString(argv[i]));
        }

        LocalFree(argv);
        return result;
    }

    /**
     * @brief 引数列に --bridge-port が含まれるかを判定する
     *
     * NorvesEditor 連携（Workstream L）でエディタが Game を起動するときは
     * --bridge-port <port> を付与する。このモードでは GUI 親プロセス
     * （Tauri）にコンソールが無く、OpenDebugConsole() の
     * AttachConsole(ATTACH_PARENT_PROCESS) が失敗して AllocConsole() に
     * フォールバックすると、プロセスの STD_OUTPUT_HANDLE が新しいコンソール
     * バッファへ差し替えられてしまう。その結果 READY <port> 行がエディタ側へ
     * 継承されたパイプに届かなくなる（boot-order 問題 B1）。
     *
     * そこで --bridge-port が指定されている場合のみ、LaunchApplication が
     * OpenDebugConsole を呼ぶ前にデバッグコンソールを無効化し、
     * STD_OUTPUT_HANDLE を継承パイプのまま維持する。エディタモードでは
     * デバッグコンソールは不要で、ログはファイルへ出力され続ける。
     *
     * ここでは存在判定のみを行い、値の検証や保持は行わない（実際の
     * ポート解釈は GameApplicationHandler::OnPreInitialize が担う）。
     *
     * @param args 解析済みのコマンドライン引数
     * @return --bridge-port が含まれていれば true
     */
    bool HasBridgePortArgument(
        const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> &args)
    {
        using namespace NorvesLib::Core::Container;

        const String optionName(TEXT("--bridge-port"));
        for (size_t i = 0; i < args.size(); ++i)
        {
            const String &arg = args[i];
            // 完全一致（--bridge-port <port>）か、インライン形式（--bridge-port=...）。
            if (arg == optionName)
            {
                return true;
            }
            if (arg.size() > optionName.size() &&
                arg.substr(0, optionName.size()).compare(optionName) == 0 &&
                arg[optionName.size()] == TEXT('='))
            {
                return true;
            }
        }
        return false;
    }
} // namespace

/**
 * @brief Windows GUI アプリケーションのエントリポイント
 *
 * ゲーム側の CreateApplicationBootConfig() を呼び出して BootConfig を構築し、
 * コマンドライン引数を設定してから LaunchApplication() を呼び出します。
 */
int WINAPI WinMain(
    HINSTANCE /* hInstance */,
    HINSTANCE /* hPrevInstance */,
    LPSTR /* lpCmdLine */,
    int /* nCmdShow */)
{
    namespace Boot = NorvesLib::Core::Boot;
    namespace Diagnostics = NorvesLib::Core::Diagnostics;
    namespace Platform = NorvesLib::Core::Platform;

    EnableProcessDpiAwareness();
    auto arguments = ParseWindowsCommandLine();
    {
        // 起動設定を作る途中の異常にも、引数と環境変数による窓の抑止を適用する。
        Boot::BootConfig dialogConfig;
        dialogConfig.Arguments = arguments;
        Diagnostics::SetCrashDialogSuppressed(Boot::ShouldSuppressFatalErrorDialog(dialogConfig));
    }
    Diagnostics::InstallHandlers();

    Boot::BootConfig config = Boot::CreateApplicationBootConfig();
    config.Arguments = std::move(arguments);

    // エディタ連携（--bridge-port）時は READY 行を継承パイプへクリーンに届けるため、
    // デバッグコンソールに加えて stdout ログも無効化する。LaunchApplication が
    // OpenDebugConsole / ロガー初期化を行う前にここで決めることで、AllocConsole による
    // STD_OUTPUT_HANDLE 差し替えと、ログの stdout 混入（エディタの先頭行=READY 検出を
    // 壊す）の双方を防ぐ（boot-order 問題 B1 / N-1 の修正）。
    if (HasBridgePortArgument(config.Arguments))
    {
        config.bEnableDebugConsole = false;
        config.bLogToStdout = false;
    }

    bool bSessionRecorded = false;
    if (Diagnostics::AreCrashHandlersInstalled())
    {
        Diagnostics::ConfigureStorage(config);
        wchar_t reports[Diagnostics::CrashPathChars];
        const auto *directory = Diagnostics::GetCrashReportsDirectory(reports, Diagnostics::CrashPathChars) ? reports : nullptr;
#if NORVES_BUILD_DEVELOPMENT
        // LaunchApplication がログを開くときの作業ディレクトリを基準にする。
        const auto *logFileName = config.LogFileName.empty() ? TEXT("Game.log") : config.LogFileName.c_str();
        const auto alternateName = MakeAlternateLogName(logFileName);
        const auto currentPath = ResolveLogPath(logFileName);
        const auto alternatePath = ResolveLogPath(alternateName.c_str());
        const auto session = Diagnostics::BeginCrashSession(directory,
            Platform::IsAbsolutePath(currentPath) ? currentPath.c_str() : "",
            Platform::IsAbsolutePath(alternatePath) ? alternatePath.c_str() : nullptr);
        if (session.bUseAlternateLog)
        {
            config.LogFileName = alternateName;
        }
#else
        const auto session = Diagnostics::BeginCrashSession(directory, nullptr, nullptr);
#endif
        bSessionRecorded = session.bRecorded;
    }

    const int result = Boot::LaunchApplication(config);
    if (bSessionRecorded)
    {
        Diagnostics::EndCrashSession();
    }
    Diagnostics::ShutdownCrashReporter();
    return result;
}
