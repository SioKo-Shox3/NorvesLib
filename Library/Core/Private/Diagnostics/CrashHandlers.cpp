// 異常終了を捉えて報告を残し、起動中の描画エラーは起動結果に応じて報告する。
#include "Diagnostics/CrashHandlers.h"

#include "Boot/BootConfig.h"
#include "Diagnostics/CrashBreadcrumbs.h"
#include "Diagnostics/CrashReporter.h"
#include "Diagnostics/CrashSession.h"
#include "Platform/PlatformCrash.h"
#include "Platform/PlatformDialog.h"
#include "Platform/PlatformString.h"
#include "Thread/Atomic.h"
#include "Thread/Thread.h"

#include <exception>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        constinit Thread::Atomic<bool> g_bInstallAttempted{false};
        constinit Thread::Atomic<bool> g_bInstalled{false};

        // Platform が最初に異常を捉えたスレッドだけを通す。平常時の窓とは領域を共有しない。
        constexpr uint32_t DirectoryBytes = 3 * CrashPathChars;
        constinit char g_crashDirectory[DirectoryBytes]{};
        constinit char g_exceptionWhat[1024]{};

        template<size_t N>
        void CopyText(char (&out)[N], const char* text) noexcept
        {
            size_t i = 0;
            while (text && i + 1 < N && text[i])
            {
                out[i] = text[i];
                ++i;
            }
            out[i] = '\0';
        }

        bool WriteReport(CrashKind kind, const char* reason, const CrashExceptionInfo* info = nullptr) noexcept
        {
            if (!g_bInstalled.Load() || !ReportFatal(kind, reason, info))
            {
                return false;
            }
            MarkCrashSessionReported(GetLastCrashReportDirectory());
            return true;
        }

        struct DialogRequest
        {
            const char* Title;
            const char* Message;
            const char* Directory;
        };

        const char* GetReportDirectoryUtf8(char (&out)[DirectoryBytes]) noexcept
        {
            const wchar_t* path = GetLastCrashReportDirectory();
            return Platform::WideToUtf8ForCrash(path, CrashPathChars, out, sizeof(out)) ? out : nullptr;
        }

        void ShowDialog(void* context) noexcept
        {
            const auto& request = *static_cast<const DialogRequest*>(context);
            try
            {
                Platform::ShowFatalErrorDialog(request.Title, request.Message, request.Directory);
            }
            catch (...)
            {
                // 窓の文字列を確保できなくても、終了処理で再び異常を報告しない。
            }
        }

        void HandleCrash(CrashKind kind, const char* reason, const CrashExceptionInfo* info = nullptr) noexcept
        {
            const bool bWritten = WriteReport(kind, reason, info);
            if (!IsCrashDialogSuppressed())
            {
                DialogRequest request{"エラー", "予期しないエラーでゲームを終了します。",
                                      bWritten ? GetReportDirectoryUtf8(g_crashDirectory) : nullptr};
                // 補助スレッドを作れなくても、異常が起きたスレッドでは窓を出さない。
                Platform::RunOnCrashHelperThread(ShowDialog, &request);
            }
        }

        void OnUnhandledException(const void* ptrs, uint32_t threadId) noexcept
        {
            CrashExceptionInfo info{};
            info.PlatformExceptionPointers = ptrs;
            info.ThreadId = threadId;
            HandleCrash(CrashKind::Crash, "unhandled_exception", &info);
        }

        void OnTerminate() noexcept
        {
            CrashExceptionInfo info{};
            if (const auto exception = std::current_exception())
            {
                try
                {
                    std::rethrow_exception(exception);
                }
                catch (const std::exception& ex)
                {
                    CopyText(g_exceptionWhat, ex.what());
                    info.What = g_exceptionWhat;
                }
                catch (...)
                {
                    info.What = "non_std_exception";
                }
            }
            HandleCrash(CrashKind::Terminate, "std_terminate", &info);
        }

        void OnAbortSignal() noexcept
        {
            HandleCrash(CrashKind::Abort, "abort");
        }

        void OnPureCall() noexcept
        {
            HandleCrash(CrashKind::Crash, "pure_virtual_call");
        }

        void OnInvalidParameter() noexcept
        {
            HandleCrash(CrashKind::Crash, "invalid_parameter");
        }

        struct PendingRenderFatal
        {
            bool bPending;
            CrashKind Kind;
            char Message[512];
        };

        constinit Thread::Atomic<bool> g_bStartupLocked{false};
        constinit bool g_bStarting = false;
        constinit char g_startupReason[512]{};
        constinit PendingRenderFatal g_pending{};

        // 起動区間の切り替えと固定長の記録だけを排他する。報告中や異常終了のハンドラでは待たない。
        struct StartupGuard
        {
            StartupGuard() noexcept
            {
                bool expected = false;
                while (!g_bStartupLocked.CompareExchangeWeak(
                    expected, true, std::memory_order_acquire, std::memory_order_relaxed))
                {
                    expected = false;
                }
            }

            StartupGuard(const StartupGuard&) = delete;
            StartupGuard& operator=(const StartupGuard&) = delete;

            ~StartupGuard()
            {
                g_bStartupLocked.Store(false, std::memory_order_release);
            }
        };

        void RememberReasonLocked(const char* reason) noexcept
        {
            if (!g_startupReason[0] && reason && reason[0])
            {
                CopyText(g_startupReason, reason);
            }
        }
    } // namespace

    bool InstallHandlers() noexcept
    {
        if (g_bInstallAttempted.Exchange(true) || Platform::IsCrashDebuggerAttached())
        {
            return false;
        }

        try
        {
            Container::WideString name;
            Platform::Utf8ToWide(Boot::ResolveUserDataFolderName(Boot::BootConfig{}), name);
            SetCrashFallbackFolderName(name.c_str());
        }
        catch (...)
        {
            // 実行ファイル名を取得できない場合も共通の退避先で報告できる。
            SetCrashFallbackFolderName(nullptr);
        }

        // ダンプ専用スレッドを作れない場合も report.txt は書ける。
        InitializeCrashReporter();
        constexpr Platform::CrashHandlerCallbacks callbacks{
            OnUnhandledException, OnTerminate, OnAbortSignal, OnPureCall, OnInvalidParameter};
        if (!Platform::InstallCrashProcessHandlers(callbacks))
        {
            return false;
        }

        Platform::InstallCrashThreadHandlers();
        RegisterCrashThreadName(Platform::GetCrashCurrentThreadId(), "GameThread");
        Thread::Thread::SetStartHook(Platform::InstallCrashThreadHandlers);
        Thread::Thread::SetNameHook(RegisterCrashThreadName);
        g_bInstalled.Store(true);
        return true;
    }

    bool AreCrashHandlersInstalled() noexcept
    {
        return g_bInstalled.Load();
    }

    void ReportRenderFatal(bool bGpuLost, const char* message) noexcept
    {
        const CrashKind kind = bGpuLost ? CrashKind::GpuLost : CrashKind::FatalRender;
        {
            StartupGuard guard;
            if (g_bStarting)
            {
                RememberReasonLocked(message);
                if (!g_pending.bPending)
                {
                    g_pending.bPending = true;
                    g_pending.Kind = kind;
                    CopyText(g_pending.Message, message);
                }
                return;
            }
        }
        WriteReport(kind, message);
    }

    void BeginStartupPhase() noexcept
    {
        StartupGuard guard;
        g_startupReason[0] = '\0';
        g_pending.bPending = false;
        g_bStarting = true;
    }

    void EndStartupPhase(bool bSucceeded) noexcept
    {
        PendingRenderFatal pending;
        {
            StartupGuard guard;
            g_bStarting = false;
            pending = g_pending;
            g_pending.bPending = false;
        }
        if (bSucceeded && pending.bPending)
        {
            WriteReport(pending.Kind, pending.Message);
        }
    }

    void SetStartupFailureReason(const char* reason) noexcept
    {
        StartupGuard guard;
        RememberReasonLocked(reason);
    }

    bool ReportStartupFailure(const char* fallbackReason) noexcept
    {
        char reason[sizeof(g_startupReason)];
        {
            StartupGuard guard;
            CopyText(reason, g_startupReason);
        }
        return WriteReport(CrashKind::StartupFailure, reason[0] ? reason : fallbackReason);
    }

    void ShowFatalErrorDialogWithReport(const char* titleUtf8, const char* messageUtf8) noexcept
    {
        char directory[DirectoryBytes];
        DialogRequest request{titleUtf8, messageUtf8, GetReportDirectoryUtf8(directory)};
        if (!Platform::RunOnCrashHelperThread(ShowDialog, &request))
        {
            ShowDialog(&request);
        }
    }
} // namespace NorvesLib::Core::Diagnostics
