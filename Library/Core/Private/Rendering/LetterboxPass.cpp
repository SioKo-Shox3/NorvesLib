#include "Rendering/LetterboxPass.h"
#include "LetterboxPassGpuTypes.h"
#include "Logging/LogMacros.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/ITexture.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        float ClampAmount(float value)
        {
            return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
        }

        float GetLetterboxAmount(const CameraCinematicFraming& framing)
        {
            return std::isfinite(framing.LetterboxAspect) && framing.LetterboxAspect > 0.0f
                       ? ClampAmount(framing.LetterboxAmount)
                       : 0.0f;
        }

        GPULetterboxParams CreateParams(const CameraCinematicFraming& framing, uint32_t width, uint32_t height)
        {
            GPULetterboxParams params;
            params.fadeAmount = ClampAmount(framing.FadeAmount);
            for (size_t i = 0; i < 3; ++i)
            {
                params.fadeColor[i] = std::isfinite(framing.FadeColor[i]) ? framing.FadeColor[i] : 0.0f;
            }

            const float amount = GetLetterboxAmount(framing);
            if (amount > 0.0f)
            {
                const double imageAspect = static_cast<double>(width) / height;
                const double aspect = framing.LetterboxAspect;
                const bool horizontalBars = aspect > imageAspect;
                const double innerFraction = horizontalBars ? imageAspect / aspect : aspect / imageAspect;
                const uint32_t extent = horizontalBars ? height : width;
                const double barPixels = std::round(0.5 * extent * (1.0 - innerFraction) * amount);
                const float margin = static_cast<float>(barPixels / extent);
                const size_t axis = horizontalBars ? 1 : 0;
                params.innerMin[axis] = margin;
                params.innerMax[axis] = 1.0f - margin;
            }
            return params;
        }

        RHI::DescriptorSetDesc CreateDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings.push_back({0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
            return desc;
        }
    }

    bool LetterboxPass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr)
        {
            NORVES_LOG_ERROR("LetterboxPass", "描画デバイスまたはシェーダーマネージャーがありません");
            return false;
        }

        m_VertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_FragmentShader = context.ShaderMgr->LoadShader("Letterbox.frag", RHI::ShaderStage::Pixel);
        m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(CreateDescriptorSetDesc());
        if (!m_VertexShader || !m_FragmentShader || !m_DescriptorSetLayout)
        {
            NORVES_LOG_ERROR("LetterboxPass", "シェーダーまたは記述子セットのレイアウトを取得できません");
            Shutdown();
            return false;
        }
        m_bInitialized = true;
        return true;
    }

    void LetterboxPass::Shutdown()
    {
        m_Framebuffer.reset();
        m_Pipeline.reset();
        m_RenderPass.reset();
        m_DescriptorSetLayout.reset();
        m_FragmentShader.reset();
        m_VertexShader.reset();
        m_ColorFormat = RHI::Format::UNKNOWN;
        m_PresentationColorHandle = {};
        m_bInitialized = false;
    }

    void LetterboxPass::Declare(RenderGraphBuilder& builder)
    {
        m_PresentationColorHandle = {};
        const ViewRenderContext* context = builder.GetContext();
        const CameraProxy* camera = context ? context->GetActiveCamera() : nullptr;
        if (!camera)
        {
            return;
        }
        const CameraCinematicFraming& framing = camera->Cinematic.Framing;
        if (GetLetterboxAmount(framing) == 0.0f && ClampAmount(framing.FadeAmount) == 0.0f)
        {
            return;
        }

        RGTextureHandle handle;
        if (builder.TryGetTexture(RenderGraphResourceNames::PresentationColor, handle) &&
            builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::PresentationColor, handle,
                                                RHI::AttachmentLoadOp::Load, RHI::AttachmentStoreOp::Store,
                                                RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource))
        {
            m_PresentationColorHandle = handle.ToResourceHandle();
            builder.ExportTexture(RenderGraphResourceNames::PresentationColor, handle);
            builder.PreserveInsertionOrder();
        }
    }

    bool LetterboxPass::PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target)
    {
        // 添付の用途と状態は一定なので、形式が同じ描画先ではパイプラインを共有できる。
        if (!m_Pipeline || m_ColorFormat != target->GetFormat())
        {
            RHI::AttachmentDesc color;
            color.format = target->GetFormat();
            color.clear = false;
            color.loadOp = RHI::AttachmentLoadOp::Load;
            color.storeOp = RHI::AttachmentStoreOp::Store;
            color.initialState = RHI::ResourceState::RenderTarget;
            color.finalState = RHI::ResourceState::ShaderResource;
            RHI::RenderPassDesc passDesc;
            passDesc.colorAttachments.push_back(color);
            const RHI::RenderPassPtr renderPass = device.CreateRenderPass(passDesc);
            if (!renderPass)
            {
                NORVES_LOG_ERROR("LetterboxPass", "レンダーパスを作成できません");
                return false;
            }

            RHI::BlendAttachmentDesc blend;
            blend.blendEnable = true;
            blend.srcColorBlendFactor = RHI::BlendFactor::SrcAlpha;
            blend.dstColorBlendFactor = RHI::BlendFactor::InvSrcAlpha;
            blend.srcAlphaBlendFactor = RHI::BlendFactor::Zero;
            blend.dstAlphaBlendFactor = RHI::BlendFactor::One;

            RHI::GraphicsPipelineDesc pipelineDesc;
            pipelineDesc.vertexShader = m_VertexShader;
            pipelineDesc.pixelShader = m_FragmentShader;
            pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
            pipelineDesc.depthStencilState.depthTestEnable = false;
            pipelineDesc.depthStencilState.depthWriteEnable = false;
            pipelineDesc.blendState.attachments.push_back(blend);
            pipelineDesc.descriptorSetLayouts.push_back(CreateDescriptorSetDesc());
            pipelineDesc.renderPass = renderPass;
            m_Pipeline = device.CreateGraphicsPipeline(pipelineDesc);
            if (!m_Pipeline)
            {
                NORVES_LOG_ERROR("LetterboxPass", "描画パイプラインを作成できません");
                return false;
            }
            m_RenderPass = renderPass;
            m_ColorFormat = color.format;
            m_Framebuffer.reset();
        }

        if (!m_Framebuffer || m_Framebuffer->GetColorAttachment(0) != target ||
            m_Framebuffer->GetWidth() != target->GetWidth() || m_Framebuffer->GetHeight() != target->GetHeight())
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = m_RenderPass;
            desc.colorTargets.push_back(target);
            desc.width = target->GetWidth();
            desc.height = target->GetHeight();
            m_Framebuffer = device.CreateFramebuffer(desc);
            if (!m_Framebuffer)
            {
                NORVES_LOG_ERROR("LetterboxPass", "フレームバッファを作成できません");
                return false;
            }
        }
        return true;
    }

    void LetterboxPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        const CameraProxy* camera = context.GetActiveCamera();
        if (!m_PresentationColorHandle.IsValid() || !camera || !context.FrameResources)
        {
            return;
        }
        const RHI::TexturePtr target = resources.GetTexture(m_PresentationColorHandle);
        if (!target || target->GetWidth() == 0 || target->GetHeight() == 0 ||
            !Initialize(context) || !PrepareResources(*context.Device, target))
        {
            return;
        }

        const uint32_t width = target->GetWidth();
        const uint32_t height = target->GetHeight();
        RHI::Viewport viewport;
        viewport.width = static_cast<float>(width);
        viewport.height = static_cast<float>(height);
        const RHI::ScissorRect scissor{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};

        const GPULetterboxParams params = CreateParams(camera->Cinematic.Framing, width, height);
        const auto constants = context.FrameResources->AllocateConstants(params);
        const auto descriptor = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout);
        if (!constants.IsValid() || !descriptor.IsValid())
        {
            NORVES_LOG_ERROR("LetterboxPass", "定数または記述子セットを借りられません");
            // 描けない場合も添付をロードして保存し、宣言した最終状態に戻す。
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, nullptr, nullptr);
            return;
        }
        descriptor.Set->BindConstantBuffer(0, constants.Buffer, constants.GetOffset32(), constants.GetSize32());
        descriptor.Set->Update();
        context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, m_Pipeline, descriptor.Set);
    }
}
