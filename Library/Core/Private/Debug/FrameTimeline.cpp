#include "Debug/FrameTimeline.h"

#if NORVES_ENABLE_STATS

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <new>
#include <thread>
#include <type_traits>

#ifdef _WIN32
#include <Windows.h>
#else
#include <chrono>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace NorvesLib::Debug
{
    using Core::Container::String;
    using Core::Container::TUniquePtr;
    using Core::Container::VariableArray;

    namespace
    {
        constexpr uint64_t RingIndexMask = FrameTimelineRingCapacity - 1u;
        constexpr uint64_t FrameMarkerIndexMask = FrameTimelineFrameMarkerCapacity - 1u;
        constexpr uint64_t GPUSampleIndexMask = FrameTimelineGPUSampleCapacity - 1u;
        constexpr uint64_t GPUSubmitIndexMask = FrameTimelineGPUSubmitCapacity - 1u;
        constexpr size_t FrameIndexMarkerCapacity = 256u;
        constexpr size_t TimeIndexMarkerCapacity = 16384u;
        constexpr int64_t TimeQuantaPerSecond = 250;
        constexpr uint64_t InvalidMarkerKey = UINT64_MAX;
        static_assert(FrameIndexMarkerCapacity > FrameTimelineDefaultFrameWindow);
        static_assert(TimeIndexMarkerCapacity > FrameTimelineMaxRetentionSeconds * TimeQuantaPerSecond);
        // 区間 1 件を atomic に持つ 8 バイトの語の数
        constexpr size_t EventWordCount = sizeof(FrameTimelineEvent) / sizeof(uint64_t);
        constexpr size_t EventEndTicksWordIndex = offsetof(FrameTimelineEvent, EndTicks) / sizeof(uint64_t);
        static_assert(sizeof(FrameTimelineEvent) % sizeof(uint64_t) == 0u, "区間は 8 バイトの語へ割り切れる大きさにする");
        static_assert(offsetof(FrameTimelineEvent, EndTicks) == 10u * sizeof(uint64_t), "終了時刻は先頭から 10 語分の位置に置く");
        static_assert(std::is_trivially_copyable_v<FrameTimelineEvent>, "区間は語へ写せる型にする");
        // 回収の列に残すリングの本数の上限(超えたら古いものから解放する)
        constexpr size_t MaxRetiredRings = 64u;

        uint32_t GetCurrentOsThreadId()
        {
#ifdef _WIN32
            return static_cast<uint32_t>(::GetCurrentThreadId());
#else
            return static_cast<uint32_t>(syscall(SYS_gettid));
#endif
        }

        // src を cap バイト(NUL を含む)へ写す。切り詰めるときは UTF-8 の文字の途中で切らない。null は空文字列
        void CopyTruncatedUtf8(char* dst, size_t cap, const char* src)
        {
            if (src == nullptr)
            {
                dst[0] = '\0';
                return;
            }

            size_t length = 0;
            while (length < cap && src[length] != '\0')
            {
                ++length;
            }

            if (length >= cap)
            {
                length = cap - 1u;
                // 切る位置が続きのバイト(10xxxxxx)なら、その文字の先頭まで戻して文字ごと落とす
                while (length > 0u && (static_cast<unsigned char>(src[length]) & 0xC0u) == 0x80u)
                {
                    --length;
                }
            }

            std::memcpy(dst, src, length);
            dst[length] = '\0';
        }

#ifdef _WIN32
        // UTF-16 の文字列を UTF-8 の String にする
        void WideToUtf8(const wchar_t* wide, String& outText)
        {
            outText.clear();
            if (wide == nullptr || wide[0] == L'\0')
            {
                return;
            }

            const int required = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (required <= 1)
            {
                return;
            }

            VariableArray<char> buffer(static_cast<size_t>(required), '\0');
            if (::WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer.data(), required, nullptr, nullptr) > 0)
            {
                outText = String(buffer.data());
            }
        }

        // スレッドの OS の名前(SetThreadDescription で付けたもの)を引く
        void QueryThreadDescription(HANDLE thread, String& outName)
        {
            outName.clear();
            if (thread == nullptr)
            {
                return;
            }

            PWSTR description = nullptr;
            if (SUCCEEDED(::GetThreadDescription(thread, &description)) && description != nullptr)
            {
                WideToUtf8(description, outName);
                ::LocalFree(description);
            }
        }

        void QueryCurrentThreadDescription(String& outName)
        {
            QueryThreadDescription(::GetCurrentThread(), outName);
        }

        void QueryThreadDescriptionById(uint32_t osThreadId, String& outName)
        {
            outName.clear();
            HANDLE thread = ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(osThreadId));
            if (thread != nullptr)
            {
                QueryThreadDescription(thread, outName);
                ::CloseHandle(thread);
            }
        }
#else
        void QueryCurrentThreadDescription(String& outName)
        {
            outName.clear();
        }

        void QueryThreadDescriptionById(uint32_t, String& outName)
        {
            outName.clear();
        }
#endif
    } // namespace

    namespace Detail
    {
        /**
         * @brief リングの 1 項目(Seq は seqlock の番号。index*2+1 が書き込み中、index*2+2 が書き終わり)
         *
         * 区間の中身は 8 バイトずつ atomic の語に持つ。書き手の上書きと読み手の写しが重なっても、
         * どちらも atomic の読み書きなのでデータ競合にならず、読み手は Seq の変化で写しを捨てる。
         */
        struct FrameTimelineRingSlot
        {
            NorvesLib::Thread::Atomic<uint64_t> Seq;
            NorvesLib::Thread::Atomic<uint64_t> Words[EventWordCount];
        };

        // 区間の実データを保持し、目印の表とは別に解放できる。
        struct FrameTimelineRingSlots
        {
            FrameTimelineRingSlot Slots[FrameTimelineRingCapacity];
        };

        // 鍵(フレーム番号か 4 ms の刻み)が変わった最初の区間の番号と終了時刻を持つ。
        struct TimelineIndexMarker
        {
            NorvesLib::Thread::Atomic<uint64_t> Key{InvalidMarkerKey};
            NorvesLib::Thread::Atomic<uint64_t> FirstIndex;
            NorvesLib::Thread::Atomic<int64_t> FirstEndTicks;
        };

        // 固定長の目印の表と、書き込み位置を決める累計件数を持つ。
        template <size_t Capacity>
        struct TimelineIndexMarkers
        {
            static_assert((Capacity & (Capacity - 1u)) == 0u);
            TimelineIndexMarker Entries[Capacity];
            NorvesLib::Thread::Atomic<uint64_t> Count;
            // 無効の印と同じ最大の鍵が実際に現れた場合の位置
            NorvesLib::Thread::Atomic<uint64_t> MaxKeyFirstIndex{UINT64_MAX};
        };

        /** @brief 書き手は持ち主のスレッド 1 つ。切り出しと登録・回収は m_Mutex で排他する */
        struct FrameTimelineRing
        {
            TUniquePtr<FrameTimelineRingSlots> Storage;
            // 書いた総数(持ち主のスレッドだけが進める)
            NorvesLib::Thread::Atomic<uint64_t> Head;
            // 上書きで最後に捨てた区間の終了時刻。記憶を手放すときは最後に残っていた区間の終了時刻を入れる。
            NorvesLib::Thread::Atomic<int64_t> DroppedEndTicks{INT64_MIN};
            TimelineIndexMarkers<FrameIndexMarkerCapacity> FrameIndices;
            TimelineIndexMarkers<TimeIndexMarkerCapacity> TimeIndices;
            uint32_t OsThreadId = 0;
            String Name;
            bool bNameFromUser = false;
            bool bRetired = false;
            // 持ち主が最後の区間を覚え、回収後は使い回しの判定に使う
            bool bHasPreviousEvent = false;
            uint64_t LastFrameNumber = 0;
            int64_t LastEndTicks = INT64_MIN;
            int64_t LastTimeQuantum = 0;
        };

        /**
         * @brief 1 スレッドが覚えているインスタンスとリングの組(スレッドの終了でリングを回収する)
         */
        struct FrameTimelineThreadBinding
        {
            uint64_t InstanceId = 0;
            FrameTimelineRing* Ring = nullptr;
        };

        struct FrameTimelineThreadBindings
        {
            VariableArray<FrameTimelineThreadBinding> Entries;

            ~FrameTimelineThreadBindings();
        };
    } // namespace Detail

    namespace
    {
        struct RegistryEntry
        {
            uint64_t InstanceId;
            FrameTimeline* Instance;
        };

        NorvesLib::Thread::Atomic<bool> g_RegistryLock{false};
        NorvesLib::Thread::Atomic<uint64_t> g_NextInstanceId{1};

        // 両方の鍵を取るときは RegistryLock、m_Mutex の順を守る。
        class RegistryLock
        {
        public:
            RegistryLock()
            {
                while (g_RegistryLock.Exchange(true, std::memory_order_acquire))
                {
                    std::this_thread::yield();
                }
            }

            ~RegistryLock()
            {
                g_RegistryLock.Store(false, std::memory_order_release);
            }

            RegistryLock(const RegistryLock&) = delete;
            RegistryLock& operator=(const RegistryLock&) = delete;
        };

        // 登録簿の鍵の中で呼ぶ。プロセスの終了間際にも使えるよう、登録簿を破棄しない。
        VariableArray<RegistryEntry>& GetRegistryLocked()
        {
            alignas(VariableArray<RegistryEntry>) static unsigned char storage[sizeof(VariableArray<RegistryEntry>)];
            static auto* const registry = ::new (storage) VariableArray<RegistryEntry>();
            return *registry;
        }

        FrameTimeline* FindRegisteredInstanceLocked(uint64_t instanceId)
        {
            for (const RegistryEntry& entry : GetRegistryLocked())
            {
                if (entry.InstanceId == instanceId)
                {
                    return entry.Instance;
                }
            }
            return nullptr;
        }

        thread_local Detail::FrameTimelineThreadBindings t_ThreadBindings;

        int64_t TimeQuantumTicks()
        {
            static const int64_t ticks = std::max(int64_t{1}, FrameTimeline::TicksPerSecond() / TimeQuantaPerSecond);
            return ticks;
        }

        int64_t GetTimeQuantum(int64_t ticks)
        {
            const int64_t quantum = TimeQuantumTicks();
            return ticks / quantum - (ticks % quantum < 0 ? 1 : 0);
        }

        uint64_t GetTimeKey(int64_t quantum)
        {
            return static_cast<uint64_t>(quantum) ^ (uint64_t{1} << 63u);
        }

        // 鍵が変わった位置を目印の表へ書き、Head が進む前に公開する。
        template <size_t Capacity>
        void WriteIndexMarker(Detail::TimelineIndexMarkers<Capacity>& markers, uint64_t key, uint64_t index, int64_t endTicks)
        {
            if (key == InvalidMarkerKey)
            {
                markers.MaxKeyFirstIndex.Store(index, std::memory_order_release);
                return;
            }
            const uint64_t count = markers.Count.Load(std::memory_order_relaxed);
            auto& marker = markers.Entries[count & (Capacity - 1u)];
            marker.Key.Store(InvalidMarkerKey, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            marker.FirstIndex.Store(index, std::memory_order_relaxed);
            marker.FirstEndTicks.Store(endTicks, std::memory_order_relaxed);
            marker.Key.Store(key, std::memory_order_release);
            markers.Count.Store(count + 1u, std::memory_order_release);
        }

        // 持ち主のスレッドが 1 件書く(seqlock の書き手の手順。中身は語ごとに relaxed で書く)
        void WriteRingEvent(Detail::FrameTimelineRing& ring, const char* name, const char* category,
                            int64_t startTicks, int64_t endTicks, uint64_t frameNumber)
        {
            if (ring.bHasPreviousEvent)
            {
                frameNumber = std::max(frameNumber, ring.LastFrameNumber);
                endTicks = std::max(endTicks, ring.LastEndTicks);
            }
            startTicks = std::min(startTicks, endTicks);

            const uint64_t index = ring.Head.Load(std::memory_order_relaxed);
            const int64_t timeQuantum = GetTimeQuantum(endTicks);
            if (!ring.bHasPreviousEvent || ring.LastFrameNumber != frameNumber)
            {
                WriteIndexMarker(ring.FrameIndices, frameNumber, index, endTicks);
            }
            if (!ring.bHasPreviousEvent || ring.LastTimeQuantum != timeQuantum)
            {
                WriteIndexMarker(ring.TimeIndices, GetTimeKey(timeQuantum), index, endTicks);
            }
            ring.bHasPreviousEvent = true;
            ring.LastFrameNumber = frameNumber;
            ring.LastEndTicks = endTicks;
            ring.LastTimeQuantum = timeQuantum;

            // 手元で組み立ててから語へ写す(名前の NUL の後ろも 0 にして、決まった値だけを語にする)
            FrameTimelineEvent event{};
            CopyTruncatedUtf8(event.Name, sizeof(event.Name), name);
            CopyTruncatedUtf8(event.Category, sizeof(event.Category), category);
            event.StartTicks = startTicks;
            event.EndTicks = endTicks;
            event.FrameNumber = frameNumber;

            uint64_t words[EventWordCount];
            std::memcpy(words, &event, sizeof(event));

            Detail::FrameTimelineRingSlot& slot = ring.Storage->Slots[index & RingIndexMask];
            if (index >= FrameTimelineRingCapacity)
            {
                const auto droppedEndTicks = static_cast<int64_t>(slot.Words[EventEndTicksWordIndex].Load(std::memory_order_relaxed));
                ring.DroppedEndTicks.Store(droppedEndTicks, std::memory_order_relaxed);
            }

            slot.Seq.Store(index * 2u + 1u, std::memory_order_release);
            std::atomic_thread_fence(std::memory_order_release);

            for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
            {
                slot.Words[wordIndex].Store(words[wordIndex], std::memory_order_relaxed);
            }

            slot.Seq.Store(index * 2u + 2u, std::memory_order_release);
            ring.Head.Store(index + 1u, std::memory_order_release);
        }

        // 切り出し範囲に入る区間の番号を半開区間 [FirstIndex, EndIndex) で表す。
        struct RingEventRange
        {
            uint64_t FirstIndex = UINT64_MAX;
            uint64_t EndIndex = UINT64_MAX;
            uint64_t FirstKey = InvalidMarkerKey;
            int64_t FirstEndTicks = 0;
            uint64_t LastKeyIndex = UINT64_MAX;
            int64_t LastKeyFirstEndTicks = 0;

            uint64_t CountBefore(uint64_t cutoff) const
            {
                const uint64_t end = std::min(cutoff, EndIndex);
                return end > FirstIndex ? end - FirstIndex : 0u;
            }
        };

        // 鍵が [firstKey, lastKey] に入る区間の番号の範囲を目印から引く。
        template <size_t Capacity>
        bool ReadIndexRange(const Detail::TimelineIndexMarkers<Capacity>& markers, uint64_t firstKey,
                            uint64_t lastKey, RingEventRange& outRange)
        {
            outRange.FirstIndex = markers.MaxKeyFirstIndex.Load(std::memory_order_acquire);
            outRange.EndIndex = lastKey < InvalidMarkerKey ? outRange.FirstIndex : UINT64_MAX;
            if (firstKey == InvalidMarkerKey)
            {
                return true;
            }
            const uint64_t count = markers.Count.Load(std::memory_order_acquire);
            const uint64_t limit = count > Capacity ? count - Capacity : 0u;
            for (uint64_t cursor = count; cursor > limit; --cursor)
            {
                const auto& marker = markers.Entries[(cursor - 1u) & (Capacity - 1u)];
                const uint64_t key = marker.Key.Load(std::memory_order_acquire);
                if (key == InvalidMarkerKey)
                {
                    return false;
                }
                const uint64_t index = marker.FirstIndex.Load(std::memory_order_relaxed);
                const int64_t endTicks = marker.FirstEndTicks.Load(std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_acquire);
                if (key != marker.Key.Load(std::memory_order_relaxed) || index >= outRange.FirstIndex)
                {
                    return false;
                }
                if (key < firstKey)
                {
                    break;
                }
                outRange.FirstIndex = index;
                outRange.FirstKey = key;
                outRange.FirstEndTicks = endTicks;
                if (key > lastKey)
                {
                    outRange.EndIndex = index;
                }
                else if (key == lastKey)
                {
                    outRange.LastKeyIndex = index;
                    outRange.LastKeyFirstEndTicks = endTicks;
                }
                if (key == firstKey || index == 0u)
                {
                    break;
                }
                // 最古の目印まで調べても下限を確定できなければ、呼び出し側で欠落を多めに数える。
                if (cursor - 1u == limit)
                {
                    return false;
                }
            }
            // Head を acquire で読んだ時点で、その手前の区間の目印は公開済み。
            // 走査位置は最初に読んだ件数で固定し、走査中の上書きは鍵の再読と区間番号の順序で検出する。
            return true;
        }

        uint64_t RingRetainedBegin(uint64_t head)
        {
            return head > FrameTimelineRingCapacity ? head - FrameTimelineRingCapacity : 0u;
        }

        struct RingDropBoundary
        {
            uint64_t Cutoff;
            bool bDroppedEndKnown;
            int64_t DroppedEndTicks;
        };

        uint64_t CountDroppedInSecondsRange(const RingEventRange& range, const RingDropBoundary& dropped,
                                            int64_t windowBeginTicks, int64_t snapshotTicks)
        {
            uint64_t lower = range.FirstIndex;
            if (dropped.Cutoff <= lower || (dropped.bDroppedEndKnown && dropped.DroppedEndTicks < windowBeginTicks))
            {
                return 0u;
            }
            if (range.FirstKey == GetTimeKey(GetTimeQuantum(windowBeginTicks)) && range.FirstEndTicks < windowBeginTicks)
            {
                // 始まりを含む刻みの最初の区間は範囲外と分かる。
                ++lower;
            }

            uint64_t upper = std::min(dropped.Cutoff, range.EndIndex);
            if (!(dropped.bDroppedEndKnown && dropped.DroppedEndTicks <= snapshotTicks) && range.LastKeyIndex != UINT64_MAX)
            {
                // 終わりを含む刻みでは、終了時刻を確認できる最初の区間だけを数える。
                const uint64_t lastKeyEnd = range.LastKeyIndex + (range.LastKeyFirstEndTicks <= snapshotTicks ? 1u : 0u);
                upper = std::min(upper, lastKeyEnd);
            }
            return upper > lower ? upper - lower : 0u;
        }

        // 読み手がリングの中身を写す(seqlock の読み手の手順。書き込み中・上書き中の項目は捨てる)
        RingDropBoundary CopyRingEvents(const Detail::FrameTimelineRing& ring, uint64_t head,
                                        const auto& isInRange, VariableArray<FrameTimelineEvent>& outEvents)
        {
            const uint64_t begin = RingRetainedBegin(head);
            uint64_t firstCopied = begin;
            outEvents.reserve(static_cast<size_t>(head - begin));

            for (uint64_t index = begin; index < head; ++index)
            {
                const Detail::FrameTimelineRingSlot& slot = ring.Storage->Slots[index & RingIndexMask];
                const uint64_t expected = index * 2u + 2u;
                const uint64_t before = slot.Seq.Load(std::memory_order_acquire);
                if (before != expected)
                {
                    outEvents.clear();
                    firstCopied = index + 1u;
                    continue;
                }

                // 語は relaxed で読み、acquire のフェンスの後で Seq を再び acquire で読む。書き込みと重なった写しは捨てる。
                uint64_t words[EventWordCount];
                for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
                {
                    words[wordIndex] = slot.Words[wordIndex].Load(std::memory_order_relaxed);
                }
                std::atomic_thread_fence(std::memory_order_acquire);

                const uint64_t after = slot.Seq.Load(std::memory_order_acquire);
                if (after != before)
                {
                    outEvents.clear();
                    firstCopied = index + 1u;
                    continue;
                }

                FrameTimelineEvent copied;
                std::memcpy(&copied, words, sizeof(copied));
                copied.Name[FrameTimelineNameBytes - 1u] = '\0';
                copied.Category[FrameTimelineCategoryBytes - 1u] = '\0';
                outEvents.push_back(copied);
            }
            // 欠落は先頭から連続するため、写した区間の番号は firstCopied からの位置で分かる。
            const uint64_t headAfterCopy = ring.Head.Load(std::memory_order_acquire);
            const int64_t droppedEndTicks = ring.DroppedEndTicks.Load(std::memory_order_acquire);
            const uint64_t retainedBegin = RingRetainedBegin(headAfterCopy);
            const uint64_t cutoff = std::min(head, std::max(firstCopied, retainedBegin));
            outEvents.erase(outEvents.begin(), outEvents.begin() + static_cast<ptrdiff_t>(cutoff - firstCopied));
            const auto removed = std::remove_if(outEvents.begin(), outEvents.end(), [&isInRange](const FrameTimelineEvent& event) {
                return !isInRange(event);
            });
            outEvents.erase(removed, outEvents.end());
            // 欠落の境 cutoff は、Head を acquire で読んで確認した上書き (retainedBegin まで) と、
            // Seq の食い違いで読み飛ばした区間 (firstCopied まで) で決まる。
            // 書き手は DroppedEndTicks を記録した後、奇数・偶数の Seq と Head を release で公開する。
            // 食い違った Seq も acquire で読むので、その後に DroppedEndTicks を acquire で読むと、
            // その上書きで記録した値か、さらに新しい値が見える。
            // 終了時刻は単調にそろえているため、読んだ値は cutoff より前のすべての区間の終了時刻以上になる。
            // 書き手がさらに上書きを進めていれば、欠落の境での終了時刻より後の値になることもある。
            return RingDropBoundary{cutoff, true, droppedEndTicks};
        }

        uint64_t GetRingDroppedCount(const Detail::FrameTimelineRing& ring)
        {
            return RingRetainedBegin(ring.Head.Load(std::memory_order_acquire));
        }

        // 使い回し・上限での解放・秒数の書き出しは m_Mutex 内で得た時刻から指定の秒数を引いて窓の始まりを求める。
        int64_t ComputeRetentionWindowBeginTicks(int64_t nowTicks, double seconds)
        {
            return nowTicks - std::llround(seconds * static_cast<double>(FrameTimeline::TicksPerSecond()));
        }

        bool IsAtOrAfterWindowBegin(int64_t ticks, int64_t windowBeginTicks)
        {
            return ticks >= windowBeginTicks;
        }

        // 保持の判定には、欠落数を引く目印と同じ刻みを使う。
        bool IsAtOrAfterWindowQuantum(int64_t ticks, int64_t windowBeginTicks)
        {
            return GetTimeQuantum(ticks) >= GetTimeQuantum(windowBeginTicks);
        }

        bool IsInRetentionWindow(uint64_t frameNumber, int64_t endTicks, uint64_t currentFrame, int64_t windowBeginTicks)
        {
            return currentFrame < FrameTimelineDefaultFrameWindow ||
                   frameNumber > currentFrame - FrameTimelineDefaultFrameWindow ||
                   IsAtOrAfterWindowQuantum(endTicks, windowBeginTicks);
        }

        template <size_t Capacity>
        void ResetIndexMarkers(Detail::TimelineIndexMarkers<Capacity>& markers)
        {
            for (auto& marker : markers.Entries)
            {
                marker.Key.Store(InvalidMarkerKey, std::memory_order_relaxed);
            }
            markers.Count.Store(0u, std::memory_order_relaxed);
            markers.MaxKeyFirstIndex.Store(UINT64_MAX, std::memory_order_relaxed);
        }

        // 持ち主の居ないリングを、新しいスレッドの持ち物として空にする(m_Mutex の中で呼ぶ)
        void ResetRingForCurrentThread(Detail::FrameTimelineRing& ring)
        {
            for (Detail::FrameTimelineRingSlot& slot : ring.Storage->Slots)
            {
                slot.Seq.Store(0u, std::memory_order_relaxed);
            }
            ResetIndexMarkers(ring.FrameIndices);
            ResetIndexMarkers(ring.TimeIndices);
            ring.bHasPreviousEvent = false;
            ring.DroppedEndTicks.Store(INT64_MIN, std::memory_order_relaxed);
            ring.Head.Store(0u, std::memory_order_release);
            ring.OsThreadId = GetCurrentOsThreadId();
            ring.bNameFromUser = false;
            ring.bRetired = false;
            QueryCurrentThreadDescription(ring.Name);
        }

        // 持ち主以外から回収するときは、最後に公開された区間から保持の窓の判定に使う値を得る。
        void RestoreRetentionBoundsFromLastEvent(Detail::FrameTimelineRing& ring)
        {
            const uint64_t head = ring.Head.Load(std::memory_order_acquire);
            if (head == 0u)
            {
                return;
            }

            const auto& slot = ring.Storage->Slots[(head - 1u) & RingIndexMask];
            const uint64_t expected = head * 2u;
            if (slot.Seq.Load(std::memory_order_acquire) != expected)
            {
                return;
            }

            uint64_t words[EventWordCount];
            for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
            {
                words[wordIndex] = slot.Words[wordIndex].Load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (slot.Seq.Load(std::memory_order_relaxed) == expected)
            {
                FrameTimelineEvent event;
                std::memcpy(&event, words, sizeof(event));
                ring.LastFrameNumber = event.FrameNumber;
                ring.LastEndTicks = event.EndTicks;
            }
        }

        // 回収したリングは、空か、どちらの保持の窓にも区間が入らなければ使い回せる。m_Mutex の中で呼ぶ
        bool IsRetiredRingReusable(const Detail::FrameTimelineRing& ring, uint64_t currentFrame, int64_t windowBeginTicks)
        {
            return ring.Head.Load(std::memory_order_acquire) == 0u ||
                   !IsInRetentionWindow(ring.LastFrameNumber, ring.LastEndTicks, currentFrame, windowBeginTicks);
        }

        void PruneReleasedRings(VariableArray<TUniquePtr<Detail::FrameTimelineRing>>& rings,
                                uint64_t currentFrame, int64_t windowBeginTicks)
        {
            const auto expired = std::remove_if(rings.begin(), rings.end(), [=](const auto& ring) {
                return IsRetiredRingReusable(*ring, currentFrame, windowBeginTicks);
            });
            rings.erase(expired, rings.end());
        }

        // 区間を StartTicks の昇順・同じなら EndTicks の降順(親が子より先)に並べる
        void SortEvents(VariableArray<FrameTimelineEvent>& events)
        {
            std::sort(events.begin(), events.end(), [](const FrameTimelineEvent& left, const FrameTimelineEvent& right) {
                if (left.StartTicks != right.StartTicks)
                {
                    return left.StartTicks < right.StartTicks;
                }
                return left.EndTicks > right.EndTicks;
            });
        }
    } // namespace

    Detail::FrameTimelineThreadBindings::~FrameTimelineThreadBindings()
    {
        for (const FrameTimelineThreadBinding& binding : Entries)
        {
            // 鍵を持ったまま回収し、インスタンスの破棄と行き違わないようにする。
            RegistryLock lock;
            if (FrameTimeline* instance = FindRegisteredInstanceLocked(binding.InstanceId))
            {
                instance->RetireRing(binding.Ring);
            }
        }
        Entries.clear();
    }

    FrameTimelineRange FrameTimelineRange::LastFrames(uint32_t frameCount)
    {
        FrameTimelineRange range;
        range.Kind = EKind::Frames;
        range.FrameCount = frameCount;
        return range;
    }

    FrameTimelineRange FrameTimelineRange::LastSeconds(double seconds)
    {
        FrameTimelineRange range;
        range.Kind = EKind::Seconds;
        range.Seconds = seconds;
        return range;
    }

    FrameTimeline::FrameTimeline()
        : m_InstanceId(g_NextInstanceId.FetchAdd(1u, std::memory_order_relaxed))
    {
        RegistryLock lock;
        GetRegistryLocked().push_back({m_InstanceId, this});
    }

    FrameTimeline::~FrameTimeline()
    {
        {
            RegistryLock lock;
            auto& registry = GetRegistryLocked();
            for (RegistryEntry& entry : registry)
            {
                if (entry.InstanceId == m_InstanceId)
                {
                    entry = registry.back();
                    registry.pop_back();
                    break;
                }
            }
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        m_LiveRings.clear();
        m_RetiredRings.clear();
        m_ReleasedRings.clear();
    }

    int64_t FrameTimeline::NowTicks()
    {
#ifdef _WIN32
        LARGE_INTEGER counter;
        ::QueryPerformanceCounter(&counter);
        return static_cast<int64_t>(counter.QuadPart);
#else
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
    }

    int64_t FrameTimeline::TicksPerSecond()
    {
        static const int64_t s_TicksPerSecond = []() -> int64_t {
#ifdef _WIN32
            LARGE_INTEGER frequency;
            if (::QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0)
            {
                return static_cast<int64_t>(frequency.QuadPart);
            }
            return 1;
#else
            return 1000000000;
#endif
        }();
        return s_TicksPerSecond;
    }

    void FrameTimeline::SetEnabled(bool bEnabled)
    {
        m_bEnabled.Store(bEnabled, std::memory_order_relaxed);
    }

    bool FrameTimeline::IsEnabled() const
    {
        return m_bEnabled.Load(std::memory_order_relaxed);
    }

    void FrameTimeline::SetRetentionSeconds(double seconds)
    {
        if (std::isfinite(seconds) && seconds > 0.0)
        {
            NorvesLib::Thread::ScopedLock lock(m_Mutex);
            m_RetentionSeconds = std::min(seconds, FrameTimelineMaxRetentionSeconds);
        }
    }

    void FrameTimeline::BeginFrame(uint64_t frameNumber)
    {
        m_CurrentFrame.Store(frameNumber, std::memory_order_relaxed);
        if (!IsEnabled())
        {
            return;
        }

        const int64_t beginTicks = NowTicks();
        NorvesLib::Thread::ScopedLock lock(m_SampleMutex);
        m_FrameMarkers[m_FrameMarkerHead & FrameMarkerIndexMask] = FrameTimelineFrameMarker{frameNumber, beginTicks};
        ++m_FrameMarkerHead;
    }

    uint64_t FrameTimeline::GetCurrentFrame() const
    {
        return m_CurrentFrame.Load(std::memory_order_relaxed);
    }

    void FrameTimeline::SetCurrentThreadName(const char* name)
    {
        Detail::FrameTimelineRing* ring = AcquireCurrentThreadRing();
        if (ring == nullptr)
        {
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        ring->Name = name != nullptr ? String(name) : String{};
        ring->bNameFromUser = !ring->Name.empty();
    }

    void FrameTimeline::WriteScope(const char* name, const char* category, int64_t startTicks, int64_t endTicks)
    {
        if (!m_bEnabled.Load(std::memory_order_relaxed))
        {
            return;
        }

        Detail::FrameTimelineRing* ring = AcquireCurrentThreadRing();
        if (ring == nullptr)
        {
            return;
        }

        WriteRingEvent(*ring, name, category, startTicks, endTicks, m_CurrentFrame.Load(std::memory_order_relaxed));
    }

    void FrameTimeline::WriteGPUSample(uint64_t gpuFrameNumber, const char* name, float durationMs)
    {
        if (!IsEnabled())
        {
            return;
        }

        const int64_t readbackTicks = NowTicks();
        NorvesLib::Thread::ScopedLock lock(m_SampleMutex);
        if (m_GPUSamples.empty())
        {
            m_GPUSamples.resize(FrameTimelineGPUSampleCapacity);
        }

        FrameTimelineGPUSample& sample = m_GPUSamples[static_cast<size_t>(m_GPUSampleHead & GPUSampleIndexMask)];
        CopyTruncatedUtf8(sample.Name, sizeof(sample.Name), name);
        sample.GPUFrameNumber = gpuFrameNumber;
        sample.DurationMs = durationMs;
        sample.ReadbackTicks = readbackTicks;
        ++m_GPUSampleHead;
    }

    void FrameTimeline::WriteGPUSubmit(uint64_t gpuFrameNumber)
    {
        if (!IsEnabled())
        {
            return;
        }

        const FrameTimelineGPUSubmit submit{gpuFrameNumber, GetCurrentFrame(), NowTicks(), GetCurrentOsThreadId()};
        NorvesLib::Thread::ScopedLock lock(m_SampleMutex);
        m_GPUSubmits[m_GPUSubmitHead & GPUSubmitIndexMask] = submit;
        ++m_GPUSubmitHead;
    }

    Detail::FrameTimelineRing* FrameTimeline::AcquireCurrentThreadRing()
    {
        auto& entries = t_ThreadBindings.Entries;
        for (const Detail::FrameTimelineThreadBinding& binding : entries)
        {
            if (binding.InstanceId == m_InstanceId)
            {
                return binding.Ring;
            }
        }

        {
            RegistryLock lock;
            const auto expired = std::remove_if(entries.begin(), entries.end(), [](const auto& binding) {
                return FindRegisteredInstanceLocked(binding.InstanceId) == nullptr;
            });
            entries.erase(expired, entries.end());
        }

        // リングの登録に成功した後は、確保せずに終了時の記録を足せるようにする。
        if (entries.size() == entries.capacity())
        {
            entries.reserve(entries.size() + std::max(size_t{1}, entries.size() / 2u));
        }
        Detail::FrameTimelineRing* ring = RegisterCurrentThread();
        if (ring != nullptr)
        {
            entries.push_back({m_InstanceId, ring});
        }
        return ring;
    }

    Detail::FrameTimelineRing* FrameTimeline::RegisterCurrentThread()
    {
        const uint32_t osThreadId = GetCurrentOsThreadId();
        NorvesLib::Thread::ScopedLock lock(m_Mutex);

        // このスレッドに登録が無いので、同じ番号のリングは前の持ち主のものとして回収する。
        for (size_t index = 0; index < m_LiveRings.size(); ++index)
        {
            if (m_LiveRings[index]->OsThreadId == osThreadId)
            {
                RetireLiveRingLocked(index, false);
                break;
            }
        }

        const uint64_t currentFrame = GetCurrentFrame();
        const int64_t windowBeginTicks = ComputeRetentionWindowBeginTicks(NowTicks(), m_RetentionSeconds);
        PruneReleasedRings(m_ReleasedRings, currentFrame, windowBeginTicks);

        // 回収の列のうち、空か古いものを先に使い回す
        for (size_t index = 0; index < m_RetiredRings.size(); ++index)
        {
            if (IsRetiredRingReusable(*m_RetiredRings[index], currentFrame, windowBeginTicks))
            {
                Core::Container::TUniquePtr<Detail::FrameTimelineRing> reused = std::move(m_RetiredRings[index]);
                m_RetiredRings.erase(m_RetiredRings.begin() + static_cast<ptrdiff_t>(index));
                m_FreedDroppedCount += GetRingDroppedCount(*reused);
                ResetRingForCurrentThread(*reused);
                m_LiveRings.push_back(std::move(reused));
                return m_LiveRings.back().get();
            }
        }

        // 確保はここ(スレッドの登録)の時だけ
        Core::Container::TUniquePtr<Detail::FrameTimelineRing> created = Core::Container::MakeUnique<Detail::FrameTimelineRing>();
        created->Storage = Core::Container::MakeUnique<Detail::FrameTimelineRingSlots>();
        ResetRingForCurrentThread(*created);
        m_LiveRings.push_back(std::move(created));
        return m_LiveRings.back().get();
    }

    void FrameTimeline::RetireRing(Detail::FrameTimelineRing* ring)
    {
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        for (size_t index = 0; index < m_LiveRings.size(); ++index)
        {
            if (m_LiveRings[index].get() == ring)
            {
                RetireLiveRingLocked(index, true);
                return;
            }
        }
    }

    void FrameTimeline::RetireLiveRingLocked(size_t index, bool bOnOwnerThread)
    {
        auto& ring = *m_LiveRings[index];
        if (!bOnOwnerThread)
        {
            RestoreRetentionBoundsFromLastEvent(ring);
        }
        else if (ring.Name.empty())
        {
            QueryCurrentThreadDescription(ring.Name);
        }
        ring.bRetired = true;

        m_RetiredRings.push_back(std::move(m_LiveRings[index]));
        m_LiveRings.erase(m_LiveRings.begin() + static_cast<ptrdiff_t>(index));

        // 窓より古いリングを先に解放する。該当するものが無ければ最古のリングの目印だけを残す。
        const uint64_t currentFrame = GetCurrentFrame();
        const int64_t windowBeginTicks = ComputeRetentionWindowBeginTicks(NowTicks(), m_RetentionSeconds);
        PruneReleasedRings(m_ReleasedRings, currentFrame, windowBeginTicks);
        while (m_RetiredRings.size() > MaxRetiredRings)
        {
            const auto reusable = std::find_if(m_RetiredRings.begin(), m_RetiredRings.end(),
                                                [currentFrame, windowBeginTicks](const auto& candidate) {
                                                    return IsRetiredRingReusable(*candidate, currentFrame, windowBeginTicks);
                                                });
            const bool bAllInWindow = reusable == m_RetiredRings.end();
            const auto release = bAllInWindow ? m_RetiredRings.begin() : reusable;
            auto& releasedRing = **release;
            const uint64_t head = releasedRing.Head.Load(std::memory_order_acquire);
            // 上限で解放するリングは、溢れた区間に加えてまだ残っていた区間も数える。
            m_FreedDroppedCount += head;
            if (bAllInWindow)
            {
                // 空のリングは使い回せるため、この枝では最後の区間がある。
                const auto& slot = releasedRing.Storage->Slots[(head - 1u) & RingIndexMask];
                const int64_t droppedEndTicks = slot.Seq.Load(std::memory_order_acquire) == head * 2u
                    ? static_cast<int64_t>(slot.Words[EventEndTicksWordIndex].Load(std::memory_order_relaxed))
                    : INT64_MAX;
                releasedRing.DroppedEndTicks.Store(droppedEndTicks, std::memory_order_relaxed);
                m_ReleasedRings.push_back(std::move(*release));
                releasedRing.Storage.reset();
            }
            m_RetiredRings.erase(release);
        }
    }

    void FrameTimeline::Snapshot(const FrameTimelineRange& range, FrameTimelineSnapshot& outSnapshot) const
    {
        outSnapshot = FrameTimelineSnapshot{};
        outSnapshot.TicksPerSecond = TicksPerSecond();
        int64_t snapshotTicks;
        uint64_t currentFrame;
        uint64_t firstFrameInWindow = 0;
        int64_t windowBeginTicks = 0;
        const bool bFrameRange = range.Kind == FrameTimelineRange::EKind::Frames;
        const uint64_t frameOffset = std::clamp(range.FrameCount, uint32_t{1}, FrameTimelineDefaultFrameWindow) - 1u;

        // 各スレッドのリングを写す(登録・回収とは排他し、書き込みとは排他しない)
        {
            NorvesLib::Thread::ScopedLock lock(m_Mutex);
            snapshotTicks = NowTicks();
            currentFrame = GetCurrentFrame();
            const double retentionSeconds = m_RetentionSeconds;
            firstFrameInWindow = currentFrame - std::min(currentFrame, frameOffset);
            if (!bFrameRange)
            {
                const double seconds = (std::isfinite(range.Seconds) && range.Seconds > 0.0)
                    ? std::min(range.Seconds, retentionSeconds)
                    : 0.0;
                windowBeginTicks = ComputeRetentionWindowBeginTicks(snapshotTicks, seconds);
            }

            struct RingSnapshot
            {
                Detail::FrameTimelineRing* Ring;
                uint64_t Head = 0;
                RingEventRange Range;
            };
            VariableArray<RingSnapshot> rings;
            rings.reserve(m_LiveRings.size() + m_RetiredRings.size() + m_ReleasedRings.size());
            for (const auto* ringList : {&m_LiveRings, &m_RetiredRings, &m_ReleasedRings})
            {
                for (const auto& ring : *ringList)
                {
                    rings.push_back(RingSnapshot{ring.get()});
                }
            }

            // 時刻とフレーム番号を取ってから各リングの Head を読む。その間に公開された区間も Head の手前に入りうる。
            // 取得した時刻より後に終わった区間や、取得したフレーム番号より後の区間は、それぞれの範囲の上限で除く。
            for (RingSnapshot& captured : rings)
            {
                captured.Head = captured.Ring->Head.Load(std::memory_order_acquire);
            }

            for (RingSnapshot& captured : rings)
            {
                if (captured.Head == 0u)
                {
                    continue;
                }
                // 秒数の範囲は両端を含む刻みの目印から引き、欠落数は目印と最後に捨てた区間の終了時刻で絞る。
                const bool bRangeValid = bFrameRange
                    ? ReadIndexRange(captured.Ring->FrameIndices, firstFrameInWindow, currentFrame, captured.Range)
                    : ReadIndexRange(captured.Ring->TimeIndices, GetTimeKey(GetTimeQuantum(windowBeginTicks)),
                                     GetTimeKey(GetTimeQuantum(snapshotTicks)), captured.Range);
                if (!bRangeValid)
                {
                    // 通常は窓が表より狭いため、書き換わる最古の目印より手前で境界が決まる。
                    // 境界を確定できなければ、秒数の範囲で欠落がすべて窓より前と分かる場合を除き、欠落の全体を数える。
                    captured.Range = RingEventRange{0u, UINT64_MAX};
                }
            }

            outSnapshot.Threads.reserve(m_LiveRings.size() + m_RetiredRings.size());
            const auto isInRange = [&](const FrameTimelineEvent& event) {
                return bFrameRange
                    ? firstFrameInWindow <= event.FrameNumber && event.FrameNumber <= currentFrame
                    : IsAtOrAfterWindowBegin(event.EndTicks, windowBeginTicks) && event.EndTicks <= snapshotTicks;
            };
            for (const RingSnapshot& captured : rings)
            {
                Detail::FrameTimelineRing& ring = *captured.Ring;
                if (!ring.Storage)
                {
                    outSnapshot.ReleasedDroppedCount += bFrameRange
                        ? captured.Range.CountBefore(captured.Head)
                        : CountDroppedInSecondsRange(captured.Range,
                              RingDropBoundary{captured.Head, true, ring.DroppedEndTicks.Load(std::memory_order_relaxed)},
                              windowBeginTicks, snapshotTicks);
                    continue;
                }
                FrameTimelineThreadSnapshot thread;
                thread.OsThreadId = ring.OsThreadId;
                if (ring.Name.empty() && !ring.bRetired)
                {
                    // 生成側のスレッドが名前を後から付けることがあるので、空ならもう一度引いて覚える
                    QueryThreadDescriptionById(ring.OsThreadId, ring.Name);
                }
                thread.Name = ring.Name;
                thread.bRetired = ring.bRetired;
                const RingDropBoundary dropped = CopyRingEvents(ring, captured.Head, isInRange, thread.Events);
                thread.DroppedCount = bFrameRange
                    ? captured.Range.CountBefore(dropped.Cutoff)
                    : CountDroppedInSecondsRange(captured.Range, dropped, windowBeginTicks, snapshotTicks);
                outSnapshot.Threads.push_back(std::move(thread));
            }
        }

        // 境目の印・送信の印・GPU の標本を古い順に写す
        VariableArray<FrameTimelineFrameMarker> markers;
        VariableArray<FrameTimelineGPUSubmit> gpuSubmits;
        VariableArray<FrameTimelineGPUSample> gpuSamples;
        {
            NorvesLib::Thread::ScopedLock lock(m_SampleMutex);
            const uint64_t markerBegin =
                m_FrameMarkerHead > FrameTimelineFrameMarkerCapacity ? m_FrameMarkerHead - FrameTimelineFrameMarkerCapacity : 0u;
            markers.reserve(static_cast<size_t>(m_FrameMarkerHead - markerBegin));
            for (uint64_t index = markerBegin; index < m_FrameMarkerHead; ++index)
            {
                markers.push_back(m_FrameMarkers[index & FrameMarkerIndexMask]);
            }

            const uint64_t submitBegin =
                m_GPUSubmitHead > FrameTimelineGPUSubmitCapacity ? m_GPUSubmitHead - FrameTimelineGPUSubmitCapacity : 0u;
            gpuSubmits.reserve(static_cast<size_t>(m_GPUSubmitHead - submitBegin));
            for (uint64_t index = submitBegin; index < m_GPUSubmitHead; ++index)
            {
                gpuSubmits.push_back(m_GPUSubmits[index & GPUSubmitIndexMask]);
            }

            const uint64_t gpuBegin =
                m_GPUSampleHead > FrameTimelineGPUSampleCapacity ? m_GPUSampleHead - FrameTimelineGPUSampleCapacity : 0u;
            if (!m_GPUSamples.empty())
            {
                gpuSamples.reserve(static_cast<size_t>(m_GPUSampleHead - gpuBegin));
                for (uint64_t index = gpuBegin; index < m_GPUSampleHead; ++index)
                {
                    gpuSamples.push_back(m_GPUSamples[static_cast<size_t>(index & GPUSampleIndexMask)]);
                }
            }
            outSnapshot.GPUDroppedCount = gpuBegin;
        }

        bool bHasRangeBegin = false;
        int64_t rangeBegin = 0;
        int64_t rangeEnd = 0;
        const auto includeBegin = [&bHasRangeBegin, &rangeBegin](int64_t ticks) {
            if (!bHasRangeBegin || ticks < rangeBegin)
            {
                rangeBegin = ticks;
                bHasRangeBegin = true;
            }
        };

        if (bFrameRange)
        {
            const uint64_t firstFrame = firstFrameInWindow;
            outSnapshot.FirstFrame = firstFrame;
            outSnapshot.LastFrame = currentFrame;

            bool bHasRangeEnd = false;
            for (const FrameTimelineThreadSnapshot& thread : outSnapshot.Threads)
            {
                for (const FrameTimelineEvent& event : thread.Events)
                {
                    includeBegin(event.StartTicks);
                    if (!bHasRangeEnd || event.EndTicks > rangeEnd)
                    {
                        rangeEnd = event.EndTicks;
                        bHasRangeEnd = true;
                    }
                }
            }

            for (const FrameTimelineFrameMarker& marker : markers)
            {
                if (marker.FrameNumber >= firstFrame && marker.FrameNumber <= currentFrame)
                {
                    outSnapshot.Frames.push_back(marker);
                    includeBegin(marker.BeginTicks);
                    if (!bHasRangeEnd || marker.BeginTicks > rangeEnd)
                    {
                        rangeEnd = marker.BeginTicks;
                        bHasRangeEnd = true;
                    }
                }
            }

            // 送信の印は、送ったときのタイムラインのフレーム番号で選ぶ
            for (const FrameTimelineGPUSubmit& submit : gpuSubmits)
            {
                if (submit.FrameNumber >= firstFrame && submit.FrameNumber <= currentFrame)
                {
                    outSnapshot.GPUSubmits.push_back(submit);
                }
            }

            if (!bHasRangeBegin)
            {
                rangeBegin = snapshotTicks;
                rangeEnd = rangeBegin;
            }
        }
        else
        {
            rangeBegin = windowBeginTicks;
            rangeEnd = snapshotTicks;

            bool bHasFrame = false;
            uint64_t firstFrame = 0;
            uint64_t lastFrame = 0;
            const auto includeFrame = [&bHasFrame, &firstFrame, &lastFrame](uint64_t frameNumber) {
                if (!bHasFrame)
                {
                    firstFrame = frameNumber;
                    lastFrame = frameNumber;
                    bHasFrame = true;
                    return;
                }
                firstFrame = std::min(firstFrame, frameNumber);
                lastFrame = std::max(lastFrame, frameNumber);
            };

            for (const FrameTimelineThreadSnapshot& thread : outSnapshot.Threads)
            {
                for (const FrameTimelineEvent& event : thread.Events)
                {
                    includeFrame(event.FrameNumber);
                }
            }

            for (const FrameTimelineFrameMarker& marker : markers)
            {
                if (IsAtOrAfterWindowBegin(marker.BeginTicks, windowBeginTicks) && marker.BeginTicks <= rangeEnd)
                {
                    outSnapshot.Frames.push_back(marker);
                    includeFrame(marker.FrameNumber);
                }
            }

            // 送信の印は、送った時刻で選ぶ
            for (const FrameTimelineGPUSubmit& submit : gpuSubmits)
            {
                if (IsAtOrAfterWindowBegin(submit.Ticks, windowBeginTicks) && submit.Ticks <= rangeEnd)
                {
                    outSnapshot.GPUSubmits.push_back(submit);
                }
            }

            outSnapshot.FirstFrame = bHasFrame ? firstFrame : currentFrame;
            outSnapshot.LastFrame = bHasFrame ? lastFrame : currentFrame;
        }

        outSnapshot.RangeBeginTicks = rangeBegin;
        outSnapshot.RangeEndTicks = rangeEnd;

        // GPU の標本は、範囲内に送信の印がある描画パケットのフレームのものだけを残す
        // (読み戻しは送信より遅れるので、読み戻しの時刻では選ばない)
        VariableArray<uint64_t> submittedFrames;
        submittedFrames.reserve(outSnapshot.GPUSubmits.size());
        for (const FrameTimelineGPUSubmit& submit : outSnapshot.GPUSubmits)
        {
            submittedFrames.push_back(submit.GPUFrameNumber);
        }
        std::sort(submittedFrames.begin(), submittedFrames.end());
        for (const FrameTimelineGPUSample& sample : gpuSamples)
        {
            if (std::binary_search(submittedFrames.begin(), submittedFrames.end(), sample.GPUFrameNumber))
            {
                outSnapshot.GPUSamples.push_back(sample);
            }
        }

        for (FrameTimelineThreadSnapshot& thread : outSnapshot.Threads)
        {
            SortEvents(thread.Events);
        }
    }

    uint64_t FrameTimeline::GetTotalDroppedCount() const
    {
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        uint64_t total = m_FreedDroppedCount;
        for (const Core::Container::TUniquePtr<Detail::FrameTimelineRing>& ring : m_LiveRings)
        {
            total += GetRingDroppedCount(*ring);
        }
        for (const Core::Container::TUniquePtr<Detail::FrameTimelineRing>& ring : m_RetiredRings)
        {
            total += GetRingDroppedCount(*ring);
        }
        return total;
    }

} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS
