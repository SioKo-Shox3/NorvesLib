#pragma once

#include "Video/VideoStagingPool.h"
#include "Rendering/IViewPass.h"
#include "Rendering/FramePacket.h"

namespace NorvesLib::Modules::Video::Private
{
    class VideoOverlayPass final : public Core::Rendering::IViewPass
    {
    public:
        const char* GetName() const override { return "VideoOverlayPass"; }
        bool Initialize(Core::Rendering::ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(Core::Rendering::ViewRenderContext&) override {}
        void Execute(Core::Rendering::ViewRenderContext& context) override;

        void SetDevice(const RHI::DevicePtr& device) { m_StagingPool.SetDevice(device); }
        void Hide();
        bool HasStagedSlots() const;
        void SetPending(Core::Container::TSharedPtr<const VideoFrame> frame, float opacity);
        void OnAssignedToPacket(uint32_t slotIndex) override;

    private:
        struct Snapshot
        {
            VideoStagingFramePtr Staging;
            uint64_t Serial = 0;
            float Opacity = 0.0f;
        };

        bool UploadFrame(Core::Rendering::ViewRenderContext& context, const Snapshot& snapshot);
        RHI::DescriptorSetPtr PrepareVideo(Core::Rendering::ViewRenderContext& context, Snapshot snapshot);
        void ReleaseTextures();

        // 保留は GameThread 専用。各スロットはパケットの書き手と読み手が順に使う。
        VideoStagingPool m_StagingPool;
        Core::Container::TSharedPtr<const VideoFrame> m_DisplayedFrame;
        Snapshot m_Pending;
        bool m_StagedSlots[Core::Rendering::FRAME_PACKET_BUFFER_COUNT] = {};
#if NORVES_BUILD_DEVELOPMENT
        bool m_bStagingWarned = false;
#endif
        Snapshot m_Slots[Core::Rendering::FRAME_PACKET_BUFFER_COUNT];

        RHI::PipelinePtr m_VideoPipeline;
        RHI::PipelinePtr m_BlackPipeline;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RHI::SamplerPtr m_Sampler;
        RHI::TexturePtr m_Textures[3];
        uint64_t m_UploadedSerial = 0;
        Core::Rendering::FrameResourceGeneration m_PendingGeneration;
#if NORVES_BUILD_DEVELOPMENT
        bool m_bWarned = false;
#endif
    };
} // namespace NorvesLib::Modules::Video::Private
