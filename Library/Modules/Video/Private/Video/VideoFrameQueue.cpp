#include "Video/VideoFrameQueue.h"
#include "Thread/ConditionVariable.h"
#include "Thread/Mutex.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::Video
{
    namespace Private
    {
        struct VideoFramePool
        {
            using PixelBuffers = Core::Container::FixedArray<Core::Container::TUniquePtr<uint16_t[]>, VideoFrameQueue::MaxFrames>;

            VideoFrameLayout Layout;
            PixelBuffers Pixels;
            Core::Container::FixedArray<size_t, VideoFrameQueue::MaxFrames> FreeSlots;
            size_t FreeCount = 0;
            Thread::Mutex Mutex;
            Thread::ConditionVariable SpaceAvailable;
            bool bStopped = false;
            bool bEndOfStream = false;

            // 初期化後は配置と画素領域を入れ替えない。判定には Mutex を取る。
            bool CanInitialize() const noexcept
            {
                return !bStopped && !bEndOfStream && Layout.TotalSamples == 0;
            }

            void Release(size_t slot)
            {
                {
                    Thread::ScopedLock lock(Mutex);
                    FreeSlots[FreeCount++] = slot;
                }
                SpaceAvailable.NotifyOne();
            }
        };
    } // namespace Private

    VideoFrame::VideoFrame(Core::Container::TSharedPtr<Private::VideoFramePool> pool, size_t slot,
                           const VideoFrameTarget& target, uint64_t pts, int64_t presentationTimeNs) noexcept
        : Pts(pts), PresentationTimeNs(presentationTimeNs), Layout(target.Layout),
          Y(target.Y), U(target.U), V(target.V), m_Pool(std::move(pool)), m_Slot(slot)
    {
    }

    VideoFrame::~VideoFrame()
    {
        m_Pool->Release(m_Slot);
    }

    VideoFrameQueue::WriteFrame::~WriteFrame()
    {
        if (m_Pool)
        {
            m_Pool->Release(m_Slot);
        }
    }

    VideoFrameQueue::WriteFrame& VideoFrameQueue::WriteFrame::operator=(WriteFrame&& other) noexcept
    {
        if (this != &other)
        {
            WriteFrame previous(std::move(*this));
            m_Pool = std::move(other.m_Pool);
            m_Slot = other.m_Slot;
        }
        return *this;
    }

    VideoFrameTarget VideoFrameQueue::WriteFrame::GetTarget() const noexcept
    {
        if (!m_Pool)
        {
            return {};
        }
        const auto& layout = m_Pool->Layout;
        const size_t yCount = static_cast<size_t>(layout.Y.StrideSamples) * layout.Y.Height;
        const size_t uvCount = static_cast<size_t>(layout.U.StrideSamples) * layout.U.Height;
        uint16_t* pixels = m_Pool->Pixels[m_Slot].get();
        return {{pixels, yCount}, {pixels + yCount, uvCount}, {pixels + yCount + uvCount, uvCount}, layout};
    }

    VideoFrameQueue::VideoFrameQueue()
    {
        // 画素の確保中にも停止を受け付けるため、同期に使う置き場を先に作る。
        try
        {
            m_Pool = Core::Container::MakeShared<Private::VideoFramePool>();
        }
        catch (...)
        {
            // 置き場の確保に失敗した場合も Initialize で false を返す。
        }
    }

    VideoFrameQueue::~VideoFrameQueue()
    {
        Stop();
    }

    bool VideoFrameQueue::Initialize(const VideoFrameLayout& layout, size_t frameCount)
    {
        VideoFrameLayout expected;
        if (!m_Pool || !TryMakeVideoFrameLayout(layout.Y.Width, layout.Y.Height, expected) || expected != layout)
        {
            return false;
        }

        {
            Thread::ScopedLock lock(m_Pool->Mutex);
            if (!m_Pool->CanInitialize())
            {
                return false;
            }
        }

        const size_t count = std::clamp<size_t>(frameCount, 4, MaxFrames);
        Private::VideoFramePool::PixelBuffers pixels;
        try
        {
            for (size_t i = 0; i < count; ++i)
            {
                // 配列の new は確保に失敗すると例外を送出する。確保済みの分は pixels が解放する。
                pixels[i].reset(new uint16_t[layout.TotalSamples]);
            }
        }
        catch (...)
        {
            return false;
        }

        Thread::ScopedLock lock(m_Pool->Mutex);
        // ロックを外して確保している間に停止した場合も公開しない。
        if (!m_Pool->CanInitialize())
        {
            return false;
        }
        m_Pool->Layout = layout;
        m_Pool->Pixels.swap(pixels);
        for (size_t i = 0; i < count; ++i)
        {
            m_Pool->FreeSlots[i] = i;
        }
        m_Pool->FreeCount = count;
        return true;
    }

    bool VideoFrameQueue::IsFull() const
    {
        if (!m_Pool)
        {
            return false;
        }
        Thread::ScopedLock lock(m_Pool->Mutex);
        return m_Pool->Layout.TotalSamples != 0 && m_Pool->FreeCount == 0;
    }

    VideoFrameQueue::WriteFrame VideoFrameQueue::AcquireWriteFrame()
    {
        auto pool = m_Pool;
        if (!pool)
        {
            return {};
        }

        Thread::ScopedLock lock(pool->Mutex);
        if (pool->Layout.TotalSamples == 0)
        {
            return {};
        }
        pool->SpaceAvailable.Wait(pool->Mutex, [&pool]()
        {
            return pool->bStopped || pool->bEndOfStream || pool->FreeCount != 0;
        });
        if (pool->bStopped || pool->bEndOfStream)
        {
            return {};
        }

        WriteFrame frame;
        frame.m_Slot = pool->FreeSlots[--pool->FreeCount];
        frame.m_Pool = std::move(pool);
        return frame;
    }

    bool VideoFrameQueue::Enqueue(WriteFrame frame, uint64_t pts, int64_t presentationTimeNs)
    {
        if (!frame || frame.m_Pool != m_Pool)
        {
            return false;
        }

        // 共有参照の確保に失敗した場合も、領域の返却でロックを取り直せるようにする。
        Core::Container::TSharedPtr<const VideoFrame> published;
        try
        {
            const auto target = frame.GetTarget();
            published.reset(new VideoFrame(std::move(frame.m_Pool), frame.m_Slot, target, pts, presentationTimeNs));
        }
        catch (...)
        {
            return false;
        }

        FrameList discarded;
        Thread::ScopedLock lock(m_Pool->Mutex);
        if (m_Pool->bStopped || m_Pool->bEndOfStream || (m_bHasLastTime && presentationTimeNs <= m_LastTimeNs))
        {
            return false;
        }

        // 表示時刻が昇順なので、新しい 1 枚が目標時刻以下なら未表示分をすべて捨てられる。
        if (m_bHasTarget && presentationTimeNs <= m_TargetTimeNs)
        {
#if NORVES_BUILD_DEVELOPMENT
            m_DroppedFrames += m_Count;
#endif
            discarded.swap(m_Pending);
            m_Count = 0;
        }
        // 書き込み中の 1 枚も同じ置き場から借りているので、末尾には必ず空きがある。
        m_Pending[(m_Head + m_Count) % MaxFrames].swap(published);
        ++m_Count;
        m_LastTimeNs = presentationTimeNs;
        m_bHasLastTime = true;
        return true;
    }

    Core::Container::TSharedPtr<const VideoFrame> VideoFrameQueue::Advance(int64_t targetTimeNs)
    {
        if (!m_Pool)
        {
            return {};
        }

        // ロックより先に宣言し、古いフレームの最後の参照は必ず解錠後に外す。
        FrameList due;
        size_t count = 0;
        Thread::ScopedLock lock(m_Pool->Mutex);
        m_TargetTimeNs = targetTimeNs;
        m_bHasTarget = true;
        while (m_Count != 0 && m_Pending[m_Head]->PresentationTimeNs <= targetTimeNs)
        {
            due[count++].swap(m_Pending[m_Head]);
            m_Head = (m_Head + 1) % MaxFrames;
            --m_Count;
        }
        if (count == 0)
        {
            return {};
        }
#if NORVES_BUILD_DEVELOPMENT
        m_DroppedFrames += count - 1;
#endif
        return std::move(due[count - 1]);
    }

    void VideoFrameQueue::SignalEndOfStream()
    {
        if (!m_Pool)
        {
            return;
        }
        {
            Thread::ScopedLock lock(m_Pool->Mutex);
            if (m_Pool->bStopped)
            {
                return;
            }
            m_Pool->bEndOfStream = true;
        }
        m_Pool->SpaceAvailable.NotifyAll();
    }

    bool VideoFrameQueue::IsDrained() const
    {
        if (!m_Pool)
        {
            return false;
        }
        Thread::ScopedLock lock(m_Pool->Mutex);
        return m_Pool->bEndOfStream && m_Count == 0;
    }

#if NORVES_BUILD_DEVELOPMENT
    uint64_t VideoFrameQueue::GetDroppedFrameCount() const
    {
        if (!m_Pool)
        {
            return 0;
        }
        Thread::ScopedLock lock(m_Pool->Mutex);
        return m_DroppedFrames;
    }
#endif

    void VideoFrameQueue::Stop()
    {
        if (!m_Pool)
        {
            return;
        }
        FrameList discarded;
        {
            Thread::ScopedLock lock(m_Pool->Mutex);
            m_Pool->bStopped = true;
            discarded.swap(m_Pending);
            m_Count = 0;
        }
        m_Pool->SpaceAvailable.NotifyAll();
    }
} // namespace NorvesLib::Modules::Video
