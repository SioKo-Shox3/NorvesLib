// 前回の起動の手がかりを保存し、今回の実行中・正常終了・報告済みの状態を .session に記録する。
#include "Diagnostics/CrashSession.h"

#include "Container/StringView.h"
#include "Diagnostics/BuildInfo.h"
#include "Diagnostics/CrashReporter.h"
#include "Platform/PlatformCrash.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Thread/Atomic.h"

#include <charconv>
#include <cstdio>
#include <cstring>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        using Container::String;
        using Container::StringView;
        using Container::VariableArray;

        constexpr size_t MaxSessionBytes = 16 * 1024;
        constexpr size_t MaxLogBytes = 64 * 1024 * 1024;
        constexpr char Schema[] = "schema=norves_crash_session_v1\n";
        constexpr size_t HeaderBytes = 192;

        enum class SessionPhase : uint8_t
        {
            NotStarted,
            Starting,
            Running,
            Ending,
            Clean,
            Reported
        };

        constinit PreviousSessionInfo g_previous{};
        constinit Thread::Atomic<SessionPhase> g_phase{SessionPhase::NotStarted};
        constinit Thread::Atomic<bool> g_bWritingReport{false};
        // 起動時に終了用の文面を作っておき、報告時には末尾にフォルダ名と改行だけを足す。
        constinit wchar_t g_sessionPath[CrashPathChars + 32]{};
        constinit char g_clean[HeaderBytes]{};
        constinit uint32_t g_cleanBytes = 0;
        constinit char g_reported[HeaderBytes + sizeof(PreviousSessionInfo::ReportDirectory)]{};
        constinit uint32_t g_reportPrefixBytes = 0;
        constinit uint32_t g_reportedBytes = 0;

        template<size_t N>
        void CopyField(char (&out)[N], StringView value)
        {
            if (value.size() >= N || value.find('\0') != StringView::npos)
            {
                out[0] = '\0';
                return;
            }
            std::memcpy(out, value.data(), value.size());
            out[value.size()] = '\0';
        }

        PreviousSessionState ParseState(StringView value)
        {
            for (auto state : {PreviousSessionState::Running, PreviousSessionState::Clean, PreviousSessionState::Reported})
            {
                if (value == StringView(ToString(state)))
                {
                    return state;
                }
            }
            return PreviousSessionState::None;
        }

        // log の値が空や不正でも、項目自体があれば true を返す。
        bool ParseSession(StringView text)
        {
            bool bHasLogField = false;
            while (!text.empty())
            {
                const size_t end = text.find('\n');
                StringView line = text.substr(0, end);
                text.remove_prefix(end == StringView::npos ? text.size() : end + 1);
                if (!line.empty() && line.back() == '\r')
                {
                    line.remove_suffix(1);
                }
                const size_t separator = line.find('=');
                if (separator == StringView::npos)
                {
                    continue;
                }
                const StringView key = line.substr(0, separator);
                const StringView value = line.substr(separator + 1);
                if (key == StringView("state"))
                {
                    g_previous.State = ParseState(value);
                }
                else if (key == StringView("build"))
                {
                    CopyField(g_previous.BuildId, value);
                }
                else if (key == StringView("pid"))
                {
                    uint32_t pid = 0;
                    const auto parsed = std::from_chars(value.begin(), value.end(), pid);
                    g_previous.ProcessId = parsed.ec == std::errc{} && parsed.ptr == value.end() ? pid : 0;
                }
                else if (key == StringView("log"))
                {
                    bHasLogField = true;
                    CopyField(g_previous.LogPath, value);
                    if (!Platform::IsAbsolutePath(g_previous.LogPath))
                    {
                        g_previous.LogPath[0] = '\0';
                    }
                }
                else if (key == StringView("report"))
                {
                    CopyField(g_previous.ReportDirectory, value);
                }
            }
            if (g_previous.State != PreviousSessionState::Reported)
            {
                g_previous.ReportDirectory[0] = '\0';
            }
            if (g_previous.State != PreviousSessionState::Running)
            {
                g_previous.LogPath[0] = '\0';
            }
            return bHasLogField;
        }

        bool CreateUnknownExitDirectory(const String& reports, String& directory)
        {
            Platform::CrashLocalTime time{};
            Platform::GetCrashLocalTime(time);
            char name[48]{};
            std::snprintf(name, sizeof(name), "%04d%02d%02d-%02d%02d%02d-unknown-exit",
                          time.Year, time.Month, time.Day, time.Hour, time.Minute, time.Second);
            const String base = Platform::JoinPath(reports, name);
            for (int attempt = 1; attempt <= 9; ++attempt)
            {
                directory = base;
                if (attempt > 1)
                {
                    directory += '-';
                    directory += static_cast<char>('0' + attempt);
                }
                Container::WideString native;
                if (directory.size() >= sizeof(g_previous.UnknownExitDirectory) || Platform::ToNativePath(directory, native))
                {
                    return false;
                }
                bool bAlreadyExists = false;
                if (Platform::CreateCrashDirectory(native.c_str(), bAlreadyExists))
                {
                    CopyField(g_previous.UnknownExitDirectory, directory);
                    return true;
                }
                if (!bAlreadyExists)
                {
                    return false;
                }
            }
            return false;
        }

        void SaveUnknownExit(const String& reports, VariableArray<uint8_t>& session, const char* logPath)
        {
            String directory;
            if (!CreateUnknownExitDirectory(reports, directory))
            {
                return;
            }

            VariableArray<uint8_t> log;
            bool bReadLog = false;
            if (logPath && *logPath)
            {
                const auto read = Platform::ReadFileBytes(logPath, log, MaxLogBytes);
                bReadLog = read.bSuccess;
                if (read.Kind == Platform::FileErrorKind::TooLarge)
                {
                    constexpr char skipped[] = "log_copy=skipped_too_large\n";
                    if (session.back() != '\n')
                    {
                        session.push_back('\n');
                    }
                    session.insert(session.end(), skipped, skipped + sizeof(skipped) - 1);
                }
            }

            Platform::WriteFileAtomic(Platform::JoinPath(directory, "session.txt"), session, false);
            if (bReadLog)
            {
                const StringView path(logPath);
                const size_t separator = path.find_last_of("\\/:");
                const String name = path.substr(separator == StringView::npos ? 0 : separator + 1);
                const String target = Platform::JoinPath(directory, name);
                // 大文字と小文字の違いを含め、session.txt と同名のログで前回の記録を上書きしない。
                if (!Platform::PathExists(target))
                {
                    g_previous.bCopiedLog = Platform::WriteFileAtomic(target, log, false).bSuccess;
                }
            }
        }

        void WriteFinalState(const char* text, uint32_t bytes) noexcept
        {
            if (const auto file = Platform::OpenCrashFileForWrite(g_sessionPath))
            {
                Platform::WriteCrashFile(file, text, bytes);
                Platform::CloseCrashFile(file);
            }
        }

        void WriteReportedState() noexcept
        {
            WriteFinalState(g_reported, g_reportedBytes);
            g_bWritingReport.Store(false);
        }
    } // namespace

    const char* ToString(PreviousSessionState state) noexcept
    {
        switch (state)
        {
        case PreviousSessionState::Clean: return "clean";
        case PreviousSessionState::Running: return "running";
        case PreviousSessionState::Reported: return "reported";
        default: return "none";
        }
    }

    bool BeginCrashSession(const wchar_t* reportsDirectory, const char* currentLogPathUtf8)
    {
        SessionPhase expected = SessionPhase::NotStarted;
        if (!g_phase.CompareExchangeStrong(expected, SessionPhase::Starting))
        {
            return false;
        }

        try
        {
            String reports;
            if (!reportsDirectory || !*reportsDirectory || !Platform::WideToUtf8(reportsDirectory, reports) ||
                !Platform::CreateDirectories(reports).bSuccess)
            {
                return false;
            }
            const String path = Platform::JoinPath(reports, ".session");
            Container::WideString native;
            if (Platform::ToNativePath(path, native) || native.size() >= sizeof(g_sessionPath) / sizeof(wchar_t))
            {
                return false;
            }
            std::memcpy(g_sessionPath, native.c_str(), (native.size() + 1) * sizeof(wchar_t));

            Platform::CrashSystemInfo system{};
            Platform::GetCrashSystemInfo(system);
            char buildAndPid[128]{};
            const int length = std::snprintf(buildAndPid, sizeof(buildAndPid), "build=%s\npid=%u\n",
                                             GetBuildIdString(), system.ProcessId);
            if (length < 0 || static_cast<size_t>(length) >= sizeof(buildAndPid))
            {
                return false;
            }
            const String clean = String(Schema) + "state=clean\n" + buildAndPid;
            const String reported = String(Schema) + "state=reported\n" + buildAndPid + "report=";
            if (clean.size() > HeaderBytes || reported.size() > HeaderBytes)
            {
                return false;
            }
            std::memcpy(g_clean, clean.data(), clean.size());
            std::memcpy(g_reported, reported.data(), reported.size());
            g_cleanBytes = static_cast<uint32_t>(clean.size());
            g_reportPrefixBytes = static_cast<uint32_t>(reported.size());

            VariableArray<uint8_t> session;
            if (Platform::ReadFileBytes(path, session, MaxSessionBytes).bSuccess && !session.empty())
            {
                const bool bHasLogField = ParseSession({reinterpret_cast<const char*>(session.data()), session.size()});
                if (g_previous.State == PreviousSessionState::Running)
                {
                    const char* logPath = currentLogPathUtf8 && bHasLogField ? g_previous.LogPath : currentLogPathUtf8;
                    SaveUnknownExit(reports, session, logPath);
                }
            }

            String running = String(Schema) + "state=running\n" + buildAndPid;
            const StringView logPath(currentLogPathUtf8 ? currentLogPathUtf8 : "");
            if (!logPath.empty() && logPath.size() < sizeof(g_previous.LogPath) &&
                logPath.find_first_of("\r\n") == StringView::npos)
            {
                running += "log=";
                running += currentLogPathUtf8;
                running += '\n';
            }
            const Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(running.data()), running.size()};
            if (!Platform::WriteFileAtomic(path, bytes, false).bSuccess)
            {
                return false;
            }
            g_phase.Store(SessionPhase::Running);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    const PreviousSessionInfo& GetPreviousCrashSession() noexcept
    {
        return g_previous;
    }

    void MarkCrashSessionReported(const wchar_t* reportDirectory) noexcept
    {
        const auto phase = g_phase.Load();
        if (phase == SessionPhase::NotStarted || phase == SessionPhase::Starting || g_bWritingReport.Exchange(true))
        {
            return;
        }

        // 同時に呼ばれた場合は待たずに戻り、変換が終わってから終了処理に公開する。
        const uint32_t bytes = Platform::WideToUtf8ForCrash(reportDirectory, CrashPathChars,
            g_reported + g_reportPrefixBytes, sizeof(PreviousSessionInfo::ReportDirectory));
        g_reportedBytes = g_reportPrefixBytes + bytes;
        g_reported[g_reportedBytes++] = '\n';
        if (g_phase.Exchange(SessionPhase::Reported) != SessionPhase::Ending)
        {
            WriteReportedState();
        }
    }

    void EndCrashSession() noexcept
    {
        SessionPhase expected = SessionPhase::Running;
        if (!g_phase.CompareExchangeStrong(expected, SessionPhase::Ending))
        {
            return;
        }
        WriteFinalState(g_clean, g_cleanBytes);
        // clean の書き込み中に届いた報告は、ファイルを閉じたこのスレッドが書き直す。
        expected = SessionPhase::Ending;
        if (!g_phase.CompareExchangeStrong(expected, SessionPhase::Clean))
        {
            WriteReportedState();
        }
    }
} // namespace NorvesLib::Core::Diagnostics
