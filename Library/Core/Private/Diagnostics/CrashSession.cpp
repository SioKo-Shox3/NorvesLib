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

        constexpr size_t MaxLogBytes = 64 * 1024 * 1024;
        constexpr char Schema[] = "schema=norves_crash_session_v1\n";
        constexpr size_t HeaderBytes = 256;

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
                else if (key == StringView("start"))
                {
                    uint64_t start = 0;
                    const auto parsed = std::from_chars(value.begin(), value.end(), start);
                    info.StartTime = parsed.ec == std::errc{} && parsed.ptr == value.end() ? start : 0;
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

        struct SessionCandidate
        {
            String Path;
            PreviousSessionInfo Info;
            VariableArray<uint8_t> Bytes;
        };

        bool IsSameFile(const String& first, const String& second)
        {
            Container::WideString firstPath, secondPath;
            return !first.empty() && !second.empty() && !Platform::ToNativePath(first, firstPath) &&
                   !Platform::ToNativePath(second, secondPath) &&
                   Platform::AreCrashPathsEquivalent(firstPath.c_str(), secondPath.c_str());
        }

        String SessionPath(const wchar_t* directory)
        {
            String reports;
            if (!*directory || !Platform::WideToUtf8(directory, reports))
            {
                return {};
            }
            return Platform::JoinPath(reports, ".session");
        }

        enum class SessionReadResult : uint8_t
        {
            Missing,
            Read,
            Unreadable
        };

        SessionReadResult ReadSession(SessionCandidate& candidate)
        {
            const auto read = Platform::ReadFileBytes(candidate.Path, candidate.Bytes, MaxSessionBytes);
            if (!read.bSuccess)
            {
                return read.Kind == Platform::FileErrorKind::NotFound ? SessionReadResult::Missing : SessionReadResult::Unreadable;
            }
            if (!candidate.Bytes.empty())
            {
                ParseSession({reinterpret_cast<const char*>(candidate.Bytes.data()), candidate.Bytes.size()}, candidate.Info);
            }
            return SessionReadResult::Read;
        }

        struct UnknownExit
        {
            VariableArray<uint8_t> Session;
            VariableArray<uint8_t> Log;
            String LogName;
            bool bLogRequired = false;
        };

        // 片方が読めなくても、もう片方に有効な印があれば退避に使う。戻り値は前回を判定できたかどうか。
        bool ReadPreviousSession(UnknownExit& previous)
        {
            wchar_t requested[CrashPathChars], fallback[CrashPathChars];
            GetRequestedCrashReportsDirectory(requested);
            GetCrashFallbackReportsDirectory(fallback);

            bool bComparisonFailed = false;
            const auto isSameSession = [&](const String& requestedPath, const String& fallbackPath)
            {
                try
                {
                    return IsSameFile(requestedPath, fallbackPath);
                }
                catch (...)
                {
                    // 同じファイルと確認できなければ、一時フォルダの印も読む。
                    bComparisonFailed = true;
                    return false;
                }
            };
            const auto readCandidate = [&](const wchar_t* directory, SessionCandidate& candidate, const String* requestedPath)
            {
                if (!*directory)
                {
                    return SessionReadResult::Missing;
                }
                try
                {
                    candidate.Path = SessionPath(directory);
                    if (requestedPath && isSameSession(*requestedPath, candidate.Path))
                    {
                        return SessionReadResult::Missing;
                    }
                    return ReadSession(candidate);
                }
                catch (...)
                {
                    candidate.Path.clear();
                    candidate.Info = {};
                    candidate.Bytes.clear();
                    return SessionReadResult::Unreadable;
                }
            };

            SessionCandidate primary, temp;
            const auto primaryRead = readCandidate(requested, primary, nullptr);
            const auto tempRead = readCandidate(fallback, temp, &primary.Path);

            // 旧形式同士でも running を優先する。両方が running で開始時刻も同じなら指定先を使う。
            const bool bPreferTemp = temp.Info.State != PreviousSessionState::None &&
                (primary.Info.State == PreviousSessionState::None || temp.Info.StartTime > primary.Info.StartTime ||
                 (temp.Info.StartTime == primary.Info.StartTime && temp.Info.State == PreviousSessionState::Running &&
                  primary.Info.State != PreviousSessionState::Running));
            auto& selected = bPreferTemp ? temp : primary;
            g_previous = selected.Info;
            previous.Session.swap(selected.Bytes);

            if (bComparisonFailed || primaryRead == SessionReadResult::Unreadable || tempRead == SessionReadResult::Unreadable)
            {
                return false;
            }
            // 有効な印が無い場合、どちらにも .session が無いときだけ前回の記録が無いと判断できる。
            return g_previous.State != PreviousSessionState::None ||
                   (primaryRead == SessionReadResult::Missing && tempRead == SessionReadResult::Missing);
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

        bool IsValidLogPath(const char* path, size_t prefixBytes)
        {
            const StringView value(path ? path : "");
            // log= までの本文とパスに、行末の改行 1 バイトを加える。
            return !value.empty() && prefixBytes + value.size() + 1 <= MaxSessionBytes &&
                   value.find_first_of("\r\n") == StringView::npos;
        }

        // 退避先が変わっても同じ内容を使い、上限超過の印も一度だけ書く。
        void ReadPreviousLog(UnknownExit& exit, const char* logPath)
        {
            // 属性の取得やログの読み取りを拒否されても、ファイルが無いとは限らない。
            exit.bLogRequired = true;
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
            else if (read.Kind == Platform::FileErrorKind::NotFound || Platform::DirectoryExists(logPath))
            {
                exit.bLogRequired = false;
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

        // 終了時に時刻を取り直したり、文字列を組み立てたりせずに済むよう、3 状態の共通部分を起動時に作る。
        String PrepareSessionHeaders(uint64_t startTime)
        {
            Platform::CrashSystemInfo system{};
            Platform::GetCrashSystemInfo(system);
            char fields[160]{};
            const int length = std::snprintf(fields, sizeof(fields), "build=%s\npid=%u\nstart=%llu\n",
                                             GetBuildIdString(), system.ProcessId, static_cast<unsigned long long>(startTime));
            if (length < 0 || static_cast<size_t>(length) >= sizeof(fields))
            {
                return {};
            }
            const String clean = String(Schema) + "state=clean\n" + fields;
            const String reported = String(Schema) + "state=reported\n" + fields + "report=";
            if (clean.size() > HeaderBytes || reported.size() > HeaderBytes)
            {
                return {};
            }
            std::memcpy(g_clean, clean.data(), clean.size());
            std::memcpy(g_reported, reported.data(), reported.size());
            g_cleanBytes = static_cast<uint32_t>(clean.size());
            g_reportPrefixBytes = static_cast<uint32_t>(reported.size());
            return String(Schema) + "state=running\n" + fields + "log=";
        }

        bool PrepareSessionDirectory(const wchar_t* directory, const UnknownExit& previous, String& reports)
        {
            if (!Platform::WideToUtf8(directory, reports) || !Platform::CreateDirectories(reports).bSuccess)
            {
                return false;
            }
            // 保存先を切り替えたときも、今回の .session を書く前に同じ内容をそこへ退避する。
            return g_previous.State != PreviousSessionState::Running || SaveUnknownExit(reports, previous);
        }

        bool WriteRunning(const String& reports, const String& prefix, const char* logPath)
        {
            const String running = prefix + logPath + '\n';
            const Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(running.data()), running.size()};
            const String path = Platform::JoinPath(reports, ".session");
            Container::WideString native;
            if (Platform::ToNativePath(path, native) || native.size() >= sizeof(g_sessionPath) / sizeof(wchar_t) ||
                !Platform::WriteFileAtomic(path, bytes, false).bSuccess)
            {
                return false;
            }
            std::memcpy(g_sessionPath, native.c_str(), (native.size() + 1) * sizeof(wchar_t));
            g_phase.Store(SessionPhase::Running);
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

    CrashSessionStartResult BeginCrashSession(const wchar_t* reportsDirectory, const char* currentLogPathUtf8,
                                              const char* alternateLogPathUtf8)
    {
        CrashSessionStartResult result;
        SessionPhase expected = SessionPhase::NotStarted;
        if (!g_phase.CompareExchangeStrong(expected, SessionPhase::Starting))
        {
            return result;
        }

        const uint64_t startTime = Platform::GetCrashUtcFileTime();
        UnknownExit previous;
        bool bPreviousSessionKnown = false;
        bool bSameLogFile = false;
        const auto shouldUseAlternateLog = [&](bool bRecorded)
        {
            return currentLogPathUtf8 && (!bPreviousSessionKnown ||
                (bSameLogFile && previous.bLogRequired && (!g_previous.bCopiedLog || !bRecorded)));
        };
        try
        {
            const bool bMarkersKnown = ReadPreviousSession(previous);
            try
            {
                if (g_previous.State == PreviousSessionState::Running && currentLogPathUtf8)
                {
                    // log の項目がない旧形式だけ、今回のパスを前回のログとみなす。
                    const char* logPath = g_previous.bHasLogField ? g_previous.LogPath : currentLogPathUtf8;
                    if (*logPath)
                    {
                        bSameLogFile = IsSameFile(logPath, currentLogPathUtf8);
                        ReadPreviousLog(previous, logPath);
                    }
                }
                bPreviousSessionKnown = bMarkersKnown;
            }
            catch (...)
            {
                // ログの退避が不要とは判断できない。読み取れた印だけを退避する。
                previous.Log.clear();
                previous.LogName.clear();
                previous.bLogRequired = true;
            }

            const String prefix = PrepareSessionHeaders(startTime);
            if (reportsDirectory && *reportsDirectory && !prefix.empty())
            {
                const auto record = [&](const wchar_t* directory)
                {
                    try
                    {
                        String reports;
                        if (!PrepareSessionDirectory(directory, previous, reports))
                        {
                            return false;
                        }

                        // .session には、この書き込みが成功した場合に開くログのパスを残す。
                        const char* path = shouldUseAlternateLog(true) ? alternateLogPathUtf8 : currentLogPathUtf8;
                        return WriteRunning(reports, prefix, IsValidLogPath(path, prefix.size()) ? path : "");
                    }
                    catch (...)
                    {
                        return false;
                    }
                };

                result.bRecorded = record(reportsDirectory);
                if (!result.bRecorded)
                {
                    UseCrashFallbackStorage();
                    wchar_t fallback[CrashPathChars];
                    if (GetCrashReportsDirectory(fallback, CrashPathChars) &&
                        !Platform::AreCrashPathsEquivalent(reportsDirectory, fallback))
                    {
                        result.bRecorded = record(fallback);
                    }
                }
            }
        }
        catch (...)
        {
            // 記録できなくても、前回のログを上書きしないようにする。
        }
        result.bPreviousLogSaved = !previous.bLogRequired || g_previous.bCopiedLog;
        result.bUseAlternateLog = shouldUseAlternateLog(result.bRecorded);
        return result;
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
