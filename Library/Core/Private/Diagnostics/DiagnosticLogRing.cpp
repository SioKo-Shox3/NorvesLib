// クラッシュ報告に使う診断ログのリングを実装する。
#include "Diagnostics/DiagnosticLogRing.h"

#include <chrono>
#include <cstdio>
#include <cstring>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        struct FloodEntry
        {
            Thread::Atomic<uint64_t> Key;
            Thread::Atomic<uint64_t> WindowSecond;
            Thread::Atomic<uint32_t> Count;
            Thread::Atomic<uint32_t> Dropped;
        };

        static constinit DiagnosticLogSlot g_slots[DiagnosticLogRingCapacity]{};
        static constinit Thread::Atomic<uint64_t> g_head{0};
        static constinit FloodEntry g_floodTable[DiagnosticLogFloodTableSize]{};
        static constinit Thread::Atomic<uint64_t> g_suppressedTotal{0};

        constexpr size_t SlotPayloadOffset = offsetof(DiagnosticLogSlot, TimestampNs);
        constexpr size_t RecordPayloadOffset = offsetof(DiagnosticLogRecord, TimestampNs);
        constexpr size_t PayloadSize = sizeof(DiagnosticLogRecord) - RecordPayloadOffset;
        static_assert(SlotPayloadOffset == RecordPayloadOffset);
        static_assert(offsetof(DiagnosticLogSlot, Text) == offsetof(DiagnosticLogRecord, Text));
        static_assert(sizeof(DiagnosticLogSlot) - SlotPayloadOffset == PayloadSize);

        FloodEntry* FindFloodEntry(uint64_t floodKey) noexcept
        {
            constexpr uint64_t HashMultiplier = 0x9E3779B97F4A7C15ull;
            const uint64_t hash = (floodKey ^ (floodKey >> 32)) * HashMultiplier;
            const size_t start = hash / (UINT64_MAX / DiagnosticLogFloodTableSize + 1);

            for (size_t probe = 0; probe < 4; ++probe)
            {
                auto& entry = g_floodTable[(start + probe) % DiagnosticLogFloodTableSize];
                uint64_t key = entry.Key.Load(std::memory_order_relaxed);
                if (key == 0 && entry.Key.CompareExchangeStrong(key, floodKey,
                                                                std::memory_order_relaxed,
                                                                std::memory_order_relaxed))
                {
                    return &entry;
                }
                if (key == floodKey)
                {
                    return &entry;
                }
            }

            return nullptr;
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

        bool WriteLogRecord(uint64_t timestampNs, uint8_t level, const char* category, uint32_t line,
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

            slot.TimestampNs = timestampNs;
            slot.ThreadId = threadId;
            slot.Level = level;
            slot.Line = static_cast<uint16_t>(line > UINT16_MAX ? UINT16_MAX : line);

            size_t categoryLength = 0;
            if (category != nullptr)
            {
                while (categoryLength < DiagnosticLogCategoryBytes && category[categoryLength] != '\0')
                {
                    ++categoryLength;
                }
            }
            const size_t copiedCategoryLength = CopyLogField(slot.Category, sizeof(slot.Category), category, categoryLength);
            const size_t copiedTextLength = CopyLogField(slot.Text, sizeof(slot.Text), text, textLength);
            if (copiedCategoryLength < categoryLength || (text != nullptr && copiedTextLength < textLength))
            {
                flags |= DiagnosticLogFlagTruncated;
            }
            slot.Flags = flags;

            // NUL を含む本文の制御文字を置換し、診断ログの 1 項目を 1 行に収める。
            for (size_t offset = 0; offset < copiedTextLength; ++offset)
            {
                const auto byte = static_cast<unsigned char>(slot.Text[offset]);
                if (byte < 0x20 && byte != '\t')
                {
                    slot.Text[offset] = ' ';
                }
            }

            slot.Stamp.Store(writingStamp + 1, std::memory_order_release);
            return true;
        }
    }

    bool WriteDiagnosticLog(uint8_t level, const char* category, uint32_t line, uint32_t threadId,
                            uint64_t floodKey, const char* text, size_t textLength) noexcept
    {
        const uint64_t timestampNs = GetDiagnosticLogTimestampNs();
        FloodEntry* flood = floodKey != 0 ? FindFloodEntry(floodKey) : nullptr;
        if (flood != nullptr)
        {
            constexpr uint64_t NanosecondsPerSecond = 1'000'000'000;
            const uint64_t window = timestampNs / NanosecondsPerSecond;
            uint64_t previousWindow = flood->WindowSecond.Load(std::memory_order_relaxed);
            if (previousWindow != window &&
                flood->WindowSecond.CompareExchangeStrong(previousWindow, window,
                                                          std::memory_order_relaxed,
                                                          std::memory_order_relaxed))
            {
                // 窓の切り替えと件数の更新は別々に行うため、境界付近の件数にはずれが出る。
                flood->Count.Store(0, std::memory_order_relaxed);
                const uint32_t dropped = flood->Dropped.Exchange(0, std::memory_order_relaxed);
                if (dropped > 0)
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
            }

            const uint32_t count = flood->Count.FetchAdd(1, std::memory_order_relaxed) + 1;
            if (count > DiagnosticLogFloodLimitPerSecond)
            {
                flood->Dropped.FetchAdd(1, std::memory_order_relaxed);
                g_suppressedTotal.FetchAdd(1, std::memory_order_relaxed);
                return false;
            }
        }

        return WriteLogRecord(timestampNs, level, category, line, threadId, DiagnosticLogFlagNone, text, textLength);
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

        std::memcpy(reinterpret_cast<char*>(&out) + RecordPayloadOffset,
                    reinterpret_cast<const char*>(&slot) + SlotPayloadOffset, PayloadSize);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (stamp != slot.Stamp.Load(std::memory_order_relaxed))
        {
            return false;
        }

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
