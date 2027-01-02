#include "Rendering/ForwardPass.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/EnvironmentGpuParams.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/GBufferPass.h"
#include "Rendering/HeightFogGpuParams.h"
#include "Rendering/LightingPass.h"
#include "Rendering/LightingPassGpuTypes.h"
#include "Rendering/ParticleFlipbook.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/SceneView.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SharedResourceRegistry.h"
#include "Rendering/SparseResidencyShading.h"
#include "Rendering/VirtualTextureFeedbackMaterial.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VolumetricFog.h"
#include "Rendering/Wind.h"
#include "RHI/IBuffer.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "RHI/TransientResourcePool.h"
#include "Logging/LogMacros.h"
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // VT の要求のバッファの binding（forward_transparent.frag の VT_FEEDBACK_BINDING と同じ。点光源のキューブシャドウ 14 の次）
        constexpr uint32_t VirtualTextureFeedbackBindingIndex = 15;

        // 半透明の空の放射輝度 LUT の binding。空の遮蔽 16・17 の次。forward_transparent.frag と同じ。
        constexpr uint32_t TransparentHeightFogSkyBindingIndex = 18;

        // 環境の UBO の binding。空の放射輝度 LUT 18 の次。forward_transparent.frag の NORVES_DECLARE_ENVIRONMENT_UBO と同じ。
        constexpr uint32_t EnvironmentBindingIndex = 19;

        // 板の空の放射輝度 LUT の binding。world_board.frag と同じ。
        constexpr uint32_t WorldBoardHeightFogSkyBindingIndex = 2;

        RHI::DescriptorSetDesc MakeWorldBoardDescriptorSetDesc()
        {
            using RHI::ResourceBindType;
            using RHI::ShaderStage;
            RHI::DescriptorSetDesc desc;
            desc.bindings = {
                {0, ResourceBindType::ConstantBuffer, ShaderStage::Vertex | ShaderStage::Pixel},
                {1, ResourceBindType::CombinedImageSampler, ShaderStage::Pixel},
                {WorldBoardHeightFogSkyBindingIndex, ResourceBindType::CombinedImageSampler, ShaderStage::Pixel},
                {3, ResourceBindType::CombinedImageSampler, ShaderStage::Pixel},
                {4, ResourceBindType::ConstantBuffer, ShaderStage::Pixel},
                {5, ResourceBindType::CombinedImageSampler, ShaderStage::Pixel},
                {7, ResourceBindType::StructuredBuffer, ShaderStage::Vertex}
            };
            return desc;
        }

        const ParticleFlipbookFrame* GetReadyBoardFlipbook(const ViewRenderContext& context, const DrawParams& draw)
        {
            if (draw.BoardSubtype != BoardRenderSubtype::Standard ||
                draw.ParticleFlipbookIndex == kInvalidParticleFlipbook || !context.SnapshotScene)
            {
                return nullptr;
            }
            const auto& frames = context.SnapshotScene->GpuParticles.Flipbooks;
            const uint32_t index = draw.ParticleFlipbookIndex;
            return index < frames.size() && frames[index].State == ParticleFlipbookState::Ready
                ? &frames[index] : nullptr;
        }

        struct WorldBoardFlipbook
        {
            RHI::TexturePtr Texture;
            RHI::TexturePtr Motion;
            RHI::BufferPtr Constants;
            uint32_t Offset = 0;
            bool bPrepared = false;

            void Prepare(ViewRenderContext& context, ParticleFlipbookFrame frame, const ParticleFlipbookLighting& lighting)
            {
                // 主画像を取得できない場合も、同じ番号の板でフレーム内の結果を揃える。
                bPrepared = true;
                auto* textures = context.Resources.Textures;
                if (!textures || !frame.Texture.IsValid())
                {
                    return;
                }
                Texture = textures->GetRHITexturePtr(frame.Texture);
                if (!Texture)
                {
                    return;
                }
                if (frame.Interpolation == ParticleFlipbookInterpolation::Motion)
                {
                    if (frame.MotionTexture.IsValid())
                    {
                        Motion = textures->GetRHITexturePtr(frame.MotionTexture);
                    }
                    if (!Motion)
                    {
                        frame.Interpolation = ParticleFlipbookInterpolation::Blend;
                    }
                }
                const auto params = BuildParticleFlipbookGpuParams(frame, lighting);
                if (params.Grid[2] != 0u)
                {
                    Upload(context, params);
                }
            }

            void Upload(ViewRenderContext& context, const GpuParticleFlipbookParams& params)
            {
                if (context.FrameResources)
                {
                    const auto allocation = context.FrameResources->AllocateConstants(params);
                    if (allocation.IsValid())
                    {
                        Constants = allocation.Buffer;
                        Offset = allocation.GetOffset32();
                    }
                }
                else if (context.Device)
                {
                    // フレームの持ち主がない場合は、板の定数と同様に記述子が保持するバッファを使う。
                    Constants = context.Device->CreateBuffer(
                        RHI::BufferDesc(sizeof(params), RHI::ResourceUsage::ConstantBuffer, true, "WorldBoardFlipbook"));
                    if (Constants)
                    {
                        Constants->Update(&params, sizeof(params));
                    }
                }
            }
        };

        static void AddSkyOcclusionBindings(RHI::DescriptorSetDesc& descriptorSetDesc)
        {
            for (uint32_t binding = 16u; binding <= 17u; ++binding)
            {
                RHI::DescriptorBinding textureBinding;
                textureBinding.binding = binding;
                textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
                textureBinding.stages = RHI::ShaderStage::Pixel;
                descriptorSetDesc.bindings.push_back(textureBinding);
            }
        }

        static void AddHeightFogSkyBinding(RHI::DescriptorSetDesc& descriptorSetDesc, uint32_t binding)
        {
            RHI::DescriptorBinding textureBinding;
            textureBinding.binding = binding;
            textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            textureBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(textureBinding);
        }

        static void AddEnvironmentBinding(RHI::DescriptorSetDesc& descriptorSetDesc)
        {
            RHI::DescriptorBinding environmentBinding;
            environmentBinding.binding = EnvironmentBindingIndex;
            environmentBinding.type = RHI::ResourceBindType::ConstantBuffer;
            environmentBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(environmentBinding);
        }

        struct alignas(16) TransparentForwardUBO
        {
            float view[16];
            float projection[16];
            float cameraPosition[4];
            float emissiveColor[4];
            float pomParams[4];
            float sceneColorParams[4]; // x=プリエクスポージャ、y=被覆率を出す印（再描画の UBO だけ 1）、z=濡れの感度（DefaultLit の材質の P0。負は未指定で 1）
            float lightView[4][16];
            float lightProjection[4][16];
            float shadowSplitDistances[8];
            uint32_t cascadeCount;
            uint32_t lightCount;
            uint32_t bShadowEnabled;
            uint32_t bIBLEnabled;
            uint32_t prefilteredSpecularMipLevels;
            float iblIntensity;
            uint32_t bVirtualTexture; // 材質のテクスチャが sparse（VT）か（1/0）
            uint32_t virtualTextureFeedbackParam; // VT のフィードバックのパラメータ（アルベド。0 は書かない）
            uint32_t virtualTextureFeedbackNormalParam; // 同じく法線
            uint32_t virtualTextureFeedbackOrmParam; // 同じく ORM（metallic の枠）
            uint32_t virtualTextureFeedbackHeightParam; // 同じく高さ
            float staticEnvironmentMaxRadiance; // 静的HDRの鏡面の放射輝度の上限（倍率を掛ける前。0は上限なし）
            alignas(16) float cameraForward[4];
            uint32_t skyOcclusionInfo[4];
            float skyOcclusionParams[4];
            int32_t skyOcclusionWindowOrigin[4][4];
            float skyOcclusionTexelMeters[4];
            GPUHeightFogParams heightFog; // 高さフォグ（Common/HeightFog.glsl の HeightFogParams）
            GPULocalFogParams localFog; // 局所霧（Common/HeightFog.glsl の LocalFogParams）
        };

        static_assert(alignof(TransparentForwardUBO) == 16);
        static_assert(offsetof(TransparentForwardUBO, view) == 0);
        static_assert(offsetof(TransparentForwardUBO, projection) == 64);
        static_assert(offsetof(TransparentForwardUBO, cameraPosition) == 128);
        static_assert(offsetof(TransparentForwardUBO, emissiveColor) == 144);
        static_assert(offsetof(TransparentForwardUBO, pomParams) == 160);
        static_assert(offsetof(TransparentForwardUBO, sceneColorParams) == 176);
        static_assert(offsetof(TransparentForwardUBO, lightView) == 192);
        static_assert(offsetof(TransparentForwardUBO, lightProjection) == 448);
        static_assert(offsetof(TransparentForwardUBO, shadowSplitDistances) == 704);
        static_assert(offsetof(TransparentForwardUBO, cascadeCount) == 736);
        static_assert(offsetof(TransparentForwardUBO, lightCount) == 740);
        static_assert(offsetof(TransparentForwardUBO, bShadowEnabled) == 744);
        static_assert(offsetof(TransparentForwardUBO, bIBLEnabled) == 748);
        static_assert(offsetof(TransparentForwardUBO, prefilteredSpecularMipLevels) == 752);
        static_assert(offsetof(TransparentForwardUBO, iblIntensity) == 756);
        static_assert(offsetof(TransparentForwardUBO, bVirtualTexture) == 760);
        static_assert(offsetof(TransparentForwardUBO, virtualTextureFeedbackParam) == 764);
        static_assert(offsetof(TransparentForwardUBO, virtualTextureFeedbackNormalParam) == 768);
        static_assert(offsetof(TransparentForwardUBO, virtualTextureFeedbackOrmParam) == 772);
        static_assert(offsetof(TransparentForwardUBO, virtualTextureFeedbackHeightParam) == 776);
        static_assert(offsetof(TransparentForwardUBO, staticEnvironmentMaxRadiance) == 780);
        static_assert(offsetof(TransparentForwardUBO, cameraForward) == 784);
        static_assert(offsetof(TransparentForwardUBO, skyOcclusionInfo) == 800);
        static_assert(offsetof(TransparentForwardUBO, skyOcclusionParams) == 816);
        static_assert(offsetof(TransparentForwardUBO, skyOcclusionWindowOrigin) == 832);
        static_assert(offsetof(TransparentForwardUBO, skyOcclusionTexelMeters) == 896);
        static_assert(offsetof(TransparentForwardUBO, heightFog) == 912);
        static_assert(offsetof(TransparentForwardUBO, localFog) == 1008);
        static_assert(sizeof(TransparentForwardUBO) == 1696);
        static_assert(PhysicalLightingShadowCascadeCount >= 2u);

        static void InitializeSafeTransparentShadowParams(TransparentForwardUBO& ubo)
        {
            for (uint32_t cascadeIndex = 0u;
                 cascadeIndex < PhysicalLightingShadowCascadeCount;
                 ++cascadeIndex)
            {
                for (uint32_t matrixIndex = 0u; matrixIndex < 16u; ++matrixIndex)
                {
                    ubo.lightView[cascadeIndex][matrixIndex] = 0.0f;
                    ubo.lightProjection[cascadeIndex][matrixIndex] = 0.0f;
                }
                ubo.lightView[cascadeIndex][0] = 1.0f;
                ubo.lightView[cascadeIndex][5] = 1.0f;
                ubo.lightView[cascadeIndex][10] = 1.0f;
                ubo.lightView[cascadeIndex][15] = 1.0f;
                ubo.lightProjection[cascadeIndex][0] = 1.0f;
                ubo.lightProjection[cascadeIndex][5] = 1.0f;
                ubo.lightProjection[cascadeIndex][10] = 1.0f;
                ubo.lightProjection[cascadeIndex][15] = 1.0f;
            }
            ubo.shadowSplitDistances[0] = 0.0f;
            ubo.shadowSplitDistances[1] = 1.0f;
            ubo.shadowSplitDistances[2] = 2.0f;
            ubo.shadowSplitDistances[3] = 3.0f;
            ubo.shadowSplitDistances[4] = 4.0f;
            ubo.shadowSplitDistances[5] = 0.0f;
            ubo.shadowSplitDistances[6] = 0.0f;
            ubo.shadowSplitDistances[7] = 0.0f;
            ubo.cascadeCount = 0u;
        }

        struct alignas(16) WorldBoardForwardUBO
        {
            float view[16];
            float projection[16];
            float cameraPosition[4];
            float cameraRight[4];
            float cameraUp[4];
            float sceneColorParams[4]; // x はプリエクスポージャ、y は反応マスクを出す印
            GPUHeightFogParams heightFog; // 高さフォグ（Common/HeightFog.glsl の HeightFogParams）
            GPULocalFogParams localFog; // 局所霧（Common/HeightFog.glsl の LocalFogParams）
        };

        static_assert(offsetof(WorldBoardForwardUBO, sceneColorParams) == 176);
        static_assert(offsetof(WorldBoardForwardUBO, heightFog) == 192);
        static_assert(offsetof(WorldBoardForwardUBO, localFog) == 288);
        static_assert(sizeof(WorldBoardForwardUBO) == 976);
    } // namespace

    ForwardPass::ForwardPass(SceneView* sceneView, SceneRenderer* sceneRenderer)
        : m_SceneView(sceneView), m_SceneRenderer(sceneRenderer)
    {
    }

    ForwardPass::~ForwardPass()
    {
        Shutdown();
    }

    bool ForwardPass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!context.Device)
        {
            NORVES_LOG_ERROR("ForwardPass", "Device is null");
            return false;
        }

        if (!m_SceneView || !m_SceneRenderer)
        {
            NORVES_LOG_ERROR("ForwardPass", "SceneView or SceneRenderer is null");
            return false;
        }

        m_Device = context.Device;
        m_ShaderManager = context.ShaderMgr;
        m_ReactiveTargetBinder.Initialize(m_Device);

        if (m_bTransparentOnly)
        {
            if (!context.ShaderMgr)
            {
                NORVES_LOG_ERROR("ForwardPass", "ShaderManager is null");
                return false;
            }

            m_TransparentVertexShader = context.ShaderMgr->LoadShader("forward_transparent.vert",
                                                                      RHI::ShaderStage::Vertex);
            if (!m_TransparentVertexShader)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to load transparent forward vertex shader");
                return false;
            }

            m_TransparentFragmentShader = context.ShaderMgr->LoadShader("forward_transparent.frag",
                                                                        RHI::ShaderStage::Pixel);
            if (!m_TransparentFragmentShader)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to load transparent forward fragment shader");
                return false;
            }

            m_WorldBoardVertexShader = context.ShaderMgr->LoadShader("world_board.vert",
                                                                     RHI::ShaderStage::Vertex);
            if (!m_WorldBoardVertexShader)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to load world-board vertex shader");
                return false;
            }

            m_WorldBoardFragmentShader = context.ShaderMgr->LoadShader("world_board.frag",
                                                                       RHI::ShaderStage::Pixel);
            if (!m_WorldBoardFragmentShader)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to load world-board fragment shader");
                return false;
            }

            const GPUEnvironmentParams defaultEnvironment = MakeDefaultEnvironmentGpuParams();
            RHI::BufferDesc environmentDesc(sizeof(GPUEnvironmentParams), RHI::ResourceUsage::ConstantBuffer,
                                            true, "ForwardDefaultEnvironment");
            m_DefaultEnvironmentBuffer = m_Device->CreateBuffer(environmentDesc);
            if (!m_DefaultEnvironmentBuffer)
            {
                NORVES_LOG_ERROR("ForwardPass", "既定の環境定数バッファを作れませんでした");
                return false;
            }
            m_DefaultEnvironmentBuffer->Update(&defaultEnvironment, sizeof(defaultEnvironment));

            RHI::DescriptorSetDesc descriptorSetDesc;

            RHI::DescriptorBinding uboBinding;
            uboBinding.binding = 0;
            uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
            uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(uboBinding);

            for (uint32_t binding = 1; binding <= 6; ++binding)
            {
                RHI::DescriptorBinding textureBinding;
                textureBinding.binding = binding;
                textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
                textureBinding.stages = RHI::ShaderStage::Pixel;
                descriptorSetDesc.bindings.push_back(textureBinding);
            }

            RHI::DescriptorBinding instanceBinding;
            instanceBinding.binding = 7;
            instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
            instanceBinding.stages = RHI::ShaderStage::Vertex;
            descriptorSetDesc.bindings.push_back(instanceBinding);

            RHI::DescriptorBinding lightBufferBinding;
            lightBufferBinding.binding = 8;
            lightBufferBinding.type = RHI::ResourceBindType::StructuredBuffer;
            lightBufferBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(lightBufferBinding);

            // 9=CSM、10〜13=IBL、14=点光源のキューブシャドウ
            for (uint32_t binding = 9; binding <= 14; ++binding)
            {
                RHI::DescriptorBinding lightingTextureBinding;
                lightingTextureBinding.binding = binding;
                lightingTextureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
                lightingTextureBinding.stages = RHI::ShaderStage::Pixel;
                descriptorSetDesc.bindings.push_back(lightingTextureBinding);
            }

            // VT の要求のバッファ（対応するデバイスだけ。forward_transparent.frag の VT_FEEDBACK_BINDING）
            if (UsesVirtualTextureFeedbackBinding(m_Device))
            {
                AddVirtualTextureFeedbackBinding(descriptorSetDesc, VirtualTextureFeedbackBindingIndex);
            }

            AddSkyOcclusionBindings(descriptorSetDesc);
            AddHeightFogSkyBinding(descriptorSetDesc, TransparentHeightFogSkyBindingIndex);
            AddEnvironmentBinding(descriptorSetDesc);

            constexpr uint32_t UBO_SIZE = sizeof(TransparentForwardUBO);
            if (!m_UniformAllocator.Initialize(m_Device, UBO_SIZE, descriptorSetDesc))
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to initialize transparent uniform allocator");
                return false;
            }

            constexpr uint32_t WORLD_BOARD_UBO_SIZE = sizeof(WorldBoardForwardUBO);
            if (!m_WorldBoardUniformAllocator.Initialize(m_Device,
                                                         WORLD_BOARD_UBO_SIZE,
                                                         MakeWorldBoardDescriptorSetDesc()))
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to initialize world-board uniform allocator");
                return false;
            }

            auto createDefault1x1Texture = [this](const char* debugName,
                                                  uint8_t r,
                                                  uint8_t g,
                                                  uint8_t b,
                                                  uint8_t a) -> RHI::TexturePtr
            {
                RHI::TextureDesc textureDesc;
                textureDesc.Width = 1;
                textureDesc.Height = 1;
                textureDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
                textureDesc.Usage = RHI::ResourceUsage::ShaderRead;
                textureDesc.DebugName = debugName;

                RHI::TexturePtr texture = m_Device->CreateTexture(textureDesc);
                if (texture)
                {
                    uint8_t pixel[4] = {r, g, b, a};
                    texture->Update(pixel, 4, 4);
                }

                return texture;
            };

            m_DefaultWhiteTexture = createDefault1x1Texture("ForwardDefaultWhite1x1", 255, 255, 255, 255);
            m_DefaultFlatNormalTexture = createDefault1x1Texture("ForwardDefaultFlatNormal1x1", 128, 128, 255, 255);
            m_DefaultBlackTexture = createDefault1x1Texture("ForwardDefaultBlack1x1", 0, 0, 0, 255);
            m_DefaultMidGrayTexture = createDefault1x1Texture("ForwardDefaultMidGray1x1", 128, 128, 128, 255);

            // 影の予備の配列（4 層）を、空の遮蔽が未公開のときの結び先にも使う（そのときシェーダーは引かない）。
            RHI::TextureDesc shadowMapFallbackDesc;
            shadowMapFallbackDesc.Width = 1u;
            shadowMapFallbackDesc.Height = 1u;
            shadowMapFallbackDesc.ArraySize = PhysicalLightingShadowCascadeCount;
            shadowMapFallbackDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
            shadowMapFallbackDesc.Usage = RHI::ResourceUsage::ShaderRead |
                                          RHI::ResourceUsage::TransferDst;
            shadowMapFallbackDesc.DebugName = "ForwardShadowMapArrayFallback";
            m_DefaultShadowMapArrayTexture = m_Device->CreateTexture(shadowMapFallbackDesc);
            if (m_DefaultShadowMapArrayTexture)
            {
                const uint8_t shadowMapFallbackPixel[4] = {255u, 255u, 255u, 255u};
                for (uint32_t layer = 0u;
                     layer < PhysicalLightingShadowCascadeCount;
                     ++layer)
                {
                    m_DefaultShadowMapArrayTexture->Update(shadowMapFallbackPixel,
                                                           sizeof(shadowMapFallbackPixel),
                                                           sizeof(shadowMapFallbackPixel),
                                                           0u,
                                                           layer);
                }
            }

            // samplerCubeArrayの既定値（LightingPassの公開が無いとき）。キューブ配列のビューにするため
            // 2キューブにし、各キューブの6面を距離1（遮るものなし）で埋める。
            RHI::TextureDesc pointShadowFallbackDesc;
            pointShadowFallbackDesc.Width = 1u;
            pointShadowFallbackDesc.Height = 1u;
            pointShadowFallbackDesc.ArraySize = 2u;
            pointShadowFallbackDesc.IsCubemap = true;
            pointShadowFallbackDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
            pointShadowFallbackDesc.Usage = shadowMapFallbackDesc.Usage;
            pointShadowFallbackDesc.DebugName = "ForwardPointShadowCubeFallback";
            m_DefaultPointShadowCubeTexture = m_Device->CreateTexture(pointShadowFallbackDesc);
            if (m_DefaultPointShadowCubeTexture)
            {
                uint8_t pointShadowFallbackFaces[6u * 4u];
                for (uint8_t& value : pointShadowFallbackFaces)
                {
                    value = 255u;
                }
                for (uint32_t cubeIndex = 0u; cubeIndex < pointShadowFallbackDesc.ArraySize; ++cubeIndex)
                {
                    // キューブの更新は6面をまとめて転送する（slicePitchに6面分の大きさを渡す）。
                    m_DefaultPointShadowCubeTexture->Update(pointShadowFallbackFaces,
                                                            4u,
                                                            sizeof(pointShadowFallbackFaces),
                                                            0u,
                                                            cubeIndex);
                }
            }

            if (!m_DefaultWhiteTexture ||
                !m_DefaultFlatNormalTexture ||
                !m_DefaultBlackTexture ||
                !m_DefaultMidGrayTexture ||
                !m_DefaultShadowMapArrayTexture ||
                !m_DefaultPointShadowCubeTexture)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to create transparent forward fallback textures");
                return false;
            }

            RHI::SamplerDesc samplerDesc;
            samplerDesc.filterMin = RHI::FilterMode::Anisotropic;
            samplerDesc.filterMag = RHI::FilterMode::Anisotropic;
            samplerDesc.filterMip = RHI::FilterMode::Anisotropic;
            samplerDesc.addressU = RHI::TextureAddressMode::Wrap;
            samplerDesc.addressV = RHI::TextureAddressMode::Wrap;
            samplerDesc.addressW = RHI::TextureAddressMode::Wrap;
            samplerDesc.maxAnisotropy = 4;

            m_DefaultLinearSampler = m_Device->CreateSampler(samplerDesc);
            if (!m_DefaultLinearSampler)
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to create transparent forward sampler");
                return false;
            }

            RHI::SamplerDesc flipbookSamplerDesc;
            flipbookSamplerDesc.filterMin = RHI::FilterMode::Linear;
            flipbookSamplerDesc.filterMag = RHI::FilterMode::Linear;
            flipbookSamplerDesc.filterMip = RHI::FilterMode::Linear;
            flipbookSamplerDesc.addressU = RHI::TextureAddressMode::Clamp;
            flipbookSamplerDesc.addressV = RHI::TextureAddressMode::Clamp;
            flipbookSamplerDesc.addressW = RHI::TextureAddressMode::Clamp;
            m_FlipbookSampler = m_Device->CreateSampler(flipbookSamplerDesc);
            if (!m_FlipbookSampler)
            {
                NORVES_LOG_ERROR("ForwardPass", "板の連番画像用サンプラーを作れませんでした");
                return false;
            }

            RHI::SamplerDesc skyRadianceSamplerDesc;
            skyRadianceSamplerDesc.filterMin = RHI::FilterMode::Linear;
            skyRadianceSamplerDesc.filterMag = RHI::FilterMode::Linear;
            skyRadianceSamplerDesc.filterMip = RHI::FilterMode::Linear;
            skyRadianceSamplerDesc.addressU = RHI::TextureAddressMode::Wrap;
            skyRadianceSamplerDesc.addressV = RHI::TextureAddressMode::Clamp;
            skyRadianceSamplerDesc.addressW = RHI::TextureAddressMode::Clamp;
            m_SkyRadianceSampler = m_Device->CreateSampler(skyRadianceSamplerDesc);
            if (!m_SkyRadianceSampler)
            {
                NORVES_LOG_ERROR("ForwardPass", "高さフォグの空の放射輝度 LUT 用サンプラーを作れませんでした");
                return false;
            }
        }

        m_bInitialized = true;
        NORVES_LOG_INFO("ForwardPass", "ForwardPass initialized");
        return true;
    }

    void ForwardPass::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_ReactivePipeline.reset();
        m_ReactivePipelineDesc = {};
        m_WorldBoardReactivePipeline.reset();
        m_WorldBoardReactivePipelineDesc = {};
        m_ReactiveTargetBinder.Reset();
        m_bReactiveDeclared = false;
        m_ColorTexture = nullptr;
        m_DepthTexture = nullptr;
        m_SceneColorTexture.reset();
        m_GBufferDepthTexture.reset();
        m_ForwardRenderPass.reset();
        m_RibbonTrailRenderPass.reset();
        m_ForwardFramebuffer.reset();
        m_TransparentPipeline.reset();
        m_WorldBoardPipeline.reset();
        m_RibbonTrailRenderer.Shutdown();
        m_TransparentVertexShader.reset();
        m_TransparentFragmentShader.reset();
        m_WorldBoardVertexShader.reset();
        m_WorldBoardFragmentShader.reset();
        m_DefaultWhiteTexture.reset();
        m_DefaultFlatNormalTexture.reset();
        m_DefaultBlackTexture.reset();
        m_DefaultShadowMapArrayTexture.reset();
        m_DefaultPointShadowCubeTexture.reset();
        m_DefaultMidGrayTexture.reset();
        m_DefaultLinearSampler.reset();
        m_FlipbookSampler.reset();
        m_DefaultEnvironmentBuffer.reset();
        m_SkyRadianceSampler.reset();
        m_UniformAllocator.Shutdown();
        m_WorldBoardUniformAllocator.Shutdown();
        m_Device = nullptr;
        m_ShaderManager = nullptr;
        m_bTransparentRenderPassUsesRenderGraphInitialStates = false;
        m_FramebufferSceneColorTexture = nullptr;
        m_FramebufferGBufferDepthTexture = nullptr;
        m_TransparentRenderPassSignature = {};

        m_bInitialized = false;
        NORVES_LOG_INFO("ForwardPass", "ForwardPass shutdown");
    }

    void ForwardPass::Setup(ViewRenderContext& context)
    {
        const uint32_t width = context.GetActiveRenderWidth();
        const uint32_t height = context.GetActiveRenderHeight();

        if (width == 0 || height == 0)
        {
            return;
        }

        if (m_bTransparentOnly)
        {
            if (!context.SharedResources)
            {
                return;
            }

            RHI::TexturePtr sceneColorTexture = context.SharedResources->GetTexturePtr("SceneColor");
            RHI::TexturePtr gbufferDepthTexture = context.SharedResources->GetTexturePtr("GBuffer_Depth");
            if (!sceneColorTexture || !gbufferDepthTexture)
            {
                return;
            }

            if (PrepareTransparentResources(width, height, sceneColorTexture, gbufferDepthTexture, false))
            {
                NORVES_LOG_INFO("ForwardPass",
                                "Transparent forward resources updated (%ux%u)",
                                width,
                                height);
            }

            return;
        }

        if (context.bRenderPassActive)
        {
            m_CurrentWidth = width;
            m_CurrentHeight = height;
            return;
        }

        if (!context.TransientPool)
        {
            return;
        }

        m_ColorTexture = context.TransientPool->AcquireRenderTarget(
            width, height, RHI::Format::R16G16B16A16_FLOAT, "ForwardColor");

        m_DepthTexture = context.TransientPool->AcquireDepthStencil(
            width, height, RHI::Format::D32_FLOAT, "ForwardDepth");

        if (width != m_CurrentWidth || height != m_CurrentHeight)
        {
            m_CurrentWidth = width;
            m_CurrentHeight = height;
            NORVES_LOG_INFO("ForwardPass", "Forward resources resized (%ux%u)", width, height);
        }
    }

    void ForwardPass::Declare(RenderGraphBuilder &builder)
    {
        m_bReactiveDeclared = false;
        m_RenderGraphSceneColorHandle = {};
        m_RenderGraphDepthHandle = {};
        m_SkyAtmosphereRadianceHandle = {};

        if (m_bTransparentOnly)
        {
            // SSRがあれば、その出力（照明・SSR・フォグの後の色）へ半透明を重ねる
            RGTextureHandle sceneColorHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::SSRSceneColor,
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
                                                    RHI::ResourceState::ShaderResource))
            {
                m_RenderGraphSceneColorHandle = sceneColorHandle.ToResourceHandle();
            }

            RGTextureHandle depthHandle;
            if (builder.TryUseAttachment(RenderGraphResourceNames::SceneDepth,
                                         depthHandle,
                                         RGAttachmentKind::DepthStencil,
                                         RGAttachmentMutability::ReadOnly,
                                         RHI::AttachmentLoadOp::Load,
                                         RHI::AttachmentStoreOp::Store,
                                         RHI::ResourceState::DepthRead,
                                         RHI::ResourceState::DepthRead))
            {
                m_RenderGraphDepthHandle = depthHandle.ToResourceHandle();
            }
            else if (builder.TryUseAttachment(RenderGraphResourceNames::GBufferDepth,
                                              depthHandle,
                                              RGAttachmentKind::DepthStencil,
                                              RGAttachmentMutability::ReadOnly,
                                              RHI::AttachmentLoadOp::Load,
                                              RHI::AttachmentStoreOp::Store,
                                              RHI::ResourceState::DepthRead,
                                              RHI::ResourceState::DepthRead))
            {
                m_RenderGraphDepthHandle = depthHandle.ToResourceHandle();
            }

            RGTextureHandle skyOcclusionHandle;
            builder.TryReadTexture(RenderGraphResourceNames::SkyOcclusionVisibility,
                                   skyOcclusionHandle, RHI::ResourceState::ShaderResource);
            builder.TryReadTexture(RenderGraphResourceNames::SkyOcclusionAux,
                                   skyOcclusionHandle, RHI::ResourceState::ShaderResource);

            // 半透明の霧の色を体積の霧と同じ空の LUT から引く。
            RGTextureHandle skyRadianceHandle;
            if (builder.TryReadTexture(RenderGraphResourceNames::SkyAtmosphereRadiance,
                                       skyRadianceHandle, RHI::ResourceState::ShaderResource))
            {
                m_SkyAtmosphereRadianceHandle = skyRadianceHandle.ToResourceHandle();
            }

            // 連番画像の板は絵が動いても速度を書かないため、反応マスクで TAA の残像を抑える。
            const ViewRenderContext* context = builder.GetContext();
            if (context)
            {
                for (const DrawCommand& command : context->GetActiveTransparentCommands())
                {
                    const auto& draw = command.Draw;
                    if (draw.PayloadKind == DrawPayloadKind::Board)
                    {
                        if (!GetReadyBoardFlipbook(*context, draw))
                        {
                            continue;
                        }
                    }
                    else
                    {
                        const auto* material = context->Resources.Materials && draw.MaterialHandle.IsValid()
                            ? context->Resources.Materials->GetData(draw.MaterialHandle) : nullptr;
                        if (!material || !material->bWritesReactive)
                        {
                            continue;
                        }
                    }
                    // Execute で初期化する構成でも Declare 済みのハンドルを保つ。
                    m_ReactiveTargetBinder.Initialize(context->Device);
                    m_bReactiveDeclared = m_ReactiveTargetBinder.Declare(builder, true);
                    break;
                }
            }

            builder.PreserveInsertionOrder();
            return;
        }

        builder.PreserveInsertionOrder();
    }

    void ForwardPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_bTransparentOnly)
        {
            Setup(context);
            Execute(context);
            return;
        }

        if (!m_bInitialized)
        {
            if (!Initialize(context))
            {
                NORVES_LOG_ERROR("ForwardPass", "Failed to initialize native RenderGraph execution");
                return;
            }
        }

        RHI::TexturePtr sceneColorTexture;
        RHI::TexturePtr gbufferDepthTexture;

        if (m_RenderGraphSceneColorHandle.IsValid())
        {
            sceneColorTexture = resources.GetTexture(m_RenderGraphSceneColorHandle);
        }

        if (m_RenderGraphDepthHandle.IsValid())
        {
            gbufferDepthTexture = resources.GetTexture(m_RenderGraphDepthHandle);
        }

        if (m_LightingPass)
        {
            const RGResourceHandle sceneColorHandle = m_LightingPass->GetSceneColorHandle();
            if (!sceneColorTexture && sceneColorHandle.IsValid())
            {
                sceneColorTexture = resources.GetTexture(sceneColorHandle);
            }
        }

        if (m_GBufferPass)
        {
            const RGResourceHandle depthHandle = m_GBufferPass->GetDepthHandle();
            if (!gbufferDepthTexture && depthHandle.IsValid())
            {
                gbufferDepthTexture = resources.GetTexture(depthHandle);
            }
        }

        if ((!sceneColorTexture || !gbufferDepthTexture) && context.SharedResources)
        {
            if (!sceneColorTexture)
            {
                sceneColorTexture = context.SharedResources->GetTexturePtr("SceneColor");
            }

            if (!gbufferDepthTexture)
            {
                gbufferDepthTexture = context.SharedResources->GetTexturePtr("GBuffer_Depth");
            }
        }

        if (!sceneColorTexture || !gbufferDepthTexture)
        {
            return;
        }

        if (!PrepareTransparentResources(sceneColorTexture->GetWidth(),
                                         sceneColorTexture->GetHeight(),
                                         sceneColorTexture,
                                         gbufferDepthTexture,
                                         true))
        {
            return;
        }

        Container::TSharedPtr<Container::VariableArray<DrawCommand>> reactiveCommands;
        if (m_bReactiveDeclared && m_ReactiveTargetBinder.Prepare(resources))
        {
            // 宣言後に描画を見送った場合も、最初の書き手のゼロクリアは実行する。
            reactiveCommands = MakeShared<Container::VariableArray<DrawCommand>>();
        }

        RegisterTransparentBridge(context, sceneColorTexture, gbufferDepthTexture);
        ExecuteTransparentCommands(context, true,
                                   m_SkyAtmosphereRadianceHandle.IsValid()
                                       ? resources.GetTexture(m_SkyAtmosphereRadianceHandle) : RHI::TexturePtr{},
                                   reactiveCommands);
        if (reactiveCommands)
        {
            context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(
                m_ReactiveTargetBinder.GetRenderPass(),
                m_ReactiveTargetBinder.GetFramebuffer(),
                reactiveCommands,
                context.GetActiveLocalViewport(),
                context.GetActiveLocalScissor(),
                context.Resources.Meshes));
        }
    }

    void ForwardPass::Execute(ViewRenderContext& context)
    {
        if (!context.CommandList || !m_SceneRenderer)
        {
            return;
        }

        if (m_bTransparentOnly)
        {
            RegisterTransparentBridge(context, m_SceneColorTexture, m_GBufferDepthTexture);
            ExecuteTransparentCommands(context, false, RHI::TexturePtr{});
            return;
        }

        const DrawCommandView drawCommands = context.GetActiveDrawCommands();

        if (m_bRegisterOutputs && context.SharedResources)
        {
            if (m_ColorTexture)
            {
                context.SharedResources->RegisterTexture("SceneColor", m_ColorTexture);
            }

            if (m_DepthTexture)
            {
                context.SharedResources->RegisterTexture("SceneDepth", m_DepthTexture);
            }
        }

        if (drawCommands.empty())
        {
            return;
        }

        if (context.bRenderPassActive)
        {
            m_SceneRenderer->ExecuteDrawCommands(drawCommands, context.CommandList);
            return;
        }

        // 単独フォワードパイプラインのFrameCommand化は未移行。
    }

    bool ForwardPass::CreateTransparentFramebuffer(uint32_t width, uint32_t height)
    {
        try
        {
            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = m_ForwardRenderPass;
            framebufferDesc.colorTargets.push_back(m_SceneColorTexture);
            framebufferDesc.depthStencilTarget = m_GBufferDepthTexture;
            framebufferDesc.width = width;
            framebufferDesc.height = height;
            m_ForwardFramebuffer = m_Device->CreateFramebuffer(framebufferDesc);
        }
        catch (...)
        {
            // 準備と描画が別々に呼ばれても、古い描画先を使わせない。
            m_ForwardFramebuffer.reset();
        }
        if (!m_ForwardFramebuffer)
        {
            NORVES_LOG_ERROR("ForwardPass", "半透明描画用のフレームバッファを作れませんでした");
            return false;
        }
        return true;
    }

    bool ForwardPass::CreateTransparentResources(const RenderPassSignature& signature)
    {
        if (!m_Device ||
            !m_ShaderManager ||
            !m_SceneColorTexture ||
            !m_GBufferDepthTexture ||
            !m_TransparentVertexShader ||
            !m_TransparentFragmentShader ||
            !m_WorldBoardVertexShader ||
            !m_WorldBoardFragmentShader)
        {
            return false;
        }

        m_ForwardFramebuffer.reset();
        m_TransparentPipeline.reset();
        m_WorldBoardPipeline.reset();
        m_RibbonTrailRenderer.Shutdown();
        m_ForwardRenderPass.reset();
        m_RibbonTrailRenderPass.reset();
        m_TransparentRenderPassSignature = {};

        RHI::RenderPassDesc renderPassDesc;

        RHI::AttachmentDesc colorAttachment;
        colorAttachment.format = signature.SceneColor.Format;
        colorAttachment.isDepthStencil = false;
        colorAttachment.clear = false;
        colorAttachment.loadOp = signature.SceneColor.LoadOp;
        colorAttachment.storeOp = signature.SceneColor.StoreOp;
        colorAttachment.initialState = signature.SceneColor.InitialState;
        colorAttachment.finalState = signature.SceneColor.FinalState;
        renderPassDesc.colorAttachments.push_back(colorAttachment);

        renderPassDesc.hasDepthStencil = true;
        renderPassDesc.depthStencilAttachment.format = signature.Depth.Format;
        renderPassDesc.depthStencilAttachment.isDepthStencil = true;
        renderPassDesc.depthStencilAttachment.clear = false;
        renderPassDesc.depthStencilAttachment.loadOp = signature.Depth.LoadOp;
        renderPassDesc.depthStencilAttachment.storeOp = signature.Depth.StoreOp;
        renderPassDesc.depthStencilAttachment.initialState = signature.Depth.InitialState;
        renderPassDesc.depthStencilAttachment.finalState = signature.Depth.FinalState;

        m_ForwardRenderPass = m_Device->CreateRenderPass(renderPassDesc);
        if (!m_ForwardRenderPass)
        {
            NORVES_LOG_ERROR("ForwardPass", "Failed to create transparent forward render pass");
            return false;
        }

        // 半透明の描画が終わった状態から始め、同じ状態へ戻して後の段の前提を保つ。
        // 的の形式と構成は元のパスから写し、互換なフレームバッファを共用する。
        RHI::RenderPassDesc ribbonRenderPassDesc = renderPassDesc;
        for (RHI::AttachmentDesc& attachment : ribbonRenderPassDesc.colorAttachments)
        {
            attachment.clear = false;
            attachment.loadOp = RHI::AttachmentLoadOp::Load;
            attachment.storeOp = RHI::AttachmentStoreOp::Store;
            attachment.initialState = attachment.finalState;
        }
        ribbonRenderPassDesc.depthStencilAttachment.clear = false;
        ribbonRenderPassDesc.depthStencilAttachment.loadOp = RHI::AttachmentLoadOp::Load;
        ribbonRenderPassDesc.depthStencilAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        ribbonRenderPassDesc.depthStencilAttachment.initialState =
            ribbonRenderPassDesc.depthStencilAttachment.finalState;
        m_RibbonTrailRenderPass = m_Device->CreateRenderPass(ribbonRenderPassDesc);
        if (!m_RibbonTrailRenderPass)
        {
            NORVES_LOG_ERROR("ForwardPass", "帯のレンダーパスを作れませんでした");
            return false;
        }

        if (!CreateTransparentFramebuffer(signature.SceneColor.Width, signature.SceneColor.Height))
        {
            return false;
        }

        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_TransparentVertexShader;
        pipelineDesc.pixelShader = m_TransparentFragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

        RHI::VertexBindingDesc vertexBinding;
        vertexBinding.binding = 0;
        vertexBinding.stride = sizeof(Mesh3DVertex);
        vertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        pipelineDesc.vertexBindings.push_back(vertexBinding);

        RHI::VertexAttributeDesc positionAttribute;
        positionAttribute.location = 0;
        positionAttribute.binding = 0;
        positionAttribute.format = RHI::Format::R32G32B32_FLOAT;
        positionAttribute.offset = 0;
        pipelineDesc.vertexAttributes.push_back(positionAttribute);

        RHI::VertexAttributeDesc normalAttribute;
        normalAttribute.location = 1;
        normalAttribute.binding = 0;
        normalAttribute.format = RHI::Format::R32G32B32_FLOAT;
        normalAttribute.offset = sizeof(float) * 3;
        pipelineDesc.vertexAttributes.push_back(normalAttribute);

        RHI::VertexAttributeDesc texCoordAttribute;
        texCoordAttribute.location = 2;
        texCoordAttribute.binding = 0;
        texCoordAttribute.format = RHI::Format::R32G32_FLOAT;
        texCoordAttribute.offset = sizeof(float) * 6;
        pipelineDesc.vertexAttributes.push_back(texCoordAttribute);

        pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;

        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = false;
        pipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOp();

        RHI::BlendAttachmentDesc blendAttachment;
        blendAttachment.blendEnable = true;
        blendAttachment.srcColorBlendFactor = RHI::BlendFactor::SrcAlpha;
        blendAttachment.dstColorBlendFactor = RHI::BlendFactor::InvSrcAlpha;
        blendAttachment.colorBlendOp = RHI::BlendOp::Add;
        blendAttachment.srcAlphaBlendFactor = RHI::BlendFactor::One;
        blendAttachment.dstAlphaBlendFactor = RHI::BlendFactor::InvSrcAlpha;
        blendAttachment.alphaBlendOp = RHI::BlendOp::Add;
        blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
        pipelineDesc.blendState.attachments.push_back(blendAttachment);

        pipelineDesc.renderPass = m_ForwardRenderPass;

        RHI::DescriptorSetDesc descriptorSetDesc;

        RHI::DescriptorBinding uboBinding;
        uboBinding.binding = 0;
        uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
        uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
        descriptorSetDesc.bindings.push_back(uboBinding);

        for (uint32_t binding = 1; binding <= 6; ++binding)
        {
            RHI::DescriptorBinding textureBinding;
            textureBinding.binding = binding;
            textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            textureBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(textureBinding);
        }

        RHI::DescriptorBinding instanceBinding;
        instanceBinding.binding = 7;
        instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
        instanceBinding.stages = RHI::ShaderStage::Vertex;
        descriptorSetDesc.bindings.push_back(instanceBinding);

        RHI::DescriptorBinding lightBufferBinding;
        lightBufferBinding.binding = 8;
        lightBufferBinding.type = RHI::ResourceBindType::StructuredBuffer;
        lightBufferBinding.stages = RHI::ShaderStage::Pixel;
        descriptorSetDesc.bindings.push_back(lightBufferBinding);

        // 9=CSM、10〜13=IBL、14=点光源のキューブシャドウ
        for (uint32_t binding = 9; binding <= 14; ++binding)
        {
            RHI::DescriptorBinding lightingTextureBinding;
            lightingTextureBinding.binding = binding;
            lightingTextureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            lightingTextureBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(lightingTextureBinding);
        }
        if (UsesVirtualTextureFeedbackBinding(m_Device))
        {
            AddVirtualTextureFeedbackBinding(descriptorSetDesc, VirtualTextureFeedbackBindingIndex);
        }

        AddSkyOcclusionBindings(descriptorSetDesc);
        AddHeightFogSkyBinding(descriptorSetDesc, TransparentHeightFogSkyBindingIndex);
        AddEnvironmentBinding(descriptorSetDesc);

        pipelineDesc.descriptorSetLayouts.push_back(descriptorSetDesc);

        m_TransparentPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!m_TransparentPipeline)
        {
            NORVES_LOG_ERROR("ForwardPass", "Failed to create transparent forward pipeline");
            return false;
        }

        // 主のパイプラインの頂点・記述子・ブレンド設定を引き継ぎ、書き込みだけ R に絞る。
        m_ReactivePipeline.reset();
        m_ReactivePipelineDesc = pipelineDesc;
        m_ReactivePipelineDesc.renderPass.reset();
        m_ReactivePipelineDesc.blendState.attachments[0].colorWriteMask = RHI::ColorWriteMask::R;

        RHI::GraphicsPipelineDesc boardPipelineDesc;
        boardPipelineDesc.vertexShader = m_WorldBoardVertexShader;
        boardPipelineDesc.pixelShader = m_WorldBoardFragmentShader;
        boardPipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
        boardPipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        boardPipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        boardPipelineDesc.rasterState.frontFace = RHI::FrontFace::CounterClockwise;
        boardPipelineDesc.rasterState.lineWidth = 1.0f;

        boardPipelineDesc.depthStencilState.depthTestEnable = true;
        boardPipelineDesc.depthStencilState.depthWriteEnable = false;
        boardPipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOp();

        RHI::BlendAttachmentDesc boardBlendAttachment;
        boardBlendAttachment.blendEnable = true;
        boardBlendAttachment.srcColorBlendFactor = RHI::BlendFactor::One;
        boardBlendAttachment.dstColorBlendFactor = RHI::BlendFactor::InvSrcAlpha;
        boardBlendAttachment.colorBlendOp = RHI::BlendOp::Add;
        boardBlendAttachment.srcAlphaBlendFactor = RHI::BlendFactor::One;
        boardBlendAttachment.dstAlphaBlendFactor = RHI::BlendFactor::InvSrcAlpha;
        boardBlendAttachment.alphaBlendOp = RHI::BlendOp::Add;
        boardBlendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
        boardPipelineDesc.blendState.attachments.push_back(boardBlendAttachment);

        boardPipelineDesc.renderPass = m_ForwardRenderPass;
        boardPipelineDesc.descriptorSetLayouts.push_back(MakeWorldBoardDescriptorSetDesc());

        m_WorldBoardPipeline = m_Device->CreateGraphicsPipeline(boardPipelineDesc);
        if (!m_WorldBoardPipeline)
        {
            NORVES_LOG_ERROR("ForwardPass", "Failed to create world-board forward pipeline");
            return false;
        }

        m_WorldBoardReactivePipeline.reset();
        m_WorldBoardReactivePipelineDesc = boardPipelineDesc;
        m_WorldBoardReactivePipelineDesc.renderPass.reset();
        auto& reactiveBlend = m_WorldBoardReactivePipelineDesc.blendState.attachments[0];
        // 赤は 1 を出すので、被覆率を掛けてから既存値 × (1 - 被覆率) に足す。
        reactiveBlend.srcColorBlendFactor = RHI::BlendFactor::SrcAlpha;
        reactiveBlend.colorWriteMask = RHI::ColorWriteMask::R;

        if (!m_RibbonTrailRenderer.Initialize(m_Device, m_ShaderManager, m_RibbonTrailRenderPass))
        {
            return false;
        }

        return true;
    }

    bool ForwardPass::AttachmentPassSettingsEqual(const AttachmentSignature& lhs,
                                                   const AttachmentSignature& rhs) const
    {
        return lhs.Kind == rhs.Kind &&
               lhs.Format == rhs.Format &&
               lhs.LoadOp == rhs.LoadOp &&
               lhs.StoreOp == rhs.StoreOp &&
               lhs.InitialState == rhs.InitialState &&
               lhs.FinalState == rhs.FinalState &&
               lhs.bDepthReadOnly == rhs.bDepthReadOnly;
    }

    bool ForwardPass::AttachmentTargetsEqual(const AttachmentSignature& lhs,
                                              const AttachmentSignature& rhs) const
    {
        return lhs.Target == rhs.Target &&
               lhs.Width == rhs.Width &&
               lhs.Height == rhs.Height;
    }

    ForwardPass::RenderPassSignature ForwardPass::CreateTransparentRenderPassSignature(
        uint32_t width,
        uint32_t height,
        bool bUseRenderGraphInitialStates) const
    {
        RenderPassSignature signature;
        signature.bValid = true;
        signature.SceneColor = {RGAttachmentKind::Color,
                                m_SceneColorTexture ? m_SceneColorTexture->GetFormat() : RHI::Format::UNKNOWN,
                                RHI::AttachmentLoadOp::Load,
                                RHI::AttachmentStoreOp::Store,
                                bUseRenderGraphInitialStates ? RHI::ResourceState::RenderTarget : RHI::ResourceState::ShaderResource,
                                RHI::ResourceState::ShaderResource,
                                m_SceneColorTexture.get(),
                                width,
                                height,
                                false};
        signature.Depth = {RGAttachmentKind::DepthStencil,
                           m_GBufferDepthTexture ? m_GBufferDepthTexture->GetFormat() : RHI::Format::UNKNOWN,
                           RHI::AttachmentLoadOp::Load,
                           RHI::AttachmentStoreOp::Store,
                           RHI::ResourceState::DepthRead,
                           RHI::ResourceState::DepthRead,
                           m_GBufferDepthTexture.get(),
                           width,
                           height,
                           true};
        return signature;
    }

    bool ForwardPass::PrepareTransparentResources(uint32_t width,
                                                  uint32_t height,
                                                  const RHI::TexturePtr& sceneColorTexture,
                                                  const RHI::TexturePtr& gbufferDepthTexture,
                                                  bool bUseRenderGraphInitialStates)
    {
        if (!sceneColorTexture || !gbufferDepthTexture)
        {
            return false;
        }

        m_SceneColorTexture = sceneColorTexture;
        m_GBufferDepthTexture = gbufferDepthTexture;

        const RenderPassSignature signature = CreateTransparentRenderPassSignature(width,
                                                                                   height,
                                                                                   bUseRenderGraphInitialStates);
        const RenderPassSignature& previous = m_TransparentRenderPassSignature;
        const bool bCanReusePasses =
            previous.bValid && m_ForwardRenderPass && m_RibbonTrailRenderPass &&
            m_TransparentPipeline && m_WorldBoardPipeline && m_RibbonTrailRenderer.IsInitialized() &&
            m_ForwardFramebuffer &&
            AttachmentPassSettingsEqual(previous.SceneColor, signature.SceneColor) &&
            AttachmentPassSettingsEqual(previous.Depth, signature.Depth);

        if (bCanReusePasses)
        {
            if (AttachmentTargetsEqual(previous.SceneColor, signature.SceneColor) &&
                AttachmentTargetsEqual(previous.Depth, signature.Depth))
            {
                return true;
            }

            // ビューポートとシザーは描画時に設定するため、描画先と寸法はフレームバッファだけに反映する。
            if (!CreateTransparentFramebuffer(width, height))
            {
                return false;
            }
        }
        else if (!CreateTransparentResources(signature))
        {
            return false;
        }

        m_TransparentRenderPassSignature = signature;
        m_CurrentWidth = width;
        m_CurrentHeight = height;
        m_bTransparentRenderPassUsesRenderGraphInitialStates = bUseRenderGraphInitialStates;
        m_FramebufferSceneColorTexture = sceneColorTexture.get();
        m_FramebufferGBufferDepthTexture = gbufferDepthTexture.get();
        return true;
    }

    void ForwardPass::ExecuteTransparentCommands(
        ViewRenderContext& context,
        bool bUseRenderGraphManagedStates,
        const RHI::TexturePtr& skyRadianceTexture,
        const Container::TSharedPtr<Container::VariableArray<DrawCommand>>& reactiveCommands)
    {
        const DrawCommandView activeTransparentCommands = context.GetActiveTransparentCommands();
        const bool bHasRibbonTrails = context.SnapshotRibbonTrails &&
                                      !context.SnapshotRibbonTrails->IsEmpty() &&
                                      context.CommandList && context.FrameResources;
        if (activeTransparentCommands.empty() && !bHasRibbonTrails)
        {
            if (bUseRenderGraphManagedStates)
            {
                EnqueueEmptyTransparentPass(context);
            }
            return;
        }

        if (!m_ForwardRenderPass ||
            !m_ForwardFramebuffer ||
            !m_TransparentPipeline ||
            !m_WorldBoardPipeline ||
            (bHasRibbonTrails && (!m_RibbonTrailRenderPass || !m_RibbonTrailRenderer.IsInitialized())) ||
            (!context.InstanceDataBuffer && !activeTransparentCommands.empty()))
        {
            if (bUseRenderGraphManagedStates)
            {
                EnqueueEmptyTransparentPass(context);
            }
            return;
        }

        // 帯だけのフレームにはメッシュや板のインスタンスのバッファは要らない。
        const uint64_t instanceDataSize64 = context.InstanceDataBuffer ? context.InstanceDataBuffer->GetSize() : 0;
        if (instanceDataSize64 == 0 && !activeTransparentCommands.empty())
        {
            if (bUseRenderGraphManagedStates)
            {
                EnqueueEmptyTransparentPass(context);
            }
            return;
        }

        bool bHasReadyFlipbook = false;
        bool bHasPhysicalMeshCommand = false;
        for (const DrawCommand& command : activeTransparentCommands)
        {
            if (command.Draw.PayloadKind != DrawPayloadKind::Board)
            {
                bHasPhysicalMeshCommand = true;
            }
            else if (GetReadyBoardFlipbook(context, command.Draw))
            {
                bHasReadyFlipbook = true;
            }
            if (bHasPhysicalMeshCommand &&
                (bHasReadyFlipbook || !context.SnapshotScene || context.SnapshotScene->GpuParticles.Flipbooks.empty()))
            {
                break;
            }
        }

        if (reactiveCommands)
        {
            const RHI::RenderPassPtr renderPass = m_ReactiveTargetBinder.GetRenderPass();
            const auto preparePipeline = [&](RHI::PipelinePtr& pipeline, RHI::GraphicsPipelineDesc& desc)
            {
                if (!pipeline || desc.renderPass != renderPass)
                {
                    desc.renderPass = renderPass;
                    pipeline = m_Device->CreateGraphicsPipeline(desc);
                    if (!pipeline)
                    {
                        NORVES_LOG_ERROR("ForwardPass", "反応マスクのパイプラインを作れませんでした");
                    }
                }
            };
            if (bHasPhysicalMeshCommand)
            {
                preparePipeline(m_ReactivePipeline, m_ReactivePipelineDesc);
            }
            if (bHasReadyFlipbook)
            {
                preparePipeline(m_WorldBoardReactivePipeline, m_WorldBoardReactivePipelineDesc);
            }
        }

        // 板だけのビューでも今のフレームの拡散 IBL を使える。メッシュ専用の光源バッファは要らない。
        const PhysicalLightingResources& published = context.PhysicalLighting;
        const bool bCurrentLighting = context.CurrentViewport && context.CurrentViewport->HasDrawableExtent() &&
            context.CurrentViewport->ViewId != UINT32_MAX && context.CurrentViewport->ViewportId != UINT32_MAX &&
            published.Matches(context.FrameNumber, context.CurrentViewport->ViewId, context.CurrentViewport->ViewportId) &&
            published.bLightingPublished;
        const bool bBoardIblReady = bHasReadyFlipbook && bCurrentLighting && published.bIBLEnabled &&
            published.DiffuseIrradianceTexture && published.DiffuseIrradianceSampler &&
            std::isfinite(published.IBLIntensity) && published.IBLIntensity > 0.0f;

        PhysicalLightingResources physicalLighting;
        bool bShadowSamplingReady = false;
        if (bHasPhysicalMeshCommand)
        {
            const uint64_t requiredLightBytes =
                static_cast<uint64_t>(published.LogicalLightCount) * sizeof(GPULightData);
            bool bCascadedMatricesFinite = true;
            for (uint32_t cascadeIndex = 0u;
                 cascadeIndex < PhysicalLightingShadowCascadeCount;
                 ++cascadeIndex)
            {
                for (uint32_t matrixIndex = 0u; matrixIndex < 16u; ++matrixIndex)
                {
                    bCascadedMatricesFinite = bCascadedMatricesFinite &&
                        std::isfinite(published.CascadedShadow.View[cascadeIndex][matrixIndex]) &&
                        std::isfinite(published.CascadedShadow.Projection[cascadeIndex][matrixIndex]);
                }
            }
            bool bCascadedSplitsValid = true;
            for (uint32_t splitIndex = 0u;
                 splitIndex < PhysicalLightingShadowSplitCount;
                 ++splitIndex)
            {
                bCascadedSplitsValid = bCascadedSplitsValid &&
                    std::isfinite(published.CascadedShadow.SplitDistances[splitIndex]) &&
                    (splitIndex == 0u ||
                     published.CascadedShadow.SplitDistances[splitIndex] >
                         published.CascadedShadow.SplitDistances[splitIndex - 1u]);
            }
            bShadowSamplingReady =
                published.bShadowPublished && published.ShadowMapTexture &&
                published.ShadowSampler &&
                published.ShadowMapTexture->GetArraySize() == PhysicalLightingShadowCascadeCount &&
                published.CascadedShadow.bEnabled &&
                published.CascadedShadow.CascadeCount == PhysicalLightingShadowCascadeCount &&
                bCascadedMatricesFinite && bCascadedSplitsValid;
            const bool bPhysicalLightingReady =
                bCurrentLighting && published.LightBuffer &&
                published.EnvironmentRadianceTexture && published.EnvironmentRadianceSampler &&
                published.DiffuseIrradianceTexture && published.DiffuseIrradianceSampler &&
                published.PrefilteredSpecularTexture && published.PrefilteredSpecularSampler &&
                published.DfgLutTexture && published.DfgLutSampler &&
                published.PrefilteredSpecularMipLevels > 0u &&
                std::isfinite(published.IBLIntensity) && published.IBLIntensity >= 0.0f &&
                requiredLightBytes <= static_cast<uint64_t>(published.LightBufferSizeBytes) &&
                static_cast<uint64_t>(published.LightBufferOffset) + published.LightBufferSizeBytes <=
                    published.LightBuffer->GetSize();
            if (!bPhysicalLightingReady)
            {
                NORVES_LOG_ERROR("ForwardPass", "半透明メッシュの照明データが不足しています");
                if (!bHasReadyFlipbook)
                {
                    if (bUseRenderGraphManagedStates)
                    {
                        EnqueueEmptyTransparentPass(context);
                    }
                    return;
                }
                // メッシュの照明が揃わなくても連番画像は描ける。
                bShadowSamplingReady = false;
            }
            else
            {
                physicalLighting = published;
            }
        }

        auto* materials = context.Resources.Materials;
        auto* textures = context.Resources.Textures;
        auto* meshes = context.Resources.Meshes;

        CameraViewConstants cameraConstants;
        float cameraPosition[4] = {0.0f, 1.5f, 4.0f, 1.0f};
        float cameraForward[4] = {0.0f, 0.0f, -1.0f, 0.0f};
        float cameraRight[4] = {1.0f, 0.0f, 0.0f, 0.0f};
        float cameraUp[4] = {0.0f, 1.0f, 0.0f, 0.0f};

        const CameraProxy *activeCamera = context.GetActiveCamera();
        if (activeCamera)
        {
            cameraConstants =
                CameraViewConstants::BuildForDevice(*activeCamera, context.GetActiveAspectRatio(), context.Device);
            cameraConstants.CopyCameraPosition(cameraPosition);
            const float forwardLengthSquared =
                activeCamera->ForwardX * activeCamera->ForwardX +
                activeCamera->ForwardY * activeCamera->ForwardY +
                activeCamera->ForwardZ * activeCamera->ForwardZ;
            if (std::isfinite(forwardLengthSquared) && forwardLengthSquared > 1.0e-10f)
            {
                const float inverseForwardLength = 1.0f / std::sqrt(forwardLengthSquared);
                if (std::isfinite(inverseForwardLength))
                {
                    cameraForward[0] = activeCamera->ForwardX * inverseForwardLength;
                    cameraForward[1] = activeCamera->ForwardY * inverseForwardLength;
                    cameraForward[2] = activeCamera->ForwardZ * inverseForwardLength;
                }
            }
            cameraRight[0] = activeCamera->RightX;
            cameraRight[1] = activeCamera->RightY;
            cameraRight[2] = activeCamera->RightZ;
            cameraUp[0] = activeCamera->UpX;
            cameraUp[1] = activeCamera->UpY;
            cameraUp[2] = activeCamera->UpZ;
        }

        float viewData[16];
        float projectionData[16];
        cameraConstants.CopyShaderView(viewData);
        cameraConstants.CopyShaderProjection(projectionData);

        const uint32_t instanceDataSize = instanceDataSize64 > 0xFFFFFFFFull
                                              ? 0xFFFFFFFFu
                                              : static_cast<uint32_t>(instanceDataSize64);

        const DebugViewMode activeDebugMode = context.GetActiveDebugMode();
        const uint32_t activeDebugModeValue = static_cast<uint32_t>(activeDebugMode);
        const bool bApplySceneColorPreExposure =
            activeDebugMode == DebugViewMode::Normal ||
            activeDebugModeValue == 252u ||
            activeDebugModeValue == 253u ||
            activeDebugModeValue == 254u;
        const float sceneColorPreExposure =
            activeCamera && bApplySceneColorPreExposure ? activeCamera->PreExposure : 1.0f;

        // VT の要求を書く先（このフレームのバッファ。対応しないデバイスでは null で、シェーダーに binding は入らない）
        const TextureResources::VirtualTextureFeedbackTarget feedbackTarget =
            textures ? textures->GetVirtualTextureFeedbackTarget() : TextureResources::VirtualTextureFeedbackTarget{};

        // 高さフォグ（体積の霧と同じ式）。空の LUT が無いときは黒の 1×1 を結び、シェーダーは予備の霧の色を使う。
        // 通常の表示（プリエクスポージャを掛ける表示）だけで掛け、ほかのデバッグ表示では密度 0 で今と同じ色にする。
        const bool bHeightFogSkyRadianceAvailable = static_cast<bool>(skyRadianceTexture);
        const RHI::TexturePtr heightFogSkyTexture =
            bHeightFogSkyRadianceAvailable ? skyRadianceTexture : m_DefaultBlackTexture;
        GPUHeightFogParams heightFogParams{};
        if (activeCamera && bApplySceneColorPreExposure)
        {
            heightFogParams = BuildHeightFogGpuParams(context, *activeCamera, bHeightFogSkyRadianceAvailable);
        }

        GPULocalFogParams localFogParams{};
        if (context.SnapshotScene && !context.SnapshotScene->LocalFogVolumes.empty())
        {
            localFogParams = BuildLocalFogGpuParams(
                context.SnapshotScene->LocalFogVolumes.data(),
                static_cast<uint32_t>(context.SnapshotScene->LocalFogVolumes.size()),
                context.Wind, WindClockSeconds(context.ExtensionFrame.GameTotalTime));
        }

        WorldBoardForwardUBO worldBoardFrameUBO{};
        std::memcpy(worldBoardFrameUBO.view, viewData, sizeof(viewData));
        std::memcpy(worldBoardFrameUBO.projection, projectionData, sizeof(projectionData));
        std::memcpy(worldBoardFrameUBO.cameraPosition, cameraPosition, sizeof(cameraPosition));
        std::memcpy(worldBoardFrameUBO.cameraRight, cameraRight, sizeof(cameraRight));
        std::memcpy(worldBoardFrameUBO.cameraUp, cameraUp, sizeof(cameraUp));
        worldBoardFrameUBO.sceneColorParams[0] = sceneColorPreExposure;
        worldBoardFrameUBO.heightFog = heightFogParams;
        worldBoardFrameUBO.localFog = localFogParams;

        TransparentForwardUBO transparentFrameTemplate{};
        InitializeSafeTransparentShadowParams(transparentFrameTemplate);
        std::memcpy(transparentFrameTemplate.view, viewData, sizeof(viewData));
        std::memcpy(transparentFrameTemplate.projection, projectionData, sizeof(projectionData));
        std::memcpy(transparentFrameTemplate.cameraPosition, cameraPosition, sizeof(cameraPosition));
        std::memcpy(transparentFrameTemplate.cameraForward, cameraForward, sizeof(cameraForward));
        transparentFrameTemplate.sceneColorParams[0] = sceneColorPreExposure;
        transparentFrameTemplate.sceneColorParams[2] = -1.0f;
        transparentFrameTemplate.heightFog = heightFogParams;
        transparentFrameTemplate.localFog = localFogParams;
        std::memcpy(transparentFrameTemplate.lightView,
                    physicalLighting.CascadedShadow.View,
                    sizeof(transparentFrameTemplate.lightView));
        std::memcpy(transparentFrameTemplate.lightProjection,
                    physicalLighting.CascadedShadow.Projection,
                    sizeof(transparentFrameTemplate.lightProjection));
        std::memcpy(transparentFrameTemplate.shadowSplitDistances,
                    physicalLighting.CascadedShadow.SplitDistances,
                    sizeof(float) * PhysicalLightingShadowSplitCount);
        transparentFrameTemplate.cascadeCount =
            bShadowSamplingReady ? PhysicalLightingShadowCascadeCount : 0u;
        transparentFrameTemplate.lightCount = physicalLighting.LogicalLightCount;
        transparentFrameTemplate.bShadowEnabled =
            bShadowSamplingReady ? 1u : 0u;
        transparentFrameTemplate.bIBLEnabled = physicalLighting.bIBLEnabled ? 1u : 0u;
        transparentFrameTemplate.prefilteredSpecularMipLevels =
            physicalLighting.PrefilteredSpecularMipLevels;
        transparentFrameTemplate.iblIntensity = physicalLighting.IBLIntensity;
        transparentFrameTemplate.staticEnvironmentMaxRadiance = physicalLighting.StaticEnvironmentMaxRadiance;

        const auto& skyOcclusion = context.SkyOcclusion;
        const bool bSkyOcclusionPublished = skyOcclusion.bSnapshotEnabled && skyOcclusion.bValid &&
            skyOcclusion.VisibilityTexture && skyOcclusion.AuxTexture;
        const bool bValidationMode = activeDebugModeValue >= 246u && activeDebugModeValue <= 255u;
        if (!bValidationMode && bSkyOcclusionPublished)
        {
            transparentFrameTemplate.skyOcclusionInfo[0] = 1u;
            transparentFrameTemplate.skyOcclusionInfo[1] = skyOcclusion.LevelCount;
            transparentFrameTemplate.skyOcclusionInfo[2] = skyOcclusion.Resolution;
            transparentFrameTemplate.skyOcclusionInfo[3] = std::bit_cast<uint32_t>(skyOcclusion.Parameters.MaxHorizonMeters);
            transparentFrameTemplate.skyOcclusionParams[0] = skyOcclusion.Parameters.Strength;
            transparentFrameTemplate.skyOcclusionParams[1] = skyOcclusion.Parameters.DiffuseExponent;
            transparentFrameTemplate.skyOcclusionParams[2] = skyOcclusion.Parameters.GroundHeightMeters;
            transparentFrameTemplate.skyOcclusionParams[3] = skyOcclusion.Parameters.SpecularStrength;
            for (uint32_t level = 0u; level < skyOcclusion.LevelCount && level < 4u; ++level)
            {
                transparentFrameTemplate.skyOcclusionWindowOrigin[level][0] = skyOcclusion.WindowOrigin[level][0];
                transparentFrameTemplate.skyOcclusionWindowOrigin[level][1] = skyOcclusion.WindowOrigin[level][1];
                transparentFrameTemplate.skyOcclusionTexelMeters[level] = skyOcclusion.TexelMeters[level];
            }
        }
        const RHI::SamplerPtr skyOcclusionSampler = bSkyOcclusionPublished && skyOcclusion.Sampler
            ? skyOcclusion.Sampler : m_DefaultLinearSampler;

        const FrameUploadAllocation environmentConstants = AcquireEnvironmentConstants(context);

        // 同じ番号の板と反応マスクで画像と再生定数を共有する。番号なしの全ゼロ定数も一度だけ借りる。
        WorldBoardFlipbook noFlipbook;
        Container::VariableArray<WorldBoardFlipbook> flipbooks;
        ParticleFlipbookLighting flipbookLighting;
        if (bHasReadyFlipbook)
        {
            flipbooks.resize(context.SnapshotScene->GpuParticles.Flipbooks.size());
            flipbookLighting = BuildSceneParticleFlipbookLighting(
                context.SnapshotScene, context.SnapshotLightProxies, bBoardIblReady ? published.IBLIntensity : 0.0f);
        }

        auto transparentCommands = MakeShared<Container::VariableArray<DrawCommand>>();
        transparentCommands->reserve(activeTransparentCommands.size());

        for (const DrawCommand& cmd : activeTransparentCommands)
        {
            if (cmd.Draw.PayloadKind == DrawPayloadKind::Board)
            {
                // インポスターは ImpostorGBufferPass が GBuffer へ書く。
                if (cmd.Draw.BoardSubtype == BoardRenderSubtype::Impostor)
                {
                    continue;
                }

                const bool bFlipbook = cmd.Draw.ParticleFlipbookIndex != kInvalidParticleFlipbook;
                const WorldBoardFlipbook* bindings = &noFlipbook;
                RHI::TexturePtr boardTexture;
                if (bFlipbook)
                {
                    const auto* frame = GetReadyBoardFlipbook(context, cmd.Draw);
                    if (!frame)
                    {
                        continue;
                    }
                    auto& entry = flipbooks[cmd.Draw.ParticleFlipbookIndex];
                    if (!entry.bPrepared)
                    {
                        entry.Prepare(context, *frame, flipbookLighting);
                    }
                    bindings = &entry;
                    boardTexture = entry.Texture;
                }
                else
                {
                    if (!noFlipbook.Constants)
                    {
                        noFlipbook.Upload(context, {});
                    }
                    if (textures && cmd.Draw.Texture.IsValid())
                    {
                        boardTexture = textures->GetRHITexturePtr(cmd.Draw.Texture);
                    }
                    if (!boardTexture)
                    {
                        boardTexture = m_DefaultWhiteTexture;
                    }
                }
                if (!bindings->Constants)
                {
                    continue;
                }

                const auto bindBoard = [&](const RHI::DescriptorSetPtr& set)
                {
                    set->BindTexture(1, boardTexture);
                    set->BindSampler(1, bFlipbook ? m_FlipbookSampler : m_DefaultLinearSampler);
                    set->BindTexture(WorldBoardHeightFogSkyBindingIndex, heightFogSkyTexture);
                    set->BindSampler(WorldBoardHeightFogSkyBindingIndex, m_SkyRadianceSampler);
                    set->BindTexture(3, bindings->Motion ? bindings->Motion : m_DefaultBlackTexture);
                    set->BindSampler(3, m_FlipbookSampler);
                    set->BindConstantBuffer(4, bindings->Constants, bindings->Offset, sizeof(GpuParticleFlipbookParams));
                    set->BindTexture(5, bFlipbook && bBoardIblReady ? published.DiffuseIrradianceTexture : m_DefaultBlackTexture);
                    set->BindSampler(5, m_FlipbookSampler);
                    set->BindStorageBuffer(7, context.InstanceDataBuffer, 0, instanceDataSize);
                    set->Update();
                };

                auto allocation = m_WorldBoardUniformAllocator.Allocate(context.FrameResources);
                if (!allocation.IsValid())
                {
                    NORVES_LOG_WARNING("ForwardPass", "板の描画定数を確保できないため、残りの描画を省きます");
                    break;
                }
                allocation.Write(&worldBoardFrameUBO, sizeof(WorldBoardForwardUBO));
                bindBoard(allocation.DescriptorSet);
                DrawCommand drawCommand = cmd;
                drawCommand.Pipeline = m_WorldBoardPipeline;
                drawCommand.DescriptorSet = allocation.DescriptorSet;
                drawCommand.DescriptorSetSlot = 0;
                transparentCommands->push_back(drawCommand);

                if (bFlipbook && reactiveCommands && m_WorldBoardReactivePipeline)
                {
                    auto reactiveAllocation = m_WorldBoardUniformAllocator.Allocate(context.FrameResources);
                    if (!reactiveAllocation.IsValid())
                    {
                        NORVES_LOG_WARNING("ForwardPass", "板の反応マスクの描画定数を確保できませんでした");
                        continue;
                    }
                    WorldBoardForwardUBO reactiveUBO = worldBoardFrameUBO;
                    reactiveUBO.sceneColorParams[1] = 1.0f;
                    reactiveAllocation.Write(&reactiveUBO, sizeof(reactiveUBO));
                    bindBoard(reactiveAllocation.DescriptorSet);
                    drawCommand.Pipeline = m_WorldBoardReactivePipeline;
                    drawCommand.DescriptorSet = reactiveAllocation.DescriptorSet;
                    reactiveCommands->push_back(drawCommand);
                }
                continue;
            }

            if (!physicalLighting.bLightingPublished || !materials || !textures || !meshes)
            {
                continue;
            }

            auto allocation = m_UniformAllocator.Allocate(context.FrameResources);
            if (!allocation.UniformBuffer)
            {
                NORVES_LOG_WARNING("ForwardPass",
                                   "Transparent UBO allocation failed, skipping remaining objects");
                break;
            }

            TransparentForwardUBO uboData = transparentFrameTemplate;

            TextureHandle matAlbedo;
            TextureHandle matNormal;
            TextureHandle matMetallic;
            TextureHandle matRoughness;
            TextureHandle matAO;
            TextureHandle matORM;
            TextureHandle matHeight;
            bool bMatNormalTwoChannel = false;
            bool bWritesReactive = false;

            if (cmd.Draw.MaterialHandle.IsValid())
            {
                const MaterialResourceData* materialData = materials->GetData(cmd.Draw.MaterialHandle);
                if (materialData)
                {
                    matAlbedo = materialData->AlbedoTexture;
                    matNormal = materialData->NormalTexture;
                    matMetallic = materialData->MetallicTexture;
                    matRoughness = materialData->RoughnessTexture;
                    matAO = materialData->AOTexture;
                    matORM = materialData->ORMTexture;
                    matHeight = materialData->HeightTexture;
                    bMatNormalTwoChannel = materialData->bNormalTwoChannel;
                    bWritesReactive = materialData->bWritesReactive;
                    uboData.emissiveColor[0] = materialData->EmissiveColor[0];
                    uboData.emissiveColor[1] = materialData->EmissiveColor[1];
                    uboData.emissiveColor[2] = materialData->EmissiveColor[2];
                    uboData.emissiveColor[3] = materialData->EmissiveLuminanceNits;
                    uboData.pomParams[0] = materialData->HeightScale;
                    uboData.sceneColorParams[2] = materialData->ShadingParams[ShadingParamP0];
                }
            }
            uboData.pomParams[1] = matHeight.IsValid() ? 1.0f : 0.0f;

            auto resolveTexture = [&](TextureHandle handle, const RHI::TexturePtr& defaultTexture) -> RHI::TexturePtr
            {
                if (handle.IsValid())
                {
                    RHI::TexturePtr texture = textures->GetRHITexturePtr(handle);
                    if (texture)
                    {
                        return texture;
                    }
                }

                return defaultTexture;
            };

            // ORM は metallic の枠に張り、シェーダーへフラグで伝える（descriptor の binding は増やさない）。
            // texture が解決できないときは別々の枠（既定値）の経路へ落とす。
            const RHI::TexturePtr ormTexture = resolveTexture(matORM, nullptr);
            uboData.pomParams[2] = ormTexture ? 1.0f : 0.0f;
            uboData.pomParams[3] = bMatNormalTwoChannel ? 1.0f : 0.0f;

            const RHI::TexturePtr albedoTexture = resolveTexture(matAlbedo, m_DefaultWhiteTexture);
            const RHI::TexturePtr normalTexture = resolveTexture(matNormal, m_DefaultFlatNormalTexture);
            const RHI::TexturePtr metallicTexture =
                ormTexture ? ormTexture : resolveTexture(matMetallic, m_DefaultBlackTexture);
            const RHI::TexturePtr roughnessTexture =
                ormTexture ? ormTexture : resolveTexture(matRoughness, m_DefaultMidGrayTexture);
            const RHI::TexturePtr aoTexture = ormTexture ? ormTexture : resolveTexture(matAO, m_DefaultWhiteTexture);
            const RHI::TexturePtr heightTexture = resolveTexture(matHeight, m_DefaultBlackTexture);

            // 張るテクスチャに sparse（VT）が1枚でもあれば、シェーダーは常駐しないタイルを読まず粗いミップへ逃げる。
            uboData.bVirtualTexture =
                AnySparseTexture(albedoTexture, normalTexture, metallicTexture, roughnessTexture, aoTexture,
                                 heightTexture) ? 1u : 0u;
            // アルベドが VT のとき、シェーダーがこのフレームの要求を書く
            uboData.virtualTextureFeedbackParam =
                ResolveVirtualTextureFeedbackParam(textures, matAlbedo, albedoTexture.get(), feedbackTarget);
            // 法線・ORM・高さも VT のとき、それぞれの表の番号で要求を書く（ORM の枠は metallic に張ったテクスチャ）
            uboData.virtualTextureFeedbackNormalParam =
                ResolveVirtualTextureFeedbackParam(textures, matNormal, normalTexture.get(), feedbackTarget);
            uboData.virtualTextureFeedbackOrmParam =
                ResolveVirtualTextureFeedbackParam(textures, matORM, ormTexture.get(), feedbackTarget);
            uboData.virtualTextureFeedbackHeightParam =
                ResolveVirtualTextureFeedbackParam(textures, matHeight, heightTexture.get(), feedbackTarget);
            allocation.Write(&uboData, sizeof(TransparentForwardUBO));

            auto bindDescriptorSet = [&](const RHI::DescriptorSetPtr& descriptorSet)
            {
                descriptorSet->BindTexture(1, albedoTexture);
                descriptorSet->BindSampler(1, m_DefaultLinearSampler);
                descriptorSet->BindTexture(2, normalTexture);
                descriptorSet->BindSampler(2, m_DefaultLinearSampler);
                descriptorSet->BindTexture(3, metallicTexture);
                descriptorSet->BindSampler(3, m_DefaultLinearSampler);
                descriptorSet->BindTexture(4, roughnessTexture);
                descriptorSet->BindSampler(4, m_DefaultLinearSampler);
                descriptorSet->BindTexture(5, aoTexture);
                descriptorSet->BindSampler(5, m_DefaultLinearSampler);
                descriptorSet->BindTexture(6, heightTexture);
                descriptorSet->BindSampler(6, m_DefaultLinearSampler);
                descriptorSet->BindStorageBuffer(7,
                                                            context.InstanceDataBuffer,
                                                            0,
                                                            instanceDataSize);
                descriptorSet->BindStorageBuffer(8,
                                                            physicalLighting.LightBuffer,
                                                            physicalLighting.LightBufferOffset,
                                                            physicalLighting.LightBufferSizeBytes);
                const bool bShadowTextureIsArray =
                    physicalLighting.ShadowMapTexture &&
                    physicalLighting.ShadowMapTexture->GetArraySize() ==
                        PhysicalLightingShadowCascadeCount;
                descriptorSet->BindTexture(
                    9,
                    bShadowTextureIsArray ? physicalLighting.ShadowMapTexture :
                                            m_DefaultShadowMapArrayTexture);
                descriptorSet->BindSampler(
                    9,
                    bShadowTextureIsArray && physicalLighting.ShadowSampler ?
                        physicalLighting.ShadowSampler : m_DefaultLinearSampler);
                descriptorSet->BindTexture(10, physicalLighting.EnvironmentRadianceTexture);
                descriptorSet->BindSampler(10, physicalLighting.EnvironmentRadianceSampler);
                descriptorSet->BindTexture(11, physicalLighting.DiffuseIrradianceTexture);
                descriptorSet->BindSampler(11, physicalLighting.DiffuseIrradianceSampler);
                descriptorSet->BindTexture(12, physicalLighting.PrefilteredSpecularTexture);
                descriptorSet->BindSampler(12, physicalLighting.PrefilteredSpecularSampler);
                descriptorSet->BindTexture(13, physicalLighting.DfgLutTexture);
                descriptorSet->BindSampler(13, physicalLighting.DfgLutSampler);
                const bool bPointShadowCubesPublished =
                    physicalLighting.PointShadowCubeTexture && physicalLighting.PointShadowCubeSampler;
                descriptorSet->BindTexture(
                    14,
                    bPointShadowCubesPublished ? physicalLighting.PointShadowCubeTexture
                                               : m_DefaultPointShadowCubeTexture);
                descriptorSet->BindSampler(
                    14,
                    bPointShadowCubesPublished ? physicalLighting.PointShadowCubeSampler
                                               : m_DefaultLinearSampler);
                BindVirtualTextureFeedback(*descriptorSet, VirtualTextureFeedbackBindingIndex, feedbackTarget);
                descriptorSet->BindTexture(16, bSkyOcclusionPublished
                    ? skyOcclusion.VisibilityTexture : m_DefaultShadowMapArrayTexture);
                descriptorSet->BindTexture(17, bSkyOcclusionPublished
                    ? skyOcclusion.AuxTexture : m_DefaultShadowMapArrayTexture);
                descriptorSet->BindSampler(16, skyOcclusionSampler);
                descriptorSet->BindSampler(17, skyOcclusionSampler);
                descriptorSet->BindTexture(TransparentHeightFogSkyBindingIndex, heightFogSkyTexture);
                descriptorSet->BindSampler(TransparentHeightFogSkyBindingIndex, m_SkyRadianceSampler);
                if (environmentConstants.IsValid())
                {
                    descriptorSet->BindConstantBuffer(EnvironmentBindingIndex, environmentConstants.Buffer,
                                                      environmentConstants.GetOffset32(), environmentConstants.GetSize32());
                }
                else
                {
                    descriptorSet->BindConstantBuffer(EnvironmentBindingIndex, m_DefaultEnvironmentBuffer,
                                                      0, sizeof(GPUEnvironmentParams));
                }
                descriptorSet->Update();
            };
            bindDescriptorSet(allocation.DescriptorSet);

            DrawCommand drawCommand = cmd;
            drawCommand.Pipeline = m_TransparentPipeline;
            drawCommand.DescriptorSet = allocation.DescriptorSet;
            drawCommand.DescriptorSetSlot = 0;
            transparentCommands->push_back(drawCommand);

            if (bWritesReactive && reactiveCommands && m_ReactivePipeline)
            {
                auto reactiveAllocation = m_UniformAllocator.Allocate(context.FrameResources);
                if (!reactiveAllocation.UniformBuffer)
                {
                    NORVES_LOG_WARNING("ForwardPass", "リアクティブの UBO を割り当てられませんでした");
                    continue;
                }
                // 主描画の UBO を共有せず、同じ alpha を算出する再描画だけに印を立てる。
                uboData.sceneColorParams[1] = 1.0f;
                reactiveAllocation.Write(&uboData, sizeof(TransparentForwardUBO));
                bindDescriptorSet(reactiveAllocation.DescriptorSet);
                drawCommand.Pipeline = m_ReactivePipeline;
                drawCommand.DescriptorSet = reactiveAllocation.DescriptorSet;
                reactiveCommands->push_back(drawCommand);
            }
        }

        if (transparentCommands->empty() && !bHasRibbonTrails)
        {
            if (bUseRenderGraphManagedStates)
            {
                EnqueueEmptyTransparentPass(context);
            }
            return;
        }

        if (!bUseRenderGraphManagedStates)
        {
            context.EnqueueTextureBarrier(m_GBufferDepthTexture,
                                          RHI::ResourceState::ShaderResource,
                                          RHI::ResourceState::DepthRead);
        }

        context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(m_ForwardRenderPass,
                                                                     m_ForwardFramebuffer,
                                                                     transparentCommands,
                                                                     context.GetActiveLocalViewport(),
                                                                     context.GetActiveLocalScissor(),
                                                                     meshes));

        if (bHasRibbonTrails)
        {
            // 板などの半透明の記録を先に流し、その最後の状態から帯を重ねる。
            if (context.PendingFrameCommands && !context.PendingFrameCommands->empty())
            {
                m_SceneRenderer->ExecuteFrameCommands(*context.PendingFrameCommands, context.CommandList);
                context.PendingFrameCommands->clear();
            }
            context.CommandList->BeginRenderPass(m_RibbonTrailRenderPass, m_ForwardFramebuffer);
            context.CommandList->SetViewport(context.GetActiveLocalViewport());
            context.CommandList->SetScissor(context.GetActiveLocalScissor());
            const RibbonTrailHeightFog ribbonHeightFog{heightFogParams, heightFogSkyTexture, m_SkyRadianceSampler, localFogParams};
            if (!m_RibbonTrailRenderer.Record(context.CommandList, context.FrameResources,
                                             *context.SnapshotRibbonTrails, viewData, projectionData,
                                             sceneColorPreExposure, &ribbonHeightFog))
            {
                NORVES_LOG_WARNING("ForwardPass", "帯の描画に必要なフレームの資源または頂点を準備できませんでした");
            }
            context.CommandList->EndRenderPass();
        }

        if (!bUseRenderGraphManagedStates)
        {
            context.EnqueueTextureBarrier(m_GBufferDepthTexture,
                                          RHI::ResourceState::DepthRead,
                                          RHI::ResourceState::ShaderResource);
        }
    }

    void ForwardPass::EnqueueEmptyTransparentPass(ViewRenderContext& context) const
    {
        if (!m_ForwardRenderPass || !m_ForwardFramebuffer)
        {
            return;
        }

        context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(
            m_ForwardRenderPass,
            m_ForwardFramebuffer,
            MakeShared<Container::VariableArray<DrawCommand>>(),
            context.GetActiveLocalViewport(),
            context.GetActiveLocalScissor(),
            context.Resources.Meshes));
    }

    void ForwardPass::RegisterTransparentBridge(ViewRenderContext& context,
                                                const RHI::TexturePtr& sceneColorTexture,
                                                const RHI::TexturePtr& gbufferDepthTexture) const
    {
        if (!m_bRegisterOutputs || !context.SharedResources)
        {
            return;
        }

        if (sceneColorTexture)
        {
            context.SharedResources->RegisterTexturePtr("SceneColor", sceneColorTexture);
        }

        if (gbufferDepthTexture)
        {
            context.SharedResources->RegisterTexturePtr("GBuffer_Depth", gbufferDepthTexture);
            context.SharedResources->RegisterTexturePtr("SceneDepth", gbufferDepthTexture);
        }
    }

} // namespace NorvesLib::Core::Rendering
