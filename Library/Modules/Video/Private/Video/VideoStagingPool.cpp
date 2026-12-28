#include "Video/VideoStagingPool.h"
#include "Thread/Mutex.h"

#include <cstring>
#include <utility>

namespace NorvesLib::Modules::Video::Private
{
    namespace Rendering = Core::Rendering;

    namespace
    {
        void CopyPlane(uint8_t* destination, const uint16_t* source, const VideoPlaneLayout& plane)
        {
            const size_t rowBytes = plane.Width * sizeof(uint16_t);
            if (plane.Width == plane.StrideSamples)
            {
                std::memcpy(destination, source, rowBytes * plane.Height);
                return;
            }
            for (size_t row = 0; row < plane.Height; ++row)
            {
                std::memcpy(destination + row * rowBytes, source + row * plane.StrideSamples, rowBytes);
            }
        }
    } // 無名名前空間

    // 同じ配置の動画だけで空きを共有する。返却はどちらのスレッドからも起こる。
    struct VideoStagingCache
    {
        using Pages = Core::Container::FixedArray<Rendering::FrameUploadPage, Rendering::FrameResourceMaxInFlightSlots>;

        explicit VideoStagingCache(const VideoFrameLayout& layout) : Layout(layout) {}

        Rendering::FrameUploadPage Take()
        {
            Thread::ScopedLock lock(Mutex);
            if (FreeCount == 0)
            {
                return {};
            }
            return std::move(Free[--FreeCount]);
        }

        void Return(Rendering::FrameUploadPage page)
        {
            Thread::ScopedLock lock(Mutex);
            if (bAccepting && FreeCount < Free.size())
            {
                Free[FreeCount++] = std::move(page);
            }
        }

        void Stop()
        {
            // 空きのバッファの最後の参照は解錠後に外す。
            Pages discarded;
            Thread::ScopedLock lock(Mutex);
            bAccepting = false;
            FreeCount = 0;
            Free.swap(discarded);
        }

        const VideoFrameLayout Layout;
        Thread::Mutex Mutex;
        Pages Free;
        size_t FreeCount = 0;
        bool bAccepting = true;
    };

    VideoStagingFrame::VideoStagingFrame(const Core::Container::TSharedPtr<VideoStagingCache>& cache,
                                         Rendering::FrameUploadPage page, const PlaneList& planes, uint64_t pts)
        : Planes(planes), Pts(pts), m_Cache(cache), m_Page(std::move(page))
    {
    }

    VideoStagingFrame::~VideoStagingFrame()
    {
        m_Cache->Return(std::move(m_Page));
    }

    VideoStagingFramePtr VideoStagingPool::Stage(const VideoFrame& frame) noexcept
    {
        if (!m_Device)
        {
            return {};
        }
        try
        {
            if (!m_Cache || m_Cache->Layout != frame.Layout)
            {
                ReleaseFreeBuffers();
                m_Cache = Core::Container::MakeShared<VideoStagingCache>(frame.Layout);
            }

            const VideoPlaneLayout layouts[] = {frame.Layout.Y, frame.Layout.U, frame.Layout.V};
            const uint16_t* sources[] = {frame.Y.data(), frame.U.data(), frame.V.data()};
            VideoStagingFrame::PlaneList planes;
            uint64_t totalBytes = 0;
            for (uint32_t i = 0; i < 3; ++i)
            {
                const auto& plane = layouts[i];
                // 標本数が奇数の面の直後もコピー元を 4 バイト境界に置く。
                const uint64_t offset = (totalBytes + 3ull) & ~3ull;
                planes[i] = {plane.Width, plane.Height, offset};
                totalBytes = offset + static_cast<uint64_t>(plane.Width) * plane.Height * sizeof(uint16_t);
            }

            auto page = m_Cache->Take();
            if (!page.Buffer)
            {
                RHI::BufferDesc desc;
                desc.Size = totalBytes;
                desc.Usage = RHI::ResourceUsage::TransferSrc;
                desc.CPUAccessible = true;
                desc.DebugName = "Video.Staging";
                RHI::FrameResourceProtectedCreationScope protectedCreation;
                page.Buffer = m_Device->CreateBuffer(desc);
                if (!page.Buffer)
                {
                    return {};
                }
                page.CPUAddress = static_cast<uint8_t*>(page.Buffer->Map(0, 0));
                if (!page.CPUAddress)
                {
                    return {};
                }
                page.Size = totalBytes;
            }

            for (uint32_t i = 0; i < 3; ++i)
            {
                CopyPlane(page.CPUAddress + planes[i].Offset, sources[i], layouts[i]);
            }
            return Core::Container::MakeShared<VideoStagingFrame>(m_Cache, std::move(page), planes, frame.Pts);
        }
        catch (...)
        {
            return {};
        }
    }

    void VideoStagingPool::ReleaseFreeBuffers()
    {
        if (m_Cache)
        {
            m_Cache->Stop();
            m_Cache.reset();
        }
    }

    bool VideoStagingPool::RetainUntilReclaimed(Rendering::FrameResourceOwner& owner, const VideoStagingFramePtr& frame)
    {
        const auto generation = owner.GetGeneration();
        if (!frame || !generation.IsSet() || generation.SlotIndex >= Rendering::FrameResourceMaxInFlightSlots)
        {
            return false;
        }
        auto& entry = m_InFlight[generation.SlotIndex];
        if (!entry.Owner)
        {
            owner.AttachAllocator(this);
            entry.Owner = &owner;
        }
        // 1 パケットに動画は 1 枚。回収前のコピー元は上書きしない。
        if (entry.Owner != &owner || entry.Frame)
        {
            return entry.Owner == &owner && entry.Generation == generation.Generation && entry.Frame == frame;
        }
        entry.Generation = generation.Generation;
        entry.Frame = frame;
        return true;
    }

    void VideoStagingPool::OnFrameResourcesReclaimed(const Rendering::FrameResourceGeneration& generation)
    {
        if (generation.SlotIndex >= Rendering::FrameResourceMaxInFlightSlots)
        {
            return;
        }
        auto& entry = m_InFlight[generation.SlotIndex];
        if (entry.Generation == generation.Generation)
        {
            entry.Frame.reset();
            entry.Generation = 0;
        }
    }

    void VideoStagingPool::Shutdown()
    {
        ReleaseFreeBuffers();
        for (auto& entry : m_InFlight)
        {
            if (entry.Owner)
            {
                entry.Owner->DetachAllocator(this);
                entry = {};
            }
        }
        m_Device.reset();
    }
} // namespace NorvesLib::Modules::Video::Private
