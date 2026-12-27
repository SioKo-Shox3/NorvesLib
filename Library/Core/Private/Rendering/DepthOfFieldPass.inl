// ラスタの被写界深度。グラフに宣言した SceneColor の新しい版へ、Wide の合成または全探索の結果を描く。
#include "Rendering/DepthOfFieldPass.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/IPipeline.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "Logging/LogMacros.h"

#include <cmath>
#include <exception>
#include <initializer_list>

namespace NorvesLib::Core::Rendering
{
    namespace DepthOfFieldPassDetail
    {
        struct alignas(16) GPUDepthOfFieldParams
        {
            // 深度からワールド位置を復元する逆ビュー射影行列
            float InverseViewProjection[16];
            // xyz: カメラ位置、w: ピント距離（m）
            float CameraPositionAndFocusDistance[4];
            // xyz: 視線方向、w: 入力画像の画素でのCoCの直径の係数（CocScale × FilmScale）
            float CameraForwardAndCocScale[4];
            // xy: 全解像度の寸法、z: CoCの半径の上限（入力画像の画素）、w: 最終画像の拡大の倍率（FilmScale）
            float ImageSizeAndLimits[4];
            // x: 絞り羽根の枚数（0 は円板）、y: 回転角（ラジアン）、z: Wide の標本数、w: 0
            float BokehParams[4];
            // xy: 半解像度の寸法、zw: 横と縦のタイル数
            float HalfSizeAndTiles[4];
        };
        static_assert(sizeof(GPUDepthOfFieldParams) == 144u);

        constexpr uint32_t ParamsBinding = 2u;

        RHI::DescriptorSetDesc CreatePassLayout(std::initializer_list<uint32_t> imageBindings)
        {
            RHI::DescriptorSetDesc desc;
            for (uint32_t binding : imageBindings)
            {
                desc.bindings.push_back({binding, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            }
            desc.bindings.push_back({ParamsBinding, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
            return desc;
        }

        uint32_t HalfExtent(uint32_t extent)
        {
            return extent / 2u + extent % 2u;
        }

        uint32_t TileExtent(uint32_t halfExtent)
        {
            return (halfExtent + DepthOfFieldWideTileSize - 1u) / DepthOfFieldWideTileSize;
        }

        void BindImage(RHI::IDescriptorSet& set, uint32_t binding,
                       const RHI::TexturePtr& texture, const RHI::SamplerPtr& sampler)
        {
            set.BindTexture(binding, texture);
            set.BindSampler(binding, sampler);
        }

        RHI::SamplerPtr CreateClampSampler(RHI::IDevice& device, RHI::FilterMode filter)
        {
            RHI::SamplerDesc desc;
            desc.filterMin = filter;
            desc.filterMag = filter;
            desc.filterMip = RHI::FilterMode::Point;
            desc.addressU = RHI::TextureAddressMode::Clamp;
            desc.addressV = RHI::TextureAddressMode::Clamp;
            desc.addressW = RHI::TextureAddressMode::Clamp;
            return device.CreateSampler(desc);
        }

        // 全画素を上書きし、色の各出力を次のパスで読める状態にする。
        RHI::RenderPassPtr CreateOverwriteRenderPass(RHI::IDevice& device,
                                                     const Container::VariableArray<RHI::Format>& formats)
        {
            RHI::RenderPassDesc desc;
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.isDepthStencil = false;
            colorAttachment.clear = false;
            colorAttachment.loadOp = RHI::AttachmentLoadOp::DontCare;
            colorAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            colorAttachment.initialState = RHI::ResourceState::RenderTarget;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            for (RHI::Format format : formats)
            {
                colorAttachment.format = format;
                desc.colorAttachments.push_back(colorAttachment);
            }
            desc.hasDepthStencil = false;
            return device.CreateRenderPass(desc);
        }

        RHI::PipelinePtr CreateFullscreenPipeline(RHI::IDevice& device,
                                                  const RHI::ShaderPtr& vertexShader,
                                                  const RHI::ShaderPtr& pixelShader,
                                                  const RHI::RenderPassPtr& renderPass,
                                                  const RHI::DescriptorSetDesc& layout,
                                                  uint32_t colorTargetCount = 1u)
        {
            RHI::GraphicsPipelineDesc desc;
            desc.vertexShader = vertexShader;
            desc.pixelShader = pixelShader;
            desc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            desc.rasterState.polygonMode = RHI::PolygonMode::Fill;
            desc.rasterState.cullMode = RHI::CullMode::None;
            desc.rasterState.frontFace = RHI::FrontFace::CounterClockwise;
            desc.rasterState.lineWidth = 1.0f;
            desc.depthStencilState.depthTestEnable = false;
            desc.depthStencilState.depthWriteEnable = false;
            RHI::BlendAttachmentDesc blendAttachment;
            blendAttachment.blendEnable = false;
            blendAttachment.colorWriteMask = RHI::ColorWriteMask::R | RHI::ColorWriteMask::G |
                                             RHI::ColorWriteMask::B | RHI::ColorWriteMask::A;
            desc.blendState.attachments.assign(colorTargetCount, blendAttachment);
            desc.renderPass = renderPass;
            desc.descriptorSetLayouts.push_back(layout);
            return device.CreateGraphicsPipeline(desc);
        }

        // 被写界深度を掛けられるカメラと表示か（ピント距離0のピンホールと検証表示では働かない）。
        const CameraProxy* FindDepthOfFieldCamera(const ViewRenderContext& context)
        {
            const CameraProxy* camera = context.GetActiveCamera();
            if (!camera || context.GetActiveDebugMode() != DebugViewMode::Normal ||
                !BuildDepthOfFieldLens(*camera, 1u).bEnabled)
            {
                return nullptr;
            }
            return camera;
        }
    } // namespace DepthOfFieldPassDetail

    DepthOfFieldPass::~DepthOfFieldPass()
    {
        Shutdown();
    }

    bool DepthOfFieldPass::Initialize(ViewRenderContext& context)
    {
        using namespace DepthOfFieldPassDetail;
        if (m_bInitialized)
        {
            return true;
        }
        const auto logInitializationFailure = [this](const char* message)
        {
#if NORVES_ENABLE_LOGGING
            if (!m_bLoggedInitializationFailure)
            {
                NORVES_LOG_ERROR("DepthOfFieldPass", "%s", message);
                m_bLoggedInitializationFailure = true;
            }
#endif
        };
        if (!context.Device || !context.ShaderMgr)
        {
            logInitializationFailure("デバイスまたはシェーダーマネージャーがありません");
            return false;
        }

        m_Device = context.Device;
        RHI::ShaderPtr vertexShader;
        const auto createPipeline = [&](const char* shaderName, const RHI::RenderPassPtr& renderPass,
                                        const RHI::DescriptorSetLayoutPtr& layout, uint32_t targetCount = 1u)
        {
            const auto shader = context.ShaderMgr->LoadShader(shaderName, RHI::ShaderStage::Pixel);
            return vertexShader && shader && renderPass && layout
                ? CreateFullscreenPipeline(*m_Device, vertexShader, shader, renderPass, layout->GetDesc(), targetCount)
                : RHI::PipelinePtr{};
        };
        try
        {
            vertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
            m_PointSampler = CreateClampSampler(*m_Device, RHI::FilterMode::Point);
            m_GatherDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u}));
            m_ResampleDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u}));
            m_OutputRenderPass = CreateOverwriteRenderPass(*m_Device, {DepthOfFieldOutputFormat});
            m_ReferencePipeline = createPipeline("DepthOfField.frag", m_OutputRenderPass, m_GatherDescriptorSetLayout);
            m_ResamplePipeline = createPipeline("DepthOfFieldResample.frag", m_OutputRenderPass, m_ResampleDescriptorSetLayout);
            m_bInitialized = m_PointSampler && m_ReferencePipeline && m_ResamplePipeline;
        }
        catch (const std::exception&)
        {
            m_bInitialized = false;
        }
        if (!m_bInitialized)
        {
            logInitializationFailure("全探索または入力を写すための描画資源を作れませんでした");
            Shutdown();
            return false;
        }

        try
        {
            m_LinearSampler = CreateClampSampler(*m_Device, RHI::FilterMode::Linear);
        }
        catch (const std::exception&)
        {
            m_LinearSampler.reset();
        }

        try
        {
            m_WideGatherDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u, 3u}));
            m_WideCompositeDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u, 3u, 4u}));
            const auto createStage = [&](WideStage& stage, const char* shaderName,
                                         const RHI::DescriptorSetLayoutPtr& layout,
                                         const Container::VariableArray<RHI::Format>& formats)
            {
                stage.RenderPass = CreateOverwriteRenderPass(*m_Device, formats);
                stage.Pipeline = createPipeline(shaderName, stage.RenderPass, layout, static_cast<uint32_t>(formats.size()));
            };
            createStage(m_CocStage, "DepthOfFieldCoc.frag", m_GatherDescriptorSetLayout,
                        {DepthOfFieldOutputFormat, RHI::Format::R16_FLOAT, DepthOfFieldOutputFormat});
            createStage(m_TileMaxStage, "DepthOfFieldTileMax.frag", m_ResampleDescriptorSetLayout,
                        {RHI::Format::R16G16_FLOAT});
            createStage(m_GatherWideStage, "DepthOfFieldGatherWide.frag", m_WideGatherDescriptorSetLayout,
                        {DepthOfFieldOutputFormat, DepthOfFieldOutputFormat});
            m_CompositePipeline = createPipeline("DepthOfFieldComposite.frag", m_OutputRenderPass,
                                                 m_WideCompositeDescriptorSetLayout);
            m_bWideAvailable = m_CocStage.Pipeline && m_TileMaxStage.Pipeline &&
                               m_GatherWideStage.Pipeline && m_CompositePipeline;
        }
        catch (const std::exception&)
        {
            m_bWideAvailable = false;
        }
        if (!m_bWideAvailable)
        {
            NORVES_LOG_WARNING("DepthOfFieldPass", "Wide のシェーダーまたはパイプラインを作れないため Reference を使います");
        }
        else if (!m_LinearSampler)
        {
            NORVES_LOG_WARNING("DepthOfFieldPass", "Wide の線形サンプラーを作れないため、Wide では入力の色をそのまま出力へ写します");
        }
        return true;
    }

    void DepthOfFieldPass::Shutdown()
    {
        m_bInitialized = false;
        m_bWideAvailable = false;
        m_bWideDeclared = false;
        m_SceneColorHandle = {};
        m_SceneDepthHandle = {};
        m_OutputHandle = {};
        m_WideHandles = {};
        m_UnownedDescriptorSets.clear();
        m_UnownedBuffers.clear();
        m_CompositePipeline.reset();
        m_GatherWideStage = {};
        m_TileMaxStage = {};
        m_CocStage = {};
        m_ResamplePipeline.reset();
        m_ReferencePipeline.reset();
        m_OutputRenderPass.reset();
        m_WideCompositeDescriptorSetLayout.reset();
        m_WideGatherDescriptorSetLayout.reset();
        m_ResampleDescriptorSetLayout.reset();
        m_GatherDescriptorSetLayout.reset();
        m_LinearSampler.reset();
        m_PointSampler.reset();
        m_Device = nullptr;
    }

    void DepthOfFieldPass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void DepthOfFieldPass::Execute(ViewRenderContext& /*context*/)
    {
    }

    void DepthOfFieldPass::Declare(RenderGraphBuilder& builder)
    {
        using namespace DepthOfFieldPassDetail;
        m_SceneColorHandle = {};
        m_SceneDepthHandle = {};
        m_OutputHandle = {};
        m_WideHandles = {};
        m_bWideDeclared = false;
        const ViewRenderContext* context = builder.GetContext();
        if (!m_bEnabled || !context || !FindDepthOfFieldCamera(*context))
        {
            return;
        }
        const uint32_t width = context->GetActiveRenderWidth();
        const uint32_t height = context->GetActiveRenderHeight();
        RGTextureHandle available;
        if (!width || !height || !builder.TryGetTexture(RenderGraphResourceNames::SceneDepth, available))
        {
            return;
        }
        const Identity colorName = builder.TryGetTexture(RenderGraphResourceNames::SSRSceneColor, available)
            ? RenderGraphResourceNames::SSRSceneColor : RenderGraphResourceNames::SceneColor;
        constexpr auto readState = RHI::ResourceState::ShaderResource;
        constexpr auto writeState = RHI::ResourceState::RenderTarget;
        if (!builder.TryGetTexture(colorName, available) ||
            !builder.TryReadTexture(RenderGraphResourceNames::SceneDepth, m_SceneDepthHandle, readState) ||
            !builder.TryReadTexture(colorName, m_SceneColorHandle, readState))
        {
            return;
        }
        auto desc = RGTextureDesc::RenderTarget(width, height, DepthOfFieldOutputFormat, "DepthOfField.Output");
        desc.Usage = desc.Usage | RHI::ResourceUsage::TransferSrc | RHI::ResourceUsage::TransferDst;
        m_OutputHandle = builder.WriteTexture(colorName, desc, writeState, readState);
        if (!m_OutputHandle.IsValid())
        {
            return;
        }
        builder.ExportTexture(colorName, m_OutputHandle);
        if (m_Quality == DepthOfFieldQuality::Wide && (!m_bInitialized || (m_bWideAvailable && m_LinearSampler)))
        {
            const uint32_t halfWidth = HalfExtent(width);
            const uint32_t halfHeight = HalfExtent(height);
            const auto createTarget = [&](uint32_t w, uint32_t h, RHI::Format format, const char* name)
            {
                return builder.CreateTextureHandle(RGTextureDesc::RenderTarget(w, h, format, name));
            };
            auto& wide = m_WideHandles;
            wide.HalfColor = createTarget(halfWidth, halfHeight, DepthOfFieldOutputFormat, "DepthOfField.HalfColor");
            wide.HalfCoc = createTarget(halfWidth, halfHeight, RHI::Format::R16_FLOAT, "DepthOfField.HalfCoc");
            wide.FullCoc = createTarget(halfWidth, halfHeight, DepthOfFieldOutputFormat, "DepthOfField.FullCoc");
            wide.TileMax = createTarget(TileExtent(halfWidth), TileExtent(halfHeight),
                                        RHI::Format::R16G16_FLOAT, "DepthOfField.TileMax");
            wide.NearLayer = createTarget(halfWidth, halfHeight, DepthOfFieldOutputFormat, "DepthOfField.NearLayer");
            wide.FarLayer = createTarget(halfWidth, halfHeight, DepthOfFieldOutputFormat, "DepthOfField.FarLayer");
            m_bWideDeclared = wide.HalfColor.IsValid() && wide.HalfCoc.IsValid() && wide.FullCoc.IsValid() &&
                              wide.TileMax.IsValid() && wide.NearLayer.IsValid() && wide.FarLayer.IsValid();
            if (m_bWideDeclared)
            {
                for (const auto handle : {wide.HalfColor, wide.HalfCoc, wide.FullCoc, wide.TileMax, wide.NearLayer, wide.FarLayer})
                {
                    builder.Write(handle.ToResourceHandle(), writeState, readState);
                }
            }
        }
        builder.PreserveInsertionOrder();
    }

    // この Execute が借りた画像と定数を束ねる。描画コマンドがフレームバッファを保持する。
    struct DepthOfFieldPass::FrameDraw
    {
        using Params = DepthOfFieldPassDetail::GPUDepthOfFieldParams;

        DepthOfFieldPass& Pass;
        ViewRenderContext& Context;
        RHI::TexturePtr Color;
        RHI::TexturePtr Depth;
        RHI::TexturePtr Output;
        WideImages<RHI::TexturePtr> Wide;
        RHI::BufferPtr ParamsBuffer;
        uint32_t ParamsOffset = 0u;

        bool BorrowConstants(const Params& params)
        {
            if (Context.FrameResources)
            {
                const auto allocation = Context.FrameResources->AllocateConstants(params);
                if (!allocation.IsValid())
                {
                    return false;
                }
                ParamsBuffer = allocation.Buffer;
                ParamsOffset = allocation.GetOffset32();
                return true;
            }
            ParamsBuffer = Pass.m_Device->CreateBuffer(RHI::BufferDesc(sizeof(params), RHI::ResourceUsage::ConstantBuffer,
                                                                       true, "DepthOfFieldParams.Unowned"));
            if (!ParamsBuffer)
            {
                return false;
            }
            ParamsBuffer->Update(&params, sizeof(params));
            Pass.m_UnownedBuffers.push_back(ParamsBuffer);
            return true;
        }

        struct ImageBinding
        {
            uint32_t Binding;
            const RHI::TexturePtr& Texture;
            const RHI::SamplerPtr& Sampler;
        };

        RHI::DescriptorSetPtr PrepareSet(const RHI::DescriptorSetLayoutPtr& layout,
                                         std::initializer_list<ImageBinding> images)
        {
            RHI::DescriptorSetPtr set;
            if (Context.FrameResources)
            {
                set = Context.FrameResources->AllocateDescriptorSet(layout).Set;
            }
            else
            {
                set = Pass.m_Device->CreateDescriptorSet(layout->GetDesc());
                if (set)
                {
                    Pass.m_UnownedDescriptorSets.push_back(set);
                }
            }
            if (set)
            {
                for (const auto& image : images)
                {
                    DepthOfFieldPassDetail::BindImage(*set, image.Binding, image.Texture, image.Sampler);
                }
                set->BindConstantBuffer(DepthOfFieldPassDetail::ParamsBinding, ParamsBuffer, ParamsOffset, sizeof(Params));
                set->Update();
            }
            return set;
        }

        RHI::FramebufferPtr MakeFramebuffer(const RHI::RenderPassPtr& renderPass,
                                            const Container::VariableArray<RHI::TexturePtr>& targets) const
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = renderPass;
            desc.colorTargets = targets;
            desc.width = targets.front()->GetWidth();
            desc.height = targets.front()->GetHeight();
            return Pass.m_Device->CreateFramebuffer(desc);
        }

        // 全探索と入力の写しは、ともに新しい SceneColor の全解像度へ直接描く。
        bool DrawToOutput(const Params& params, const RHI::PipelinePtr& pipeline,
                          const RHI::DescriptorSetLayoutPtr& layout, std::initializer_list<ImageBinding> images)
        {
            RHI::DescriptorSetPtr set;
            RHI::FramebufferPtr framebuffer;
            try
            {
                if (Output->GetFormat() != DepthOfFieldOutputFormat || !BorrowConstants(params))
                {
                    return false;
                }
                set = PrepareSet(layout, images);
                framebuffer = MakeFramebuffer(Pass.m_OutputRenderPass, {Output});
            }
            catch (const std::exception&)
            {
                return false;
            }
            if (!set || !framebuffer)
            {
                return false;
            }
            Context.EnqueueFullscreenPass(Pass.m_OutputRenderPass, framebuffer, Context.GetActiveLocalViewport(),
                                          Context.GetActiveLocalScissor(), pipeline, set);
            return true;
        }

        bool DrawWide(const Params& params)
        {
            const auto& point = Pass.m_PointSampler;
            const auto& linear = Pass.m_LinearSampler;
            RHI::DescriptorSetPtr cocSet, tileSet, gatherSet, compositeSet;
            RHI::FramebufferPtr cocFramebuffer, tileFramebuffer, gatherFramebuffer, outputFramebuffer;
            // 準備に失敗したフレームでは入力の写しへ移れるよう、4 段ともそろってから描画を記録する。
            try
            {
                if (!BorrowConstants(params))
                {
                    return false;
                }
                cocSet = PrepareSet(Pass.m_GatherDescriptorSetLayout, {{0u, Color, point}, {1u, Depth, point}});
                tileSet = PrepareSet(Pass.m_ResampleDescriptorSetLayout, {{0u, Wide.HalfCoc, point}});
                gatherSet = PrepareSet(Pass.m_WideGatherDescriptorSetLayout,
                                       {{0u, Wide.HalfColor, linear}, {1u, Wide.HalfCoc, point}, {3u, Wide.TileMax, point}});
                compositeSet = PrepareSet(Pass.m_WideCompositeDescriptorSetLayout,
                                          {{0u, Color, linear}, {1u, Wide.FullCoc, point},
                                           {3u, Wide.NearLayer, linear}, {4u, Wide.FarLayer, linear}});
                cocFramebuffer = MakeFramebuffer(Pass.m_CocStage.RenderPass, {Wide.HalfColor, Wide.HalfCoc, Wide.FullCoc});
                tileFramebuffer = MakeFramebuffer(Pass.m_TileMaxStage.RenderPass, {Wide.TileMax});
                gatherFramebuffer = MakeFramebuffer(Pass.m_GatherWideStage.RenderPass, {Wide.NearLayer, Wide.FarLayer});
                outputFramebuffer = MakeFramebuffer(Pass.m_OutputRenderPass, {Output});
            }
            catch (const std::exception&)
            {
                return false;
            }
            if (!cocSet || !tileSet || !gatherSet || !compositeSet ||
                !cocFramebuffer || !tileFramebuffer || !gatherFramebuffer || !outputFramebuffer)
            {
                return false;
            }
            const auto drawReduced = [&](const WideStage& stage, const RHI::FramebufferPtr& framebuffer,
                                         const RHI::DescriptorSetPtr& set)
            {
                RHI::Viewport viewport;
                viewport.width = static_cast<float>(framebuffer->GetWidth());
                viewport.height = static_cast<float>(framebuffer->GetHeight());
                RHI::ScissorRect scissor;
                scissor.right = static_cast<int32_t>(framebuffer->GetWidth());
                scissor.bottom = static_cast<int32_t>(framebuffer->GetHeight());
                Context.EnqueueFullscreenPass(stage.RenderPass, framebuffer, viewport, scissor, stage.Pipeline, set);
            };
            drawReduced(Pass.m_CocStage, cocFramebuffer, cocSet);
            drawReduced(Pass.m_TileMaxStage, tileFramebuffer, tileSet);
            drawReduced(Pass.m_GatherWideStage, gatherFramebuffer, gatherSet);
            Context.EnqueueFullscreenPass(Pass.m_OutputRenderPass, outputFramebuffer, Context.GetActiveLocalViewport(),
                                          Context.GetActiveLocalScissor(), Pass.m_CompositePipeline, compositeSet);
            return true;
        }

        enum class DrawOutcome : uint8_t
        {
            Drawn,
            NotDrawn,
            WideFailed
        };

        DrawOutcome DrawDepthOfField()
        {
            using namespace DepthOfFieldPassDetail;
            const uint32_t width = Color->GetWidth();
            const uint32_t height = Color->GetHeight();
            const auto hasSize = [](const RHI::TexturePtr& image, uint32_t w, uint32_t h)
            {
                return image && image->GetWidth() == w && image->GetHeight() == h;
            };
            const CameraProxy* camera = FindDepthOfFieldCamera(Context);
            if (!camera || !width || !height || !hasSize(Depth, width, height) ||
                !hasSize(Output, width, height) || Output->GetFormat() != DepthOfFieldOutputFormat)
            {
                return DrawOutcome::NotDrawn;
            }
            const DepthOfFieldLens lens = BuildDepthOfFieldLens(*camera, height);
            float forward[3] = {camera->ForwardX, camera->ForwardY, camera->ForwardZ};
            if (!lens.bEnabled || !PathTracingCameraDetail::Normalize(forward))
            {
                return DrawOutcome::NotDrawn;
            }

            Params params{};
            const CameraViewConstants cameraConstants = CameraViewConstants::BuildForDevice(
                *camera, Context.GetActiveAspectRatio(), Context.Device);
            cameraConstants.CopyShaderInverseViewProjection(params.InverseViewProjection);
            cameraConstants.CopyCameraPosition(params.CameraPositionAndFocusDistance, 3u);
            params.CameraPositionAndFocusDistance[3] = lens.FocusDistance;
            params.CameraForwardAndCocScale[0] = forward[0];
            params.CameraForwardAndCocScale[1] = forward[1];
            params.CameraForwardAndCocScale[2] = forward[2];
            params.CameraForwardAndCocScale[3] = lens.CocScale * lens.FilmScale;
            params.ImageSizeAndLimits[0] = static_cast<float>(width);
            params.ImageSizeAndLimits[1] = static_cast<float>(height);
            params.ImageSizeAndLimits[3] = lens.FilmScale;
            params.BokehParams[2] = static_cast<float>(Pass.m_WideSampleCount);
            const uint32_t halfWidth = HalfExtent(width);
            const uint32_t halfHeight = HalfExtent(height);
            const uint32_t tileWidth = TileExtent(halfWidth);
            const uint32_t tileHeight = TileExtent(halfHeight);
            params.HalfSizeAndTiles[0] = static_cast<float>(halfWidth);
            params.HalfSizeAndTiles[1] = static_cast<float>(halfHeight);
            params.HalfSizeAndTiles[2] = static_cast<float>(tileWidth);
            params.HalfSizeAndTiles[3] = static_cast<float>(tileHeight);

            if (Pass.m_Quality == DepthOfFieldQuality::Wide && Pass.m_bWideAvailable)
            {
                if (!Pass.m_LinearSampler)
                {
                    return DrawOutcome::WideFailed;
                }
                if (!hasSize(Wide.HalfColor, halfWidth, halfHeight) || !hasSize(Wide.HalfCoc, halfWidth, halfHeight) ||
                    !hasSize(Wide.FullCoc, halfWidth, halfHeight) || !hasSize(Wide.TileMax, tileWidth, tileHeight) ||
                    !hasSize(Wide.NearLayer, halfWidth, halfHeight) || !hasSize(Wide.FarLayer, halfWidth, halfHeight))
                {
                    return DrawOutcome::WideFailed;
                }
                params.ImageSizeAndLimits[2] = ComputeDepthOfFieldMaxCocRadiusPixels(*camera, height);
                params.BokehParams[0] = static_cast<float>(ResolveDepthOfFieldBladeCount(*camera));
                const float rotation = camera->Cinematic.Bokeh.BladeRotationRad;
                params.BokehParams[1] = std::isfinite(rotation) ? rotation : 0.0f;
                return DrawWide(params) ? DrawOutcome::Drawn : DrawOutcome::WideFailed;
            }

            // 品質が Reference か Wide のパイプラインを作れない場合だけ、半径 16 画素の円板で全探索する。
            params.ImageSizeAndLimits[2] = DepthOfFieldMaxCocRadiusPixels;
            params.BokehParams[0] = 0.0f;
            params.BokehParams[1] = 0.0f;
            const bool drawn = DrawToOutput(params, Pass.m_ReferencePipeline, Pass.m_GatherDescriptorSetLayout,
                                            {{0u, Color, Pass.m_PointSampler}, {1u, Depth, Pass.m_PointSampler}});
            return drawn ? DrawOutcome::Drawn : DrawOutcome::NotDrawn;
        }

        bool CopyInputTexture() const
        {
            if (!Context.CommandList || !Color || !Output ||
                Color->GetFormat() != Output->GetFormat() ||
                Color->GetWidth() != Output->GetWidth() || Color->GetHeight() != Output->GetHeight() ||
                (Color->GetUsage() & RHI::ResourceUsage::TransferSrc) == RHI::ResourceUsage::None ||
                (Output->GetUsage() & RHI::ResourceUsage::TransferDst) == RHI::ResourceUsage::None)
            {
                return false;
            }

            // 写しと前後のバリアを同じコマンドリストに直接記録し、順序を保つ。
            using RHI::ResourceState;
            auto& commandList = *Context.CommandList;
            commandList.TextureBarrier(Color, ResourceState::ShaderResource, ResourceState::CopySource);
            commandList.TextureBarrier(Output, ResourceState::RenderTarget, ResourceState::CopyDest);
            commandList.CopyTexture(Color, Output, Color->GetWidth(), Color->GetHeight());
            commandList.TextureBarrier(Color, ResourceState::CopySource, ResourceState::ShaderResource);
            commandList.TextureBarrier(Output, ResourceState::CopyDest, ResourceState::ShaderResource);
            return true;
        }

        bool CopyInput()
        {
            Params params{};
            params.ImageSizeAndLimits[0] = static_cast<float>(Color->GetWidth());
            params.ImageSizeAndLimits[1] = static_cast<float>(Color->GetHeight());
            return DrawToOutput(params, Pass.m_ResamplePipeline, Pass.m_ResampleDescriptorSetLayout,
                                {{0u, Color, Pass.m_PointSampler}});
        }
    };

    void DepthOfFieldPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_OutputHandle.IsValid())
        {
            return;
        }
        FrameDraw draw{*this, context, resources.GetTexture(m_SceneColorHandle),
                       resources.GetTexture(m_SceneDepthHandle), resources.GetTexture(m_OutputHandle)};
        if (!draw.Output)
        {
            return;
        }
        if (m_bWideDeclared)
        {
            const auto& handles = m_WideHandles;
            draw.Wide = {resources.GetTexture(handles.HalfColor), resources.GetTexture(handles.HalfCoc),
                         resources.GetTexture(handles.FullCoc), resources.GetTexture(handles.TileMax),
                         resources.GetTexture(handles.NearLayer), resources.GetTexture(handles.FarLayer)};
        }
        const bool canDraw = (m_bInitialized || Initialize(context)) && draw.Color;
        using DrawOutcome = FrameDraw::DrawOutcome;
        const auto outcome = canDraw ? draw.DrawDepthOfField() : DrawOutcome::NotDrawn;
        if (outcome == DrawOutcome::Drawn)
        {
            return;
        }
        // 描けないときは品質によらず定数の要らない転送を先に試し、転送できず描画資源があるときだけ Resample で写す。
        if (draw.CopyInputTexture())
        {
#if NORVES_ENABLE_LOGGING
            if (outcome == DrawOutcome::WideFailed)
            {
                if (!m_bLoggedWideFrameFailure)
                {
                    NORVES_LOG_WARNING("DepthOfFieldPass", "Wide の準備に失敗したため、このフレームは入力の色をそのまま出力へ写しました");
                    m_bLoggedWideFrameFailure = true;
                }
            }
            else if (!m_bLoggedTextureCopy)
            {
                NORVES_LOG_WARNING("DepthOfFieldPass", "被写界深度を描けないため入力の色をそのまま出力へ写しました");
                m_bLoggedTextureCopy = true;
            }
#endif
            return;
        }
        if (canDraw && draw.CopyInput())
        {
            return;
        }
#if NORVES_ENABLE_LOGGING
        if (!m_bLoggedOutputFailure)
        {
            NORVES_LOG_ERROR("DepthOfFieldPass", canDraw ? "被写界深度を描けず、入力の色も出力へ写せませんでした"
                                                       : "入力の色または描画資源がないため出力を描けませんでした");
            m_bLoggedOutputFailure = true;
        }
#endif
        context.EnqueueTextureBarrier(draw.Output, RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
    }
} // namespace NorvesLib::Core::Rendering
