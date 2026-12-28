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
    } // 無名名前空間

    void VideoOverlayPass::Hide()
    {
        SetPending(nullptr, 0.0f);
        m_StagingPool.ReleaseFreeBuffers();
#if NORVES_BUILD_DEVELOPMENT
        m_bStagingWarned = false;
#endif
    }

    bool VideoOverlayPass::HasStagedSlots() const
    {
        for (bool staged : m_StagedSlots)
        {
            if (staged)
            {
                return true;
            }
        }
        return false;
    }

    void VideoOverlayPass::SetPending(Core::Container::TSharedPtr<const VideoFrame> frame, float opacity)
    {
        // 比較が済むまで前のフレームを保持し、復号領域の再利用と同じフレームの再表示を区別する。
        if (m_DisplayedFrame != frame)
        {
            ++m_Pending.Serial;
            m_DisplayedFrame = std::move(frame);
            m_Pending.Staging.reset();
        }
        m_Pending.Opacity = opacity;
    }

    void VideoOverlayPass::OnAssignedToPacket(uint32_t slotIndex)
    {
        if (slotIndex >= Rendering::FRAME_PACKET_BUFFER_COUNT)
        {
            return;
        }
        if (m_DisplayedFrame && !m_Pending.Staging)
        {
            // 未描画のまま残った分は、今回の転送にも使えるよう先に返す。
            m_Slots[slotIndex].Staging.reset();
            m_Pending.Staging = m_StagingPool.Stage(*m_DisplayedFrame);
#if NORVES_BUILD_DEVELOPMENT
            if (!m_Pending.Staging && !m_bStagingWarned)
            {
                NORVES_LOG_WARNING("Video", "動画の転送用バッファを用意できないため黒を表示します。");
            }
            m_bStagingWarned = !m_Pending.Staging;
#endif
        }
        m_Slots[slotIndex] = m_Pending;
        // GameThread は最後に書いた内容だけを覚え、読み取り中のスロットを調べない。
        m_StagedSlots[slotIndex] = static_cast<bool>(m_Pending.Staging);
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
        m_DisplayedFrame.reset();
        m_Pending = {};
        for (uint32_t i = 0; i < Rendering::FRAME_PACKET_BUFFER_COUNT; ++i)
        {
            m_Slots[i] = {};
            m_StagedSlots[i] = false;
        }
        m_StagingPool.Shutdown();
#if NORVES_BUILD_DEVELOPMENT
        m_bStagingWarned = false;
        m_bWarned = false;
#endif
        m_bInitialized = false;
    }

    bool VideoOverlayPass::UploadFrame(Rendering::ViewRenderContext& context, const Snapshot& snapshot)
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
        if (m_UploadedSerial == snapshot.Serial)
        {
            return true;
        }

        if (!m_StagingPool.RetainUntilReclaimed(resources.GetOwner(), snapshot.Staging))
        {
            return false;
        }

        const auto& planes = snapshot.Staging->Planes;
        bool recreate = false;
        for (uint32_t i = 0; i < 3; ++i)
        {
            const auto& plane = planes[i];
            const auto& texture = m_Textures[i];
            if (!texture || texture->GetWidth() != plane.Width || texture->GetHeight() != plane.Height)
            {
                recreate = true;
            }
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

        auto& commands = *context.CommandList;
        const auto before = recreate ? RHI::ResourceState::Undefined : RHI::ResourceState::ShaderResource;
        for (const auto& texture : m_Textures)
        {
            commands.TextureBarrier(texture, before, RHI::ResourceState::CopyDest);
        }
        for (uint32_t i = 0; i < 3; ++i)
        {
            commands.CopyBufferToTexture(snapshot.Staging->GetBuffer(), m_Textures[i], planes[i].Width,
                                         planes[i].Height, planes[i].Offset);
        }
        for (const auto& texture : m_Textures)
        {
            commands.TextureBarrier(texture, RHI::ResourceState::CopyDest, RHI::ResourceState::ShaderResource);
        }
        m_PendingGeneration = resources.GetGeneration();
        m_UploadedSerial = snapshot.Serial;
        return true;
    }

    RHI::DescriptorSetPtr VideoOverlayPass::PrepareVideo(Rendering::ViewRenderContext& context, Snapshot snapshot)
    {
        auto& resources = *context.FrameResources;
        const auto constants = resources.AllocateUpload(sizeof(VideoConstants), Rendering::FrameUploadUsage::Constants);
        const auto set = resources.AllocateDescriptorSet(m_DescriptorSetLayout).Set;
        const auto& frame = *snapshot.Staging;
        if (!constants.IsValid() || !set || !UploadFrame(context, snapshot))
        {
            return nullptr;
        }

        const VideoConstants data{
            GetVideoDisplayRect(context.OverlayLoadFramebuffer->GetWidth(), context.OverlayLoadFramebuffer->GetHeight(),
                                frame.Planes[0].Width, frame.Planes[0].Height),
            snapshot.Opacity, static_cast<uint32_t>(frame.Pts), static_cast<uint32_t>(frame.Pts >> 32), 0};
        snapshot.Staging.reset();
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
        if (!snapshot.Staging && snapshot.Opacity == 0.0f)
        {
            ReleaseTextures();
            return;
        }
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
        if (snapshot.Staging)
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
