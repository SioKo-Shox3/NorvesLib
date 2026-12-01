#include "Debug/FrameTimeline.h"

#if NORVES_ENABLE_STATS

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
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
    using Core::Container::VariableArray;

    namespace
    {
        constexpr uint64_t RingIndexMask = FrameTimelineRingCapacity - 1u;
        constexpr uint64_t FrameMarkerIndexMask = FrameTimelineFrameMarkerCapacity - 1u;
        constexpr uint64_t GPUSampleIndexMask = FrameTimelineGPUSampleCapacity - 1u;
        constexpr uint64_t GPUSubmitIndexMask = FrameTimelineGPUSubmitCapacity - 1u;
        // 区間 1 件を atomic に持つ 8 バイトの語の数
        constexpr size_t EventWordCount = sizeof(FrameTimelineEvent) / sizeof(uint64_t);
        static_assert(sizeof(FrameTimelineEvent) % sizeof(uint64_t) == 0u, "区間は 8 バイトの語へ割り切れる大きさにする");
        static_assert(std::is_trivially_copyable_v<FrameTimelineEvent>, "区間は語へ写せる型にする");
        // 回収の列に残すリングの本数の上限(超えたら古いものから解放する)
        constexpr size_t MaxRetiredRings = 64u;
        // 1 スレッドが同時に覚えておくインスタンスの数
        constexpr uint32_t ThreadBindingCount = 4u;
        // 同時に生きていられるインスタンスの数(登録簿の大きさ)
        constexpr uint32_t MaxRegisteredInstances = 64u;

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

        /**
         * @brief 1 スレッドのリング(書き手は持ち主のスレッド 1 つ、読み手は切り出し 1 つ)
         *
         * Slots と Head 以外は FrameTimeline::m_Mutex の中でだけ読み書きする。
         */
        struct FrameTimelineRing
        {
            FrameTimelineRingSlot Slots[FrameTimelineRingCapacity];
            // 書いた総数(持ち主のスレッドだけが進める)
            NorvesLib::Thread::Atomic<uint64_t> Head;
            uint32_t OsThreadId = 0;
            String Name;
            bool bNameFromUser = false;
            bool bRetired = false;
            uint64_t RetainedMaxFrameNumber = 0;
            int64_t RetainedMaxEndTicks = INT64_MIN;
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
            FrameTimelineThreadBinding Entries[ThreadBindingCount];
            uint32_t NextEvict = 0;

            ~FrameTimelineThreadBindings();
        };
    } // namespace Detail

    namespace
    {
        // 生きているインスタンスの登録簿。定数で初期化され、破棄されない(プロセスの終わりの近くのスレッドの終了でも触れる)
        struct RegistryEntry
        {
            uint64_t InstanceId;
            FrameTimeline* Instance;
        };

        NorvesLib::Thread::Atomic<bool> g_RegistryLock{false};
        RegistryEntry g_Registry[MaxRegisteredInstances] = {};
        uint32_t g_RegistryCount = 0;
        NorvesLib::Thread::Atomic<uint64_t> g_NextInstanceId{1};

        // 登録簿の鍵(登録・抜け・スレッドの終了でだけ取るので回して待つ)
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

        // 登録簿の鍵の中で呼ぶ
        FrameTimeline* FindRegisteredInstance(uint64_t instanceId)
        {
            for (uint32_t index = 0; index < g_RegistryCount; ++index)
            {
                if (g_Registry[index].InstanceId == instanceId)
                {
                    return g_Registry[index].Instance;
                }
            }
            return nullptr;
        }

        thread_local Detail::FrameTimelineThreadBindings t_ThreadBindings;

        // 持ち主のスレッドが 1 件書く(seqlock の書き手の手順。中身は語ごとに relaxed で書く)
        void WriteRingEvent(Detail::FrameTimelineRing& ring, const char* name, const char* category,
                            int64_t startTicks, int64_t endTicks, uint64_t frameNumber)
        {
            // 手元で組み立ててから語へ写す(名前の NUL の後ろも 0 にして、決まった値だけを語にする)
            FrameTimelineEvent event{};
            CopyTruncatedUtf8(event.Name, sizeof(event.Name), name);
            CopyTruncatedUtf8(event.Category, sizeof(event.Category), category);
            event.StartTicks = startTicks;
            event.EndTicks = endTicks;
            event.FrameNumber = frameNumber;

            uint64_t words[EventWordCount];
            std::memcpy(words, &event, sizeof(event));

            const uint64_t index = ring.Head.Load(std::memory_order_relaxed);
            Detail::FrameTimelineRingSlot& slot = ring.Slots[index & RingIndexMask];

            slot.Seq.Store(index * 2u + 1u, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);

            for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
            {
                slot.Words[wordIndex].Store(words[wordIndex], std::memory_order_relaxed);
            }

            slot.Seq.Store(index * 2u + 2u, std::memory_order_release);
            ring.Head.Store(index + 1u, std::memory_order_release);
        }

        // 項目の語を区間へ写す(書き手の居ないリングを m_Mutex の中で読むときにも使う)
        void LoadSlotEvent(const Detail::FrameTimelineRingSlot& slot, FrameTimelineEvent& outEvent)
        {
            uint64_t words[EventWordCount];
            for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
            {
                words[wordIndex] = slot.Words[wordIndex].Load(std::memory_order_relaxed);
            }
            std::memcpy(&outEvent, words, sizeof(outEvent));
            outEvent.Name[FrameTimelineNameBytes - 1u] = '\0';
            outEvent.Category[FrameTimelineCategoryBytes - 1u] = '\0';
        }

        // 読み手がリングの中身を写す(seqlock の読み手の手順。書き込み中・上書き中の項目は捨てる)
        uint64_t CopyRingEvents(const Detail::FrameTimelineRing& ring, VariableArray<FrameTimelineEvent>& outEvents)
        {
            const uint64_t head = ring.Head.Load(std::memory_order_acquire);
            const uint64_t begin = head > FrameTimelineRingCapacity ? head - FrameTimelineRingCapacity : 0u;
            uint64_t droppedCount = begin;
            outEvents.reserve(outEvents.size() + static_cast<size_t>(head - begin));

            for (uint64_t index = begin; index < head; ++index)
            {
                const Detail::FrameTimelineRingSlot& slot = ring.Slots[index & RingIndexMask];
                const uint64_t expected = index * 2u + 2u;
                const uint64_t before = slot.Seq.Load(std::memory_order_acquire);
                if (before != expected)
                {
                    ++droppedCount;
                    continue;
                }

                // 語は relaxed で読み、acquire のフェンスの後で Seq を読み直して、書き手と重なった写しを捨てる
                uint64_t words[EventWordCount];
                for (size_t wordIndex = 0; wordIndex < EventWordCount; ++wordIndex)
                {
                    words[wordIndex] = slot.Words[wordIndex].Load(std::memory_order_relaxed);
                }
                std::atomic_thread_fence(std::memory_order_acquire);

                const uint64_t after = slot.Seq.Load(std::memory_order_relaxed);
                if (after != before)
                {
                    ++droppedCount;
                    continue;
                }

                FrameTimelineEvent copied;
                std::memcpy(&copied, words, sizeof(copied));
                copied.Name[FrameTimelineNameBytes - 1u] = '\0';
                copied.Category[FrameTimelineCategoryBytes - 1u] = '\0';
                outEvents.push_back(copied);
            }
            return droppedCount;
        }

        uint64_t GetRingDroppedCount(const Detail::FrameTimelineRing& ring)
        {
            const uint64_t head = ring.Head.Load(std::memory_order_acquire);
            return head > FrameTimelineRingCapacity ? head - FrameTimelineRingCapacity : 0u;
        }

        // 使い回し・上限での解放・秒数の書き出しは m_Mutex 内で得た時刻から同じ式で窓を求める。
        // 書き出しは保持秒数以下なので、保持秒数を広げない限り後から書き出す窓に期限切れの区間は入らない。
        double ComputeRetentionWindowBeginTicks(int64_t nowTicks, double seconds)
        {
            return static_cast<double>(nowTicks) - seconds * static_cast<double>(FrameTimeline::TicksPerSecond());
        }

        bool IsAtOrAfterWindowBegin(int64_t ticks, double windowBeginTicks)
        {
            return static_cast<double>(ticks) >= windowBeginTicks;
        }

        bool IsInRetentionWindow(uint64_t frameNumber, int64_t endTicks, uint64_t currentFrame, double windowBeginTicks)
        {
            return currentFrame < FrameTimelineDefaultFrameWindow ||
                   frameNumber > currentFrame - FrameTimelineDefaultFrameWindow ||
                   IsAtOrAfterWindowBegin(endTicks, windowBeginTicks);
        }

        // 書き手の居ないリングに残る区間のうち、保持の窓に入るものを数える。m_Mutex の中で呼ぶ
        uint64_t CountRetainedEventsInWindow(const Detail::FrameTimelineRing& ring, uint64_t currentFrame,
                                             double windowBeginTicks)
        {
            const uint64_t head = ring.Head.Load(std::memory_order_acquire);
            const uint64_t begin = head > FrameTimelineRingCapacity ? head - FrameTimelineRingCapacity : 0u;
            uint64_t count = 0;
            for (uint64_t index = begin; index < head; ++index)
            {
                FrameTimelineEvent event;
                LoadSlotEvent(ring.Slots[index & RingIndexMask], event);
                if (IsInRetentionWindow(event.FrameNumber, event.EndTicks, currentFrame, windowBeginTicks))
                {
                    ++count;
                }
            }
            return count;
        }

        // 持ち主の居ないリングを、新しいスレッドの持ち物として空にする(m_Mutex の中で呼ぶ)
        void ResetRingForCurrentThread(Detail::FrameTimelineRing& ring)
        {
            for (Detail::FrameTimelineRingSlot& slot : ring.Slots)
            {
                slot.Seq.Store(0u, std::memory_order_relaxed);
            }
            ring.Head.Store(0u, std::memory_order_release);
            ring.OsThreadId = GetCurrentOsThreadId();
            ring.bNameFromUser = false;
            ring.bRetired = false;
            ring.RetainedMaxFrameNumber = 0;
            ring.RetainedMaxEndTicks = INT64_MIN;
            QueryCurrentThreadDescription(ring.Name);
        }

        // 回収したリングは、空か、どちらの保持の窓にも区間が入らなければ使い回せる。m_Mutex の中で呼ぶ
        bool IsRetiredRingReusable(const Detail::FrameTimelineRing& ring, uint64_t currentFrame, double windowBeginTicks)
        {
            return ring.Head.Load(std::memory_order_acquire) == 0u ||
                   !IsInRetentionWindow(ring.RetainedMaxFrameNumber, ring.RetainedMaxEndTicks, currentFrame, windowBeginTicks);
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
        for (FrameTimelineThreadBinding& binding : Entries)
        {
            if (binding.InstanceId == 0u || binding.Ring == nullptr)
            {
                continue;
            }

            {
                // インスタンスが先に破棄されていれば触らない。鍵を持ったまま回収し、破棄と行き違わないようにする
                RegistryLock lock;
                if (FrameTimeline* instance = FindRegisteredInstance(binding.InstanceId))
                {
                    instance->RetireRing(binding.Ring);
                }
            }

            binding = FrameTimelineThreadBinding{};
        }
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
        if (g_RegistryCount < MaxRegisteredInstances)
        {
            g_Registry[g_RegistryCount] = RegistryEntry{m_InstanceId, this};
            ++g_RegistryCount;
        }
        // 登録簿が満杯なら、スレッドの終了での回収をしない(リングはこのインスタンスの破棄で解放する)
    }

    FrameTimeline::~FrameTimeline()
    {
        {
            RegistryLock lock;
            for (uint32_t index = 0; index < g_RegistryCount; ++index)
            {
                if (g_Registry[index].InstanceId == m_InstanceId)
                {
                    g_Registry[index] = g_Registry[g_RegistryCount - 1u];
                    g_Registry[g_RegistryCount - 1u] = RegistryEntry{};
                    --g_RegistryCount;
                    break;
                }
            }
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        m_LiveRings.clear();
        m_RetiredRings.clear();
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
            m_RetentionSeconds = seconds;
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
        Detail::FrameTimelineThreadBindings& bindings = t_ThreadBindings;
        for (const Detail::FrameTimelineThreadBinding& binding : bindings.Entries)
        {
            if (binding.InstanceId == m_InstanceId)
            {
                return binding.Ring;
            }
        }

        Detail::FrameTimelineRing* ring = RegisterCurrentThread();
        if (ring == nullptr)
        {
            return nullptr;
        }

        for (Detail::FrameTimelineThreadBinding& binding : bindings.Entries)
        {
            if (binding.InstanceId == 0u)
            {
                binding = Detail::FrameTimelineThreadBinding{m_InstanceId, ring};
                return ring;
            }
        }

        // 表が満杯なら 1 件を追い出す(追い出したリングは生きたまま残り、同じスレッドが次に書くとき登録で引き直す)
        Detail::FrameTimelineThreadBinding& evicted = bindings.Entries[bindings.NextEvict % ThreadBindingCount];
        bindings.NextEvict = (bindings.NextEvict + 1u) % ThreadBindingCount;
        evicted = Detail::FrameTimelineThreadBinding{m_InstanceId, ring};
        return ring;
    }

    Detail::FrameTimelineRing* FrameTimeline::RegisterCurrentThread()
    {
        const uint32_t osThreadId = GetCurrentOsThreadId();
        NorvesLib::Thread::ScopedLock lock(m_Mutex);

        // 同じ OS のスレッドのリングが生きていれば使う(表から追い出された場合と、終わったスレッドの番号の再利用)
        for (const Core::Container::TUniquePtr<Detail::FrameTimelineRing>& ring : m_LiveRings)
        {
            if (ring->OsThreadId == osThreadId)
            {
                return ring.get();
            }
        }

        // 回収の列のうち、空か古いものを先に使い回す
        const uint64_t currentFrame = GetCurrentFrame();
        const double windowBeginTicks = ComputeRetentionWindowBeginTicks(NowTicks(), m_RetentionSeconds);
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
        ResetRingForCurrentThread(*created);
        m_LiveRings.push_back(std::move(created));
        return m_LiveRings.back().get();
    }

    void FrameTimeline::RetireRing(Detail::FrameTimelineRing* ring)
    {
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        for (size_t index = 0; index < m_LiveRings.size(); ++index)
        {
            if (m_LiveRings[index].get() != ring)
            {
                continue;
            }

            // 終わるスレッドの上で呼ばれるので、名前が無ければ OS の名前をここで引いて残す
            if (ring->Name.empty())
            {
                QueryCurrentThreadDescription(ring->Name);
            }
            ring->bRetired = true;

            // 残っている区間の最大値を覚え、使い回しの判定で全件を読み直さずに済むようにする
            const uint64_t head = ring->Head.Load(std::memory_order_acquire);
            const uint64_t begin = head > FrameTimelineRingCapacity ? head - FrameTimelineRingCapacity : 0u;
            for (uint64_t eventIndex = begin; eventIndex < head; ++eventIndex)
            {
                FrameTimelineEvent event;
                LoadSlotEvent(ring->Slots[eventIndex & RingIndexMask], event);
                ring->RetainedMaxFrameNumber = std::max(ring->RetainedMaxFrameNumber, event.FrameNumber);
                ring->RetainedMaxEndTicks = std::max(ring->RetainedMaxEndTicks, event.EndTicks);
            }

            m_RetiredRings.push_back(std::move(m_LiveRings[index]));
            m_LiveRings.erase(m_LiveRings.begin() + static_cast<ptrdiff_t>(index));

            // 上限を超えたら、中身が直近の窓より古いリングを先に解放する。無ければ最も古いリングを解放し、
            // 窓の中に残っていた区間も捨てた数に入れる(切り出しから黙って消えないようにする)
            const uint64_t currentFrame = GetCurrentFrame();
            const double windowBeginTicks = ComputeRetentionWindowBeginTicks(NowTicks(), m_RetentionSeconds);
            while (m_RetiredRings.size() > MaxRetiredRings)
            {
                const auto reusable = std::find_if(m_RetiredRings.begin(), m_RetiredRings.end(),
                                                    [currentFrame, windowBeginTicks](const auto& candidate) {
                                                        return IsRetiredRingReusable(*candidate, currentFrame, windowBeginTicks);
                                                    });
                const bool bAllInWindow = reusable == m_RetiredRings.end();
                const auto release = bAllInWindow ? m_RetiredRings.begin() : reusable;
                m_FreedDroppedCount += GetRingDroppedCount(**release);
                if (bAllInWindow)
                {
                    m_FreedDroppedCount += CountRetainedEventsInWindow(**release, currentFrame, windowBeginTicks);
                }
                m_RetiredRings.erase(release);
            }
            return;
        }
    }

    void FrameTimeline::Snapshot(const FrameTimelineRange& range, FrameTimelineSnapshot& outSnapshot) const
    {
        outSnapshot = FrameTimelineSnapshot{};
        outSnapshot.TicksPerSecond = TicksPerSecond();
        int64_t snapshotTicks;
        uint64_t currentFrame;
        double retentionSeconds;

        // 各スレッドのリングを写す(登録・回収とは排他し、書き込みとは排他しない)
        {
            NorvesLib::Thread::ScopedLock lock(m_Mutex);
            snapshotTicks = NowTicks();
            currentFrame = GetCurrentFrame();
            retentionSeconds = m_RetentionSeconds;
            outSnapshot.ReleasedDroppedCount = m_FreedDroppedCount;
            outSnapshot.Threads.reserve(m_LiveRings.size() + m_RetiredRings.size());

            const auto copyRing = [&outSnapshot](Detail::FrameTimelineRing& ring) {
                FrameTimelineThreadSnapshot thread;
                thread.OsThreadId = ring.OsThreadId;
                if (ring.Name.empty() && !ring.bRetired)
                {
                    // 生成側のスレッドが名前を後から付けることがあるので、空ならもう一度引いて覚える
                    QueryThreadDescriptionById(ring.OsThreadId, ring.Name);
                }
                thread.Name = ring.Name;
                thread.bRetired = ring.bRetired;
                thread.DroppedCount = CopyRingEvents(ring, thread.Events);
                outSnapshot.Threads.push_back(std::move(thread));
            };

            for (const Core::Container::TUniquePtr<Detail::FrameTimelineRing>& ring : m_LiveRings)
            {
                copyRing(*ring);
            }
            for (const Core::Container::TUniquePtr<Detail::FrameTimelineRing>& ring : m_RetiredRings)
            {
                copyRing(*ring);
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

        if (range.Kind == FrameTimelineRange::EKind::Frames)
        {
            const uint64_t frameCount = std::clamp(range.FrameCount, uint32_t{1}, FrameTimelineDefaultFrameWindow);
            const uint64_t firstFrame = currentFrame + 1u >= frameCount ? currentFrame + 1u - frameCount : 0u;
            outSnapshot.FirstFrame = firstFrame;
            outSnapshot.LastFrame = currentFrame;

            bool bHasRangeEnd = false;
            for (FrameTimelineThreadSnapshot& thread : outSnapshot.Threads)
            {
                const auto removed = std::remove_if(thread.Events.begin(), thread.Events.end(),
                                                    [firstFrame](const FrameTimelineEvent& event) { return event.FrameNumber < firstFrame; });
                thread.Events.erase(removed, thread.Events.end());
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
            rangeEnd = snapshotTicks;
            const double seconds = (std::isfinite(range.Seconds) && range.Seconds > 0.0)
                                       ? std::min(range.Seconds, retentionSeconds)
                                       : 0.0;
            const double windowBeginTicks = ComputeRetentionWindowBeginTicks(rangeEnd, seconds);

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

            for (FrameTimelineThreadSnapshot& thread : outSnapshot.Threads)
            {
                const auto removed = std::remove_if(thread.Events.begin(), thread.Events.end(),
                                                    [windowBeginTicks, rangeEnd](const FrameTimelineEvent& event) {
                                                        return !IsAtOrAfterWindowBegin(event.EndTicks, windowBeginTicks) ||
                                                               event.EndTicks > rangeEnd;
                                                    });
                thread.Events.erase(removed, thread.Events.end());
                for (const FrameTimelineEvent& event : thread.Events)
                {
                    includeBegin(event.StartTicks);
                    includeFrame(event.FrameNumber);
                }
            }

            for (const FrameTimelineFrameMarker& marker : markers)
            {
                if (IsAtOrAfterWindowBegin(marker.BeginTicks, windowBeginTicks) && marker.BeginTicks <= rangeEnd)
                {
                    outSnapshot.Frames.push_back(marker);
                    includeBegin(marker.BeginTicks);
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

            if (!bHasRangeBegin)
            {
                // 窓の始まりが整数で表せる範囲を超えた場合は、最も近い端の値を使う。
                constexpr int64_t minTicks = std::numeric_limits<int64_t>::min();
                constexpr int64_t maxTicks = std::numeric_limits<int64_t>::max();
                rangeBegin = windowBeginTicks >= static_cast<double>(maxTicks)
                                 ? maxTicks
                                 : static_cast<int64_t>(std::max(windowBeginTicks, static_cast<double>(minTicks)));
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
