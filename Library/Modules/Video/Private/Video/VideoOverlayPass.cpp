#include "Video/VideoOverlayPass.h"

#include "Video/VideoDisplayRect.h"
#include "Logging/LogMacros.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/ITexture.h"

#include <bit>
#include <cstddef>
#include <cstring>
#include <utility>

namespace NorvesLib::Modules::Video::Private
{
    namespace Rendering = Core::Rendering;

    namespace
    {
        // video_yuv.frag の std140 と同じ順に並べる。
        struct VideoConstants
        {
            VideoDisplayRect Rect;
            float Opacity;
            uint32_t PtsLow;
            uint32_t PtsHigh;
            uint32_t Padding;
        };
        static_assert(sizeof(VideoConstants) == 32);
        static_assert(offsetof(VideoConstants, Opacity) == 16);
        static_assert(offsetof(VideoConstants, PtsLow) == 20);
        static_assert(offsetof(VideoConstants, PtsHigh) == 24);

        template <typename T>
        Core::Container::TSharedPtr<T> NonOwning(T* raw)
        {
            return Core::Container::TSharedPtr<T>(Core::Container::TSharedPtr<T>{}, raw);
        }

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

    void VideoOverlayPass::SetPending(Core::Container::TSharedPtr<const VideoFrame> frame, float opacity)
    {
        // 比較が済むまで前のフレームを保持し、復号領域の再利用と同じフレームの再表示を区別する。
        if (m_Pending.Frame != frame)
        {
            ++m_Pending.Serial;
            m_Pending.Frame = std::move(frame);
        }
        m_Pending.Opacity = opacity;
    }

    void VideoOverlayPass::OnAssignedToPacket(uint32_t slotIndex)
    {
        if (slotIndex < Rendering::FRAME_PACKET_BUFFER_COUNT)
        {
            m_Slots[slotIndex] = m_Pending;
        }
    }

    bool VideoOverlayPass::Initialize(Rendering::ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr || !context.OverlayLoadRenderPass)
        {
            return false;
        }
        if (!context.Device->IsFormatSupported(RHI::Format::R16_UNORM, RHI::FormatUsage::Sampled))
        {
            NORVES_LOG_WARNING("Video", "R16_UNORM のテクスチャをシェーダーで読み取れないため、動画を描画できません。");
            return false;
        }

        const auto vertex = context.ShaderMgr->LoadShader("video_yuv.vert", RHI::ShaderStage::Vertex);
        const auto pixel = context.ShaderMgr->LoadShader("video_yuv.frag", RHI::ShaderStage::Pixel);
        const auto black = context.ShaderMgr->LoadShader("line_overlay.frag", RHI::ShaderStage::Pixel);
        if (!vertex || !pixel || !black)
        {
            return false;
        }

        RHI::SamplerDesc sampler;
        sampler.filterMin = sampler.filterMag = sampler.filterMip = RHI::FilterMode::Linear;
        sampler.addressU = sampler.addressV = sampler.addressW = RHI::TextureAddressMode::Clamp;
        m_Sampler = context.Device->CreateSampler(sampler);

        RHI::DescriptorSetDesc layout;
        layout.bindings.push_back({0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
        for (uint32_t binding = 1; binding <= 3; ++binding)
        {
            layout.bindings.push_back({binding, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
        }
        m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(layout);
        if (!m_Sampler || !m_DescriptorSetLayout)
        {
            return false;
        }

        RHI::GraphicsPipelineDesc pipeline;
        pipeline.renderPass = NonOwning(context.OverlayLoadRenderPass);
        pipeline.vertexShader = vertex;
        pipeline.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
        pipeline.rasterState.cullMode = RHI::CullMode::None;
        pipeline.depthStencilState.depthTestEnable = false;
        pipeline.depthStencilState.depthWriteEnable = false;
        RHI::BlendAttachmentDesc blend;
        blend.blendEnable = true;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = RHI::BlendFactor::One;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = RHI::BlendFactor::InvSrcAlpha;
        pipeline.blendState.attachments.push_back(blend);

        // 頂点色だけを出す経路なら、記述子を借りられないときも黒を重ねられる。
        pipeline.pixelShader = black;
        m_BlackPipeline = context.Device->CreateGraphicsPipeline(pipeline);
        pipeline.pixelShader = pixel;
        pipeline.descriptorSetLayouts.push_back(layout);
        m_VideoPipeline = context.Device->CreateGraphicsPipeline(pipeline);
        m_bInitialized = m_VideoPipeline && m_BlackPipeline;
        return m_bInitialized;
    }

    void VideoOverlayPass::ReleaseTextures()
    {
        for (auto& texture : m_Textures)
        {
            texture.reset();
        }
        m_PendingGeneration = {};
        m_UploadedSerial = 0;
    }

    void VideoOverlayPass::Shutdown()
    {
        ReleaseTextures();
        m_VideoPipeline.reset();
        m_BlackPipeline.reset();
        m_DescriptorSetLayout.reset();
        m_Sampler.reset();
        m_Pending = {};
        for (auto& slot : m_Slots)
        {
            slot = {};
        }
#if NORVES_BUILD_DEVELOPMENT
        m_bWarned = false;
#endif
        m_bInitialized = false;
    }

    bool VideoOverlayPass::UploadFrame(Rendering::ViewRenderContext& context, const VideoFrame& frame, uint64_t serial)
    {
        auto& resources = *context.FrameResources;
        if (m_PendingGeneration.IsSet())
        {
            const auto outcome = resources.GetSubmissionOutcome(m_PendingGeneration);
            if (outcome == Rendering::FrameSubmissionOutcome::Aborted || outcome == Rendering::FrameSubmissionOutcome::Unknown)
            {
                // 初回の遷移も実行されていない可能性がある。
                ReleaseTextures();
            }
            else if (outcome == Rendering::FrameSubmissionOutcome::Submitted)
            {
                m_PendingGeneration = {};
            }
        }
        if (m_UploadedSerial == serial)
        {
            return true;
        }

        const VideoPlaneLayout planes[] = {frame.Layout.Y, frame.Layout.U, frame.Layout.V};
        const uint16_t* sources[] = {frame.Y.data(), frame.U.data(), frame.V.data()};
        uint64_t offsets[3];
        uint64_t totalBytes = 0;
        bool recreate = false;
        for (uint32_t i = 0; i < 3; ++i)
        {
            const auto& plane = planes[i];
            const auto& texture = m_Textures[i];
            if (!texture || texture->GetWidth() != plane.Width || texture->GetHeight() != plane.Height)
            {
                recreate = true;
            }
            // 標本数が奇数の面の直後もコピー元を 4 バイト境界に置く。
            offsets[i] = (totalBytes + 3ull) & ~3ull;
            totalBytes = offsets[i] + static_cast<uint64_t>(plane.Width) * plane.Height * sizeof(uint16_t);
        }

        // Vertex は先頭が 16 バイト境界にそろい、記述子の範囲制限がないので約 25 MB も一度に借りられる。
        const auto upload = resources.AllocateUpload(totalBytes, Rendering::FrameUploadUsage::Vertex);
        if (!upload.IsValid())
        {
            return false;
        }
        if (recreate)
        {
            ReleaseTextures();
            RHI::TextureDesc desc;
            desc.TextureFormat = RHI::Format::R16_UNORM;
            desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
            constexpr const char* names[] = {"Video.Y", "Video.U", "Video.V"};
            for (uint32_t i = 0; i < 3; ++i)
            {
                desc.Width = planes[i].Width;
                desc.Height = planes[i].Height;
                desc.DebugName = names[i];
                m_Textures[i] = context.Device->CreateTexture(desc);
                if (!m_Textures[i])
                {
                    ReleaseTextures();
                    return false;
                }
            }
        }

        for (uint32_t i = 0; i < 3; ++i)
        {
            CopyPlane(static_cast<uint8_t*>(upload.CPUAddress) + offsets[i], sources[i], planes[i]);
        }

        auto& commands = *context.CommandList;
        const auto before = recreate ? RHI::ResourceState::Undefined : RHI::ResourceState::ShaderResource;
        for (const auto& texture : m_Textures)
        {
            commands.TextureBarrier(texture, before, RHI::ResourceState::CopyDest);
        }
        for (uint32_t i = 0; i < 3; ++i)
        {
            commands.CopyBufferToTexture(upload.Buffer, m_Textures[i], planes[i].Width, planes[i].Height,
                                         upload.Offset + offsets[i]);
        }
        for (const auto& texture : m_Textures)
        {
            commands.TextureBarrier(texture, RHI::ResourceState::CopyDest, RHI::ResourceState::ShaderResource);
        }
        m_PendingGeneration = resources.GetGeneration();
        m_UploadedSerial = serial;
        return true;
    }

    RHI::DescriptorSetPtr VideoOverlayPass::PrepareVideo(Rendering::ViewRenderContext& context, Snapshot snapshot)
    {
        auto& resources = *context.FrameResources;
        const auto constants = resources.AllocateUpload(sizeof(VideoConstants), Rendering::FrameUploadUsage::Constants);
        const auto set = resources.AllocateDescriptorSet(m_DescriptorSetLayout).Set;
        const auto& frame = *snapshot.Frame;
        if (!constants.IsValid() || !set || !UploadFrame(context, frame, snapshot.Serial))
        {
            return nullptr;
        }

        const VideoConstants data{
            GetVideoDisplayRect(context.OverlayLoadFramebuffer->GetWidth(), context.OverlayLoadFramebuffer->GetHeight(),
                                frame.Layout.Y.Width, frame.Layout.Y.Height),
            snapshot.Opacity, static_cast<uint32_t>(frame.Pts), static_cast<uint32_t>(frame.Pts >> 32), 0};
        snapshot.Frame.reset();
        std::memcpy(constants.CPUAddress, &data, sizeof(data));
        set->BindConstantBuffer(0, constants.Buffer, constants.GetOffset32(), constants.GetSize32());
        for (uint32_t i = 0; i < 3; ++i)
        {
            set->BindTexture(i + 1, m_Textures[i]);
            set->BindSampler(i + 1, m_Sampler);
        }
        set->Update();
        return set;
    }

    void VideoOverlayPass::Execute(Rendering::ViewRenderContext& context)
    {
        const uint32_t slot = context.OverlayPacketSlotIndex;
        if (slot >= Rendering::FRAME_PACKET_BUFFER_COUNT)
        {
            return;
        }
        Snapshot snapshot = std::exchange(m_Slots[slot], {});
        if (!m_bInitialized || !context.CommandList || !context.Device || !context.OverlayLoadRenderPass ||
            !context.OverlayLoadFramebuffer || !context.FrameResources || !context.FrameResources->IsRecording())
        {
            return;
        }
        const uint32_t width = context.OverlayLoadFramebuffer->GetWidth();
        const uint32_t height = context.OverlayLoadFramebuffer->GetHeight();
        if (!width || !height || snapshot.Opacity == 0.0f)
        {
            return;
        }

        const float opacity = snapshot.Opacity;
        RHI::DescriptorSetPtr set;
        if (snapshot.Frame)
        {
            try
            {
                set = PrepareVideo(context, std::move(snapshot));
            }
            catch (...)
            {
                ReleaseTextures();
            }
#if NORVES_BUILD_DEVELOPMENT
            if (!set && !m_bWarned)
            {
                NORVES_LOG_WARNING("Video", "動画の描画に必要な資源を確保できないため黒を表示します。");
            }
            m_bWarned = !set;
#endif
        }

        auto& commands = *context.CommandList;
        commands.BeginRenderPass(NonOwning(context.OverlayLoadRenderPass), NonOwning(context.OverlayLoadFramebuffer));
        commands.SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)});
        commands.SetScissor({0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)});
        if (set)
        {
            commands.SetPipeline(m_VideoPipeline);
            commands.SetDescriptorSet(set);
            commands.Draw(3);
        }
        else
        {
            commands.SetPipeline(m_BlackPipeline);
            // 定数領域がなくても不透明度を渡せるよう、1 個だけ描くインスタンスの開始番号に格納する。
            commands.DrawInstanced(3, 1, 0, std::bit_cast<uint32_t>(opacity));
        }
        commands.EndRenderPass();
    }
} // namespace NorvesLib::Modules::Video::Private
