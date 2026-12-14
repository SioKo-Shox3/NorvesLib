// ファイルの内容が連続して同じになるまで変更通知を保留する。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    // FNV-1a 64。分割して渡しても全体を一度に渡した場合と同じ値になる。
    class ContentHasher final
    {
    public:
        void Update(const void* data, size_t size) noexcept;
        uint64_t GetValue() const noexcept { return m_Value; }

    private:
        uint64_t m_Value = 14695981039346656037ull;
    };

    uint64_t ComputeContentHash(Container::Span<const uint8_t> bytes) noexcept;

    class PollIntervalTimer final
    {
    public:
        static constexpr double DefaultIntervalSeconds = 0.25;
        void Reset() noexcept;
        // 呼び出し側で経過時間を有限かつ非負に、間隔を有限かつ正に限定する。
        bool IsDue(double elapsedSeconds, double interval = DefaultIntervalSeconds) noexcept;

    private:
        double m_Elapsed = 0;
        bool m_bFirst = true;
    };

    enum class FileChangeKind : uint8_t
    {
        Added,
        Modified,
        Removed
    };

    struct FileChangeEvent
    {
        Container::AnsiString Path;
        FileChangeKind Kind = FileChangeKind::Modified;
    };

    enum class FileSettleState : uint8_t
    {
        Unknown, // 監視が無効、未登録、またはまだ一度も観測していない。
        Waiting, // 読み取りに失敗した（初回の観測を含む）か、変更が落ち着くのを待っている。
        Settled  // 最後の観測で内容が確定している。
    };

    struct SettledFileContent
    {
        FileSettleState State = FileSettleState::Unknown;
        bool bExists = false; // Settled のときだけ有効。
        uint64_t Hash = 0;    // Settled でファイルが存在するときだけ有効。
    };

    // GameThread 専用。登録後の最初の観測は通知せず、以後の比較の基準にする。
    class FileChangeWatcher final
    {
    public:
        static constexpr double DefaultPollIntervalSeconds = PollIntervalTimer::DefaultIntervalSeconds;
        static constexpr uint32_t StablePollCount = 2;

        static bool IsEnabled() noexcept;
        // UTF-8 の相対パスは作業ディレクトリを基準にする。通知の区切りは常に /。
        bool AddFile(Container::AnsiStringView path);
        // 拡張子は .glsl の形式で指定する。大文字小文字を区別せず、空の一覧は全件に一致する。
        bool AddDirectory(Container::AnsiStringView directory,
                          Container::Span<const Container::AnsiStringView> extensions,
                          bool bRecursive = true);
        void Clear();
        // 有限の正の値だけを受け付ける。Clear 後も設定した間隔を使う。
        void SetPollInterval(double seconds);
        // 実時間の経過を渡す。確定した変更を末尾に加え、その件数を返す。
        size_t Poll(double elapsedSeconds, Container::VariableArray<FileChangeEvent>& outEvents);
        // 最後の Poll までに確定した内容を返す。通知の状態は変えない。
        SettledFileContent QuerySettledContent(Container::AnsiStringView path) const;

    private:
#if NORVES_ENABLE_STATS && defined(_WIN32)
        struct Directory
        {
            Container::AnsiString Path;
            Container::VariableArray<Container::AnsiString> Extensions;
            bool bRecursive = true;
            bool bFirst = true;
        };

        struct Observation
        {
            uint64_t Size = 0;
            uint64_t WriteTime = 0;
            uint64_t ChangeTime = 0;
            uint64_t FileIndex = 0;
            uint64_t Hash = 0;
            uint32_t VolumeSerialNumber = 0;
            bool bExists = false;

            bool SameMetadata(const Observation& other) const noexcept;
            bool SameContent(const Observation& other) const noexcept;
        };

        struct File
        {
            Container::AnsiString Path;
            Container::AnsiString Key;
            Observation Confirmed;
            Observation Pending;
            uint32_t Consecutive = 0;
            bool bNeedsBaseline = true;
            bool bWaiting = false;
            bool bExplicit = false;
        };

        static bool ReadHandleMetadata(void* handle, Observation& out);
        static bool ReadMetadata(const wchar_t* path, Observation& out);
        static bool ReadHash(const wchar_t* path, Observation& out);
        static void Observe(File& file, Container::VariableArray<FileChangeEvent>& outEvents);
        void DiscoverFiles();

        Container::VariableArray<Directory> m_Directories;
        Container::VariableArray<File> m_Files;
        PollIntervalTimer m_Timer;
        double m_Interval = DefaultPollIntervalSeconds;
#endif
    };
} // 名前空間 NorvesLib::Core::Asset
