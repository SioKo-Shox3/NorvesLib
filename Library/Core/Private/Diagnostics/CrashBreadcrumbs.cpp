// クラッシュ報告に使うスレッドの状態とパス履歴を実装する。
#include "Diagnostics/CrashBreadcrumbs.h"

#include "Thread/Atomic.h"

#include <atomic>
#include <thread>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        using NorvesLib::Thread::Atomic;

        static_assert(std::atomic<uint64_t>::is_always_lock_free &&
                      std::atomic<uint32_t>::is_always_lock_free &&
                      std::atomic<const char*>::is_always_lock_free &&
                      std::atomic<char>::is_always_lock_free);

        struct ThreadRoleState
        {
            Atomic<uint64_t> FrameNumber;
            Atomic<const char*> StageName;
        };

        // 読み取りと書き込みが重なってもデータ競合が起きないよう、内容も原子的に扱う。
        struct alignas(64) PassSlot
        {
            Atomic<uint64_t> Stamp;
            Atomic<uint64_t> FrameNumber;
            Atomic<uint32_t> GraphOrdinal;
            Atomic<uint32_t> ExecutionOrder;
            Atomic<char> Name[CrashPassNameBytes];
        };

        static_assert(sizeof(PassSlot) == 64);

        struct ThreadNameEntry
        {
            Atomic<uint32_t> ThreadId;
            // 1 は ID 取得直後で名前が未登録、3 以上の奇数は書き込み中、2 以上の偶数は名前が確定済み。
            // 版番号が一周したら確定値を 2 に戻すため、初期化後は 0 も 1 も現れない。
            Atomic<uint32_t> Version{1};
            Atomic<char> Name[CrashThreadNameBytes];
        };

        static constinit ThreadRoleState g_threadRoles[CrashThreadRoleCount]{};
        static constinit PassSlot g_passSlots[CrashPassHistoryCapacity]{};
        static constinit Atomic<uint32_t> g_graphOrdinal{};
        static constinit Atomic<uint64_t> g_passHead{};
        static constinit ThreadNameEntry g_threadNames[CrashThreadNameTableSize]{};

        uint32_t GetUtf8PrefixLength(const char* name, uint32_t maxBytes) noexcept
        {
            if (name == nullptr)
            {
                return 0;
            }

            uint32_t length = 0;
            while (length < maxBytes && name[length] != '\0')
            {
                ++length;
            }

            // 切り詰め位置が継続バイトに当たれば、その文字の先頭まで戻す。
            while (length > 0 && (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80)
            {
                --length;
            }
            return length;
        }

        template <uint32_t NameBytes>
        void StoreCrashName(Atomic<char> (&destination)[NameBytes], const char* name) noexcept
        {
            const uint32_t length = GetUtf8PrefixLength(name, NameBytes - 1);
            for (uint32_t index = 0; index < NameBytes; ++index)
            {
                destination[index].Store(index < length ? name[index] : '\0', std::memory_order_relaxed);
            }
        }

        template <uint32_t NameBytes>
        void LoadCrashName(char (&destination)[NameBytes], const Atomic<char> (&source)[NameBytes]) noexcept
        {
            for (uint32_t index = 0; index < NameBytes - 1; ++index)
            {
                destination[index] = source[index].Load(std::memory_order_relaxed);
            }
            destination[NameBytes - 1] = '\0';
        }
    }

    void SetCrashThreadFrame(CrashThreadRole role, uint64_t frameNumber) noexcept
    {
        const auto index = static_cast<uint32_t>(role);
        if (index < CrashThreadRoleCount)
        {
            g_threadRoles[index].FrameNumber.Store(frameNumber, std::memory_order_relaxed);
        }
    }

    void SetCrashThreadStage(CrashThreadRole role, const char* stageName) noexcept
    {
        const auto index = static_cast<uint32_t>(role);
        if (index < CrashThreadRoleCount)
        {
            g_threadRoles[index].StageName.Store(stageName, std::memory_order_relaxed);
        }
    }

    CrashThreadState GetCrashThreadState(CrashThreadRole role) noexcept
    {
        const auto index = static_cast<uint32_t>(role);
        if (index >= CrashThreadRoleCount)
        {
            return {};
        }

        const ThreadRoleState& state = g_threadRoles[index];
        return {state.FrameNumber.Load(std::memory_order_relaxed),
                state.StageName.Load(std::memory_order_relaxed)};
    }

    const char* CrashThreadRoleToString(CrashThreadRole role) noexcept
    {
        switch (role)
        {
        case CrashThreadRole::Game:
            return "game";
        case CrashThreadRole::Render:
            return "render";
        default:
            return "unknown";
        }
    }

    uint32_t AllocateCrashGraphOrdinal() noexcept
    {
        return g_graphOrdinal.FetchAdd(1, std::memory_order_relaxed) + 1;
    }

    uint64_t RecordCrashPass(uint64_t frameNumber, uint32_t graphOrdinal, uint32_t executionOrder,
                             const char* name) noexcept
    {
        const uint64_t seq = g_passHead.FetchAdd(1, std::memory_order_relaxed) + 1;
        PassSlot& slot = g_passSlots[seq % CrashPassHistoryCapacity];
        const uint64_t writingStamp = seq * 2 + 1;
        uint64_t stamp = slot.Stamp.Load(std::memory_order_acquire);
        if ((stamp & 1) != 0 || stamp >= writingStamp ||
            !slot.Stamp.CompareExchangeStrong(stamp, writingStamp, std::memory_order_acq_rel,
                                              std::memory_order_relaxed))
        {
            return seq;
        }

        // 新しい内容を読んだ側が、確定番号の再確認で上書きを検出できるようにする。
        std::atomic_thread_fence(std::memory_order_release);
        slot.FrameNumber.Store(frameNumber, std::memory_order_relaxed);
        slot.GraphOrdinal.Store(graphOrdinal, std::memory_order_relaxed);
        slot.ExecutionOrder.Store(executionOrder, std::memory_order_relaxed);
        StoreCrashName(slot.Name, name);
        slot.Stamp.Store(writingStamp + 1, std::memory_order_release);
        return seq;
    }

    uint64_t GetCrashPassHead() noexcept
    {
        return g_passHead.Load(std::memory_order_acquire);
    }

    bool ReadCrashPass(uint64_t seq, CrashPassBreadcrumb& out) noexcept
    {
        const uint64_t head = GetCrashPassHead();
        if (seq == 0 || seq > head || head - seq >= CrashPassHistoryCapacity)
        {
            return false;
        }

        const PassSlot& slot = g_passSlots[seq % CrashPassHistoryCapacity];
        const uint64_t stamp = slot.Stamp.Load(std::memory_order_acquire);
        if (stamp != seq * 2 + 2)
        {
            return false;
        }

        CrashPassBreadcrumb breadcrumb;
        breadcrumb.Seq = seq;
        breadcrumb.FrameNumber = slot.FrameNumber.Load(std::memory_order_relaxed);
        breadcrumb.GraphOrdinal = slot.GraphOrdinal.Load(std::memory_order_relaxed);
        breadcrumb.ExecutionOrder = slot.ExecutionOrder.Load(std::memory_order_relaxed);
        LoadCrashName(breadcrumb.Name, slot.Name);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (stamp != slot.Stamp.Load(std::memory_order_relaxed))
        {
            return false;
        }

        out = breadcrumb;
        return true;
    }

    uint32_t CopyRecentCrashPasses(CrashPassBreadcrumb* out, uint32_t maxCount) noexcept
    {
        if (out == nullptr || maxCount == 0)
        {
            return 0;
        }

        uint32_t count = 0;
        uint64_t seq = GetCrashPassHead();
        for (uint32_t visited = 0;
             visited < CrashPassHistoryCapacity && seq != 0 && count < maxCount;
             ++visited, --seq)
        {
            if (ReadCrashPass(seq, out[count]))
            {
                ++count;
            }
        }

        for (uint32_t index = 0; index < count / 2; ++index)
        {
            const uint32_t opposite = count - index - 1;
            const CrashPassBreadcrumb breadcrumb = out[index];
            out[index] = out[opposite];
            out[opposite] = breadcrumb;
        }
        return count;
    }

    void RegisterCrashThreadName(uint32_t threadId, const char* name) noexcept
    {
        if (threadId == 0)
        {
            return;
        }

        for (ThreadNameEntry& entry : g_threadNames)
        {
            uint32_t currentId = entry.ThreadId.Load(std::memory_order_relaxed);
            // 先頭から空きを埋め、ID は消さないため、空きの後ろに同じ ID は存在しない。
            if (currentId == 0 &&
                entry.ThreadId.CompareExchangeStrong(currentId, threadId, std::memory_order_relaxed,
                                                     std::memory_order_relaxed))
            {
                currentId = threadId;
            }
            if (currentId != threadId)
            {
                continue;
            }

            uint32_t writingVersion;
            for (;;)
            {
                uint32_t expected = entry.Version.Load(std::memory_order_relaxed);
                if (expected != 1u && (expected & 1u) != 0)
                {
                    std::this_thread::yield();
                    continue;
                }

                // 初回は 1 から 3 へ進める。版番号を更新できた書き手だけが名前を書く。
                writingVersion = expected == 1u ? 3u : expected + 1u;
                if (entry.Version.CompareExchangeWeak(expected, writingVersion, std::memory_order_acquire,
                                                      std::memory_order_relaxed))
                {
                    break;
                }
            }

            // 読み手が書き込み中のバイトを読んだ場合に、版番号の再確認でその名前を捨てられるようにする。
            std::atomic_thread_fence(std::memory_order_release);
            StoreCrashName(entry.Name, name);
            // 初期化後に 0 や未登録を表す 1 が現れないよう、版番号が一周したら確定値を 2 に戻す。
            const uint32_t committedVersion = writingVersion == UINT32_MAX ? 2u : writingVersion + 1u;
            entry.Version.Store(committedVersion, std::memory_order_release);
            return;
        }
    }

    bool FindCrashThreadName(uint32_t threadId, char* out, uint32_t outBytes) noexcept
    {
        if (out == nullptr || outBytes == 0)
        {
            return false;
        }

        out[0] = '\0';
        if (threadId == 0)
        {
            return false;
        }

        for (const ThreadNameEntry& entry : g_threadNames)
        {
            if (entry.ThreadId.Load(std::memory_order_relaxed) != threadId)
            {
                continue;
            }

            for (uint32_t attempt = 0; attempt < 2; ++attempt)
            {
                const uint32_t version = entry.Version.Load(std::memory_order_acquire);
                if ((version & 1) != 0)
                {
                    continue;
                }

                char name[CrashThreadNameBytes];
                LoadCrashName(name, entry.Name);
                std::atomic_thread_fence(std::memory_order_acquire);
                if (version != entry.Version.Load(std::memory_order_relaxed))
                {
                    continue;
                }

                const uint32_t length = GetUtf8PrefixLength(name, outBytes - 1);
                for (uint32_t index = 0; index < length; ++index)
                {
                    out[index] = name[index];
                }
                out[length] = '\0';
                return true;
            }
            return false;
        }
        return false;
    }
} // namespace NorvesLib::Core::Diagnostics
