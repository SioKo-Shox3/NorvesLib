// クラッシュ報告のファイル出力を実装する。
#include "Diagnostics/CrashReporter.h"

#include "Boot/BootConfig.h"
#include "Debug/DebugConfig.h"
#include "Diagnostics/BuildInfo.h"
#include "Diagnostics/CrashBreadcrumbs.h"
#include "Diagnostics/DiagnosticLogRing.h"
#include "Diagnostics/GpuFaultSnapshot.h"
#include "Platform/PlatformCrash.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformPaths.h"
#include "Platform/PlatformString.h"
#include "Platform/RuntimePaths.h"
#include "Text/Utf8.h"

#include <algorithm>
#include <iterator>
#include <type_traits>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        constexpr uint32_t MaxFallbackFolderChars = 64;
        constexpr uint32_t MaxAppFolderChars = 255;
        constexpr uint32_t MaxDirectoryBuildIdChars = 96;
        // ④ の gpu_fault.txt・gpu_fault.bin が最も長い。
        constexpr wchar_t LongestReportFileName[] = L"gpu_fault.txt";
        constexpr uint32_t SequenceSuffixChars = std::size(L"-9") - 1;
        constexpr uint32_t FileSuffixChars = 1 + (std::size(LongestReportFileName) - 1);
        constexpr uint32_t FileBufferBytes = 64 * 1024;
        constexpr uint32_t CommandLineChars = 32768;
        constexpr uint32_t RedactionTermChars = CrashPathChars;
        // UTF-16 のコード単位あたり最大 3 バイトと、終端の 1 バイトを確保する。
        constexpr uint32_t RedactionTermBytes = 3 * RedactionTermChars + 1;
        constexpr uint32_t DumpCommentBytes = 512;
        constexpr uint64_t BytesPerMiB = 1024 * 1024;

        struct RedactionTerms
        {
            char Values[3][RedactionTermBytes];
            uint32_t Lengths[3];
            bool bAvailable;
        };

        struct RedactionStorage
        {
            RedactionTerms Terms;
            wchar_t Wide[RedactionTermChars];
            char Utf8[RedactionTermBytes];
        };

        struct GpuCandidateList
        {
            uint32_t Count;
            uint32_t Total;
            CrashGpuCandidate Items[CrashGpuCandidateCapacity];
        };

        constinit wchar_t g_storageRoot[CrashPathChars]{};
        constinit wchar_t g_requestedReports[CrashPathChars]{};
        constinit Thread::Atomic<uint32_t> g_storageRootAccess{0};
        constinit wchar_t g_fallbackFolderName[MaxFallbackFolderChars + 1]{};
        constinit wchar_t g_originalFolderName[MaxAppFolderChars + 1]{};
        constinit uint32_t g_originalFolderLength = 0;
        constinit Thread::Atomic<uint32_t> g_fallbackFolderAccess{0};
        constinit Thread::Atomic<bool> g_dialogSuppressed{false};
        constinit wchar_t g_lastReportDirectory[CrashPathChars]{};
        constinit CrashGpuInfo g_gpuInfo{};
        constinit Thread::Atomic<uint32_t> g_gpuInfoPublished{0};
        constinit Thread::Atomic<uint32_t> g_gpuInfoAccess{0};
        constinit GpuCandidateList g_gpuCandidates{};
        constinit Thread::Atomic<uint32_t> g_gpuCandidatesAccess{0};
        constinit Thread::Atomic<uint32_t> g_reporting{0};

        // 0 は未取得、1 は取得中、2 は公開済み。
        constinit Thread::Atomic<uint32_t> g_redactionState{0};
        constinit RedactionStorage g_redaction{};

        // 報告中の印を取った呼び出しだけが、ここから下の作業領域を使う。
        constinit wchar_t g_reportRoot[CrashPathChars]{};
        constinit wchar_t g_reportDirectory[CrashPathChars]{};
        constinit wchar_t g_filePath[CrashPathChars]{};
        constinit wchar_t g_commandLine[CommandLineChars]{};
        constinit char g_valueUtf8[3 * CommandLineChars + 1]{};
        constinit char g_reportBuffer[FileBufferBytes]{};
        constinit char g_logBuffer[FileBufferBytes]{};
        constinit char g_dumpComment[DumpCommentBytes]{};
        constinit char g_threadName[CrashThreadNameBytes]{};
        constinit CrashGpuInfo g_reportGpuInfo{};
        constinit GpuCandidateList g_reportGpuCandidates{};
        constinit DiagnosticLogRecord g_logRecords[DiagnosticLogRingCapacity]{};
        constinit CrashPassBreadcrumb g_passes[CrashReportPassHistoryCount]{};

        template <typename Char>
        uint32_t BoundedLength(const Char* value, uint32_t limit) noexcept
        {
            uint32_t length = 0;
            while (value && length < limit && value[length])
            {
                ++length;
            }
            return length;
        }

        bool IsPathSeparator(uint32_t ch) noexcept
        {
            return ch == L'\\' || ch == L'/';
        }

        struct PathWriter
        {
            wchar_t* Data;
            uint32_t Length = 0;
            uint32_t Capacity = CrashPathChars;
            bool Valid = true;

            void Put(wchar_t ch) noexcept
            {
                if (Length + 1 >= Capacity)
                {
                    Valid = false;
                    return;
                }
                Data[Length++] = ch;
                Data[Length] = L'\0';
            }

            void Append(const wchar_t* value) noexcept
            {
                while (Valid && *value)
                {
                    Put(*value++);
                }
            }

            void Separator() noexcept
            {
                if (!Length || !IsPathSeparator(Data[Length - 1]))
                {
                    Put(L'\\');
                }
            }
        };

        bool MakeChildPath(wchar_t* out, const wchar_t* parent, const wchar_t* child) noexcept
        {
            PathWriter path{out};
            path.Append(parent);
            path.Separator();
            path.Append(child);
            return path.Valid;
        }

        template <typename Writer>
        void WriteDecimal(Writer& writer, uint64_t value, uint32_t minDigits = 1) noexcept
        {
            uint64_t divisor = 1;
            uint32_t digits = 1;
            while (value / divisor >= 10)
            {
                divisor *= 10;
                ++digits;
            }
            for (; digits < minDigits; ++digits)
            {
                writer.Put('0');
            }
            for (; divisor; divisor /= 10)
            {
                writer.Put(static_cast<char>('0' + value / divisor));
                value %= divisor;
            }
        }

        constexpr wchar_t SafeBuildIdCharacter(char ch) noexcept
        {
            const bool alphanumeric = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
                                      (ch >= 'a' && ch <= 'z');
            return alphanumeric || ch == '.' || ch == '+' || ch == '-' || ch == '_'
                       ? static_cast<wchar_t>(ch)
                       : L'_';
        }

        bool TryAccess(Thread::Atomic<uint32_t>& access) noexcept
        {
            uint32_t expected = 0;
            return access.CompareExchangeStrong(expected, 1, std::memory_order_acquire, std::memory_order_relaxed);
        }

        void AccessForUpdate(Thread::Atomic<uint32_t>& access) noexcept
        {
            // 設定側だけが、固定長のコピーを終えるまで待つ。
            while (!TryAccess(access))
            {
            }
        }

        bool CreateReportsRoot(PathWriter& path) noexcept
        {
            path.Separator();
            path.Append(L"Reports");
            return path.Valid && Platform::CreateCrashDirectoryTree(path.Data);
        }

        // 起動時に Reports 直下でファイルと子フォルダを作れるか、既存の .session を置き換えられるか確かめる。
        bool CanCreateReportEntries(const wchar_t* root, uint32_t length) noexcept
        {
            wchar_t buffer[CrashPathChars];
            PathWriter path{buffer};
            for (uint32_t i = 0; i < length; ++i)
            {
                path.Put(root[i]);
            }
            if (!CreateReportsRoot(path))
            {
                return false;
            }

            path.Separator();
            const uint32_t prefixLength = path.Length;
            path.Append(L".write-probe-");
            WriteDecimal(path, GetDiagnosticLogTimestampNs());
            if (!path.Valid)
            {
                return false;
            }

            bool bCreated = false;
            try
            {
                const Container::WideString probe(buffer);
                auto& files = Platform::GetDefaultFileOperations();
                Platform::IFileOperations::Handle file = nullptr;
                bCreated = files.CreateNew(probe, file) == 0;
                if (bCreated)
                {
                    files.Close(file);
                    files.Delete(probe);
                }
            }
            catch (...)
            {
                // 作成後の後始末に失敗しても、保存先は切り替えない。
            }
            if (!bCreated)
            {
                return false;
            }

            path.Length = prefixLength;
            path.Append(L".write-probe-dir-");
            WriteDecimal(path, GetDiagnosticLogTimestampNs());
            bool bAlreadyExists = false;
            if (!path.Valid || !Platform::CreateCrashDirectory(buffer, bAlreadyExists))
            {
                return false;
            }
            Platform::RemoveCrashDirectory(buffer);

            path.Length = prefixLength;
            path.Append(L".session");
            return path.Valid && Platform::CanReplaceCrashFile(buffer);
        }

        void SetFallbackFolderNames(const wchar_t* name, size_t nameLength) noexcept
        {
            const bool bValidOriginal = nameLength <= MaxAppFolderChars && Platform::IsAppNameValid(name, nameLength);
            // 置き換える名前は途中に NUL があればその直前までを使う。
            const uint32_t length = BoundedLength(name, MaxFallbackFolderChars);
            // 現在のフォルダや親フォルダを指す名前は使わない。
            const bool relative = (length == 1 && name[0] == L'.') ||
                                  (length == 2 && name[0] == L'.' && name[1] == L'.');

            AccessForUpdate(g_fallbackFolderAccess);
            g_originalFolderLength = bValidOriginal ? static_cast<uint32_t>(nameLength) : 0;
            for (uint32_t i = 0; i < g_originalFolderLength; ++i)
            {
                g_originalFolderName[i] = name[i];
            }
            g_originalFolderName[g_originalFolderLength] = L'\0';

            for (uint32_t i = 0; i < length; ++i)
            {
                const wchar_t ch = name[i];
                const bool alphanumeric = (ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'Z') ||
                                          (ch >= L'a' && ch <= L'z');
                const bool allowed = alphanumeric || ch == L'-' || ch == L'_' || (ch == L'.' && !relative);
                g_fallbackFolderName[i] = allowed ? ch : L'_';
            }
            g_fallbackFolderName[length] = L'\0';
            g_fallbackFolderAccess.Store(0, std::memory_order_release);
        }

        struct ExtendedPathPrefix
        {
            const wchar_t* Text;
            uint32_t ExtraChars;
        };

        ExtendedPathPrefix GetExtendedPathPrefix(const wchar_t* temp, uint32_t length) noexcept
        {
            static constexpr wchar_t Prefix[] = L"\\\\?\\";
            static constexpr wchar_t UncPrefix[] = L"\\\\?\\UNC\\";
            if (length >= 3 && temp[1] == L':' && temp[2] == L'\\' &&
                ((temp[0] >= L'A' && temp[0] <= L'Z') || (temp[0] >= L'a' && temp[0] <= L'z')))
            {
                return {Prefix, std::size(Prefix) - 1};
            }
            if (length < 4 || temp[0] != L'\\' || temp[1] != L'\\')
            {
                return {};
            }
            if ((temp[2] == L'?' || temp[2] == L'.') && temp[3] == L'\\')
            {
                return {Prefix, 0};
            }

            // UNC ではサーバー名と共有名が必要。先頭の逆斜線 2 文字を 8 文字に置き換える。
            uint32_t serverEnd = 2;
            while (serverEnd < length && temp[serverEnd] != L'\\')
            {
                ++serverEnd;
            }
            if (serverEnd == 2 || serverEnd + 1 >= length || temp[serverEnd + 1] == L'\\')
            {
                return {};
            }
            return {UncPrefix, std::size(UncPrefix) - 1 - 2};
        }

        void ApplyExtendedPathPrefix(PathWriter& path, ExtendedPathPrefix prefix) noexcept
        {
            if (path.Length + prefix.ExtraChars >= path.Capacity)
            {
                path.Valid = false;
                return;
            }
            // 終端も含めて後ろから移し、同じバッファの先頭に接頭辞を書く。
            if (prefix.ExtraChars)
            {
                for (uint32_t i = path.Length + 1; i > 0; --i)
                {
                    path.Data[i - 1 + prefix.ExtraChars] = path.Data[i - 1];
                }
                path.Length += prefix.ExtraChars;
            }
            for (uint32_t i = 0; prefix.Text[i]; ++i)
            {
                path.Data[i] = prefix.Text[i];
            }
        }

        // path は一時フォルダの下の NorvesLib まで。名前を決めてから、必要ならパスの書き方だけを変える。
        void AppendFallbackFolder(PathWriter& path, uint32_t tempLength) noexcept
        {
            const auto prefix = GetExtendedPathPrefix(path.Data, tempLength);
            constexpr uint32_t DirectorySuffixChars =
                std::size(L"\\Reports\\yyyyMMdd-HHmmss-") - 1 + SequenceSuffixChars;
            const uint32_t directoryWithoutId = path.Length + 1 + g_originalFolderLength + DirectorySuffixChars;

            // ビルドが変わっても同じ場所で .session を探せるよう、名前を選ぶときはビルド ID を 0 文字と数える。
            // 報告フォルダを作るときに、残りの文字数に合わせてビルド ID を短くする。
            const uint32_t maxFileLength = prefix.ExtraChars + directoryWithoutId + FileSuffixChars;
            if (g_originalFolderLength && prefix.Text && maxFileLength + 1 <= CrashPathChars)
            {
                // longPathAware でも長いパスの利用はレジストリの設定に依存する。標準の上限は終端を含まない。
                constexpr uint32_t MaxDirectoryChars = 247;
                constexpr uint32_t MaxFileChars = 259;
                const uint32_t buildIdLength = BoundedLength(GetBuildIdString(), MaxDirectoryBuildIdChars);
                const uint32_t directoryLength = directoryWithoutId + buildIdLength;
                if (directoryLength > MaxDirectoryChars || directoryLength + FileSuffixChars > MaxFileChars ||
                    Platform::IsWindowsReservedDeviceName(g_originalFolderName, g_originalFolderLength))
                {
                    ApplyExtendedPathPrefix(path, prefix);
                }
                path.Separator();
                path.Append(g_originalFolderName);
            }
            else if (*g_fallbackFolderName)
            {
                // 通常のパスと拡張パスでは末尾の '.' の扱いが異なる。別のフォルダを指さないよう書き方を保つ。
                path.Separator();
                path.Append(g_fallbackFolderName);
            }
        }

        // 前回の印を探すときにも使うので、ここではフォルダを作らない。
        uint32_t BuildFallbackReportsPath(PathWriter& path) noexcept
        {
            const uint32_t length = Platform::GetCrashTempDirectory(path.Data, path.Capacity);
            if (!length)
            {
                return 0;
            }
            path.Length = length;
            path.Valid = true;
            path.Separator();
            path.Append(L"NorvesLib");
            if (!path.Valid)
            {
                return 0;
            }
            if (TryAccess(g_fallbackFolderAccess))
            {
                AppendFallbackFolder(path, length);
                g_fallbackFolderAccess.Store(0, std::memory_order_release);
            }
            const uint32_t rootLength = path.Length;
            path.Separator();
            path.Append(L"Reports");
            return path.Valid ? rootLength : 0;
        }

        // path に Reports までを書き、報告の storage 欄に使う親フォルダの文字数を返す。失敗時は 0。
        // bUseTemp が true なら設定先を試さない。途中で退避先に切り替えた場合も true にする。
        uint32_t PrepareReportsRoot(PathWriter& path, bool& bUseTemp) noexcept
        {
            if (!bUseTemp && TryAccess(g_storageRootAccess))
            {
                path.Append(g_storageRoot);
                g_storageRootAccess.Store(0, std::memory_order_release);
            }
            if (path.Length || !path.Valid)
            {
                const uint32_t rootLength = path.Length;
                if (CreateReportsRoot(path))
                {
                    return rootLength;
                }
                // 呼び出し側のバッファが小さいだけなら、保存先を切り替えない。
                if (!path.Valid && path.Capacity < CrashPathChars)
                {
                    return 0;
                }
            }

            bUseTemp = true;
            const uint32_t rootLength = BuildFallbackReportsPath(path);
            return rootLength && Platform::CreateCrashDirectoryTree(path.Data) ? rootLength : 0;
        }

        bool CreateReportDirectory(const char* buildId, bool& bUseTemp) noexcept
        {
            PathWriter path{g_reportDirectory};
            const uint32_t rootLength = PrepareReportsRoot(path, bUseTemp);
            if (!rootLength)
            {
                return false;
            }
            for (uint32_t i = 0; i < rootLength; ++i)
            {
                g_reportRoot[i] = path.Data[i];
            }
            g_reportRoot[rootLength] = L'\0';

            Platform::CrashLocalTime time{};
            Platform::GetCrashLocalTime(time);
            path.Separator();
            WriteDecimal(path, time.Year, 4);
            WriteDecimal(path, time.Month, 2);
            WriteDecimal(path, time.Day, 2);
            path.Put(L'-');
            WriteDecimal(path, time.Hour, 2);
            WriteDecimal(path, time.Minute, 2);
            WriteDecimal(path, time.Second, 2);
            path.Put(L'-');

            // 連番、区切り付きの最長ファイル名、終端の分を先に確保する。
            const uint32_t requiredChars = path.Length + SequenceSuffixChars + FileSuffixChars + 1;
            const uint32_t remaining = requiredChars < CrashPathChars ? CrashPathChars - requiredChars : 0;
            const uint32_t buildIdLength = BoundedLength(buildId, std::min(MaxDirectoryBuildIdChars, remaining));
            for (uint32_t i = 0; i < buildIdLength && path.Valid; ++i)
            {
                path.Put(SafeBuildIdCharacter(buildId[i]));
            }

            const uint32_t baseLength = path.Length;
            for (uint32_t attempt = 1; attempt <= 9 && path.Valid; ++attempt)
            {
                if (attempt > 1)
                {
                    path.Length = baseLength;
                    path.Put(L'-');
                    WriteDecimal(path, attempt);
                }

                if (!path.Valid || !MakeChildPath(g_filePath, g_reportDirectory, LongestReportFileName))
                {
                    return false;
                }
                bool alreadyExists = false;
                if (Platform::CreateCrashDirectory(g_reportDirectory, alreadyExists))
                {
                    return true;
                }
                if (!alreadyExists)
                {
                    return false;
                }
            }
            return false;
        }

        char CleanValueByte(char ch) noexcept
        {
            return static_cast<uint8_t>(ch) < 0x20 ? ' ' : ch;
        }

        // 対になっていないサロゲートは UTF-8 への変換で U+FFFD に置き換わり、
        // 語が実際の値と一致しなくなるため、伏せ字を使えない扱いにする。
        bool IsWellFormedUtf16(const wchar_t* text, uint32_t length) noexcept
        {
            for (uint32_t i = 0; i < length; ++i)
            {
                const uint32_t unit = static_cast<uint32_t>(text[i]);
                if (unit >= 0xD800 && unit <= 0xDBFF)
                {
                    if (i + 1 >= length)
                    {
                        return false;
                    }
                    const uint32_t low = static_cast<uint32_t>(text[i + 1]);
                    if (low < 0xDC00 || low > 0xDFFF)
                    {
                        return false;
                    }
                    ++i;
                }
                else if (unit >= 0xDC00 && unit <= 0xDFFF)
                {
                    return false;
                }
            }
            return true;
        }

        bool ReadRedactionTerms(RedactionStorage& storage) noexcept
        {
            constexpr const wchar_t* Names[] = {L"USERPROFILE", L"USERNAME", L"COMPUTERNAME"};
            for (uint32_t rule = 0; rule < 3; ++rule)
            {
                const uint32_t chars = Platform::GetCrashEnvironmentVariable(
                    Names[rule], storage.Wide, RedactionTermChars);
                if (!chars || !IsWellFormedUtf16(storage.Wide, chars))
                {
                    return false;
                }

                const uint32_t bytes = Platform::WideToUtf8ForCrash(
                    storage.Wide, chars, storage.Utf8, sizeof(storage.Utf8));
                if (!bytes || bytes >= sizeof(storage.Utf8))
                {
                    return false;
                }

                storage.Terms.Lengths[rule] = bytes;
                for (uint32_t i = 0; i < bytes; ++i)
                {
                    storage.Terms.Values[rule][i] = CleanValueByte(storage.Utf8[i]);
                }
            }
            return true;
        }

        bool PrepareRedactionTerms() noexcept
        {
            uint32_t expected = 0;
            if (!g_redactionState.CompareExchangeStrong(
                    expected, 1, std::memory_order_acquire, std::memory_order_acquire))
            {
                return expected == 2;
            }
            g_redaction.Terms.bAvailable = ReadRedactionTerms(g_redaction);
            g_redactionState.Store(2, std::memory_order_release);
            return true;
        }

        const RedactionTerms& GetReportRedactionTerms() noexcept
        {
            static constexpr RedactionTerms EmptyTerms{};
            return g_redactionState.Load(std::memory_order_acquire) == 2 ? g_redaction.Terms : EmptyTerms;
        }

        struct TextWriter
        {
            Platform::CrashFileHandle File;
            char* Buffer;
            uint32_t Capacity;
            uint32_t Size = 0;
            bool Good = true;

            void Flush() noexcept
            {
                if (Good && Size)
                {
                    Good = Platform::WriteCrashFile(File, Buffer, Size);
                    Size = 0;
                }
            }

            void Put(char ch) noexcept
            {
                if (Size == Capacity)
                {
                    Flush();
                }
                if (Good)
                {
                    Buffer[Size++] = ch;
                }
            }

            void Append(const char* value) noexcept
            {
                while (Good && *value)
                {
                    Put(*value++);
                }
            }

            void Key(const char* key) noexcept
            {
                Append(key);
                Put('=');
            }

            void EndLine() noexcept
            {
                Put('\n');
            }

            void Number(const char* key, uint64_t value) noexcept
            {
                Key(key);
                WriteDecimal(*this, value);
                EndLine();
            }

            void Hex(uint64_t value, uint32_t minDigits) noexcept
            {
                constexpr char Digits[] = "0123456789abcdef";
                uint32_t shift = 60;
                while (shift > 4 * (minDigits - 1) && (value >> shift) == 0)
                {
                    shift -= 4;
                }
                Append("0x");
                for (;; shift -= 4)
                {
                    Put(Digits[(value >> shift) & 0xF]);
                    if (shift == 0)
                    {
                        break;
                    }
                }
            }

            void Seconds(uint64_t milliseconds) noexcept
            {
                WriteDecimal(*this, milliseconds / 1000);
                Put('.');
                WriteDecimal(*this, milliseconds % 1000, 3);
            }
        };

        uint32_t ReadMatchCodePoint(const char*& cursor, const char* end) noexcept
        {
            uint32_t codePoint;
            size_t length;
            if (Utf8Detail::TryDecodeUtf8Strict(cursor, static_cast<size_t>(end - cursor), codePoint, length))
            {
                cursor += length;
                return codePoint;
            }

            // 不正なバイトを Unicode の範囲外に写し、同じバイトとだけ一致させる。
            return 0x110000 + static_cast<uint8_t>(*cursor++);
        }

        uint32_t MatchTerm(const char* cursor, const char* end, const char* term,
                           uint32_t termBytes, bool path) noexcept
        {
            const char* const start = cursor;
            const char* const termEnd = term + termBytes;
            while (term != termEnd)
            {
                if (cursor == end)
                {
                    return 0;
                }

                const uint32_t valuePoint = ReadMatchCodePoint(cursor, end);
                const uint32_t termPoint = ReadMatchCodePoint(term, termEnd);
                if (valuePoint != termPoint &&
                    !(path && IsPathSeparator(valuePoint) && IsPathSeparator(termPoint)) &&
                    !Platform::CodePointsEqualIgnoreCaseForCrash(valuePoint, termPoint))
                {
                    return 0;
                }
            }
            return static_cast<uint32_t>(cursor - start);
        }

        bool IsWordByte(char ch) noexcept
        {
            return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
                   (ch >= 'a' && ch <= 'z') || ch == '_' || static_cast<uint8_t>(ch) >= 0x80;
        }

        void AppendRedacted(TextWriter& out, const char* begin, const char* end,
                            const char* valueBegin, const char* valueEnd,
                            const RedactionTerms& terms, uint32_t rule) noexcept
        {
            if (rule == 3)
            {
                for (const char* cursor = begin; cursor != end && out.Good; ++cursor)
                {
                    out.Put(*cursor);
                }
                return;
            }

            const uint32_t length = terms.Lengths[rule];
            if (length)
            {
                const bool bShortName = rule != 0 && length < 3;
                for (const char* cursor = begin; cursor != end && out.Good;)
                {
                    const bool continuation = (static_cast<uint8_t>(*cursor) & 0xC0) == 0x80;
                    const uint32_t matchBytes =
                        continuation ? 0 : MatchTerm(cursor, end, terms.Values[rule], length, rule == 0);
                    const char* matchEnd = cursor + matchBytes;
                    // 先に置換した部分の切れ目でも、元の文字列の前後で語境界を判定する。
                    if (!matchBytes || (bShortName && ((cursor != valueBegin && IsWordByte(cursor[-1])) ||
                                                       (matchEnd != valueEnd && IsWordByte(*matchEnd)))))
                    {
                        ++cursor;
                        continue;
                    }

                    // 置換した部分を区切りにし、残りにだけ次の語を適用する。
                    AppendRedacted(out, begin, cursor, valueBegin, valueEnd, terms, rule + 1);
                    out.Append(rule == 2 ? "<pc>" : "<user>");
                    cursor = matchEnd;
                    begin = cursor;
                }
            }
            AppendRedacted(out, begin, end, valueBegin, valueEnd, terms, rule + 1);
        }

        template <typename Char>
        uint32_t PrepareValueUtf8(const Char* value) noexcept
        {
            if (!value || !*value)
            {
                return 0;
            }

            uint32_t bytes = 0;
            if constexpr (std::is_same_v<Char, wchar_t>)
            {
                bytes = Platform::WideToUtf8ForCrash(value, CommandLineChars, g_valueUtf8, sizeof(g_valueUtf8));
            }
            else
            {
                bytes = Platform::NarrowToUtf8ForCrash(value, CommandLineChars, g_valueUtf8, sizeof(g_valueUtf8));
            }
            for (uint32_t i = 0; i < bytes; ++i)
            {
                g_valueUtf8[i] = CleanValueByte(g_valueUtf8[i]);
            }
            return bytes;
        }

        template <typename Char>
        void WriteValue(TextWriter& out, const Char* value, const RedactionTerms& terms) noexcept
        {
            if (!terms.bAvailable)
            {
                if (out.Good && value && *value)
                {
                    out.Append("<redacted>");
                }
                return;
            }

            const uint32_t bytes = out.Good ? PrepareValueUtf8(value) : 0;
            if (bytes)
            {
                const char* end = g_valueUtf8 + bytes;
                AppendRedacted(out, g_valueUtf8, end, g_valueUtf8, end, terms, 0);
            }
        }

        void WriteRawField(TextWriter& out, const char* key, const char* value) noexcept
        {
            out.Key(key);
            const uint32_t bytes = out.Good ? PrepareValueUtf8(value) : 0;
            for (uint32_t i = 0; i < bytes && out.Good; ++i)
            {
                out.Put(g_valueUtf8[i]);
            }
            out.EndLine();
        }

        template <typename Char>
        void WriteField(TextWriter& out, const char* key, const Char* value, const RedactionTerms& terms) noexcept
        {
            out.Key(key);
            WriteValue(out, value, terms);
            out.EndLine();
        }

        uint32_t CopyLogTail() noexcept
        {
            uint32_t count = 0;
            const uint64_t oldest = GetDiagnosticLogOldestIndex();
            const uint64_t head = GetDiagnosticLogHead();
            uint64_t index = head - oldest > DiagnosticLogRingCapacity ? head - DiagnosticLogRingCapacity : oldest;
            for (; index < head; ++index)
            {
                if (ReadDiagnosticLog(index, g_logRecords[count]))
                {
                    ++count;
                }
            }
            return count;
        }

        void WriteThreadStates(TextWriter& out, const RedactionTerms& terms) noexcept
        {
            const CrashThreadState game = GetCrashThreadState(CrashThreadRole::Game);
            const CrashThreadState render = GetCrashThreadState(CrashThreadRole::Render);
            out.Number("game_frame", game.FrameNumber);
            WriteField(out, "game_stage", game.StageName, terms);
            out.Number("render_frame", render.FrameNumber);
            WriteField(out, "render_stage", render.StageName, terms);
        }

        void WriteException(TextWriter& out, const void* exceptionPointers, const RedactionTerms& terms) noexcept
        {
            Platform::CrashExceptionDetail exception{};
            Platform::DescribeCrashException(exceptionPointers, exception);

            out.Key("exception_code");
            if (exception.bValid)
            {
                out.Hex(exception.Code, 8);
            }
            out.EndLine();

            out.Key("exception_address");
            if (exception.bValid)
            {
                out.Hex(exception.Address, 16);
            }
            out.EndLine();

            WriteField(out, "exception_module", exception.bValid ? exception.ModuleName : nullptr, terms);

            out.Key("exception_rva");
            if (exception.bValid && exception.ModuleBase)
            {
                out.Hex(exception.Address - exception.ModuleBase, 1);
            }
            out.EndLine();
        }

        bool CopyGpuInfo(CrashGpuInfo& gpu) noexcept
        {
            // デバイス再作成と競合したときは、書き込み途中の情報を読まずに戻る。
            if (!TryAccess(g_gpuInfoAccess))
            {
                return false;
            }
            const bool published = g_gpuInfoPublished.Load(std::memory_order_acquire) != 0;
            if (published)
            {
                gpu = g_gpuInfo;
            }
            g_gpuInfoAccess.Store(0, std::memory_order_release);
            return published;
        }

        void WriteVersion(TextWriter& out, uint32_t major, uint32_t minor, uint32_t patch) noexcept
        {
            WriteDecimal(out, major);
            out.Put('.');
            WriteDecimal(out, minor);
            out.Put('.');
            WriteDecimal(out, patch);
        }

        void WriteVulkanVersion(TextWriter& out, uint32_t api) noexcept
        {
            WriteVersion(out, (api >> 22) & 0x7F, (api >> 12) & 0x3FF, api & 0xFFF);
        }

        void WriteGpuDeviceFields(TextWriter& out, const CrashGpuInfo& gpu, const RedactionTerms& terms) noexcept
        {
            WriteField(out, "gpu_name", gpu.DeviceName, terms);
            out.Key("gpu_vendor_id");
            out.Hex(gpu.VendorId, 4);
            out.EndLine();
            out.Key("gpu_device_id");
            out.Hex(gpu.DeviceId, 4);
            out.EndLine();
            out.Number("gpu_driver_version", gpu.DriverVersion);
        }

        void WriteGpuVulkanVersion(TextWriter& out, const CrashGpuInfo& gpu) noexcept
        {
            out.Key("gpu_vulkan_version");
            WriteVulkanVersion(out, gpu.ApiVersion);
            out.EndLine();
        }

        void WriteGpuInfo(TextWriter& out, const RedactionTerms& terms) noexcept
        {
            const bool published = CopyGpuInfo(g_reportGpuInfo);
            out.Number("gpu_published", published ? 1 : 0);
            if (!published)
            {
                out.Append("gpu_name=\ngpu_vendor_id=\ngpu_device_id=\ngpu_driver_version=\n"
                           "gpu_driver_version_text=\ngpu_vulkan_version=\n");
                return;
            }

            const auto& gpu = g_reportGpuInfo;
            WriteGpuDeviceFields(out, gpu, terms);
            out.Key("gpu_driver_version_text");
            const uint32_t driver = gpu.DriverVersion;
            if (gpu.VendorId == 0x10DE)
            {
                WriteVersion(out, (driver >> 22) & 0x3FF, (driver >> 14) & 0xFF, (driver >> 6) & 0xFF);
                out.Put('.');
                WriteDecimal(out, driver & 0x3F);
            }
            else
            {
                WriteVersion(out, driver >> 22, (driver >> 12) & 0x3FF, driver & 0xFFF);
            }
            out.EndLine();

            WriteGpuVulkanVersion(out, gpu);
        }

        void WriteGpuCandidates(TextWriter& out, const RedactionTerms& terms) noexcept
        {
            // 公開中なら待たずに未取得として扱い、前回の報告の候補を使わない。
            auto& list = g_reportGpuCandidates;
            if (TryAccess(g_gpuCandidatesAccess))
            {
                list = g_gpuCandidates;
                g_gpuCandidatesAccess.Store(0, std::memory_order_release);
            }
            else
            {
                list.Count = 0;
                list.Total = 0;
            }

            out.Number("gpu_candidates", list.Count);
            out.Number("gpu_candidates_total", list.Total);
            for (uint32_t i = 0; i < list.Count; ++i)
            {
                const auto& candidate = list.Items[i];
                const auto writePrefix = [&out, i]() noexcept
                {
                    out.Append("gpu_candidate_");
                    WriteDecimal(out, i);
                };

                writePrefix();
                WriteField(out, "_name", candidate.DeviceName, terms);
                writePrefix();
                out.Key("_api");
                WriteVulkanVersion(out, candidate.ApiVersion);
                out.EndLine();
                writePrefix();
                out.Number("_selected", candidate.bSelected ? 1 : 0);
                writePrefix();
                if (candidate.MissingReasons[0])
                {
                    WriteField(out, "_missing", candidate.MissingReasons, terms);
                }
                else
                {
                    out.Append("_missing=-\n");
                }
            }
        }

        void WritePassLocation(TextWriter& out, const CrashPassBreadcrumb& pass) noexcept
        {
            out.Append("frame=");
            WriteDecimal(out, pass.FrameNumber);
            out.Append(";graph=");
            WriteDecimal(out, pass.GraphOrdinal);
            out.Append(";order=");
            WriteDecimal(out, pass.ExecutionOrder);
        }

        void WritePassHistory(TextWriter& out, uint32_t count, const RedactionTerms& terms) noexcept
        {
            out.Number("pass_history_count", count);
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto& pass = g_passes[i];
                out.Append("pass_history.");
                WriteDecimal(out, i);
                out.Append("=seq=");
                WriteDecimal(out, pass.Seq);
                out.Put(';');
                WritePassLocation(out, pass);
                out.Append(";name=");
                WriteValue(out, pass.Name, terms);
                out.EndLine();
            }
            WriteField(out, "last_pass", count ? g_passes[count - 1].Name : nullptr, terms);
        }

        struct ReportData
        {
            const char* BuildId;
            const char* Kind;
            const char* Reason;
            const CrashExceptionInfo* Exception;
            uint32_t ThreadId;
            uint32_t LogCount;
            uint32_t PassCount;
            const RedactionTerms& Terms;
        };

        bool WriteReport(const ReportData& report) noexcept
        {
            if (!MakeChildPath(g_filePath, g_reportDirectory, L"report.txt"))
            {
                return false;
            }
            const auto file = Platform::OpenCrashFileForWrite(g_filePath);
            if (!file)
            {
                return false;
            }

            TextWriter out{file, g_reportBuffer, sizeof(g_reportBuffer)};
            out.Append("schema=norves_crash_report_v1\n");
            const auto& terms = report.Terms;
            out.Append(terms.bAvailable ? "redaction=applied\n" : "redaction=unavailable\n");
            const BuildInfo& build = GetBuildInfo();
            Platform::CrashSystemInfo system{};
            Platform::GetCrashSystemInfo(system);

            WriteRawField(out, "kind", report.Kind);
            WriteRawField(out, "build_id", report.BuildId);
            WriteRawField(out, "config", build.Config);
            WriteRawField(out, "git_hash", build.GitHash);
            out.Number("git_dirty", build.bDirty ? 1 : 0);
            out.Key("uptime_seconds");
            out.Seconds(static_cast<uint64_t>(system.UptimeSeconds * 1000.0 + 0.5));
            out.EndLine();
            out.Number("process_id", system.ProcessId);

            WriteThreadStates(out, terms);
            WriteException(out, report.Exception ? report.Exception->PlatformExceptionPointers : nullptr, terms);
            out.Number("thread_id", report.ThreadId);
            FindCrashThreadName(report.ThreadId, g_threadName, sizeof(g_threadName));
            WriteField(out, "thread_name", g_threadName, terms);
            WriteField(out, "reason", report.Reason, terms);
            WriteField(out, "what", report.Exception ? report.Exception->What : nullptr, terms);
            WriteGpuInfo(out, terms);
            WriteGpuCandidates(out, terms);

            out.Key("os_version");
            WriteVersion(out, system.OsMajor, system.OsMinor, system.OsBuild);
            out.EndLine();
            out.Number("memory_total_mb", system.TotalPhysicalBytes / BytesPerMiB);
            out.Number("memory_available_mb", system.AvailablePhysicalBytes / BytesPerMiB);
            out.Number("processor_count", system.ProcessorCount);

            Platform::GetCrashCommandLine(g_commandLine, CommandLineChars);
            WriteField(out, "command_line", g_commandLine, terms);
            WriteField(out, "storage", g_reportRoot, terms);
            WriteField(out, "report_dir", g_reportDirectory, terms);
            out.Number("log_tail_records", report.LogCount);
            out.Number("log_suppressed_total", GetDiagnosticLogSuppressedTotal());
            out.Number("log_suppressed_unwritten", GetDiagnosticLogSuppressedUnwritten());
            WritePassHistory(out, report.PassCount, terms);

            out.Flush();
            Platform::CloseCrashFile(file);
            return out.Good;
        }

        void WriteLogTail(uint64_t now, uint32_t count, const RedactionTerms& terms) noexcept
        {
            if (!MakeChildPath(g_filePath, g_reportDirectory, L"log_tail.txt"))
            {
                return;
            }
            const auto file = Platform::OpenCrashFileForWrite(g_filePath);
            if (!file)
            {
                return;
            }

            TextWriter out{file, g_logBuffer, sizeof(g_logBuffer)};
            if (!terms.bAvailable)
            {
                out.Append("伏せ字の情報を起動時に取れなかったので、カテゴリと本文を伏せた\n");
            }
            if (!count)
            {
#if NORVES_ENABLE_LOGGING
                out.Append("ログの記録が無い\n");
#else
                out.Append("Release の構成ではログの末尾を記録しない(ログは Debug と RelWithDebInfo だけ)\n");
#endif
            }
            constexpr const char* Levels[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
            // ACP からの変換と、1 バイトの語が <user> に置き換わる場合も見込む。
            constexpr uint32_t MaxLineBytes = 64 + 3 * 6 * (DiagnosticLogCategoryBytes + DiagnosticLogTextBytes);
            for (uint32_t i = 0; i < count && out.Good; ++i)
            {
                if (out.Capacity - out.Size < MaxLineBytes)
                {
                    out.Flush();
                }
                const auto& log = g_logRecords[i];
                const uint64_t age = now >= log.TimestampNs ? now - log.TimestampNs : 0;
                out.Append("[-");
                out.Seconds(age / 1000000 + (age % 1000000 >= 500000 ? 1 : 0));
                out.Append("] ");
                out.Append(log.Level < sizeof(Levels) / sizeof(Levels[0]) ? Levels[log.Level] : "UNKNOWN");
                out.Append(" [");
                WriteValue(out, log.Category, terms);
                out.Append("] (tid ");
                WriteDecimal(out, log.ThreadId);
                out.Append(") ");
                WriteValue(out, log.Text, terms);
                out.EndLine();
            }
            out.Flush();
            Platform::CloseCrashFile(file);
        }

        void WriteDump(const ReportData& report) noexcept
        {
            if (!MakeChildPath(g_filePath, g_reportDirectory, L"crash.dmp"))
            {
                return;
            }

            TextWriter comment{nullptr, g_dumpComment, sizeof(g_dumpComment) - 1};
            comment.Append("build_id=");
            const uint32_t reserved = sizeof(" kind=StartupFailure last_pass=") - 1 + 3 * (CrashPassNameBytes - 1);
            comment.Size += Platform::NarrowToUtf8ForCrash(report.BuildId, CommandLineChars,
                                                          g_dumpComment + comment.Size,
                                                          DumpCommentBytes - comment.Size - reserved);
            comment.Append(" kind=");
            comment.Append(report.Kind);
            comment.Append(" last_pass=");
            const char* lastPass = report.PassCount ? g_passes[report.PassCount - 1].Name : nullptr;
            Platform::NarrowToUtf8ForCrash(lastPass, CrashPassNameBytes, g_dumpComment + comment.Size,
                                           DumpCommentBytes - comment.Size);

            Platform::WriteCrashMiniDump(g_filePath,
                                         report.Exception ? report.Exception->PlatformExceptionPointers : nullptr,
                                         report.ThreadId, g_dumpComment, CrashDumpTimeoutMilliseconds);
        }

        uint32_t WriteGpuFaultBinary(const GpuFaultSnapshot& snapshot) noexcept
        {
            if (!snapshot.VendorBinaryBytes || !MakeChildPath(g_filePath, g_reportDirectory, L"gpu_fault.bin"))
            {
                return 0;
            }
            const auto file = Platform::OpenCrashFileForWrite(g_filePath);
            if (!file)
            {
                return 0;
            }
            const bool written = Platform::WriteCrashFile(file, snapshot.VendorBinary, snapshot.VendorBinaryBytes);
            Platform::CloseCrashFile(file);
            return written ? snapshot.VendorBinaryBytes : 0;
        }

        void WriteSignedNumber(TextWriter& out, const char* key, int32_t value) noexcept
        {
            out.Key(key);
            int64_t magnitude = value;
            if (magnitude < 0)
            {
                out.Put('-');
                magnitude = -magnitude;
            }
            WriteDecimal(out, static_cast<uint64_t>(magnitude));
            out.EndLine();
        }

        void WriteHex64(TextWriter& out, const char* key, uint64_t value) noexcept
        {
            out.Key(key);
            out.Hex(value, 16);
            out.EndLine();
        }

        void WriteIndexedPrefix(TextWriter& out, const char* name, uint32_t index) noexcept
        {
            out.Append(name);
            out.Put('[');
            WriteDecimal(out, index);
            out.Append("].");
        }

        void WriteGpuLastPass(TextWriter& out, const GpuFaultSnapshot& snapshot, const RedactionTerms& terms) noexcept
        {
            const int32_t index = snapshot.GpuLastPassCheckpoint;
            const auto* last = index >= 0 ? &snapshot.Checkpoints[index] : nullptr;
            WriteField(out, "gpu_last_pass", last && last->bPassFound ? last->Pass.Name : nullptr, terms);
            out.Key("gpu_last_pass_detail");
            if (last)
            {
                out.Append("seq=");
                WriteDecimal(out, last->Marker);
                if (last->bPassFound)
                {
                    out.Put(';');
                    WritePassLocation(out, last->Pass);
                }
                out.Append(";queue=");
                out.Append(last->QueueName ? last->QueueName : "");
                out.Append(";stage=");
                out.Append(last->StageName ? last->StageName : "");
            }
            out.EndLine();
        }

        void WriteGpuFaultDetails(TextWriter& out, const GpuFaultSnapshot& snapshot, uint32_t binaryWritten,
                                  const RedactionTerms& terms) noexcept
        {
            WriteGpuLastPass(out, snapshot, terms);
            WriteRawField(out, "fault_status", snapshot.FaultStatus);
            WriteSignedNumber(out, "fault_result", snapshot.FaultResult);
            WriteField(out, "description", snapshot.Description, terms);
            out.Number("address_count", snapshot.AddressCount);
            out.Number("address_total", snapshot.AddressTotal);
            for (uint32_t i = 0; i < snapshot.AddressCount; ++i)
            {
                const auto& address = snapshot.Addresses[i];
                WriteIndexedPrefix(out, "address", i);
                WriteRawField(out, "type", address.TypeName);
                WriteIndexedPrefix(out, "address", i);
                WriteHex64(out, "address", address.ReportedAddress);
                WriteIndexedPrefix(out, "address", i);
                out.Number("precision", address.AddressPrecision);
            }

            out.Number("vendor_count", snapshot.VendorCount);
            out.Number("vendor_total", snapshot.VendorTotal);
            for (uint32_t i = 0; i < snapshot.VendorCount; ++i)
            {
                const auto& vendor = snapshot.Vendors[i];
                WriteIndexedPrefix(out, "vendor", i);
                WriteField(out, "description", vendor.Description, terms);
                WriteIndexedPrefix(out, "vendor", i);
                WriteHex64(out, "code", vendor.FaultCode);
                WriteIndexedPrefix(out, "vendor", i);
                WriteHex64(out, "data", vendor.FaultData);
            }
            out.Number("vendor_binary_total", snapshot.VendorBinaryTotalBytes);
            out.Number("vendor_binary_written", binaryWritten);

            WriteRawField(out, "checkpoint_status", snapshot.CheckpointStatus);
            out.Number("checkpoint_count", snapshot.CheckpointCount);
            out.Number("checkpoint_total", snapshot.CheckpointTotal);
            for (uint32_t i = 0; i < snapshot.CheckpointCount; ++i)
            {
                const auto& checkpoint = snapshot.Checkpoints[i];
                WriteIndexedPrefix(out, "checkpoint", i);
                WriteRawField(out, "queue", checkpoint.QueueName);
                WriteIndexedPrefix(out, "checkpoint", i);
                WriteRawField(out, "stage", checkpoint.StageName);
                WriteIndexedPrefix(out, "checkpoint", i);
                out.Number("marker", checkpoint.Marker);
                WriteIndexedPrefix(out, "checkpoint", i);
                WriteField(out, "pass", checkpoint.bPassFound ? checkpoint.Pass.Name : nullptr, terms);
                WriteIndexedPrefix(out, "checkpoint", i);
                out.Key("pass_detail");
                if (checkpoint.bPassFound)
                {
                    WritePassLocation(out, checkpoint.Pass);
                }
                out.EndLine();
            }
            WriteGpuDeviceFields(out, snapshot.Gpu, terms);
            WriteGpuVulkanVersion(out, snapshot.Gpu);
        }

        void WriteGpuFault(const RedactionTerms& terms) noexcept
        {
            bool bComplete = false;
            const auto* snapshot = WaitForGpuFaultSnapshot(2000, bComplete);
            if (!snapshot)
            {
                return;
            }

            // 採取中は開始時に確定した欄だけを読み、バイナリや故障の詳細には触れない。
            const uint32_t binaryWritten = bComplete ? WriteGpuFaultBinary(*snapshot) : 0;
            if (!MakeChildPath(g_filePath, g_reportDirectory, L"gpu_fault.txt"))
            {
                return;
            }
            const auto file = Platform::OpenCrashFileForWrite(g_filePath);
            if (!file)
            {
                return;
            }

            TextWriter out{file, g_reportBuffer, sizeof(g_reportBuffer)};
            out.Append("schema=norves_gpu_fault_v1\n");
            out.Append(terms.bAvailable ? "redaction=applied\n" : "redaction=unavailable\n");
            WriteRawField(out, "snapshot", bComplete ? "complete" : "incomplete");
            WriteRawField(out, "trigger", snapshot->TriggerName);
            WriteSignedNumber(out, "trigger_code", snapshot->TriggerResult);
            WriteRawField(out, "site", snapshot->Site);
            out.Number("injected", snapshot->bInjected ? 1 : 0);
            const auto* cpuPass = snapshot->bCpuLastPassFound ? &snapshot->CpuLastPass : nullptr;
            WriteField(out, "cpu_last_pass", cpuPass ? cpuPass->Name : nullptr, terms);
            out.Key("cpu_last_pass_detail");
            if (cpuPass)
            {
                out.Append("seq=");
                WriteDecimal(out, cpuPass->Seq);
                out.Put(';');
                WritePassLocation(out, *cpuPass);
            }
            out.EndLine();

            if (bComplete)
            {
                WriteGpuFaultDetails(out, *snapshot, binaryWritten, terms);
            }
            out.Flush();
            Platform::CloseCrashFile(file);
        }

        bool WriteFatalReport(CrashKind kind, const char* reason, const CrashExceptionInfo* exception) noexcept
        {
            const char* buildId = GetBuildIdString();
            const uint32_t threadId = exception && exception->ThreadId ? exception->ThreadId
                                                                     : Platform::GetCrashCurrentThreadId();
            const uint64_t now = GetDiagnosticLogTimestampNs();
            const ReportData report{
                buildId, CrashKindToString(kind), reason, exception, threadId, CopyLogTail(),
                CopyRecentCrashPasses(g_passes, CrashReportPassHistoryCount), GetReportRedactionTerms()};

            bool bUseTemp = false;
            while (!CreateReportDirectory(buildId, bUseTemp) || !WriteReport(report))
            {
                if (bUseTemp)
                {
                    return false;
                }
                bUseTemp = true;
            }

            WriteLogTail(now, report.LogCount, report.Terms);
            WriteGpuFault(report.Terms);
            WriteDump(report);

            PathWriter lastDirectory{g_lastReportDirectory};
            lastDirectory.Append(g_reportDirectory);
            return true;
        }
    } // namespace

    const char* CrashKindToString(CrashKind kind) noexcept
    {
        switch (kind)
        {
        case CrashKind::Crash: return "Crash";
        case CrashKind::Terminate: return "Terminate";
        case CrashKind::Abort: return "Abort";
        case CrashKind::FatalRender: return "FatalRender";
        case CrashKind::GpuLost: return "GpuLost";
        case CrashKind::StartupFailure: return "StartupFailure";
        case CrashKind::Hang: return "Hang";
        case CrashKind::DebugTest: return "DebugTest";
        }
        return "Unknown";
    }

    bool InitializeCrashReporter() noexcept
    {
        PrepareRedactionTerms();
        return Platform::InitializeCrashDumpWriter();
    }

    void ShutdownCrashReporter() noexcept
    {
        Platform::ShutdownCrashDumpWriter();
    }

    bool ConfigureStorage(const wchar_t* rootDirectory) noexcept
    {
        uint32_t length = BoundedLength(rootDirectory, CrashPathChars);
        if (length == CrashPathChars)
        {
            InitializeCrashReporter();
            return false;
        }
        while (length && IsPathSeparator(rootDirectory[length - 1]))
        {
            --length;
        }
        const bool bWritable = length && CanCreateReportEntries(rootDirectory, length);
        AccessForUpdate(g_storageRootAccess);
        // 設定時や Reports の取得時に一時フォルダに切り替わっても、元の .session は読めることがある。
        if (!length || !MakeChildPath(g_requestedReports, rootDirectory, L"Reports"))
        {
            g_requestedReports[0] = L'\0';
        }
        if (!bWritable)
        {
            length = 0;
        }
        for (uint32_t i = 0; i < length; ++i)
        {
            g_storageRoot[i] = rootDirectory[i];
        }
        g_storageRoot[length] = L'\0';
        g_storageRootAccess.Store(0, std::memory_order_release);
        return InitializeCrashReporter();
    }

    void UseCrashFallbackStorage() noexcept
    {
        AccessForUpdate(g_storageRootAccess);
        g_storageRoot[0] = L'\0';
        g_storageRootAccess.Store(0, std::memory_order_release);
    }

    void GetRequestedCrashReportsDirectory(wchar_t (&out)[CrashPathChars]) noexcept
    {
        AccessForUpdate(g_storageRootAccess);
        std::copy_n(g_requestedReports, CrashPathChars, out);
        g_storageRootAccess.Store(0, std::memory_order_release);
    }

    void GetCrashFallbackReportsDirectory(wchar_t (&out)[CrashPathChars]) noexcept
    {
        PathWriter path{out};
        if (!BuildFallbackReportsPath(path))
        {
            out[0] = L'\0';
        }
    }

    void SetCrashFallbackFolderName(const wchar_t* name) noexcept
    {
        SetFallbackFolderNames(name, BoundedLength(name, MaxAppFolderChars + 1));
    }

    bool ConfigureStorage(const Boot::BootConfig& config)
    {
        g_dialogSuppressed.Store(Boot::ShouldSuppressFatalErrorDialog(config), std::memory_order_release);
        const Container::String appName = Boot::ResolveUserDataFolderName(config);
        Container::WideString wideName;
        Platform::Utf8ToWide(appName, wideName);
        SetFallbackFolderNames(wideName.c_str(), wideName.size());

        const auto inputs = Platform::RuntimePaths::CollectProcessInputs(config.Arguments, appName);
        const auto paths = Platform::RuntimePaths::Resolve(inputs);
        Container::WideString root;
        Platform::Utf8ToWide(paths.GetUserDataDirectory(), root);
        return ConfigureStorage(root.empty() ? nullptr : root.c_str());
    }

    void SetCrashDialogSuppressed(bool bSuppressed) noexcept
    {
        g_dialogSuppressed.Store(bSuppressed, std::memory_order_release);
    }

    bool IsCrashDialogSuppressed() noexcept
    {
        return g_dialogSuppressed.Load(std::memory_order_acquire);
    }

    uint32_t GetCrashReportsDirectory(wchar_t* out, uint32_t outChars) noexcept
    {
        if (!out || !outChars)
        {
            return 0;
        }
        PathWriter path{out, 0, outChars < CrashPathChars ? outChars : CrashPathChars};
        bool bUseTemp = false;
        if (!PrepareReportsRoot(path, bUseTemp))
        {
            out[0] = L'\0';
            return 0;
        }
        return path.Length;
    }

    void PublishCrashGpuInfo(const CrashGpuInfo& info) noexcept
    {
        AccessForUpdate(g_gpuInfoAccess);
        g_gpuInfoPublished.Store(0, std::memory_order_relaxed);
        g_gpuInfo = info;
        g_gpuInfo.DeviceName[CrashGpuNameBytes - 1] = '\0';
        g_gpuInfoPublished.Store(1, std::memory_order_release);
        g_gpuInfoAccess.Store(0, std::memory_order_release);
    }

    void PublishCrashGpuCandidates(const CrashGpuCandidate* candidates, uint32_t count) noexcept
    {
        AccessForUpdate(g_gpuCandidatesAccess);
        g_gpuCandidates.Total = count;
        g_gpuCandidates.Count = candidates ? std::min(count, CrashGpuCandidateCapacity) : 0;
        for (uint32_t i = 0; i < g_gpuCandidates.Count; ++i)
        {
            auto& item = g_gpuCandidates.Items[i];
            item = candidates[i];
            item.DeviceName[CrashGpuNameBytes - 1] = '\0';
            item.MissingReasons[CrashGpuCandidateReasonBytes - 1] = '\0';
        }
        g_gpuCandidatesAccess.Store(0, std::memory_order_release);
    }

    bool ReportFatal(CrashKind kind, const char* reason, const CrashExceptionInfo* exceptionInfo) noexcept
    {
        uint32_t expected = 0;
        if (!g_reporting.CompareExchangeStrong(expected, 1, std::memory_order_acquire, std::memory_order_relaxed))
        {
            return false;
        }

        const bool written = WriteFatalReport(kind, reason, exceptionInfo);
        if (!written || kind == CrashKind::DebugTest)
        {
            g_reporting.Store(0, std::memory_order_release);
        }
        return written;
    }

    const wchar_t* GetLastCrashReportDirectory() noexcept
    {
        return g_lastReportDirectory;
    }
} // namespace NorvesLib::Core::Diagnostics
