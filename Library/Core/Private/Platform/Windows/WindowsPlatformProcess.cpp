#include "Platform/PlatformProcess.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Container/VariableArray.h"

#include <chrono>
#include <cstddef>
#include <cwchar>
#include <utility>
#include <Windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace NorvesLib::Core::Platform
{

    Container::String GetExecutablePath()
    {
        constexpr DWORD maxBufferSize = 32768;
        DWORD bufferSize = 260;
        Container::VariableArray<wchar_t> buffer(bufferSize);
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), bufferSize);
            if (length == 0)
            {
                return {};
            }
            if (length < bufferSize)
            {
                Container::String path;
                if (!WideToUtf8(buffer.data(), length, path))
                {
                    return {};
                }
                return path;
            }
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bufferSize == maxBufferSize)
            {
                return {};
            }

            bufferSize = bufferSize < maxBufferSize / 2 ? bufferSize * 2 : maxBufferSize;
            buffer.resize(bufferSize);
        }
    }

    bool SetWorkingDirectory(const Container::String& path)
    {
        uint32_t error;
        return SetWorkingDirectory(path, error);
    }

    bool SetWorkingDirectory(const Container::String& path, uint32_t& outError)
    {
        if (path.empty())
        {
            outError = ERROR_INVALID_NAME;
            return false;
        }

        Container::WideString widePath;
        if (!Utf8ToWide(path, widePath))
        {
            outError = ERROR_NO_UNICODE_TRANSLATION;
            return false;
        }
        for (wchar_t& value : widePath)
        {
            if (value == L'/')
            {
                value = L'\\';
            }
        }
        if (SetCurrentDirectoryW(widePath.c_str()))
        {
            outError = ERROR_SUCCESS;
            return true;
        }

        outError = GetLastError();
        constexpr DWORD directoryLengthLimit = MAX_PATH - 1;
        if (outError != ERROR_FILENAME_EXCED_RANGE && widePath.size() < directoryLengthLimit)
        {
            return false;
        }
        Container::WideString native;
        const uint32_t pathError = ToNativePath(path, native);
        if (pathError != ERROR_SUCCESS)
        {
            if (pathError == ERROR_FILENAME_EXCED_RANGE)
            {
                outError = pathError;
            }
            return false;
        }
        Container::VariableArray<wchar_t> buffer(MAX_PATH);
        DWORD length;
        for (;;)
        {
            length = GetShortPathNameW(native.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0)
            {
                return false;
            }
            if (length < buffer.size())
            {
                break;
            }
            buffer.resize(length);
        }

        Container::WideString shortPath;
        shortPath.append(buffer.data(), length);
        if (_wcsnicmp(shortPath.c_str(), L"\\\\?\\UNC\\", 8) == 0)
        {
            shortPath.replace(0, 8, L"\\\\");
        }
        else if (shortPath.size() >= 7 && shortPath[5] == L':' && shortPath[6] == L'\\' &&
            std::wcsncmp(shortPath.c_str(), L"\\\\?\\", 4) == 0)
        {
            shortPath.replace(0, 4, {});
        }

        if (shortPath.size() >= directoryLengthLimit)
        {
            outError = ERROR_FILENAME_EXCED_RANGE;
            return false;
        }
        if (!SetCurrentDirectoryW(shortPath.c_str()))
        {
            return false;
        }
        outError = ERROR_SUCCESS;
        return true;
    }

    Container::String GetExecutableDirectory()
    {
        Container::String execPath = GetExecutablePath();
        if (execPath.empty())
        {
            return Container::String{};
        }

        // バックスラッシュを優先して検索し、なければスラッシュで試みる
        Container::String::size_type pos = execPath.FindLast('\\');
        if (pos == Container::String::npos)
        {
            pos = execPath.FindLast('/');
        }
        if (pos == Container::String::npos)
        {
            return Container::String{};
        }
        return execPath.Substring(0, pos);
    }

    namespace
    {
        void AppendArgument(Container::String& commandLine, const Container::String& argument)
        {
            bool bQuote = argument.empty();
            for (char ch : argument)
            {
                if (ch == ' ' || ch == '\t' || ch == '"')
                {
                    bQuote = true;
                    break;
                }
            }
            if (!bQuote)
            {
                commandLine.append(argument);
                return;
            }

            commandLine.push_back('"');
            size_t slashes = 0;
            for (char ch : argument)
            {
                if (ch == '\\')
                {
                    ++slashes;
                    continue;
                }

                // 引数中の引用符の前には逆斜線を 2n+1 本、それ以外には n 本置く。
                commandLine.append(ch == '"' ? slashes * 2 + 1 : slashes, '\\');
                commandLine.push_back(ch);
                slashes = 0;
            }
            // 閉じる引用符の直前では末尾の逆斜線を倍にする。
            commandLine.append(slashes * 2, '\\');
            commandLine.push_back('"');
        }

        // 起動に使う親側のハンドルと属性一覧を、失敗時もまとめて解放する。
        struct ProcessStartupResources
        {
            HANDLE Handles[2] = {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
            Container::VariableArray<std::max_align_t> AttributeStorage;
            LPPROC_THREAD_ATTRIBUTE_LIST Attributes = nullptr;

            ProcessStartupResources() = default;
            ProcessStartupResources(const ProcessStartupResources&) = delete;
            ProcessStartupResources& operator=(const ProcessStartupResources&) = delete;

            ~ProcessStartupResources()
            {
                if (Attributes)
                {
                    DeleteProcThreadAttributeList(Attributes);
                }
                for (HANDLE handle : Handles)
                {
                    if (handle != INVALID_HANDLE_VALUE)
                    {
                        CloseHandle(handle);
                    }
                }
            }

            DWORD Initialize(const Container::WideString& outputPath, STARTUPINFOEXW& startup)
            {
                SECURITY_ATTRIBUTES security = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
                Handles[0] = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (Handles[0] == INVALID_HANDLE_VALUE)
                {
                    return GetLastError();
                }
                Handles[1] = CreateFileW(outputPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    &security, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (Handles[1] == INVALID_HANDLE_VALUE)
                {
                    return GetLastError();
                }

                // 最初の呼び出しでは必要なバイト数だけを取得する。
                SIZE_T bytes = 0;
                InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
                if (bytes == 0)
                {
                    return GetLastError();
                }
                constexpr size_t unit = sizeof(std::max_align_t);
                AttributeStorage.resize((bytes + unit - 1) / unit);
                auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttributeStorage.data());
                if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
                {
                    return GetLastError();
                }
                Attributes = attributes;
                if (!UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                    Handles, sizeof(Handles), nullptr, nullptr))
                {
                    return GetLastError();
                }

                startup.lpAttributeList = Attributes;
                startup.StartupInfo.cb = sizeof(startup);
                startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                startup.StartupInfo.hStdInput = Handles[0];
                startup.StartupInfo.hStdOutput = Handles[1];
                startup.StartupInfo.hStdError = Handles[1];
                return ERROR_SUCCESS;
            }
        };
    } // namespace

    ProcessHandle::~ProcessHandle()
    {
        Reset();
    }

    ProcessHandle::ProcessHandle(ProcessHandle&& other) noexcept
    {
        *this = std::move(other);
    }

    ProcessHandle& ProcessHandle::operator=(ProcessHandle&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_Handle = std::exchange(other.m_Handle, nullptr);
            m_ProcessId = std::exchange(other.m_ProcessId, 0);
            m_ExitCode = std::exchange(other.m_ExitCode, 0);
            m_bExited = std::exchange(other.m_bExited, false);
        }
        return *this;
    }

    void ProcessHandle::Reset() noexcept
    {
        if (IsValid())
        {
            CloseHandle(m_Handle);
            m_Handle = nullptr;
        }
        m_ProcessId = 0;
        m_ExitCode = 0;
        m_bExited = false;
    }

    Container::String BuildProcessCommandLine(const Container::String& executablePath,
        Container::Span<const Container::String> arguments)
    {
        Container::String commandLine;
        AppendArgument(commandLine, executablePath);
        for (const auto& argument : arguments)
        {
            commandLine.push_back(' ');
            AppendArgument(commandLine, argument);
        }
        return commandLine;
    }

    ProcessHandle SpawnProcess(const Container::String& executablePath, Container::Span<const Container::String> arguments,
        const Container::String& workingDirectory, const Container::String& outputFilePath, uint32_t* pOutError)
    {
        const auto fail = [pOutError](DWORD error)
        {
            if (pOutError)
            {
                *pOutError = error;
            }
            return ProcessHandle{};
        };

        // Win32 に渡す途中でパスや引数が切り詰められるのを防ぐ。
        if (executablePath.empty() || outputFilePath.empty() || executablePath.find('\0') != Container::String::npos ||
            workingDirectory.find('\0') != Container::String::npos || outputFilePath.find('\0') != Container::String::npos)
        {
            return fail(ERROR_INVALID_NAME);
        }
        for (const auto& argument : arguments)
        {
            if (argument.find('\0') != Container::String::npos)
            {
                return fail(ERROR_INVALID_PARAMETER);
            }
        }

        Container::WideString executable, commandLine, directory, outputPath;
        if (!Utf8ToWide(executablePath, executable) ||
            !Utf8ToWide(BuildProcessCommandLine(executablePath, arguments), commandLine) ||
            !Utf8ToWide(workingDirectory, directory) || !Utf8ToWide(outputFilePath, outputPath))
        {
            return fail(ERROR_NO_UNICODE_TRANSLATION);
        }

        ProcessStartupResources resources;
        STARTUPINFOEXW startup = {};
        const DWORD error = resources.Initialize(outputPath, startup);
        if (error != ERROR_SUCCESS)
        {
            return fail(error);
        }

        PROCESS_INFORMATION info = {};
        constexpr DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
        // CreateProcessW はコマンドラインを書き換えるため、書き込み可能な先頭ポインタを渡す。
        if (!CreateProcessW(executable.c_str(), commandLine.begin(), nullptr, nullptr, TRUE, flags, nullptr,
            directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &info))
        {
            return fail(GetLastError());
        }

        CloseHandle(info.hThread);
        ProcessHandle process;
        process.m_Handle = info.hProcess;
        process.m_ProcessId = info.dwProcessId;
        if (pOutError)
        {
            *pOutError = ERROR_SUCCESS;
        }
        return process;
    }

    ProcessPollResult PollProcess(ProcessHandle& process)
    {
        if (!process.IsValid())
        {
            return {ProcessPollStatus::Failed, 0, ERROR_INVALID_HANDLE};
        }
        if (process.m_bExited)
        {
            return {ProcessPollStatus::Exited, process.m_ExitCode, 0};
        }

        const DWORD wait = WaitForSingleObject(process.m_Handle, 0);
        if (wait == WAIT_TIMEOUT)
        {
            return {ProcessPollStatus::Running, 0, 0};
        }
        if (wait != WAIT_OBJECT_0)
        {
            return {ProcessPollStatus::Failed, 0, GetLastError()};
        }

        DWORD exitCode = 0;
        if (!GetExitCodeProcess(process.m_Handle, &exitCode))
        {
            return {ProcessPollStatus::Failed, 0, GetLastError()};
        }
        process.m_ExitCode = exitCode;
        process.m_bExited = true;
        return {ProcessPollStatus::Exited, exitCode, 0};
    }

    bool TerminateProcess(ProcessHandle& process, uint32_t exitCode)
    {
        const ProcessPollStatus status = PollProcess(process).Status;
        if (status != ProcessPollStatus::Running)
        {
            return status == ProcessPollStatus::Exited;
        }
        if (::TerminateProcess(process.m_Handle, exitCode))
        {
            return true;
        }
        // 状態の照会と停止要求の間に子が終了した場合も成功とする。
        return PollProcess(process).Status == ProcessPollStatus::Exited;
    }

    namespace
    {
        int64_t SteadyClockNanoseconds()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    void PreciseSleepUntil(int64_t targetNanoseconds, int64_t spinTailNanoseconds)
    {
        const int64_t now = SteadyClockNanoseconds();
        if (targetNanoseconds <= now)
        {
            return;
        }

        constexpr int64_t MaxWaitNanoseconds = 1'000'000'000;
        if (now <= INT64_MAX - MaxWaitNanoseconds && targetNanoseconds > now + MaxWaitNanoseconds)
        {
            targetNanoseconds = now + MaxWaitNanoseconds;
        }

        const int64_t spin = spinTailNanoseconds < 0 ? 0 : spinTailNanoseconds;
        const int64_t sleep = targetNanoseconds - now - spin;
        if (sleep >= 100)
        {
            HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (!timer)
            {
                timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
            }

            bool bWaited = false;
            if (timer)
            {
                // 相対時刻は 100 ナノ秒単位の負の値で指定する。
                LARGE_INTEGER dueTime = {};
                dueTime.QuadPart = -(sleep / 100);
                if (SetWaitableTimer(timer, &dueTime, 0, nullptr, nullptr, FALSE))
                {
                    bWaited = WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
                }
                CloseHandle(timer);
            }
            if (!bWaited)
            {
                Sleep(static_cast<DWORD>(sleep / 1'000'000));
            }
        }

        while (SteadyClockNanoseconds() < targetNanoseconds)
        {
            YieldProcessor();
        }
    }

    bool WaitForPlatformMessages(uint32_t timeoutMilliseconds)
    {
        return MsgWaitForMultipleObjectsEx(0, nullptr, timeoutMilliseconds, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0;
    }

} // namespace NorvesLib::Core::Platform
