#pragma once

#include "Video/VideoFrame.h"
#include "Rendering/FrameResourceOwner.h"

namespace NorvesLib::Modules::Video::Private
{
    struct VideoStagingCache;

    struct VideoStagingPlane
    {
        uint32_t Width;
        uint32_t Height;
        uint64_t Offset;
    };

    class VideoStagingFrame final
    {
    public:
        using PlaneList = Core::Container::FixedArray<VideoStagingPlane, 3>;

        VideoStagingFrame(const Core::Container::TSharedPtr<VideoStagingCache>& cache,
                          Core::Rendering::FrameUploadPage page, const PlaneList& planes, uint64_t pts);
        ~VideoStagingFrame();
        VideoStagingFrame(const VideoStagingFrame&) = delete;
        VideoStagingFrame& operator=(const VideoStagingFrame&) = delete;

        const RHI::BufferPtr& GetBuffer() const { return m_Page.Buffer; }
        const PlaneList Planes;
        const uint64_t Pts;

    private:
        Core::Container::TSharedPtr<VideoStagingCache> m_Cache;
        Core::Rendering::FrameUploadPage m_Page;
    };

    using VideoStagingFramePtr = Core::Container::TSharedPtr<const VideoStagingFrame>;

    // GameThread でパケットを作るときに、画素を写す転送用バッファを貸し出す。
    // フレームの持ち主の領域は RenderThread での記録中にしか AllocateUpload で借りられない。
    // バッファの使用が終わったかどうかは、フレームの持ち主からの回収通知で判断する。
    class VideoStagingPool final : public Core::Rendering::IFrameResourceAllocator
    {
    public:
        VideoStagingPool() = default;
        VideoStagingPool(const VideoStagingPool&) = delete;
        VideoStagingPool& operator=(const VideoStagingPool&) = delete;

        // GameThread で画素を写し終えてからパケットへ渡す。
        void SetDevice(const RHI::DevicePtr& device) { m_Device = device; }
        VideoStagingFramePtr Stage(const VideoFrame& frame) noexcept;
        void ReleaseFreeBuffers();

        // RenderThread でコピー元を記録中の世代に結び付ける。
        bool RetainUntilReclaimed(Core::Rendering::FrameResourceOwner& owner, const VideoStagingFramePtr& frame);
        void OnFrameResourcesReclaimed(const Core::Rendering::FrameResourceGeneration& generation) override;
        void Shutdown();

    private:
        struct InFlight
        {
            Core::Rendering::FrameResourceOwner* Owner = nullptr;
            uint64_t Generation = 0;
            VideoStagingFramePtr Frame;
        };

        RHI::DevicePtr m_Device;
        Core::Container::TSharedPtr<VideoStagingCache> m_Cache;
        InFlight m_InFlight[Core::Rendering::FrameResourceMaxInFlightSlots];
    };
} // namespace NorvesLib::Modules::Video::Private
