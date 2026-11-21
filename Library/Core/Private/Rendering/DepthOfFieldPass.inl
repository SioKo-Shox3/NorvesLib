// ラスタの被写界深度。Wide は半解像度でぼけを集め、Reference は全解像度で全探索する。
#include "Rendering/DepthOfFieldPass.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/IBuffer.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IPipeline.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "Logging/LogMacros.h"

#include <cmath>
#include <exception>
#include <initializer_list>
#include <utility>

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
        if (!context.Device || !context.ShaderMgr)
        {
            NORVES_LOG_ERROR("DepthOfFieldPass", "Device or ShaderManager is null");
            return false;
        }
        m_Device = context.Device;
        m_VertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_GatherShader = context.ShaderMgr->LoadShader("DepthOfField.frag", RHI::ShaderStage::Pixel);
        m_ResampleShader =
            context.ShaderMgr->LoadShader("DepthOfFieldResample.frag", RHI::ShaderStage::Pixel);
        m_PointSampler = CreateClampSampler(*m_Device, RHI::FilterMode::Point);
        m_LinearSampler = CreateClampSampler(*m_Device, RHI::FilterMode::Linear);
        // 記述子セットのレイアウト（同じ形のパスと共有する 1 つずつをデバイスから引く。セットと定数は Apply ごとに借りる）
        m_GatherDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u}));
        m_ResampleDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u}));
        if (!m_VertexShader || !m_GatherShader || !m_ResampleShader || !m_PointSampler || !m_LinearSampler ||
            !m_GatherDescriptorSetLayout || !m_ResampleDescriptorSetLayout)
        {
            NORVES_LOG_ERROR("DepthOfFieldPass", "シェーダ・サンプラ・記述子セットのレイアウトのどれかを作れませんでした");
            Shutdown();
            return false;
        }
        try
        {
            m_WideCocShader = context.ShaderMgr->LoadShader("DepthOfFieldCoc.frag", RHI::ShaderStage::Pixel);
            m_WideTileMaxShader = context.ShaderMgr->LoadShader("DepthOfFieldTileMax.frag", RHI::ShaderStage::Pixel);
            m_WideGatherShader = context.ShaderMgr->LoadShader("DepthOfFieldGatherWide.frag", RHI::ShaderStage::Pixel);
            m_WideCompositeShader = context.ShaderMgr->LoadShader("DepthOfFieldComposite.frag", RHI::ShaderStage::Pixel);
            m_WideTileMaxDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u}));
            m_WideGatherDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u, 3u}));
            m_WideCompositeDescriptorSetLayout = m_Device->GetOrCreateDescriptorSetLayout(CreatePassLayout({0u, 1u, 3u, 4u}));
            m_bWideAvailable = m_WideCocShader && m_WideTileMaxShader && m_WideGatherShader && m_WideCompositeShader &&
                               m_WideTileMaxDescriptorSetLayout && m_WideGatherDescriptorSetLayout &&
                               m_WideCompositeDescriptorSetLayout;
        }
        catch (const std::exception&)
        {
            m_bWideAvailable = false;
        }
        if (!m_bWideAvailable)
        {
            NORVES_LOG_WARNING("DepthOfFieldPass", "Wide のシェーダーまたは記述子レイアウトを作れないため Reference を使います");
        }
        m_bInitialized = true;
        return true;
    }

    void DepthOfFieldPass::Shutdown()
    {
        m_bWideAvailable = false;
        m_WideResources = {};
        m_WideCompositeDescriptorSetLayout.reset();
        m_WideGatherDescriptorSetLayout.reset();
        m_WideTileMaxDescriptorSetLayout.reset();
        m_WideCompositeShader.reset();
        m_WideGatherShader.reset();
        m_WideTileMaxShader.reset();
        m_WideCocShader.reset();
        m_ResamplePipeline.reset();
        m_ResampleFramebuffer.reset();
        m_ResampleRenderPass.reset();
        m_GatherPipeline.reset();
        m_GatherFramebuffer.reset();
        m_GatherRenderPass.reset();
        m_GatherTexture.reset();
        m_UnownedDescriptorSets.clear();
        m_UnownedBuffers.clear();
        m_ResampleDescriptorSetLayout.reset();
        m_GatherDescriptorSetLayout.reset();
        m_LinearSampler.reset();
        m_PointSampler.reset();
        m_ResampleShader.reset();
        m_GatherShader.reset();
        m_VertexShader.reset();
        m_Device = nullptr;
        m_SceneColorHandle = {};
        m_SceneDepthHandle = {};
        m_CurrentWidth = 0u;
        m_CurrentHeight = 0u;
        m_CurrentFormat = RHI::Format::UNKNOWN;
        m_FramebufferSceneColorTexture = nullptr;
        m_bInitialized = false;
    }

    void DepthOfFieldPass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void DepthOfFieldPass::Execute(ViewRenderContext& /*context*/)
    {
    }

    void DepthOfFieldPass::Declare(RenderGraphBuilder& builder)
    {
        m_SceneColorHandle = {};
        m_SceneDepthHandle = {};
        const ViewRenderContext* context = builder.GetContext();
        if (!m_bEnabled || !context || !DepthOfFieldPassDetail::FindDepthOfFieldCamera(*context))
        {
            return;
        }
        RGTextureHandle sceneDepthHandle;
        if (!builder.TryReadTexture(RenderGraphResourceNames::SceneDepth, sceneDepthHandle,
                                    RHI::ResourceState::ShaderResource))
        {
            return;
        }
        // SSRがあれば、その出力（照明・SSR・フォグ・半透明の後の色）へ掛ける
        RGTextureHandle sceneColorHandle;
        const bool bHasSceneColor =
            builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::SSRSceneColor,
                                                sceneColorHandle,
                                                RHI::AttachmentLoadOp::Load,
                                                RHI::AttachmentStoreOp::Store,
                                                RHI::ResourceState::RenderTarget,
                                                RHI::ResourceState::ShaderResource) ||
            builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::SceneColor,
                                                sceneColorHandle,
                                                RHI::AttachmentLoadOp::Load,
                                                RHI::AttachmentStoreOp::Store,
                                                RHI::ResourceState::RenderTarget,
                                                RHI::ResourceState::ShaderResource);
        if (!bHasSceneColor)
        {
            return;
        }
        m_SceneDepthHandle = sceneDepthHandle.ToResourceHandle();
        m_SceneColorHandle = sceneColorHandle.ToResourceHandle();
        builder.PreserveInsertionOrder();
    }

    void DepthOfFieldPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_SceneColorHandle.IsValid() || !m_SceneDepthHandle.IsValid())
        {
            return;
        }
        const RHI::TexturePtr sceneColor = resources.GetTexture(m_SceneColorHandle);
        const RHI::TexturePtr sceneDepth = resources.GetTexture(m_SceneDepthHandle);
        if (!sceneColor)
        {
            return;
        }
        if (!m_bInitialized && !Initialize(context))
        {
            context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::RenderTarget,
                                          RHI::ResourceState::ShaderResource);
            return;
        }
        Apply(context, sceneColor, sceneDepth);
    }

    bool DepthOfFieldPass::Apply(ViewRenderContext& context,
                                 const RHI::TexturePtr& sceneColor,
                                 const RHI::TexturePtr& sceneDepth)
    {
        using namespace DepthOfFieldPassDetail;
        if (!sceneColor)
        {
            return false;
        }
        const CameraProxy* camera = FindDepthOfFieldCamera(context);
        const DepthOfFieldLens lens =
            camera ? BuildDepthOfFieldLens(*camera, sceneColor->GetHeight()) : DepthOfFieldLens{};
        if (!m_bInitialized || !lens.bEnabled || !sceneDepth ||
            sceneDepth->GetWidth() != sceneColor->GetWidth() ||
            sceneDepth->GetHeight() != sceneColor->GetHeight() || !PrepareResources(sceneColor))
        {
            context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::RenderTarget,
                                          RHI::ResourceState::ShaderResource);
            return false;
        }

        GPUDepthOfFieldParams params{};
        const CameraViewConstants cameraConstants = CameraViewConstants::BuildForDevice(
            *camera, context.GetActiveAspectRatio(), context.Device);
        cameraConstants.CopyShaderInverseViewProjection(params.InverseViewProjection);
        cameraConstants.CopyCameraPosition(params.CameraPositionAndFocusDistance, 3u);
        params.CameraPositionAndFocusDistance[3] = lens.FocusDistance;
        float forward[3] = {camera->ForwardX, camera->ForwardY, camera->ForwardZ};
        if (!PathTracingCameraDetail::Normalize(forward))
        {
            context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::RenderTarget,
                                          RHI::ResourceState::ShaderResource);
            return false;
        }
        params.CameraForwardAndCocScale[0] = forward[0];
        params.CameraForwardAndCocScale[1] = forward[1];
        params.CameraForwardAndCocScale[2] = forward[2];
        // 入力画像はピントの倍率で拡大する前の画角なので、出力画素のCoCをFilmScale倍して使う。
        params.CameraForwardAndCocScale[3] = lens.CocScale * lens.FilmScale;
        const uint32_t width = sceneColor->GetWidth();
        const uint32_t height = sceneColor->GetHeight();
        params.ImageSizeAndLimits[0] = static_cast<float>(width);
        params.ImageSizeAndLimits[1] = static_cast<float>(height);
        params.ImageSizeAndLimits[2] = ComputeDepthOfFieldMaxCocRadiusPixels(*camera, height);
        params.ImageSizeAndLimits[3] = lens.FilmScale;

        const float bladeRotation = camera->Cinematic.Bokeh.BladeRotationRad;
        params.BokehParams[0] = static_cast<float>(ResolveDepthOfFieldBladeCount(*camera));
        params.BokehParams[1] = std::isfinite(bladeRotation) ? bladeRotation : 0.0f;
        params.BokehParams[2] = static_cast<float>(m_WideSampleCount);
        params.BokehParams[3] = 0.0f;

        const uint32_t halfWidth = HalfExtent(width);
        const uint32_t halfHeight = HalfExtent(height);
        params.HalfSizeAndTiles[0] = static_cast<float>(halfWidth);
        params.HalfSizeAndTiles[1] = static_cast<float>(halfHeight);
        params.HalfSizeAndTiles[2] = static_cast<float>(TileExtent(halfWidth));
        params.HalfSizeAndTiles[3] = static_cast<float>(TileExtent(halfHeight));

        // 全パスで同じ定数の範囲を読む。持ち主がいない場合は専用バッファをパスの寿命まで保持する。
        RHI::BufferPtr paramsBuffer;
        uint32_t paramsOffset = 0u;
        if (FrameResourceLane* frameResources = context.FrameResources)
        {
            const FrameUploadAllocation paramsAllocation = frameResources->AllocateConstants(params);
            if (paramsAllocation.IsValid())
            {
                paramsBuffer = paramsAllocation.Buffer;
                paramsOffset = paramsAllocation.GetOffset32();
            }
        }
        else if (m_Device)
        {
            paramsBuffer = m_Device->CreateBuffer(RHI::BufferDesc(sizeof(GPUDepthOfFieldParams),
                                                                  RHI::ResourceUsage::ConstantBuffer,
                                                                  true,
                                                                  "DepthOfFieldParams.Unowned"));
            if (paramsBuffer)
            {
                paramsBuffer->Update(&params, sizeof(params));
                m_UnownedBuffers.push_back(paramsBuffer);
            }
        }
        const auto borrowDescriptorSet = [&](const RHI::DescriptorSetLayoutPtr& layout) -> RHI::DescriptorSetPtr
        {
            if (context.FrameResources)
            {
                return context.FrameResources->AllocateDescriptorSet(layout).Set;
            }
            auto set = m_Device->CreateDescriptorSet(layout->GetDesc());
            if (set)
            {
                m_UnownedDescriptorSets.push_back(set);
            }
            return set;
        };
        // 先頭のセットは Wide では Coc、Reference では Gather に使える。書き戻しのセットも共通。
        const auto firstSet = borrowDescriptorSet(m_GatherDescriptorSetLayout);
        const auto resampleSet = borrowDescriptorSet(m_ResampleDescriptorSetLayout);
        if (!paramsBuffer || !firstSet || !resampleSet)
        {
            NORVES_LOG_ERROR("DepthOfFieldPass",
                             "定数か記述子セットを借りられないため、このフレームは被写界深度を掛けません");
            context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::RenderTarget,
                                          RHI::ResourceState::ShaderResource);
            return false;
        }

        const auto updateSet = [&](const RHI::DescriptorSetPtr& set)
        {
            set->BindConstantBuffer(ParamsBinding, paramsBuffer, paramsOffset, sizeof(params));
            set->Update();
        };
        BindImage(*firstSet, 0u, sceneColor, m_PointSampler);
        BindImage(*firstSet, 1u, sceneDepth, m_PointSampler);
        updateSet(firstSet);
        BindImage(*resampleSet, 0u, m_GatherTexture, m_LinearSampler);
        updateSet(resampleSet);

        bool useWide = m_Quality == DepthOfFieldQuality::Wide && m_bWideAvailable && PrepareWideResources(width, height);
        RHI::DescriptorSetPtr tileMaxSet, wideGatherSet, compositeSet;
        const auto& wide = m_WideResources;
        if (useWide)
        {
            try
            {
                tileMaxSet = borrowDescriptorSet(m_WideTileMaxDescriptorSetLayout);
                wideGatherSet = borrowDescriptorSet(m_WideGatherDescriptorSetLayout);
                compositeSet = borrowDescriptorSet(m_WideCompositeDescriptorSetLayout);
                useWide = tileMaxSet && wideGatherSet && compositeSet;
                if (useWide)
                {
                    BindImage(*tileMaxSet, 0u, wide.HalfCoc, m_PointSampler);
                    updateSet(tileMaxSet);
                    BindImage(*wideGatherSet, 0u, wide.HalfColor, m_LinearSampler);
                    BindImage(*wideGatherSet, 1u, wide.HalfCoc, m_LinearSampler);
                    BindImage(*wideGatherSet, 3u, wide.TileMax, m_PointSampler);
                    updateSet(wideGatherSet);
                    BindImage(*compositeSet, 0u, sceneColor, m_LinearSampler);
                    BindImage(*compositeSet, 1u, sceneDepth, m_PointSampler);
                    BindImage(*compositeSet, 3u, wide.NearLayer, m_LinearSampler);
                    BindImage(*compositeSet, 4u, wide.FarLayer, m_LinearSampler);
                    updateSet(compositeSet);
                }
            }
            catch (const std::exception&)
            {
                useWide = false;
            }
        }

        const auto discardTarget = [&](const RHI::TexturePtr& texture)
        {
            context.EnqueueTextureBarrier(texture, RHI::ResourceState::Undefined, RHI::ResourceState::RenderTarget);
        };
        context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::RenderTarget,
                                      RHI::ResourceState::ShaderResource);
        if (useWide)
        {
            const auto drawReduced = [&](const WideStage& stage, const RHI::DescriptorSetPtr& set,
                                         uint32_t targetWidth, uint32_t targetHeight)
            {
                RHI::Viewport viewport;
                viewport.width = static_cast<float>(targetWidth);
                viewport.height = static_cast<float>(targetHeight);
                RHI::ScissorRect scissor;
                scissor.right = static_cast<int32_t>(targetWidth);
                scissor.bottom = static_cast<int32_t>(targetHeight);
                context.EnqueueFullscreenPass(stage.RenderPass, stage.Framebuffer, viewport, scissor, stage.Pipeline, set);
            };
            // Wide は色と CoC を縮小し、タイルの最大半径を求め、近景と背景を半解像度で集める。
            discardTarget(wide.HalfColor);
            discardTarget(wide.HalfCoc);
            drawReduced(wide.CocPass, firstSet, halfWidth, halfHeight);
            discardTarget(wide.TileMax);
            drawReduced(wide.TileMaxPass, tileMaxSet, TileExtent(halfWidth), TileExtent(halfHeight));
            discardTarget(wide.NearLayer);
            discardTarget(wide.FarLayer);
            drawReduced(wide.GatherPass, wideGatherSet, halfWidth, halfHeight);
        }

        // 全解像度の中間画像に Wide は合成結果を、Reference は全探索の結果を書く。
        const RHI::Viewport viewport = context.GetActiveLocalViewport();
        const RHI::ScissorRect scissor = context.GetActiveLocalScissor();
        discardTarget(m_GatherTexture);
        context.EnqueueFullscreenPass(m_GatherRenderPass, m_GatherFramebuffer, viewport, scissor,
                                      useWide ? wide.CompositePipeline : m_GatherPipeline,
                                      useWide ? compositeSet : firstSet);
        // どちらの品質も同じ Resample で SceneColor へ書き戻す。
        context.EnqueueTextureBarrier(sceneColor, RHI::ResourceState::ShaderResource,
                                      RHI::ResourceState::RenderTarget);
        context.EnqueueFullscreenPass(m_ResampleRenderPass, m_ResampleFramebuffer, viewport,
                                      scissor, m_ResamplePipeline, resampleSet);
        return true;
    }

    bool DepthOfFieldPass::PrepareResources(const RHI::TexturePtr& sceneColor)
    {
        using namespace DepthOfFieldPassDetail;
        const uint32_t width = sceneColor->GetWidth();
        const uint32_t height = sceneColor->GetHeight();
        const RHI::Format format = sceneColor->GetFormat();
        if (!m_Device || width == 0u || height == 0u)
        {
            return false;
        }
        const bool bSizeChanged = !m_GatherTexture || m_CurrentWidth != width ||
                                  m_CurrentHeight != height || m_CurrentFormat != format;
        if (bSizeChanged)
        {
            // Composite は全解像度の中間画像の形式に依存する。
            m_WideResources.CompositePipeline.reset();
            m_GatherPipeline.reset();
            m_GatherFramebuffer.reset();
            m_GatherRenderPass.reset();
            m_GatherTexture.reset();
            m_ResamplePipeline.reset();
            m_ResampleFramebuffer.reset();
            m_ResampleRenderPass.reset();
            m_FramebufferSceneColorTexture = nullptr;
            m_CurrentWidth = 0u;
            m_CurrentHeight = 0u;
            m_CurrentFormat = RHI::Format::UNKNOWN;

            m_GatherTexture = m_Device->CreateTexture(
                RHI::TextureDesc::RenderTarget(width, height, format, "DepthOfField.Gather"));
            m_GatherRenderPass = m_GatherTexture ? CreateOverwriteRenderPass(*m_Device, {format})
                                                 : RHI::RenderPassPtr{};
            if (!m_GatherRenderPass)
            {
                NORVES_LOG_ERROR("DepthOfFieldPass", "Failed to create gather texture or render pass");
                m_GatherTexture.reset();
                return false;
            }
            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = m_GatherRenderPass;
            framebufferDesc.colorTargets.push_back(m_GatherTexture);
            framebufferDesc.width = width;
            framebufferDesc.height = height;
            m_GatherFramebuffer = m_Device->CreateFramebuffer(framebufferDesc);
            m_GatherPipeline = m_GatherFramebuffer
                                   ? CreateFullscreenPipeline(*m_Device, m_VertexShader,
                                                              m_GatherShader, m_GatherRenderPass,
                                                              m_GatherDescriptorSetLayout->GetDesc())
                                   : RHI::PipelinePtr{};
            m_ResampleRenderPass = CreateOverwriteRenderPass(*m_Device, {format});
            m_ResamplePipeline = m_ResampleRenderPass
                                     ? CreateFullscreenPipeline(*m_Device, m_VertexShader,
                                                                m_ResampleShader,
                                                                m_ResampleRenderPass,
                                                                m_ResampleDescriptorSetLayout->GetDesc())
                                     : RHI::PipelinePtr{};
            if (!m_GatherPipeline || !m_ResamplePipeline)
            {
                NORVES_LOG_ERROR("DepthOfFieldPass", "Failed to create framebuffer or pipelines");
                m_GatherPipeline.reset();
                m_GatherFramebuffer.reset();
                m_GatherRenderPass.reset();
                m_GatherTexture.reset();
                m_ResamplePipeline.reset();
                m_ResampleRenderPass.reset();
                return false;
            }
            m_CurrentWidth = width;
            m_CurrentHeight = height;
            m_CurrentFormat = format;
        }
        if (m_FramebufferSceneColorTexture != sceneColor.get() || !m_ResampleFramebuffer)
        {
            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = m_ResampleRenderPass;
            framebufferDesc.colorTargets.push_back(sceneColor);
            framebufferDesc.width = width;
            framebufferDesc.height = height;
            m_ResampleFramebuffer = m_Device->CreateFramebuffer(framebufferDesc);
            m_FramebufferSceneColorTexture = m_ResampleFramebuffer ? sceneColor.get() : nullptr;
            if (!m_ResampleFramebuffer)
            {
                NORVES_LOG_ERROR("DepthOfFieldPass", "Failed to create scene color framebuffer");
                return false;
            }
        }
        return true;
    }

    bool DepthOfFieldPass::WideStage::Create(RHI::IDevice& device,
                                             const Container::VariableArray<RHI::TexturePtr>& targets,
                                             const RHI::ShaderPtr& vertexShader, const RHI::ShaderPtr& pixelShader,
                                             const RHI::DescriptorSetLayoutPtr& layout)
    {
        using namespace DepthOfFieldPassDetail;
        // 出力テクスチャの順序と枚数を、描画パス・フレームバッファ・ブレンド設定でそろえる。
        Container::VariableArray<RHI::Format> formats;
        for (const auto& target : targets)
        {
            formats.push_back(target->GetFormat());
        }
        RenderPass = CreateOverwriteRenderPass(device, formats);
        if (!RenderPass)
        {
            return false;
        }
        RHI::FramebufferDesc desc;
        desc.colorTargets = targets;
        desc.width = targets.front()->GetWidth();
        desc.height = targets.front()->GetHeight();
        desc.renderPass = RenderPass;
        Framebuffer = device.CreateFramebuffer(desc);
        if (!Framebuffer)
        {
            return false;
        }
        Pipeline = CreateFullscreenPipeline(device, vertexShader, pixelShader, RenderPass,
                                            layout->GetDesc(), static_cast<uint32_t>(targets.size()));
        return Pipeline != nullptr;
    }

    bool DepthOfFieldPass::PrepareWideResources(uint32_t width, uint32_t height)
    {
        using namespace DepthOfFieldPassDetail;
        const bool resize = m_WideResources.Width != width || m_WideResources.Height != height;
        if (!resize && m_WideResources.CompositePipeline)
        {
            return true;
        }
        try
        {
            if (resize)
            {
                m_WideResources = {};
                WideResources next;
                const uint32_t halfWidth = HalfExtent(width);
                const uint32_t halfHeight = HalfExtent(height);
                const auto createHalf = [&](RHI::Format format, const char* name)
                {
                    return m_Device->CreateTexture(RHI::TextureDesc::RenderTarget(halfWidth, halfHeight, format, name));
                };
                const auto colorFormat = RHI::Format::R16G16B16A16_FLOAT;
                next.HalfColor = createHalf(colorFormat, "DepthOfField.HalfColor");
                next.HalfCoc = createHalf(RHI::Format::R16_FLOAT, "DepthOfField.HalfCoc");
                next.TileMax = m_Device->CreateTexture(RHI::TextureDesc::RenderTarget(
                    TileExtent(halfWidth), TileExtent(halfHeight), RHI::Format::R16G16_FLOAT, "DepthOfField.TileMax"));
                next.NearLayer = createHalf(colorFormat, "DepthOfField.NearLayer");
                next.FarLayer = createHalf(colorFormat, "DepthOfField.FarLayer");
                if (!next.HalfColor || !next.HalfCoc || !next.TileMax || !next.NearLayer || !next.FarLayer)
                {
                    return false;
                }

                if (!next.CocPass.Create(*m_Device, {next.HalfColor, next.HalfCoc}, m_VertexShader,
                                         m_WideCocShader, m_GatherDescriptorSetLayout) ||
                    !next.TileMaxPass.Create(*m_Device, {next.TileMax}, m_VertexShader,
                                             m_WideTileMaxShader, m_WideTileMaxDescriptorSetLayout) ||
                    !next.GatherPass.Create(*m_Device, {next.NearLayer, next.FarLayer}, m_VertexShader,
                                            m_WideGatherShader, m_WideGatherDescriptorSetLayout))
                {
                    return false;
                }
                next.Width = width;
                next.Height = height;
                m_WideResources = std::move(next);
            }
            m_WideResources.CompositePipeline = CreateFullscreenPipeline(
                *m_Device, m_VertexShader, m_WideCompositeShader, m_GatherRenderPass, m_WideCompositeDescriptorSetLayout->GetDesc());
            if (m_WideResources.CompositePipeline)
            {
                return true;
            }
        }
        catch (const std::exception&)
        {
            // RHI が作成失敗を例外で返した場合も、呼び出し側で Reference に切り替える。
        }
        m_WideResources = {};
        return false;
    }
} // namespace NorvesLib::Core::Rendering
