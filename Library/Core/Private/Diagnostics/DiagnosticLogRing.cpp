// クラッシュ報告に使う診断ログのリングを実装する。
#include "Diagnostics/DiagnosticLogRing.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        static_assert(std::atomic<uint64_t>::is_always_lock_free &&
                      std::atomic<uint32_t>::is_always_lock_free &&
                      std::atomic<uint16_t>::is_always_lock_free &&
                      std::atomic<uint8_t>::is_always_lock_free);
        static_assert(std::endian::native == std::endian::little);

        struct FloodEntry
        {
            Thread::Atomic<uint64_t> Key;
            // 上位 32 ビットが窓の秒、下位 32 ビットがその窓で数えた件数。
            Thread::Atomic<uint64_t> State;
            Thread::Atomic<uint32_t> Dropped;
            // 下位 8 ビットがレベル、その直上の 16 ビットが行番号。
            Thread::Atomic<uint32_t> Origin;
            Thread::Atomic<uint64_t> Category[DiagnosticLogCategoryBytes / 8];
        };

        static constinit DiagnosticLogSlot g_slots[DiagnosticLogRingCapacity]{};
        static constinit Thread::Atomic<uint64_t> g_head{0};
        static constinit FloodEntry g_floodTable[DiagnosticLogFloodTableSize]{};
        static constinit Thread::Atomic<uint64_t> g_suppressedTotal{0};

        template <size_t Size>
        void StoreLogWords(Thread::Atomic<uint64_t> (&destination)[Size / sizeof(uint64_t)],
                           const char (&source)[Size]) noexcept
        {
            static_assert(Size % sizeof(uint64_t) == 0);
            for (size_t wordIndex = 0; wordIndex < Size / sizeof(uint64_t); ++wordIndex)
            {
                uint64_t word;
                std::memcpy(&word, source + wordIndex * sizeof(word), sizeof(word));
                destination[wordIndex].Store(word, std::memory_order_relaxed);
            }
        }

        template <size_t Size>
        void LoadLogWords(char (&destination)[Size],
                          const Thread::Atomic<uint64_t> (&source)[Size / sizeof(uint64_t)]) noexcept
        {
            static_assert(Size % sizeof(uint64_t) == 0);
            for (size_t wordIndex = 0; wordIndex < Size / sizeof(uint64_t); ++wordIndex)
            {
                const uint64_t word = source[wordIndex].Load(std::memory_order_relaxed);
                std::memcpy(destination + wordIndex * sizeof(word), &word, sizeof(word));
            }
        }

        size_t CopyLogField(char* destination, size_t capacity, const char* source, size_t length) noexcept
        {
            if (source == nullptr)
            {
                destination[0] = '\0';
                return 0;
            }

            if (length >= capacity)
            {
                length = capacity - 1;
                // 最初に収まらないバイトが UTF-8 の継続バイトなら、その文字の先頭まで戻す。
                while (length > 0 && (static_cast<unsigned char>(source[length]) & 0xC0) == 0x80)
                {
                    --length;
                }
            }

            std::memcpy(destination, source, length);
            destination[length] = '\0';
            return length;
        }

        bool CopyLogCategory(char (&destination)[DiagnosticLogCategoryBytes], const char* source) noexcept
        {
            if (source == nullptr)
            {
                destination[0] = '\0';
                return false;
            }

            size_t length = 0;
            while (length < sizeof(destination) && source[length] != '\0')
            {
                ++length;
            }
            return CopyLogField(destination, sizeof(destination), source, length) < length;
        }

        bool WriteLogRecord(uint64_t timestampNs, uint8_t level, const char* category, uint16_t line,
                            uint32_t threadId, uint8_t flags, const char* text, size_t textLength) noexcept
        {
            const uint64_t index = g_head.FetchAdd(1, std::memory_order_relaxed);
            auto& slot = g_slots[index % DiagnosticLogRingCapacity];
            const uint64_t writingStamp = index * 2 + 1;
            uint64_t stamp = slot.Stamp.Load(std::memory_order_acquire);
            if ((stamp & 1) != 0 || stamp >= writingStamp ||
                !slot.Stamp.CompareExchangeStrong(stamp, writingStamp,
                                                  std::memory_order_acq_rel,
                                                  std::memory_order_relaxed))
            {
                return false;
            }

            // 新しい本文を読んだ側が Stamp の再確認で上書きを検出できるようにする。
            std::atomic_thread_fence(std::memory_order_release);

            char categoryBytes[DiagnosticLogCategoryBytes]{};
            char textBytes[DiagnosticLogTextBytes]{};
            const bool categoryTruncated = CopyLogCategory(categoryBytes, category);
            const size_t copiedTextLength = CopyLogField(textBytes, sizeof(textBytes), text, textLength);
            if (categoryTruncated || (text != nullptr && copiedTextLength < textLength))
            {
                flags |= DiagnosticLogFlagTruncated;
            }

            // NUL を含む本文の制御文字を置換し、診断ログの 1 項目を 1 行に収める。
            for (size_t offset = 0; offset < copiedTextLength; ++offset)
            {
                const auto byte = static_cast<unsigned char>(textBytes[offset]);
                if (byte < 0x20 && byte != '\t')
                {
                    textBytes[offset] = ' ';
                }
            }

            slot.TimestampNs.Store(timestampNs, std::memory_order_relaxed);
            slot.ThreadId.Store(threadId, std::memory_order_relaxed);
            slot.Level.Store(level, std::memory_order_relaxed);
            slot.Flags.Store(flags, std::memory_order_relaxed);
            slot.Line.Store(line, std::memory_order_relaxed);
            StoreLogWords(slot.Category, categoryBytes);
            StoreLogWords(slot.Text, textBytes);
            slot.Stamp.Store(writingStamp + 1, std::memory_order_release);
            return true;
        }

        void WriteSuppressedSummary(uint64_t timestampNs, uint8_t level, const char* category,
                                    uint16_t line, uint32_t threadId, uint32_t dropped) noexcept
        {
            char summary[DiagnosticLogTextBytes];
            const int length = std::snprintf(summary, sizeof(summary),
                                             "省略 %u 件(同じ書式が 1 秒に %u 件を超えた分)",
                                             dropped, DiagnosticLogFloodLimitPerSecond);
            if (length > 0)
            {
                WriteLogRecord(timestampNs, level, category, line, threadId,
                               DiagnosticLogFlagSuppressedSummary, summary, static_cast<size_t>(length));
            }
        }

        FloodEntry* FindFloodEntry(uint64_t floodKey, uint32_t window, uint8_t level, const char* category,
                                   uint16_t line, uint32_t threadId, uint64_t timestampNs) noexcept
        {
            constexpr uint64_t HashMultiplier = 0x9E3779B97F4A7C15ull;
            const uint64_t hash = (floodKey ^ (floodKey >> 32)) * HashMultiplier;
            const size_t start = hash / (UINT64_MAX / DiagnosticLogFloodTableSize + 1);

            constexpr uint32_t MaxAttempts = 3;
            for (uint32_t attempt = 0; attempt < MaxAttempts; ++attempt)
            {
                FloodEntry* firstEmpty = nullptr;
                FloodEntry* oldest = nullptr;
                uint64_t oldestKey = 0;
                uint32_t oldestWindow = 0;
                for (size_t probe = 0; probe < DiagnosticLogFloodTableSize; ++probe)
                {
                    auto& entry = g_floodTable[(start + probe) % DiagnosticLogFloodTableSize];
                    const uint64_t key = entry.Key.Load(std::memory_order_relaxed);
                    if (key == floodKey)
                    {
                        return &entry;
                    }
                    if (key == 0)
                    {
                        if (firstEmpty == nullptr)
                        {
                            firstEmpty = &entry;
                        }
                        continue;
                    }

                    const auto entryWindow = static_cast<uint32_t>(entry.State.Load(std::memory_order_relaxed) >> 32);
                    if (oldest == nullptr || entryWindow < oldestWindow)
                    {
                        oldest = &entry;
                        oldestKey = key;
                        oldestWindow = entryWindow;
                    }
                }

                auto& entry = firstEmpty != nullptr ? *firstEmpty : *oldest;
                uint64_t previousKey = firstEmpty != nullptr ? 0 : oldestKey;
                if (!entry.Key.CompareExchangeStrong(previousKey, floodKey, std::memory_order_relaxed,
                                                     std::memory_order_relaxed))
                {
                    continue;
                }

                if (firstEmpty == nullptr)
                {
                    const uint32_t dropped = entry.Dropped.Exchange(0, std::memory_order_relaxed);
                    if (dropped > 0)
                    {
                        const uint32_t origin = entry.Origin.Load(std::memory_order_relaxed);
                        char previousCategory[DiagnosticLogCategoryBytes];
                        LoadLogWords(previousCategory, entry.Category);
                        WriteSuppressedSummary(timestampNs, static_cast<uint8_t>(origin), previousCategory,
                                               static_cast<uint16_t>(origin >> 8), threadId, dropped);
                    }
                }

                entry.State.Store(static_cast<uint64_t>(window) << 32, std::memory_order_relaxed);
                if (firstEmpty != nullptr)
                {
                    entry.Dropped.Store(0, std::memory_order_relaxed);
                }
                entry.Origin.Store((static_cast<uint32_t>(line) << 8) | level, std::memory_order_relaxed);
                char categoryBytes[DiagnosticLogCategoryBytes]{};
                CopyLogCategory(categoryBytes, category);
                StoreLogWords(entry.Category, categoryBytes);
                return &entry;
            }

            return nullptr;
        }
    }

    bool WriteDiagnosticLog(uint8_t level, const char* category, uint32_t line, uint32_t threadId,
                            uint64_t floodKey, const char* text, size_t textLength) noexcept
    {
        const uint64_t timestampNs = GetDiagnosticLogTimestampNs();
        const auto recordLine = static_cast<uint16_t>(line > UINT16_MAX ? UINT16_MAX : line);
        constexpr uint64_t NanosecondsPerSecond = 1'000'000'000;
        const auto window = static_cast<uint32_t>(timestampNs / NanosecondsPerSecond);
        FloodEntry* flood = floodKey != 0
                                ? FindFloodEntry(floodKey, window, level, category, recordLine, threadId, timestampNs)
                                : nullptr;
        if (flood != nullptr)
        {
            uint64_t state = flood->State.Load(std::memory_order_relaxed);
            for (;;)
            {
                const auto currentWindow = static_cast<uint32_t>(state >> 32);
                const auto count = static_cast<uint32_t>(state);
                const bool advanceWindow = window > currentWindow;
                if (!advanceWindow && count >= DiagnosticLogFloodLimitPerSecond)
                {
                    flood->Dropped.FetchAdd(1, std::memory_order_relaxed);
                    g_suppressedTotal.FetchAdd(1, std::memory_order_relaxed);
                    return false;
                }

                const uint64_t nextState = advanceWindow ? (static_cast<uint64_t>(window) << 32) | 1 : state + 1;
                if (!flood->State.CompareExchangeStrong(state, nextState, std::memory_order_relaxed,
                                                       std::memory_order_relaxed))
                {
                    continue;
                }

                if (advanceWindow)
                {
                    const uint32_t dropped = flood->Dropped.Exchange(0, std::memory_order_relaxed);
                    if (dropped > 0)
                    {
                        WriteSuppressedSummary(timestampNs, level, category, recordLine, threadId, dropped);
                    }
                }

                break;
            }
        }

        return WriteLogRecord(timestampNs, level, category, recordLine, threadId, DiagnosticLogFlagNone,
                              text, textLength);
    }

    uint64_t GetDiagnosticLogHead() noexcept
    {
        return g_head.Load(std::memory_order_relaxed);
    }

    uint64_t GetDiagnosticLogOldestIndex() noexcept
    {
        const uint64_t head = GetDiagnosticLogHead();
        return head > DiagnosticLogRingCapacity ? head - DiagnosticLogRingCapacity : 0;
    }

    bool ReadDiagnosticLog(uint64_t index, DiagnosticLogRecord& out) noexcept
    {
        if (index < GetDiagnosticLogOldestIndex() || index >= GetDiagnosticLogHead())
        {
            return false;
        }

        const auto& slot = g_slots[index % DiagnosticLogRingCapacity];
        const uint64_t stamp = slot.Stamp.Load(std::memory_order_acquire);
        if (stamp != index * 2 + 2)
        {
            return false;
        }

        DiagnosticLogRecord record{};
        record.TimestampNs = slot.TimestampNs.Load(std::memory_order_relaxed);
        record.ThreadId = slot.ThreadId.Load(std::memory_order_relaxed);
        record.Level = slot.Level.Load(std::memory_order_relaxed);
        record.Flags = slot.Flags.Load(std::memory_order_relaxed);
        record.Line = slot.Line.Load(std::memory_order_relaxed);
        LoadLogWords(record.Category, slot.Category);
        LoadLogWords(record.Text, slot.Text);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (stamp != slot.Stamp.Load(std::memory_order_relaxed))
        {
            return false;
        }

        out = record;
        out.Index = index;
        out.Category[DiagnosticLogCategoryBytes - 1] = '\0';
        out.Text[DiagnosticLogTextBytes - 1] = '\0';
        return true;
    }

    uint64_t GetDiagnosticLogSuppressedTotal() noexcept
    {
        return g_suppressedTotal.Load(std::memory_order_relaxed);
    }

    uint64_t GetDiagnosticLogTimestampNs() noexcept
    {
        const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    }

} // namespace NorvesLib::Core::Diagnostics
