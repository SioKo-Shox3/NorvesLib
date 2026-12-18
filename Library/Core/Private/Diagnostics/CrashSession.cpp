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

        void ParseSession(StringView text, PreviousSessionInfo& info)
        {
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
                    info.State = ParseState(value);
                }
                else if (key == StringView("build"))
                {
                    CopyField(info.BuildId, value);
                }
                else if (key == StringView("pid"))
                {
                    uint32_t pid = 0;
                    const auto parsed = std::from_chars(value.begin(), value.end(), pid);
                    info.ProcessId = parsed.ec == std::errc{} && parsed.ptr == value.end() ? pid : 0;
                }
                else if (key == StringView("log"))
                {
                    info.bHasLogField = true;
                    CopyField(info.LogPath, value);
                    if (!Platform::IsAbsolutePath(info.LogPath))
                    {
                        info.LogPath[0] = '\0';
                    }
                }
                else if (key == StringView("report"))
                {
                    CopyField(info.ReportDirectory, value);
                }
            }
            if (info.State != PreviousSessionState::Reported)
            {
                info.ReportDirectory[0] = '\0';
            }
            if (info.State != PreviousSessionState::Running)
            {
                info.LogPath[0] = '\0';
            }
        }

        struct UnknownExit
        {
            String SessionPath;
            VariableArray<uint8_t> Session;
            VariableArray<uint8_t> Log;
            String LogName;
        };

        Platform::FileErrorKind ReadPreviousSession(const String& reports, UnknownExit& previous)
        {
            previous.SessionPath = Platform::JoinPath(reports, ".session");
            const auto read = Platform::ReadFileBytes(previous.SessionPath, previous.Session, MaxSessionBytes);
            if (read.bSuccess && !previous.Session.empty())
            {
                ParseSession({reinterpret_cast<const char*>(previous.Session.data()), previous.Session.size()}, g_previous);
            }
            return read.Kind;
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
                    return true;
                }
                if (!bAlreadyExists)
                {
                    return false;
                }
            }
            return false;
        }

        // 退避先が変わっても同じ内容を使い、上限超過の印も一度だけ書く。
        void ReadPreviousLog(UnknownExit& exit, const char* currentLogPath)
        {
            const char* logPath = g_previous.bHasLogField ? g_previous.LogPath : currentLogPath;
            if (!currentLogPath || !logPath || !*logPath)
            {
                return;
            }

            const auto read = Platform::ReadFileBytes(logPath, exit.Log, MaxLogBytes);
            if (read.bSuccess)
            {
                const StringView path(logPath);
                const size_t separator = path.find_last_of("\\/:");
                exit.LogName = path.substr(separator == StringView::npos ? 0 : separator + 1);
            }
            else if (read.Kind == Platform::FileErrorKind::TooLarge)
            {
                g_previous.bLogTooLarge = true;
                constexpr char skipped[] = "log_copy=skipped_too_large\n";
                if (exit.Session.back() != '\n')
                {
                    exit.Session.push_back('\n');
                }
                exit.Session.insert(exit.Session.end(), skipped, skipped + sizeof(skipped) - 1);
            }
        }

        bool SaveUnknownExit(const String& reports, const UnknownExit& exit)
        {
            String directory;
            if (!CreateUnknownExitDirectory(reports, directory) ||
                !Platform::WriteFileAtomic(Platform::JoinPath(directory, "session.txt"), exit.Session, false).bSuccess)
            {
                return false;
            }
            if (!exit.LogName.empty())
            {
                const String target = Platform::JoinPath(directory, exit.LogName);
                // 大文字と小文字の違いを含め、session.txt と同名のログで前回の記録を上書きしない。
                if (Platform::PathExists(target) || !Platform::WriteFileAtomic(target, exit.Log, false).bSuccess)
                {
                    return false;
                }
                g_previous.bCopiedLog = true;
            }
            CopyField(g_previous.UnknownExitDirectory, directory);
            return true;
        }

        bool RecordSession(const String& reports, const UnknownExit& exit, Container::Span<const uint8_t> running)
        {
            if (!Platform::CreateDirectories(reports).bSuccess)
            {
                return false;
            }
            // .session の置換だけに失敗した場合、退避済みのファイルは作り直さない。
            if (g_previous.State == PreviousSessionState::Running && !g_previous.UnknownExitDirectory[0] &&
                !SaveUnknownExit(reports, exit))
            {
                return false;
            }

            const String path = Platform::JoinPath(reports, ".session");
            Container::WideString native;
            if (Platform::ToNativePath(path, native) || native.size() >= sizeof(g_sessionPath) / sizeof(wchar_t) ||
                !Platform::WriteFileAtomic(path, running, false).bSuccess)
            {
                return false;
            }
            std::memcpy(g_sessionPath, native.c_str(), (native.size() + 1) * sizeof(wchar_t));
            g_phase.Store(SessionPhase::Running);

            // 退避と今回の記録が両方済んでから、別の場所に残った前回の running だけを消す。
            if (g_previous.State == PreviousSessionState::Running && exit.SessionPath != path)
            {
                try
                {
                    Container::WideString source;
                    if (!Platform::ToNativePath(exit.SessionPath, source) &&
                        !Platform::AreCrashPathsEquivalent(source.c_str(), g_sessionPath))
                    {
                        Platform::DeleteFileIfExists(exit.SessionPath);
                    }
                }
                catch (...)
                {
                    // 古い印を消せなくても、今回の記録は有効なままにする。
                }
            }
            return true;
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
            UnknownExit previous;
            String reports;
            if (reportsDirectory && !Platform::WideToUtf8(reportsDirectory, reports))
            {
                return false;
            }
            // 保存先を取得できなかったときはログの保護用に元の印だけを調べる。
            // 保存先があれば、空のファイルや読み取り失敗を「ファイルなし」と扱わない。
            if (reports.empty() || ReadPreviousSession(reports, previous) == Platform::FileErrorKind::NotFound)
            {
                wchar_t requested[CrashPathChars];
                GetRequestedCrashReportsDirectory(requested);
                String original;
                if (*requested && !Platform::AreCrashPathsEquivalent(requested, reportsDirectory) &&
                    Platform::WideToUtf8(requested, original))
                {
                    ReadPreviousSession(original, previous);
                }
            }
            if (g_previous.State == PreviousSessionState::Running)
            {
                ReadPreviousLog(previous, currentLogPathUtf8);
            }
            if (reports.empty())
            {
                return false;
            }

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

            String running = String(Schema) + "state=running\n" + buildAndPid + "log=";
            const StringView logPath(currentLogPathUtf8 ? currentLogPathUtf8 : "");
            if (!logPath.empty() && logPath.size() < sizeof(g_previous.LogPath) &&
                logPath.find_first_of("\r\n") == StringView::npos)
            {
                running += currentLogPathUtf8;
            }
            running += '\n';
            const Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(running.data()), running.size()};
            if (RecordSession(reports, previous, bytes))
            {
                return true;
            }

            UseCrashFallbackStorage();
            wchar_t fallback[CrashPathChars];
            return GetCrashReportsDirectory(fallback, CrashPathChars) != 0 &&
                   !Platform::AreCrashPathsEquivalent(reportsDirectory, fallback) &&
                   Platform::WideToUtf8(fallback, reports) && RecordSession(reports, previous, bytes);
        }
        catch (...)
        {
            return false;
        }
    }

    bool IsCrashSessionRecorded() noexcept
    {
        const auto phase = g_phase.Load();
        return phase != SessionPhase::NotStarted && phase != SessionPhase::Starting;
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
