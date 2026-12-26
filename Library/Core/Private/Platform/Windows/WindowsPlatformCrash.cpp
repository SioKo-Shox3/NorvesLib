// クラッシュ報告に使う Windows 固有の処理を実装する。
#pragma comment(lib, "dbghelp.lib")

#include "Platform/PlatformCrash.h"

#include <csignal>
#include <cstdlib>
#include <exception>
#include <intrin.h>

#include <Windows.h>
#include <DbgHelp.h>
#include <winternl.h>

namespace NorvesLib::Core::Platform
{
    namespace
    {
        constexpr uint32_t CrashPathChars = 1024;
        constexpr uint32_t DumpCommentBytes = 512;
        constexpr uint32_t AcpBufferChars = 2048;

        template <typename CharType>
        uint32_t BoundedLength(const CharType* src, uint32_t limit) noexcept
        {
            uint32_t length = 0;
            while (length < limit && src[length] != 0)
            {
                ++length;
            }
            return length;
        }

        template <typename CharType>
        uint32_t CopyTerminated(const CharType* src, CharType* out, uint32_t capacity) noexcept
        {
            const uint32_t length = src ? BoundedLength(src, capacity - 1) : 0;
            for (uint32_t i = 0; i < length; ++i)
            {
                out[i] = src[i];
            }
            out[length] = 0;
            return length;
        }

        bool IsPathSeparator(wchar_t ch) noexcept
        {
            return ch == L'\\' || ch == L'/';
        }

        uint32_t SkipPathComponent(const wchar_t* path, uint32_t start) noexcept
        {
            while (IsPathSeparator(path[start]))
            {
                ++start;
            }
            while (path[start] && !IsPathSeparator(path[start]))
            {
                ++start;
            }
            return start;
        }

        uint32_t DirectoryRootLength(const wchar_t* path, uint32_t length) noexcept
        {
            if (length >= 2 && IsPathSeparator(path[0]) && IsPathSeparator(path[1]))
            {
                if (length >= 4 && (path[2] == L'?' || path[2] == L'.') && IsPathSeparator(path[3]))
                {
                    // 拡張パスの UNC 接頭辞、ドライブ、ボリューム名は作成対象から外す。
                    if (length >= 8 && (path[4] == L'U' || path[4] == L'u') &&
                        (path[5] == L'N' || path[5] == L'n') && (path[6] == L'C' || path[6] == L'c') &&
                        IsPathSeparator(path[7]))
                    {
                        const uint32_t serverEnd = SkipPathComponent(path, 8);
                        return SkipPathComponent(path, serverEnd);
                    }
                    return SkipPathComponent(path, 4);
                }

                const uint32_t serverEnd = SkipPathComponent(path, 2);
                return SkipPathComponent(path, serverEnd);
            }

            if (length >= 2 && path[1] == L':')
            {
                return 2;
            }
            return IsPathSeparator(path[0]) ? 1 : 0;
        }

        bool EnsureDirectory(const wchar_t* path) noexcept
        {
            bool bAlreadyExists = false;
            if (CreateCrashDirectory(path, bAlreadyExists) || bAlreadyExists)
            {
                return true;
            }

            // 既存のフォルダでも作成を拒否されることがあるため、属性で確かめる。
            const DWORD attributes = GetFileAttributesW(path);
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }

        uint64_t FileTimeTicks(const FILETIME& time) noexcept
        {
            return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
        }

        uint32_t Utf8SequenceLength(const char* src, uint32_t remaining) noexcept
        {
            const uint32_t lead = static_cast<uint8_t>(src[0]);
            if (lead < 0x80)
            {
                return 1;
            }
            if (lead < 0xC2 || lead > 0xF4)
            {
                return 0;
            }

            const uint32_t width = lead < 0xE0 ? 2 : (lead < 0xF0 ? 3 : 4);
            if (remaining < width)
            {
                return 0;
            }

            uint32_t codePoint = lead & (0x7F >> width);
            for (uint32_t i = 1; i < width; ++i)
            {
                const uint32_t byte = static_cast<uint8_t>(src[i]);
                if ((byte & 0xC0) != 0x80)
                {
                    return 0;
                }
                codePoint = (codePoint << 6) | (byte & 0x3F);
            }

            constexpr uint32_t MinCodePoint[] = {0, 0, 0x80, 0x800, 0x10000};
            if (codePoint < MinCodePoint[width] || (codePoint >= 0xD800 && codePoint <= 0xDFFF) ||
                codePoint > 0x10FFFF)
            {
                return 0;
            }
            return width;
        }

        // 前回の起動で一時フォルダに残した .session を見落とさないよう、
        // 環境変数を調べる順序を RuntimePaths::CollectProcessInputs とそろえる。
        uint32_t ReadTempDirectory(wchar_t* out, uint32_t capacity) noexcept
        {
            constexpr const wchar_t* Names[] = {L"TEMP", L"TMP"};
            wchar_t value[CrashPathChars];
            uint32_t length = 0;
            for (const wchar_t* name : Names)
            {
                if (!GetCrashEnvironmentVariable(name, value, CrashPathChars))
                {
                    continue;
                }

                const DWORD fullLength = GetFullPathNameW(value, capacity, out, nullptr);
                if (fullLength && fullLength < capacity)
                {
                    length = fullLength;
                    break;
                }
            }

            if (!length)
            {
                length = GetTempPathW(capacity, out);
            }
            if (!length || length >= capacity)
            {
                out[0] = L'\0';
                return 0;
            }

            if (out[length - 1] != L'\\')
            {
                if (length + 1 >= capacity)
                {
                    out[0] = L'\0';
                    return 0;
                }
                out[length++] = L'\\';
            }
            out[length] = L'\0';
            return length;
        }

        using NtQueryVirtualMemoryFunction = NTSTATUS(NTAPI*)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
        constexpr ULONG MemoryMappedFilenameInformation = 2;

        struct CrashStartupInfo
        {
            uint32_t m_OsMajor;
            uint32_t m_OsMinor;
            uint32_t m_OsBuild;
            NtQueryVirtualMemoryFunction m_QueryVirtualMemory;
            wchar_t m_TempDirectory[CrashPathChars];
            uint32_t m_TempDirectoryLength;
        };

        struct MappedFilenameBuffer
        {
            UNICODE_STRING m_Name;
            wchar_t m_Storage[CrashPathChars];
        };

        constexpr LONG CrashInfoUninitialized = 0;
        constexpr LONG CrashInfoInitializing = 1;
        constexpr LONG CrashInfoReady = 2;
        volatile LONG GCrashInfoState = CrashInfoUninitialized;
        CrashStartupInfo GCrashStartupInfo{};
        alignas(8) MappedFilenameBuffer GMappedFilename{};

        struct DumpRequest
        {
            wchar_t m_Path[CrashPathChars];
            EXCEPTION_RECORD m_ExceptionRecord;
            alignas(16) CONTEXT m_Context;
            EXCEPTION_POINTERS m_Pointers;
            bool m_HasException;
            DWORD m_ThreadId;
            char m_Comment[DumpCommentBytes];
            DWORD m_CommentBytes;
            CrashDumpResult m_Result;
        };

        constexpr LONG WriterAbsent = 0;
        constexpr LONG WriterStarting = 1;
        constexpr LONG WriterReady = 2;
        constexpr LONG WriterStopping = 3;
        constexpr LONG DumpIdle = 0;
        constexpr LONG DumpInUse = 1;
        constexpr LONG DumpAbandoned = 2;
        // 下位の 2 ビットはスレッド・終了処理・呼び出し元の最大 3 参照を数える。
        constexpr LONG WriterAccepting = 4;

        HANDLE GDumpThread = nullptr;
        HANDLE GDumpRequested = nullptr;
        HANDLE GDumpFinished = nullptr;
        DWORD GDumpThreadId = 0;
        volatile LONG GWriterState = WriterAbsent;
        volatile LONG GWriterReferences = 0;
        volatile LONG GDumpUse = DumpIdle;
        volatile LONG GStopWriter = 0;
        DumpRequest GDumpRequest{};

        LONG ReadInterlocked(volatile LONG& value) noexcept
        {
            return InterlockedCompareExchange(&value, 0, 0);
        }

        void CloseDumpEvents() noexcept
        {
            CloseCrashFile(GDumpRequested);
            CloseCrashFile(GDumpFinished);
            GDumpRequested = nullptr;
            GDumpFinished = nullptr;
        }

        bool AcquireWriterReference() noexcept
        {
            const LONG references = ReadInterlocked(GWriterReferences);
            return (references & WriterAccepting) != 0 &&
                   InterlockedCompareExchange(&GWriterReferences, references + 1, references) == references;
        }

        void ReleaseWriterReference() noexcept
        {
            if (InterlockedDecrement(&GWriterReferences) == 0)
            {
                // 待機中のイベントを閉じず、旧スレッドの要求が終わるまで再初期化も防ぐ。
                CloseDumpEvents();
                InterlockedCompareExchange(&GDumpUse, DumpIdle, DumpAbandoned);
                InterlockedExchange(&GWriterState, WriterAbsent);
            }
        }

        CrashDumpResult WriteDump(DumpRequest& request) noexcept
        {
            const HANDLE file = CreateFileW(request.m_Path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return CrashDumpResult::Failed;
            }

            MINIDUMP_EXCEPTION_INFORMATION exception{};
            exception.ThreadId = request.m_ThreadId;
            exception.ExceptionPointers = request.m_HasException ? &request.m_Pointers : nullptr;
            exception.ClientPointers = FALSE;

            MINIDUMP_USER_STREAM stream{};
            stream.Type = CommentStreamA;
            stream.BufferSize = request.m_CommentBytes;
            stream.Buffer = request.m_Comment;
            MINIDUMP_USER_STREAM_INFORMATION streams{1, &stream};
            constexpr auto dumpType = static_cast<MINIDUMP_TYPE>(
                MiniDumpNormal | MiniDumpWithDataSegs | MiniDumpWithHandleData | MiniDumpWithThreadInfo |
                MiniDumpWithUnloadedModules | MiniDumpWithIndirectlyReferencedMemory);
            const BOOL bWritten = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, dumpType,
                                                    exception.ExceptionPointers ? &exception : nullptr, &streams,
                                                    nullptr);
            CloseHandle(file);
            return bWritten ? CrashDumpResult::Written : CrashDumpResult::Failed;
        }

        DWORD WINAPI CrashDumpThreadProc(void*) noexcept
        {
            while (WaitForSingleObject(GDumpRequested, INFINITE) == WAIT_OBJECT_0)
            {
                if (ReadInterlocked(GStopWriter) != 0)
                {
                    break;
                }

                GDumpRequest.m_Result = WriteDump(GDumpRequest);
                SetEvent(GDumpFinished);
            }

            SetEvent(GDumpFinished);
            ReleaseWriterReference();
            return 0;
        }

        void NameCrashDumpThread(HANDLE thread) noexcept
        {
            const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
            if (kernel)
            {
                using SetThreadDescriptionFunction = HRESULT(WINAPI*)(HANDLE, PCWSTR);
                const auto setThreadDescription = reinterpret_cast<SetThreadDescriptionFunction>(
                    GetProcAddress(kernel, "SetThreadDescription"));
                if (setThreadDescription)
                {
                    setThreadDescription(thread, L"NorvesCrashDumpWriter");
                }
            }
        }
    } // namespace

    bool CreateCrashDirectory(const wchar_t* path, bool& bAlreadyExists) noexcept
    {
        bAlreadyExists = false;
        if (!path || !*path)
        {
            return false;
        }
        if (CreateDirectoryW(path, nullptr))
        {
            return true;
        }
        bAlreadyExists = GetLastError() == ERROR_ALREADY_EXISTS;
        return false;
    }

    bool RemoveCrashDirectory(const wchar_t* path) noexcept
    {
        return path && *path && RemoveDirectoryW(path) != FALSE;
    }

    bool CanReplaceCrashFile(const wchar_t* path) noexcept
    {
        if (!path || !*path)
        {
            return false;
        }
        const HANDLE file = CreateFileW(path, GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            return GetLastError() == ERROR_FILE_NOT_FOUND;
        }
        CloseHandle(file);
        return true;
    }

    bool AreCrashPathsEquivalent(const wchar_t* first, const wchar_t* second) noexcept
    {
        if (!first || !*first || !second || !*second)
        {
            return false;
        }

        if (CompareStringOrdinal(first, -1, second, -1, FALSE) == CSTR_EQUAL)
        {
            return true;
        }

        // リンクや短い名前でも同じ実体を見分ける。属性を取得できなければ大文字と小文字を区別せずに比べる。
        const auto readId = [](const wchar_t* path, BY_HANDLE_FILE_INFORMATION& info)
        {
            const HANDLE file = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return false;
            }
            const bool bRead = GetFileInformationByHandle(file, &info) != FALSE;
            CloseHandle(file);
            return bRead;
        };
        BY_HANDLE_FILE_INFORMATION a{}, b{};
        if (readId(first, a) && readId(second, b))
        {
            return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
                   a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
        }
        return CompareStringOrdinal(first, -1, second, -1, TRUE) == CSTR_EQUAL;
    }

    bool CreateCrashDirectoryTree(const wchar_t* path) noexcept
    {
        if (!path || !*path)
        {
            return false;
        }

        wchar_t buffer[CrashPathChars];
        const uint32_t length = CopyTerminated(path, buffer, CrashPathChars);
        if (path[length])
        {
            return false;
        }

        const uint32_t rootLength = DirectoryRootLength(buffer, length);
        for (uint32_t i = rootLength + 1; i < length; ++i)
        {
            if (!IsPathSeparator(buffer[i]) || IsPathSeparator(buffer[i - 1]))
            {
                continue;
            }

            const wchar_t separator = buffer[i];
            buffer[i] = L'\0';
            const bool bCreated = EnsureDirectory(buffer);
            buffer[i] = separator;
            if (!bCreated)
            {
                return false;
            }
        }

        uint32_t end = length;
        while (end > rootLength && IsPathSeparator(buffer[end - 1]))
        {
            --end;
        }
        if (end > rootLength && !EnsureDirectory(buffer))
        {
            return false;
        }

        const DWORD attributes = GetFileAttributesW(buffer);
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    CrashFileHandle OpenCrashFileForWrite(const wchar_t* path) noexcept
    {
        if (!path || !*path)
        {
            return nullptr;
        }

        const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        return file == INVALID_HANDLE_VALUE ? nullptr : file;
    }

    bool WriteCrashFile(CrashFileHandle file, const void* data, uint32_t bytes) noexcept
    {
        if (!file || !data)
        {
            return false;
        }

        const auto* cursor = static_cast<const uint8_t*>(data);
        while (bytes)
        {
            DWORD written = 0;
            if (!WriteFile(file, cursor, bytes, &written, nullptr) || !written)
            {
                return false;
            }
            cursor += written;
            bytes -= written;
        }
        return true;
    }

    void CloseCrashFile(CrashFileHandle file) noexcept
    {
        if (file)
        {
            CloseHandle(file);
        }
    }

    void GetCrashLocalTime(CrashLocalTime& out) noexcept
    {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        out = {time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond};
    }

    uint64_t GetCrashUtcFileTime() noexcept
    {
        FILETIME time{};
        GetSystemTimePreciseAsFileTime(&time);
        return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    }

    uint32_t GetCrashCurrentThreadId() noexcept
    {
        return GetCurrentThreadId();
    }

    uint32_t GetCrashTempDirectory(wchar_t* out, uint32_t outChars) noexcept
    {
        if (!out || !outChars)
        {
            return 0;
        }

        const uint32_t capacity = outChars < CrashPathChars ? outChars : CrashPathChars;
        if (ReadInterlocked(GCrashInfoState) == CrashInfoReady && GCrashStartupInfo.m_TempDirectoryLength)
        {
            if (GCrashStartupInfo.m_TempDirectoryLength >= capacity)
            {
                out[0] = L'\0';
                return 0;
            }
            return CopyTerminated(GCrashStartupInfo.m_TempDirectory, out, capacity);
        }
        out[0] = L'\0';
        return 0;
    }

    void GetCrashSystemInfo(CrashSystemInfo& out) noexcept
    {
        out = {};
        if (ReadInterlocked(GCrashInfoState) == CrashInfoReady)
        {
            out.OsMajor = GCrashStartupInfo.m_OsMajor;
            out.OsMinor = GCrashStartupInfo.m_OsMinor;
            out.OsBuild = GCrashStartupInfo.m_OsBuild;
        }

        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory))
        {
            out.TotalPhysicalBytes = memory.ullTotalPhys;
            out.AvailablePhysicalBytes = memory.ullAvailPhys;
        }

        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        out.ProcessorCount = system.dwNumberOfProcessors;
        out.ProcessId = GetCurrentProcessId();

        FILETIME creation{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
        {
            FILETIME now{};
            GetSystemTimeAsFileTime(&now);
            const uint64_t startTicks = FileTimeTicks(creation);
            const uint64_t nowTicks = FileTimeTicks(now);
            if (nowTicks >= startTicks)
            {
                out.UptimeSeconds = static_cast<double>(nowTicks - startTicks) / 10000000.0;
            }
        }
    }

    uint32_t GetCrashCommandLine(wchar_t* out, uint32_t outChars) noexcept
    {
        if (!out || !outChars)
        {
            return 0;
        }
        return CopyTerminated(GetCommandLineW(), out, outChars);
    }

    uint32_t GetCrashEnvironmentVariable(const wchar_t* name, wchar_t* out, uint32_t outChars) noexcept
    {
        if (!out || !outChars)
        {
            return 0;
        }

        const DWORD length = name ? GetEnvironmentVariableW(name, out, outChars) : 0;
        if (!length || length >= outChars)
        {
            out[0] = L'\0';
            return 0;
        }
        out[length] = L'\0';
        return length;
    }

    static uint32_t FoldSupplementaryCaseForCrash(uint32_t codePoint) noexcept
    {
        struct CaseRange
        {
            uint32_t first;
            uint32_t last;
            uint32_t offset;
        };

        // Unicode 16.0 の CaseFolding.txt の補助平面における単純な対応（状態 C）。
        // Vithkuqi の範囲に含まれる未割り当てのコード点は、写した先も未割り当て。
        static constexpr CaseRange ranges[] = {
            {0x10400, 0x10427, 0x28},
            {0x104B0, 0x104D3, 0x28},
            {0x10570, 0x10595, 0x27},
            {0x10C80, 0x10CB2, 0x40},
            {0x10D50, 0x10D65, 0x20},
            {0x118A0, 0x118BF, 0x20},
            {0x16E40, 0x16E5F, 0x20},
            {0x1E900, 0x1E921, 0x22},
        };

        for (const CaseRange& range : ranges)
        {
            if (codePoint >= range.first && codePoint <= range.last)
            {
                return codePoint + range.offset;
            }
        }
        return codePoint;
    }

    static uint32_t FoldSpecialCaseForCrash(uint32_t codePoint) noexcept
    {
        switch (codePoint)
        {
        case 0x017F: return 0x0073;
        case 0x212A: return 0x006B;
        case 0x212B: return 0x00E5;
        case 0x2126: return 0x03C9;
        case 0x1E9E: return 0x00DF;
        case 0x03F4: return 0x03B8;
        default: return codePoint;
        }
    }

    // 両側の 6 種類の特殊なコード点を先に畳む。
    // 両方が ASCII なら ASCII の大文字の表で比べる。
    // 両方が BMP で片方でも ASCII の範囲外なら OS の大文字の表で比べる。
    // 補助平面は Unicode の単純な大文字・小文字の対応を示す 8 範囲の表で比べる。
    bool CodePointsEqualIgnoreCaseForCrash(uint32_t a, uint32_t b) noexcept
    {
        a = FoldSpecialCaseForCrash(a);
        b = FoldSpecialCaseForCrash(b);
        if (a == b)
        {
            return true;
        }

        if (a <= 0x7F && b <= 0x7F)
        {
            const auto toUpperAscii = [](uint32_t codePoint) noexcept
            {
                return codePoint >= 'a' && codePoint <= 'z' ? codePoint - ('a' - 'A') : codePoint;
            };
            return toUpperAscii(a) == toUpperAscii(b);
        }

        if (a > 0x10FFFF || b > 0x10FFFF ||
            (a >= 0xD800 && a <= 0xDFFF) || (b >= 0xD800 && b <= 0xDFFF))
        {
            return false;
        }

        if (a > 0xFFFF || b > 0xFFFF)
        {
            return FoldSupplementaryCaseForCrash(a) == FoldSupplementaryCaseForCrash(b);
        }

        const wchar_t wa = static_cast<wchar_t>(a);
        const wchar_t wb = static_cast<wchar_t>(b);
        return CompareStringOrdinal(&wa, 1, &wb, 1, TRUE) == CSTR_EQUAL;
    }

    // VirtualQuery と NtQueryVirtualMemory はローダーロックもヒープも使わない。
    // 報告は入れ子にならないため、パスの取得には固定の静的領域を使う。
    void DescribeCrashException(const void* platformExceptionPointers, CrashExceptionDetail& out) noexcept
    {
        out = {};
        const auto* pointers = static_cast<const EXCEPTION_POINTERS*>(platformExceptionPointers);
        if (!pointers || !pointers->ExceptionRecord)
        {
            return;
        }

        const EXCEPTION_RECORD& record = *pointers->ExceptionRecord;
        out.Code = record.ExceptionCode;
        out.Address = reinterpret_cast<uintptr_t>(record.ExceptionAddress);
        out.bValid = true;

        MEMORY_BASIC_INFORMATION mapping{};
        if (!VirtualQuery(record.ExceptionAddress, &mapping, sizeof(mapping)) || mapping.Type != MEM_IMAGE)
        {
            return;
        }
        out.ModuleBase = reinterpret_cast<uintptr_t>(mapping.AllocationBase);

        if (ReadInterlocked(GCrashInfoState) != CrashInfoReady || !GCrashStartupInfo.m_QueryVirtualMemory)
        {
            return;
        }

        SIZE_T returned = 0;
        if (GCrashStartupInfo.m_QueryVirtualMemory(GetCurrentProcess(), mapping.AllocationBase,
                                                   MemoryMappedFilenameInformation, &GMappedFilename,
                                                   sizeof(GMappedFilename), &returned) != 0)
        {
            return;
        }

        const UNICODE_STRING& path = GMappedFilename.m_Name;
        const uint32_t length = path.Length / sizeof(wchar_t);
        uint32_t nameStart = length;
        while (nameStart && path.Buffer[nameStart - 1] != L'\\')
        {
            --nameStart;
        }
        uint32_t copied = 0;
        while (nameStart < length && copied + 1 < CrashModuleNameChars)
        {
            out.ModuleName[copied++] = path.Buffer[nameStart++];
        }
        out.ModuleName[copied] = L'\0';
    }

    uint32_t WideToUtf8ForCrash(const wchar_t* src, uint32_t srcChars, char* out, uint32_t outBytes) noexcept
    {
        if (!out || !outBytes)
        {
            return 0;
        }

        uint32_t written = 0;
        for (uint32_t i = 0; src && i < srcChars && src[i]; ++i)
        {
            uint32_t codePoint = src[i];
            if (codePoint >= 0xD800 && codePoint <= 0xDFFF)
            {
                const uint32_t high = codePoint;
                codePoint = 0xFFFD;
                if (high <= 0xDBFF && i + 1 < srcChars)
                {
                    const uint32_t low = src[i + 1];
                    if (low >= 0xDC00 && low <= 0xDFFF)
                    {
                        codePoint = 0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00);
                        ++i;
                    }
                }
            }

            const uint32_t width = codePoint < 0x80 ? 1 : (codePoint < 0x800 ? 2 : (codePoint < 0x10000 ? 3 : 4));
            if (width >= outBytes - written)
            {
                break;
            }

            for (uint32_t offset = width - 1; offset > 0; --offset)
            {
                out[written + offset] = static_cast<char>(0x80 | (codePoint & 0x3F));
                codePoint >>= 6;
            }
            constexpr uint32_t LeadByte[] = {0, 0, 0xC0, 0xE0, 0xF0};
            out[written] = static_cast<char>(LeadByte[width] | codePoint);
            written += width;
        }
        out[written] = '\0';
        return written;
    }

    uint32_t NarrowToUtf8ForCrash(const char* src, uint32_t srcBytes, char* out, uint32_t outBytes) noexcept
    {
        if (!out || !outBytes)
        {
            return 0;
        }
        if (!src)
        {
            out[0] = '\0';
            return 0;
        }

        const uint32_t length = BoundedLength(src, srcBytes);
        uint32_t copied = 0;
        for (uint32_t offset = 0; offset < length;)
        {
            const uint32_t width = Utf8SequenceLength(src + offset, length - offset);
            if (!width)
            {
                wchar_t wide[AcpBufferChars];
                const uint32_t acpBytes = length < AcpBufferChars ? length : AcpBufferChars - 1;
                const int converted = MultiByteToWideChar(CP_ACP, 0, src, static_cast<int>(acpBytes),
                                                          wide, AcpBufferChars);
                return WideToUtf8ForCrash(wide, static_cast<uint32_t>(converted), out, outBytes);
            }
            offset += width;
            if (offset < outBytes)
            {
                copied = offset;
            }
        }

        for (uint32_t i = 0; i < copied; ++i)
        {
            out[i] = src[i];
        }
        out[copied] = '\0';
        return copied;
    }

    bool InitializeCrashDumpWriter() noexcept
    {
        const LONG crashInfoState = InterlockedCompareExchange(&GCrashInfoState, CrashInfoInitializing,
                                                                CrashInfoUninitialized);
        if (crashInfoState == CrashInfoInitializing)
        {
            return false;
        }
        if (crashInfoState == CrashInfoUninitialized)
        {
            const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
            if (ntdll)
            {
                GCrashStartupInfo.m_QueryVirtualMemory = reinterpret_cast<NtQueryVirtualMemoryFunction>(
                    GetProcAddress(ntdll, "NtQueryVirtualMemory"));
                using RtlGetVersionFunction = LONG(WINAPI*)(OSVERSIONINFOW*);
                const auto rtlGetVersion = reinterpret_cast<RtlGetVersionFunction>(
                    GetProcAddress(ntdll, "RtlGetVersion"));
                OSVERSIONINFOW version{};
                version.dwOSVersionInfoSize = sizeof(version);
                if (rtlGetVersion && rtlGetVersion(&version) == 0)
                {
                    GCrashStartupInfo.m_OsMajor = version.dwMajorVersion;
                    GCrashStartupInfo.m_OsMinor = version.dwMinorVersion;
                    GCrashStartupInfo.m_OsBuild = version.dwBuildNumber;
                }
            }
            GCrashStartupInfo.m_TempDirectoryLength = ReadTempDirectory(GCrashStartupInfo.m_TempDirectory,
                                                                        CrashPathChars);
            InterlockedExchange(&GCrashInfoState, CrashInfoReady);
        }

        const LONG previousState = InterlockedCompareExchange(&GWriterState, WriterStarting, WriterAbsent);
        if (previousState != WriterAbsent)
        {
            return previousState == WriterReady;
        }

        GDumpRequested = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        GDumpFinished = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        InterlockedExchange(&GStopWriter, 0);
        if (GDumpRequested && GDumpFinished)
        {
            InterlockedExchange(&GWriterReferences, 2);
            GDumpThread = CreateThread(nullptr, 256 * 1024, CrashDumpThreadProc, nullptr,
                                       STACK_SIZE_PARAM_IS_A_RESERVATION, &GDumpThreadId);
            if (GDumpThread)
            {
                NameCrashDumpThread(GDumpThread);
                InterlockedOr(&GWriterReferences, WriterAccepting);
                InterlockedExchange(&GWriterState, WriterReady);
                return true;
            }
            InterlockedExchange(&GWriterReferences, 0);
        }

        CloseDumpEvents();
        InterlockedExchange(&GWriterState, WriterAbsent);
        return false;
    }

    void ShutdownCrashDumpWriter() noexcept
    {
        if (InterlockedCompareExchange(&GWriterState, WriterStopping, WriterReady) != WriterReady)
        {
            return;
        }

        InterlockedAnd(&GWriterReferences, ~WriterAccepting);
        InterlockedExchange(&GStopWriter, 1);
        SetEvent(GDumpRequested);
        WaitForSingleObject(GDumpThread, 2000);
        CloseHandle(GDumpThread);
        GDumpThread = nullptr;
        ReleaseWriterReference();
    }

    CrashDumpResult WriteCrashMiniDump(const wchar_t* path, const void* platformExceptionPointers,
                                      uint32_t crashedThreadId, const char* comment,
                                      uint32_t timeoutMilliseconds) noexcept
    {
        if (!path || !*path || ReadInterlocked(GWriterState) != WriterReady ||
            InterlockedCompareExchange(&GDumpUse, DumpInUse, DumpIdle) != DumpIdle)
        {
            return CrashDumpResult::Failed;
        }
        if (!AcquireWriterReference())
        {
            InterlockedExchange(&GDumpUse, DumpIdle);
            return CrashDumpResult::Failed;
        }

        const DWORD callingThreadId = GetCurrentThreadId();
        if (ReadInterlocked(GWriterState) != WriterReady || callingThreadId == GDumpThreadId)
        {
            ReleaseWriterReference();
            InterlockedExchange(&GDumpUse, DumpIdle);
            return CrashDumpResult::Failed;
        }

        const uint32_t length = CopyTerminated(path, GDumpRequest.m_Path, CrashPathChars);
        if (path[length])
        {
            ReleaseWriterReference();
            InterlockedExchange(&GDumpUse, DumpIdle);
            return CrashDumpResult::Failed;
        }

        const auto* pointers = static_cast<const EXCEPTION_POINTERS*>(platformExceptionPointers);
        GDumpRequest.m_HasException = pointers && pointers->ExceptionRecord && pointers->ContextRecord;
        if (GDumpRequest.m_HasException)
        {
            GDumpRequest.m_ExceptionRecord = *pointers->ExceptionRecord;
            GDumpRequest.m_ExceptionRecord.ExceptionRecord = nullptr;
            CopyMemory(&GDumpRequest.m_Context, pointers->ContextRecord, sizeof(CONTEXT));
            // 写しには CONTEXT に続く XSTATE 領域がないため、XSTATE ビットだけを外す。
#if defined(CONTEXT_XSTATE) && defined(CONTEXT_AMD64)
            GDumpRequest.m_Context.ContextFlags &= ~(CONTEXT_XSTATE & ~CONTEXT_AMD64);
#elif defined(CONTEXT_XSTATE) && defined(CONTEXT_i386)
            GDumpRequest.m_Context.ContextFlags &= ~(CONTEXT_XSTATE & ~CONTEXT_i386);
#endif
            GDumpRequest.m_Pointers = {&GDumpRequest.m_ExceptionRecord, &GDumpRequest.m_Context};
        }
        GDumpRequest.m_ThreadId = crashedThreadId ? crashedThreadId : callingThreadId;
        GDumpRequest.m_CommentBytes = CopyTerminated(comment, GDumpRequest.m_Comment, DumpCommentBytes) + 1;
        GDumpRequest.m_Result = CrashDumpResult::Failed;

        CrashDumpResult result = CrashDumpResult::Failed;
        if (ResetEvent(GDumpFinished) && ReadInterlocked(GStopWriter) == 0 && SetEvent(GDumpRequested))
        {
            const DWORD timeout = timeoutMilliseconds == INFINITE ? INFINITE - 1 : timeoutMilliseconds;
            const DWORD waitResult = WaitForSingleObject(GDumpFinished, timeout);
            if (waitResult == WAIT_OBJECT_0)
            {
                result = GDumpRequest.m_Result;
            }
            else
            {
                result = waitResult == WAIT_TIMEOUT ? CrashDumpResult::TimedOut : CrashDumpResult::Failed;
                // 終了を確認できなければ、専用スレッドが参照する要求を使い回さない。
                InterlockedExchange(&GDumpUse, DumpAbandoned);
                ReleaseWriterReference();
                return result;
            }
        }

        ReleaseWriterReference();
        InterlockedExchange(&GDumpUse, DumpIdle);
        return result;
    }

    namespace
    {
        constexpr LONG HandlersAbsent = 0;
        constexpr LONG HandlersInstalling = 1;
        constexpr LONG HandlersReady = 2;
        volatile LONG GHandlerState = HandlersAbsent;
        volatile LONG GCrashReportingThreadId = 0;
        // DWORD のスレッド ID と区別できる負の値で、作成中も補助スレッドの重複を防ぐ。
        constexpr LONG64 CrashHelperStarting = -1;
        alignas(8) volatile LONG64 GCrashHelperThreadId = 0;
        CrashHandlerCallbacks GCrashCallbacks{};

        bool TryBeginCrashReport(DWORD threadId) noexcept
        {
            const LONG current = static_cast<LONG>(threadId);
            const LONG owner = InterlockedCompareExchange(&GCrashReportingThreadId, current, 0);
            if (owner == 0)
            {
                return true;
            }
            // 報告中のスレッドは補助スレッドの終了を待つため、補助スレッドをここで待たせない。
            if (owner == current || InterlockedCompareExchange64(&GCrashHelperThreadId, 0, 0) == threadId)
            {
                return false;
            }

            // 別のスレッドが先にプロセスを終了して報告を中断しないよう、最初のスレッドに終了を任せる。
            for (;;)
            {
                Sleep(INFINITE);
            }
        }

        LONG WINAPI CrashUnhandledExceptionFilter(EXCEPTION_POINTERS* exceptionPointers) noexcept
        {
            const DWORD threadId = GetCurrentThreadId();
            if (TryBeginCrashReport(threadId) && GCrashCallbacks.OnUnhandledException)
            {
                GCrashCallbacks.OnUnhandledException(exceptionPointers, threadId);
            }
            return EXCEPTION_EXECUTE_HANDLER;
        }

        [[noreturn]] void HandleCrtCrash(void (*callback)() noexcept) noexcept
        {
            if (TryBeginCrashReport(GetCurrentThreadId()) && callback)
            {
                callback();
            }
            TerminateCrashedProcess(CrashAbortExitCode);
        }

        void __cdecl HandleTerminate() noexcept
        {
            HandleCrtCrash(GCrashCallbacks.OnTerminate);
        }

        void __cdecl HandleAbortSignal(int) noexcept
        {
            HandleCrtCrash(GCrashCallbacks.OnAbortSignal);
        }

        void __cdecl HandlePureCall() noexcept
        {
            HandleCrtCrash(GCrashCallbacks.OnPureCall);
        }

        void __cdecl HandleInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*,
                                            unsigned int, uintptr_t) noexcept
        {
            HandleCrtCrash(GCrashCallbacks.OnInvalidParameter);
        }

        struct CrashHelperRequest
        {
            void (*m_Function)(void*);
            void* m_Context;
        };

        DWORD WINAPI CrashHelperThreadProc(void* parameter) noexcept
        {
            const auto& request = *static_cast<const CrashHelperRequest*>(parameter);
            request.m_Function(request.m_Context);
            return 0;
        }
    } // namespace

    bool IsCrashDebuggerAttached() noexcept
    {
        return IsDebuggerPresent() != FALSE;
    }

    bool InstallCrashProcessHandlers(const CrashHandlerCallbacks& callbacks) noexcept
    {
        if (InterlockedCompareExchange(&GHandlerState, HandlersInstalling, HandlersAbsent) != HandlersAbsent)
        {
            return false;
        }

        // 設置直後から別のスレッドが参照できるよう、先に表全体を写し、以降は書き換えない。
        GCrashCallbacks = callbacks;
        SetUnhandledExceptionFilter(CrashUnhandledExceptionFilter);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        _set_purecall_handler(HandlePureCall);
        _set_invalid_parameter_handler(HandleInvalidParameter);
        InterlockedExchange(&GHandlerState, HandlersReady);
        return true;
    }

    void InstallCrashThreadHandlers() noexcept
    {
        if (ReadInterlocked(GHandlerState) != HandlersReady)
        {
            return;
        }

        ULONG size = 64 * 1024;
        SetThreadStackGuarantee(&size);
        std::set_terminate(HandleTerminate);
        std::signal(SIGABRT, HandleAbortSignal);
    }

    CrashFilterState ReinstallCrashUnhandledExceptionFilter() noexcept
    {
        if (ReadInterlocked(GHandlerState) != HandlersReady)
        {
            return CrashFilterState::NotInstalled;
        }

        const auto previous = SetUnhandledExceptionFilter(CrashUnhandledExceptionFilter);
        return previous == CrashUnhandledExceptionFilter ? CrashFilterState::Kept : CrashFilterState::Restored;
    }

    bool RunOnCrashHelperThread(void (*function)(void* context), void* context) noexcept
    {
        if (!function || InterlockedCompareExchange64(&GCrashHelperThreadId, CrashHelperStarting, 0) != 0)
        {
            return false;
        }

        CrashHelperRequest request{function, context};
        DWORD threadId = 0;
        const HANDLE thread = CreateThread(nullptr, 0, CrashHelperThreadProc, &request, CREATE_SUSPENDED, &threadId);
        if (!thread)
        {
            InterlockedExchange64(&GCrashHelperThreadId, 0);
            return false;
        }

        // 起動直後の例外でも補助スレッドを識別できるよう、実行を再開する前に ID を記録する。
        InterlockedExchange64(&GCrashHelperThreadId, threadId);
        if (ResumeThread(thread) == static_cast<DWORD>(-1))
        {
            // まだ実行を開始していないスレッドを停止状態のまま残さない。
            TerminateThread(thread, CrashAbortExitCode);
            CloseHandle(thread);
            InterlockedExchange64(&GCrashHelperThreadId, 0);
            return false;
        }

        const DWORD result = WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        if (result != WAIT_OBJECT_0)
        {
            // 補助スレッドが参照する request と context の寿命を保証できない。
            TerminateCrashedProcess(CrashAbortExitCode);
        }
        InterlockedExchange64(&GCrashHelperThreadId, 0);
        return true;
    }

    [[noreturn]] void TerminateCrashedProcess(uint32_t exitCode) noexcept
    {
        ::TerminateProcess(GetCurrentProcess(), exitCode);
        // 終了に失敗して戻った場合も CRT のハンドラに再入しない。
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
} // namespace NorvesLib::Core::Platform
