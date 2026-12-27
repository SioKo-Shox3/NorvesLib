// 地面に沿う匂いの帯をトーンマップ後の色へ合成する。
#include "Rendering/ScentTrailPass.h"

#include "Logging/LogMacros.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderExtension/RenderExtension.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/ScentTrailRenderData.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/IDevice.h"
#include <cmath>
#include <cstddef>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr RHI::Format OutputFormat = RHI::Format::R16G16B16A16_FLOAT;

        // scent_trail.frag の std140。各端点はカメラ相対の xyz と累積弧長を合わせた vec4。
        struct alignas(16) ScentTrailParams
        {
            float CameraRelativeInverseViewProjection[16];
            uint32_t SegmentCount;
            float StrengthAlpha;
            float BandWidth;
            float ContrastDelta;
            float Tint[3];
            float FlowSpeed;
            float PaintHeightMin;
            float PaintHeightMax;
            float GameTime;
            float Padding;
            ScentTrailSegment Segments[kScentTrailMaxSegments];
        };
        static_assert(offsetof(ScentTrailParams, SegmentCount) == 64);
        static_assert(offsetof(ScentTrailParams, Tint) == 80);
        static_assert(offsetof(ScentTrailParams, FlowSpeed) == 92);
        static_assert(offsetof(ScentTrailParams, PaintHeightMin) == 96);
        static_assert(offsetof(ScentTrailParams, GameTime) == 104);
        static_assert(offsetof(ScentTrailParams, Segments) == 112);
        static_assert(offsetof(ScentTrailSegment, P1) == 16);
        static_assert(sizeof(ScentTrailParams) == 2160);

        bool IsFiniteTriple(const float (&position)[3])
        {
            return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
        }

        bool CanDrawTrail(const ScentTrailRenderData& trail)
        {
            if (trail.SegmentCount == 0 || trail.SegmentCount > kScentTrailMaxSegments ||
                !std::isfinite(trail.Strength) || trail.Strength <= 0.0f ||
                !std::isfinite(trail.Alpha) || trail.Alpha <= 0.0f ||
                !std::isfinite(trail.Strength * trail.Alpha) ||
                !std::isfinite(trail.BandWidth) || trail.BandWidth <= 0.0f ||
                !std::isfinite(trail.ContrastDelta) || trail.ContrastDelta <= 0.0f ||
                !IsFiniteTriple(trail.Tint) || !std::isfinite(trail.FlowSpeed) ||
                !std::isfinite(trail.PaintHeightMin) || !std::isfinite(trail.PaintHeightMax) ||
                trail.PaintHeightMin > trail.PaintHeightMax)
            {
                return false;
            }
            for (uint32_t i = 0; i < trail.SegmentCount; ++i)
            {
                const ScentTrailSegment& segment = trail.Segments[i];
                if (!IsFiniteTriple(segment.P0) || !IsFiniteTriple(segment.P1) ||
                    !std::isfinite(segment.S0) || !std::isfinite(segment.S1))
                {
                    return false;
                }
            }
            return true;
        }
    }

#if NORVES_BUILD_DEVELOPMENT
    ScentTrailPass::ScentTrailPass(Container::TSharedPtr<ScentTrailDrawFeedback> feedback)
        : m_Feedback(std::move(feedback))
    {
    }
#else
    ScentTrailPass::ScentTrailPass() = default;
#endif

    ScentTrailPass::~ScentTrailPass()
    {
        Shutdown();
    }

    const char* ScentTrailPass::GetName() const
    {
        return "ScentTrailPass";
    }

    bool ScentTrailPass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr)
        {
            NORVES_LOG_ERROR("ScentTrailPass", "デバイスかシェーダーマネージャーがありません");
            return false;
        }

        m_bInitialized = true;
        return true;
    }

    bool ScentTrailPass::CreateResources(const ViewRenderContext& context)
    {
        RHI::GraphicsPipelineDesc pipeline;
        pipeline.vertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        pipeline.pixelShader = context.ShaderMgr->LoadShader("scent_trail.frag", RHI::ShaderStage::Pixel);
        if (!pipeline.vertexShader || !pipeline.pixelShader)
        {
            NORVES_LOG_ERROR("ScentTrailPass", "匂いの帯のシェーダーを読み込めませんでした");
            return false;
        }

        RHI::DescriptorSetDesc layout;
        layout.bindings.push_back({0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
        layout.bindings.push_back({1, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
        layout.bindings.push_back({2, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
        auto descriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(layout);
        RHI::SamplerDesc sampler;
        sampler.addressU = sampler.addressV = sampler.addressW = RHI::TextureAddressMode::Clamp;
        auto pointSampler = context.Device->CreateSampler(sampler);

        RHI::AttachmentDesc color;
        color.format = OutputFormat;
        color.clear = false;
        color.loadOp = RHI::AttachmentLoadOp::DontCare;
        color.storeOp = RHI::AttachmentStoreOp::Store;
        color.initialState = RHI::ResourceState::RenderTarget;
        color.finalState = RHI::ResourceState::ShaderResource;
        RHI::RenderPassDesc renderPass;
        renderPass.colorAttachments.push_back(color);
        auto trailRenderPass = context.Device->CreateRenderPass(renderPass);
        if (!trailRenderPass || !descriptorSetLayout || !pointSampler)
        {
            NORVES_LOG_ERROR("ScentTrailPass", "レンダーパス、記述子の配置、サンプラーを用意できませんでした");
            return false;
        }

        pipeline.renderPass = trailRenderPass;
        pipeline.descriptorSetLayouts.push_back(layout);
        pipeline.rasterState.cullMode = RHI::CullMode::None;
        pipeline.depthStencilState.depthTestEnable = false;
        pipeline.depthStencilState.depthWriteEnable = false;
        pipeline.blendState.attachments.push_back(RHI::BlendAttachmentDesc{});
        m_Pipeline = context.Device->CreateGraphicsPipeline(pipeline);
        if (!m_Pipeline)
        {
            NORVES_LOG_ERROR("ScentTrailPass", "匂いの帯の描画パイプラインを作れませんでした");
            return false;
        }
        m_RenderPass = std::move(trailRenderPass);
        m_DescriptorSetLayout = std::move(descriptorSetLayout);
        m_PointSampler = std::move(pointSampler);
        return true;
    }

    void ScentTrailPass::Shutdown()
    {
        m_Pipeline.reset();
        m_RenderPass.reset();
        m_DescriptorSetLayout.reset();
        m_PointSampler.reset();
        m_InputColor = {};
        m_Depth = {};
        m_OutputColor = {};
        m_bResourceCreationFailed = false;
        m_bInitialized = false;
    }

    // 色の版と深度がそろう RenderGraph の経路だけで描く。
    void ScentTrailPass::Setup(ViewRenderContext&)
    {
    }

    void ScentTrailPass::Execute(ViewRenderContext&)
    {
    }

    void ScentTrailPass::Declare(RenderGraphBuilder& builder)
    {
        m_InputColor = {};
        m_Depth = {};
        m_OutputColor = {};
        const ViewRenderContext* context = builder.GetContext();
        if (!context || !m_bInitialized || m_bResourceCreationFailed)
        {
            return;
        }
        const auto trails = context->FindExtensionArray(kScentTrailRenderDataKey);
        if (trails.size() != 1 || !CanDrawTrail(trails[0]) ||
            !context->FrameResources || !context->GetActiveCamera() ||
            !std::isfinite(context->ExtensionFrame.GameTotalTime))
        {
            return;
        }
        const uint32_t width = context->GetActiveRenderWidth();
        const uint32_t height = context->GetActiveRenderHeight();
        RGTextureHandle depth;
        if (!width || !height || !builder.TryGetTexture(RenderGraphResourceNames::SceneDepth, depth))
        {
            return;
        }
        if (!m_Pipeline)
        {
            // 初回は色の有無も宣言前に調べ、資源がそろってから読み取りを登録する。
            RGTextureHandle color;
            if (!builder.TryGetTexture(RenderGraphResourceNames::ToneMappedColor, color))
            {
                return;
            }
            if (!CreateResources(*context))
            {
                m_bResourceCreationFailed = true;
                return;
            }
        }
        if (!builder.TryReadTexture(RenderGraphResourceNames::ToneMappedColor, m_InputColor))
        {
            return;
        }
        m_Depth = builder.ReadTexture(RenderGraphResourceNames::SceneDepth);

        RGTextureDesc output = RGTextureDesc::RenderTarget(width, height, OutputFormat, "ScentTrailOutput");
        output.Usage = output.Usage | RHI::ResourceUsage::TransferSrc;
        m_OutputColor = builder.WriteTexture(RenderGraphResourceNames::ToneMappedColor, output,
                                             RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
        builder.ExportTexture(RenderGraphResourceNames::ToneMappedColor, m_OutputColor);
        builder.PreserveInsertionOrder();
    }

    void ScentTrailPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_OutputColor.IsValid())
        {
            return;
        }
        const auto trails = context.FindExtensionArray(kScentTrailRenderDataKey);
        const CameraProxy* camera = context.GetActiveCamera();
        if (trails.size() != 1 || !camera || !context.FrameResources ||
            (!context.PendingFrameCommands && !(context.Renderer && context.CommandList)))
        {
            return;
        }
        const RHI::TexturePtr input = resources.GetTexture(m_InputColor);
        const RHI::TexturePtr depth = resources.GetTexture(m_Depth);
        const RHI::TexturePtr output = resources.GetTexture(m_OutputColor);
        if (!input || !depth || !output)
        {
            return;
        }
        RHI::FramebufferDesc target;
        target.renderPass = m_RenderPass;
        target.colorTargets.push_back(output);
        target.width = output->GetWidth();
        target.height = output->GetHeight();
        const auto framebuffer = context.Device->CreateFramebuffer(target);
        if (!framebuffer)
        {
            return;
        }

        const auto cameraConstants = CameraViewConstants::BuildForDevice(*camera, context.GetActiveAspectRatio(),
                                                                        context.Device);
        ScentTrailParams params{};
        cameraConstants.CopyShaderCameraRelativeInverseViewProjection(params.CameraRelativeInverseViewProjection);
        float cameraPosition[3];
        cameraConstants.CopyCameraPosition(cameraPosition, 3);
        const auto& trail = trails[0];
        params.SegmentCount = trail.SegmentCount;
        params.StrengthAlpha = trail.Strength * trail.Alpha;
        params.BandWidth = trail.BandWidth;
        params.ContrastDelta = trail.ContrastDelta;
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            params.Tint[axis] = trail.Tint[axis];
        }
        params.PaintHeightMin = trail.PaintHeightMin;
        params.PaintHeightMax = trail.PaintHeightMax;
        params.FlowSpeed = trail.FlowSpeed;
        // 1 m の破線 256 区間で模様が一周する。時刻を折り返す瞬間も同じ模様を描く。
        if (trail.FlowSpeed != 0.0f)
        {
            const double period = 256.0 / std::abs(static_cast<double>(trail.FlowSpeed));
            params.GameTime = static_cast<float>(std::fmod(context.ExtensionFrame.GameTotalTime, period));
        }
        for (uint32_t i = 0; i < trail.SegmentCount; ++i)
        {
            const auto& source = trail.Segments[i];
            auto& segment = params.Segments[i];
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                segment.P0[axis] = source.P0[axis] - cameraPosition[axis];
                segment.P1[axis] = source.P1[axis] - cameraPosition[axis];
            }
            segment.S0 = source.S0;
            segment.S1 = source.S1;
        }

        const auto constants = context.FrameResources->AllocateConstants(params);
        const auto set = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout).Set;
        if (!constants.IsValid() || !set)
        {
            return;
        }
        set->BindTexture(0, input);
        set->BindSampler(0, m_PointSampler);
        set->BindTexture(1, depth);
        set->BindSampler(1, m_PointSampler);
        set->BindConstantBuffer(2, constants.Buffer, constants.GetOffset32(), sizeof(params));
        set->Update();
        context.EnqueueFullscreenPass(m_RenderPass, framebuffer, context.GetActiveLocalViewport(),
                                      context.GetActiveLocalScissor(), m_Pipeline, set);
#if NORVES_BUILD_DEVELOPMENT
        if (m_Feedback)
        {
            m_Feedback->RecordedDraws.FetchAdd(1);
        }
#endif
    }

    Container::TUniquePtr<IViewPass> CreateScentTrailPass(void* context)
    {
#if NORVES_BUILD_DEVELOPMENT
        const auto* feedback = static_cast<const Container::TSharedPtr<ScentTrailDrawFeedback>*>(context);
        return Container::MakeUnique<ScentTrailPass>(feedback ? *feedback : nullptr);
#else
        (void)context;
        return Container::MakeUnique<ScentTrailPass>();
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry,
                                     const Container::TSharedPtr<ScentTrailDrawFeedback>* feedback)
#else
    bool RegisterScentTrailExtension(RenderExtensionRegistry& registry)
#endif
    {
        RenderExtensionDesc desc;
        desc.Name = kScentTrailExtensionName;
        desc.Stage = RenderExtensionStage::PostTonemap;
        desc.Order = 0;
#if NORVES_BUILD_DEVELOPMENT
        return registry.Register(desc, {CreateScentTrailPass, const_cast<Container::TSharedPtr<ScentTrailDrawFeedback>*>(feedback)});
#else
        return registry.Register(desc, {CreateScentTrailPass, nullptr});
#endif
    }
} // 名前空間 NorvesLib::Core::Rendering
