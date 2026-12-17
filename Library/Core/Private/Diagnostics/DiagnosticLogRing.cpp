// クラッシュ報告に使う診断ログのリングを実装する。
#include "Diagnostics/DiagnosticLogRing.h"
#include "Logging/LogTypes.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        static_assert(std::atomic<uint64_t>::is_always_lock_free &&
                      std::atomic<uint32_t>::is_always_lock_free &&
                      std::atomic<uint16_t>::is_always_lock_free &&
                      std::atomic<uint8_t>::is_always_lock_free);
        static_assert(std::endian::native == std::endian::little);

        struct FloodOrigin
        {
            uint8_t Level;
            uint16_t Line;
            char Category[DiagnosticLogCategoryBytes];
        };

        struct FloodEntry
        {
            // 0 は空き枠。あふれ枠ではキーを使わない。
            uint64_t Key;
            // 窓の秒、その窓で通した件数と省略した件数、省略行の見出し。
            uint64_t Window;
            uint32_t Count;
            uint32_t Dropped;
            FloodOrigin Origin;
        };

        enum class FloodSummaryKind : uint8_t
        {
            Format,
            Overflow,
            Contended
        };

        struct FloodSummary
        {
            uint32_t Dropped;
            FloodOrigin Origin;
            FloodSummaryKind Kind;
        };

        constexpr size_t MaxFloodSummaries = DiagnosticLogFloodTableSize + 2;
        constexpr FloodOrigin ContendedFloodOrigin{
            static_cast<uint8_t>(Logging::LogLevel::Warning), 0, "DiagnosticLogRing"};

        static constinit DiagnosticLogSlot g_slots[DiagnosticLogRingCapacity]{};
        static constinit Thread::Atomic<uint64_t> g_head{0};
        // キーと件数を一緒に初期化し、今の窓の件数を枠の入れ替えで戻さない。
        static constinit Thread::Atomic<uint32_t> g_floodGuard{0};
        static constinit FloodEntry g_floodTable[DiagnosticLogFloodTableSize]{};
        static constinit FloodEntry g_floodOverflow{};
        // 上位 32 ビットに窓の秒、下位 32 ビットにその窓で受けた件数（通した分と省略した分の合計）を保持する。
        static constinit Thread::Atomic<uint64_t> g_floodContended{0};
        static constinit Thread::Atomic<uint64_t> g_suppressedTotal{0};
        static constinit Thread::Atomic<uint64_t> g_suppressedUnwritten{0};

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

        void PauseFloodGuardWait() noexcept
        {
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
            _mm_pause();
#elif defined(_M_ARM64)
            __yield();
#endif
        }

        bool TryAcquireFloodGuard() noexcept
        {
            constexpr uint32_t MaxAttempts = 1024;
            for (uint32_t attempt = 0; attempt < MaxAttempts; ++attempt)
            {
                if (g_floodGuard.Load(std::memory_order_relaxed) == 0)
                {
                    uint32_t expected = 0;
                    if (g_floodGuard.CompareExchangeStrong(expected, 1, std::memory_order_acquire,
                                                            std::memory_order_relaxed))
                    {
                        return true;
                    }
                }
                PauseFloodGuardWait();
            }
            return false;
        }

        // 窓を進める CAS に成功した呼び出しだけが、更新前の値から前の窓の省略件数を取り出す。
        // CAS 後に省略した分は新しい窓の件数に入り、前の窓の省略には混ざらない。
        bool CountContendedWrite(uint64_t window, uint32_t& droppedToReport) noexcept
        {
            const auto windowSeconds = static_cast<uint32_t>(window > UINT32_MAX ? UINT32_MAX : window);
            droppedToReport = 0;
            uint64_t state = g_floodContended.Load(std::memory_order_relaxed);
            for (;;)
            {
                const auto stateWindow = static_cast<uint32_t>(state >> 32);
                const auto total = static_cast<uint32_t>(state);
                // 遅れてきた書き込みも保存済みの窓で数え、窓を巻き戻さない。
                const bool advanceWindow = windowSeconds > stateWindow;
                if (!advanceWindow && total == UINT32_MAX)
                {
                    break;
                }

                const uint32_t nextWindow = advanceWindow ? windowSeconds : stateWindow;
                const uint32_t nextTotal = advanceWindow ? 1 : total + 1;
                const uint64_t nextState = (static_cast<uint64_t>(nextWindow) << 32) | nextTotal;
                if (!g_floodContended.CompareExchangeWeak(state, nextState, std::memory_order_acq_rel,
                                                         std::memory_order_relaxed))
                {
                    continue;
                }

                if (advanceWindow)
                {
                    droppedToReport = total > DiagnosticLogFloodLimitPerSecond
                                          ? total - DiagnosticLogFloodLimitPerSecond
                                          : 0;
                    return true;
                }
                if (total < DiagnosticLogFloodLimitPerSecond)
                {
                    return true;
                }
                break;
            }

            g_suppressedTotal.FetchAdd(1, std::memory_order_relaxed);
            return false;
        }

        // 書き込みを数えずに窓を進める場合も、CAS に成功した呼び出しだけが前の窓の省略を取り出す。
        // 失敗した場合は、読み直した窓と件数で回収できるかを判定し直す。
        uint32_t CollectContendedDrops(uint64_t window) noexcept
        {
            const auto windowSeconds = static_cast<uint32_t>(window > UINT32_MAX ? UINT32_MAX : window);
            uint64_t state = g_floodContended.Load(std::memory_order_relaxed);
            for (;;)
            {
                const auto stateWindow = static_cast<uint32_t>(state >> 32);
                const auto total = static_cast<uint32_t>(state);
                if (windowSeconds <= stateWindow || total <= DiagnosticLogFloodLimitPerSecond)
                {
                    return 0;
                }

                const uint64_t nextState = static_cast<uint64_t>(windowSeconds) << 32;
                if (g_floodContended.CompareExchangeWeak(state, nextState, std::memory_order_acq_rel,
                                                        std::memory_order_relaxed))
                {
                    return total - DiagnosticLogFloodLimitPerSecond;
                }
            }
        }

        FloodOrigin MakeFloodOrigin(uint8_t level, const char* category, uint16_t line) noexcept
        {
            FloodOrigin origin{};
            origin.Level = level;
            origin.Line = line;
            CopyLogCategory(origin.Category, category);
            return origin;
        }

        void CaptureFloodSummary(FloodEntry& entry, FloodSummary& summary, FloodSummaryKind kind) noexcept
        {
            summary = {entry.Dropped, entry.Origin, kind};
            entry.Dropped = 0;
        }

        // 表の排他の中で呼ぶ。窓が変わった後に表の排他を最初に取った書き込みが、窓の過ぎた全部の枠
        // （表の 64 枠・あふれ枠・取り合いの枠）の省略を控えて 0 に戻す。表とあふれ枠は枠の窓を進める前に
        // 控えるので、省略はその枠の窓の分として 1 回だけ書かれる。
        bool CountFloodWrite(uint64_t floodKey, uint64_t window, uint8_t level, const char* category,
                             uint16_t line, FloodSummary (&summaries)[MaxFloodSummaries],
                             size_t& summaryCount) noexcept
        {
            FloodEntry* own = nullptr;
            FloodEntry* firstEmpty = nullptr;
            FloodEntry* oldest = nullptr;

            if (g_floodOverflow.Window < window && g_floodOverflow.Dropped > 0)
            {
                CaptureFloodSummary(g_floodOverflow, summaries[summaryCount++], FloodSummaryKind::Overflow);
            }
            const uint32_t contendedDropped = CollectContendedDrops(window);
            if (contendedDropped != 0)
            {
                summaries[summaryCount++] = {contendedDropped, ContendedFloodOrigin, FloodSummaryKind::Contended};
            }

            for (auto& entry : g_floodTable)
            {
                if (entry.Key == 0)
                {
                    if (firstEmpty == nullptr)
                    {
                        firstEmpty = &entry;
                    }
                    continue;
                }
                if (entry.Key == floodKey)
                {
                    own = &entry;
                }
                if (entry.Window >= window)
                {
                    continue;
                }

                if (oldest == nullptr || entry.Window < oldest->Window)
                {
                    oldest = &entry;
                }

                if (entry.Dropped > 0)
                {
                    CaptureFloodSummary(entry, summaries[summaryCount++], FloodSummaryKind::Format);
                }
            }

            // 空き枠は先に読み飛ばしているので、キー 0 が自分の枠として見つかることはない。
            if (floodKey == 0)
            {
                return true;
            }

            FloodEntry* const replacement = firstEmpty != nullptr ? firstEmpty : oldest;
            if (own == nullptr && replacement != nullptr)
            {
                *replacement = {floodKey, window, 1, 0, MakeFloodOrigin(level, category, line)};
                return true;
            }

            // 表に入らない書式をまとめて制限し、1 つの書式の洪水でリングの 2048 枠が
            // 上書きされ、クラッシュ前の手がかりが消えるのを防ぐ。
            const bool overflow = own == nullptr;
            auto& entry = overflow ? g_floodOverflow : *own;
            if (window > entry.Window)
            {
                entry.Window = window;
                entry.Count = 0;
            }
            if (overflow && entry.Count == 0)
            {
                entry.Origin = MakeFloodOrigin(level, category, line);
            }
            if (entry.Count >= DiagnosticLogFloodLimitPerSecond)
            {
                ++entry.Dropped;
                g_suppressedTotal.FetchAdd(1, std::memory_order_relaxed);
                return false;
            }

            ++entry.Count;
            return true;
        }

        // 件数を 0 に戻した後の省略は、この関数で必ず行にするか、件数を g_suppressedUnwritten に加える。
        void WriteSuppressedSummary(uint64_t timestampNs, uint32_t threadId, const FloodSummary& entry) noexcept
        {
            char summary[DiagnosticLogTextBytes];
            int length = 0;
            switch (entry.Kind)
            {
            case FloodSummaryKind::Format:
                length = std::snprintf(summary, sizeof(summary),
                                       "省略 %u 件(同じ書式が 1 秒に %u 件を超えた分)",
                                       entry.Dropped, DiagnosticLogFloodLimitPerSecond);
                break;
            case FloodSummaryKind::Overflow:
                length = std::snprintf(summary, sizeof(summary),
                                       "省略 %u 件(頻度制限の表が満杯の間に、表に入らなかった書式が 1 秒に %u 件を超えた分)",
                                       entry.Dropped, DiagnosticLogFloodLimitPerSecond);
                break;
            case FloodSummaryKind::Contended:
                length = std::snprintf(summary, sizeof(summary),
                                       "省略 %u 件(頻度制限の表の排他を取れなかった書き込みが 1 秒に %u 件を超えた分)",
                                       entry.Dropped, DiagnosticLogFloodLimitPerSecond);
                break;
            }
            if (length > 0)
            {
                for (uint32_t attempt = 0; attempt <= DiagnosticLogRingCapacity; ++attempt)
                {
                    if (WriteLogRecord(timestampNs, entry.Origin.Level, entry.Origin.Category, entry.Origin.Line, threadId,
                                       DiagnosticLogFlagSuppressedSummary, summary, static_cast<size_t>(length)))
                    {
                        return;
                    }
                }
            }
            g_suppressedUnwritten.FetchAdd(entry.Dropped, std::memory_order_relaxed);
        }
    }

    bool WriteDiagnosticLog(uint8_t level, const char* category, uint32_t line, uint32_t threadId,
                            uint64_t floodKey, const char* text, size_t textLength) noexcept
    {
        const auto recordLine = static_cast<uint16_t>(line > UINT16_MAX ? UINT16_MAX : line);
        const bool acquiredFloodGuard = TryAcquireFloodGuard();
        constexpr uint64_t NanosecondsPerSecond = 1'000'000'000;
        const uint64_t timestampNs = GetDiagnosticLogTimestampNs();
        const uint64_t window = timestampNs / NanosecondsPerSecond;
        if (!acquiredFloodGuard)
        {
            // Logger は sink を直列に呼ぶため、取り合いはこの関数を Logger を通さずに複数のスレッドから
            // 直接呼ぶ場合に起きる。排他を持つスレッドが止まっても、キー 0 も含めて取り合いの枠で
            // 1 秒に 30 件まで通す。ここで控えるのは取り合いの枠の省略だけで、表の 64 枠とあふれ枠の
            // 省略は枠に残す。それらは次に表の排他を取った書き込みが CountFloodWrite で控えるので、
            // 省略の行はこの本文より後に出ることがある。
            uint32_t droppedToReport = 0;
            const bool write = CountContendedWrite(window, droppedToReport);
            if (droppedToReport != 0)
            {
                WriteSuppressedSummary(timestampNs, threadId,
                                       {droppedToReport, ContendedFloodOrigin, FloodSummaryKind::Contended});
            }
            return write && WriteLogRecord(timestampNs, level, category, recordLine, threadId, DiagnosticLogFlagNone,
                                           text, textLength);
        }

        FloodSummary summaries[MaxFloodSummaries];
        size_t summaryCount = 0;
        const bool write = CountFloodWrite(floodKey, window, level, category, recordLine, summaries, summaryCount);
        g_floodGuard.Store(0, std::memory_order_release);

        for (size_t index = 0; index < summaryCount; ++index)
        {
            WriteSuppressedSummary(timestampNs, threadId, summaries[index]);
        }

        return write && WriteLogRecord(timestampNs, level, category, recordLine, threadId, DiagnosticLogFlagNone,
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

    uint64_t GetDiagnosticLogSuppressedUnwritten() noexcept
    {
        return g_suppressedUnwritten.Load(std::memory_order_relaxed);
    }

    uint64_t GetDiagnosticLogTimestampNs() noexcept
    {
        const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    }

} // namespace NorvesLib::Core::Diagnostics
