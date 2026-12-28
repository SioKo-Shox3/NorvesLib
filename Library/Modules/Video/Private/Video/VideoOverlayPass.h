#pragma once

#include "Video/VideoFrame.h"
#include "Rendering/IViewPass.h"
#include "Rendering/FramePacket.h"
#include "Rendering/FrameResourceOwner.h"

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

        void SetPending(Core::Container::TSharedPtr<const VideoFrame> frame, float opacity);
        void OnAssignedToPacket(uint32_t slotIndex) override;

    private:
        struct Snapshot
        {
            Core::Container::TSharedPtr<const VideoFrame> Frame;
            uint64_t Serial = 0;
            float Opacity = 0.0f;
        };

        bool UploadFrame(Core::Rendering::ViewRenderContext& context, const VideoFrame& frame, uint64_t serial);
        RHI::DescriptorSetPtr PrepareVideo(Core::Rendering::ViewRenderContext& context, Snapshot snapshot);
        void ReleaseTextures();

        // 保留は GameThread 専用。各スロットはパケットの書き手と読み手が順に使う。
        Snapshot m_Pending;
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
