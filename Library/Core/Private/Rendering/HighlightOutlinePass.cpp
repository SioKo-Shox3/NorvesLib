// マスクにタグを書いた物の深度を読み、その物までの距離に応じて輪郭の明度を変える。
#include "Rendering/HighlightOutlinePass.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 共通仕様「輪郭の式」の量と距離。知覚の明度の差を、視点からの距離（m）で弱める。
        constexpr float SubtleAmount = 0.12f;
        constexpr float StrongAmount = 0.25f;
        constexpr float FadeStartMeters = 20.0f;
        constexpr float FadeEndMeters = 150.0f;
        constexpr float FarWeight = 0.4f;

        // highlight_outline.frag の std140 と同じ並び。
        struct OutlineParams
        {
            float inverseProjection[16];
            float colorSize[2];
            float maskSize[2];
            float colorToMask[2];
            float baseAmount;
            float widthPx;
            float fadeStart = FadeStartMeters;
            float fadeEnd = FadeEndMeters;
            float farWeight = FarWeight;
            float padding = 0.0f;
            float depthRange[2];
            float depthRangePadding[2] = {};
        };
        static_assert(sizeof(OutlineParams) == 128);

        RHI::DescriptorSetDesc CreateOutlineLayout()
        {
            RHI::DescriptorSetDesc desc;
            for (uint32_t binding = 0; binding < 3; ++binding)
            {
                desc.bindings.push_back({binding, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            }
            desc.bindings.push_back({3, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
            return desc;
        }
    }

    bool HighlightOutlinePass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr)
        {
            NORVES_LOG_ERROR("HighlightOutlinePass", "デバイスかシェーダーマネージャーがありません");
            return false;
        }

        m_VertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_FragmentShader = context.ShaderMgr->LoadShader("highlight_outline.frag", RHI::ShaderStage::Pixel);
        RHI::SamplerDesc sampler;
        sampler.addressU = sampler.addressV = sampler.addressW = RHI::TextureAddressMode::Clamp;
        m_PointSampler = context.Device->CreateSampler(sampler);
        sampler.filterMin = sampler.filterMag = RHI::FilterMode::Linear;
        m_LinearSampler = context.Device->CreateSampler(sampler);
        m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(CreateOutlineLayout());
        if (!m_VertexShader || !m_FragmentShader || !m_PointSampler || !m_LinearSampler || !m_DescriptorSetLayout)
        {
            NORVES_LOG_ERROR("HighlightOutlinePass", "輪郭の描画資源を初期化できませんでした");
            Shutdown();
            return false;
        }

        m_bInitialized = true;
        return true;
    }

    void HighlightOutlinePass::Shutdown()
    {
        m_Output = {};
        m_Framebuffer.reset();
        m_Pipeline.reset();
        m_RenderPass.reset();
        m_OutputFormat = RHI::Format::UNKNOWN;
        m_DescriptorSetLayout.reset();
        m_PointSampler.reset();
        m_LinearSampler.reset();
        m_FragmentShader.reset();
        m_VertexShader.reset();
        m_bInitialized = false;
    }

    void HighlightOutlinePass::Declare(RenderGraphBuilder& builder)
    {
        m_Output = {};
        const ViewRenderContext* context = builder.GetContext();
        if (!m_bEnabled || !context || !context->SnapshotScene)
        {
            return;
        }

        const auto outline = SanitizeAccessibilityRenderSettings(context->SnapshotScene->Accessibility).Outline;
        if (outline.Mode == AccessibilityOutlineMode::Off || outline.Strength <= 0.0f)
        {
            return;
        }

        // ToneMappingPass と同じ描画解像度を使う。全入力がそろうまで読み取りも宣言しない。
        const uint32_t width = context->GetActiveRenderWidth();
        const uint32_t height = context->GetActiveRenderHeight();
        RGTextureHandle available;
        if (!width || !height || !context->GetActiveCamera() ||
            !builder.TryGetTexture(RenderGraphResourceNames::HighlightMask, available) ||
            !builder.TryGetTexture(RenderGraphResourceNames::ToneMappedColor, available) ||
            !builder.TryGetTexture(RenderGraphResourceNames::HighlightDepth, available))
        {
            return;
        }

        constexpr auto readState = RHI::ResourceState::ShaderResource;
        if (!builder.TryReadTexture(RenderGraphResourceNames::ToneMappedColor, m_Color, readState) ||
            !builder.TryReadTexture(RenderGraphResourceNames::HighlightMask, m_Mask, readState) ||
            !builder.TryReadTexture(RenderGraphResourceNames::HighlightDepth, m_HighlightDepth, readState))
        {
            return;
        }

        auto desc = RGTextureDesc::RenderTarget(width, height, RHI::Format::R16G16B16A16_FLOAT, "HighlightOutlineOutput");
        desc.Usage = desc.Usage | RHI::ResourceUsage::TransferSrc;
        m_Output = builder.WriteTexture(RenderGraphResourceNames::ToneMappedColor, desc,
                                        RHI::ResourceState::RenderTarget, readState);
        if (m_Output.IsValid())
        {
            builder.ExportTexture(RenderGraphResourceNames::ToneMappedColor, m_Output);
            builder.PreserveInsertionOrder();
        }
    }

    bool HighlightOutlinePass::PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& output)
    {
        if (!output)
        {
            return false;
        }

        // 解像度だけが変わった場合はレンダーパスとパイプラインを使い回す。
        if (!m_RenderPass || !m_Pipeline || m_OutputFormat != output->GetFormat())
        {
            RHI::AttachmentDesc color;
            color.format = output->GetFormat();
            color.clear = false;
            color.loadOp = RHI::AttachmentLoadOp::DontCare;
            color.storeOp = RHI::AttachmentStoreOp::Store;
            color.initialState = RHI::ResourceState::RenderTarget;
            color.finalState = RHI::ResourceState::ShaderResource;
            RHI::RenderPassDesc renderPass;
            renderPass.colorAttachments.push_back(color);
            m_RenderPass = device.CreateRenderPass(renderPass);
            if (!m_RenderPass)
            {
                return false;
            }

            RHI::GraphicsPipelineDesc pipeline;
            pipeline.vertexShader = m_VertexShader;
            pipeline.pixelShader = m_FragmentShader;
            pipeline.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            pipeline.rasterState.cullMode = RHI::CullMode::None;
            pipeline.depthStencilState.depthTestEnable = false;
            pipeline.depthStencilState.depthWriteEnable = false;
            pipeline.blendState.attachments.push_back(RHI::BlendAttachmentDesc{});
            pipeline.renderPass = m_RenderPass;
            pipeline.descriptorSetLayouts.push_back(m_DescriptorSetLayout->GetDesc());
            m_Pipeline = device.CreateGraphicsPipeline(pipeline);
            if (!m_Pipeline)
            {
                return false;
            }
            m_OutputFormat = color.format;
            m_Framebuffer.reset();
        }

        // 同じ寸法でもグラフが別の画像を割り当てたときは、描画先をその画像に合わせる。
        if (!m_Framebuffer || m_Framebuffer->GetColorAttachment(0).get() != output.get() ||
            m_Framebuffer->GetWidth() != output->GetWidth() || m_Framebuffer->GetHeight() != output->GetHeight())
        {
            RHI::FramebufferDesc framebuffer;
            framebuffer.renderPass = m_RenderPass;
            framebuffer.colorTargets.push_back(output);
            framebuffer.width = output->GetWidth();
            framebuffer.height = output->GetHeight();
            m_Framebuffer = device.CreateFramebuffer(framebuffer);
        }
        return m_Framebuffer != nullptr;
    }

    RGRecordPolicy HighlightOutlinePass::GetRecordPolicy() const
    {
        // 宣言のないフレームでは専用の記録リストを借りない。
        return m_Output.IsValid() && m_bInitialized && m_Pipeline && m_Framebuffer
                   ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

    void HighlightOutlinePass::PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (m_Output.IsValid() && m_bInitialized && context.Device)
        {
            PrepareResources(*context.Device, resources.GetTexture(m_Output));
        }
    }

    void HighlightOutlinePass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_Output.IsValid())
        {
            return;
        }

        if (!Initialize(context) || !PrepareResources(*context.Device, resources.GetTexture(m_Output)))
        {
            NORVES_LOG_ERROR("HighlightOutlinePass", "輪郭の描画先を準備できませんでした");
            return;
        }

        const auto color = resources.GetTexture(m_Color);
        const auto mask = resources.GetTexture(m_Mask);
        const auto depth = resources.GetTexture(m_HighlightDepth);
        const CameraProxy* camera = context.GetActiveCamera();
        FrameResourceLane* frame = context.FrameResources;
        if (!color || !mask || !depth || !camera || !context.SnapshotScene || !frame)
        {
            NORVES_LOG_ERROR("HighlightOutlinePass", "輪郭の入力かフレームの資源がありません");
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, context.GetActiveLocalViewport(),
                                          context.GetActiveLocalScissor(), nullptr, nullptr);
            return;
        }

        // マスクと同じく TAA のジッタを外した投影で、深度を視点からの距離へ戻す。
        CameraProxy stableCamera = *camera;
        stableCamera.ProjectionJitterNdcX = 0.0f;
        stableCamera.ProjectionJitterNdcY = 0.0f;
        const auto constants = CameraViewConstants::BuildForDevice(
            stableCamera, context.GetActiveAspectRatio(), context.Device);
        const auto outline = SanitizeAccessibilityRenderSettings(context.SnapshotScene->Accessibility).Outline;
        OutlineParams params{};
        constants.CopyShaderInverseProjection(params.inverseProjection);
        params.colorSize[0] = static_cast<float>(color->GetWidth());
        params.colorSize[1] = static_cast<float>(color->GetHeight());
        params.maskSize[0] = static_cast<float>(mask->GetWidth());
        params.maskSize[1] = static_cast<float>(mask->GetHeight());
        params.colorToMask[0] = params.maskSize[0] / params.colorSize[0];
        params.colorToMask[1] = params.maskSize[1] / params.colorSize[1];
        const float base = outline.Mode == AccessibilityOutlineMode::Strong ? StrongAmount : SubtleAmount;
        params.baseAmount = base * outline.Strength;
        params.widthPx = outline.WidthPx;
        const auto viewport = context.GetActiveLocalViewport();
        params.depthRange[0] = viewport.minDepth;
        params.depthRange[1] = viewport.maxDepth;

        const auto allocation = frame->AllocateConstants(params);
        const auto descriptor = frame->AllocateDescriptorSet(m_DescriptorSetLayout);
        if (!allocation.IsValid() || !descriptor.IsValid())
        {
            NORVES_LOG_ERROR("HighlightOutlinePass", "輪郭の定数か記述子セットを借りられませんでした");
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport,
                                          context.GetActiveLocalScissor(), nullptr, nullptr);
            return;
        }

        const auto& set = descriptor.Set;
        set->BindTexture(0, color);
        set->BindSampler(0, m_LinearSampler);
        set->BindTexture(1, mask);
        set->BindSampler(1, m_PointSampler);
        set->BindTexture(2, depth);
        set->BindSampler(2, m_PointSampler);
        set->BindConstantBuffer(3, allocation.Buffer, allocation.GetOffset32(), allocation.GetSize32());
        set->Update();
        context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport,
                                      context.GetActiveLocalScissor(), m_Pipeline, set);
    }
}
