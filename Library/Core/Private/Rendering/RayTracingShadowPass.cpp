// RT可視性を生成する描画passを実装する。
#include "Rendering/RayTracingShadowPass.h"
#include "RHI/FrameResourceWriteTracker.h"
#include "RayTracingAlphaClipTable.h"

#include "Rendering/CameraViewConstants.h"
#include "Rendering/DirectionalShadowLightMatrices.h"
#include "Rendering/FramePacket.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/RenderGraph/PassOwnedTextureBarrier.h"
#include "RHI/IBuffer.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IPipeline.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "Logging/LogMacros.h"

#include <cmath>
#include <exception>
#include <type_traits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr uint32_t RayTracingShadowOpaqueCullMask =
            RayTracingInstanceMaskShadowCaster | RayTracingInstanceMaskSkyMapProxy;

        struct RayTracingShadowParameters
        {
            float InverseViewProjection[16] = {};
            float LightDirectionAndBias[4] = {};
            uint32_t Flags[4] = {}; // x は切り抜きの判定を有効にするインスタンスのビット。
        };
        static_assert(sizeof(RayTracingShadowParameters) == 96u);

        struct RayTracingShadowInstanceData
        {
            uint64_t VertexAddress = 0u;
            uint64_t IndexAddress = 0u;
            uint32_t Geometry[4] = {}; // 頂点幅、頂点数、索引数、予約の順。
            RayTracingAlphaClipGpuData AlphaClip{0u, 0.0f, 0.0f, 0u};
        };
        static_assert(sizeof(RayTracingShadowInstanceData) == 48u);

        RHI::DescriptorSetDesc CreateRayTracingShadowDescriptorSetDesc(bool bUseAlphaClip,
                                                                        bool bUpdateAfterBind = false)
        {
            RHI::DescriptorSetDesc descriptorSetDesc;
            const RHI::ShaderStage stages = RHI::ShaderStage::AllRayTracing;
            const RHI::ResourceBindType types[] = {
                RHI::ResourceBindType::AccelerationStructure,
                RHI::ResourceBindType::CombinedImageSampler,
                RHI::ResourceBindType::CombinedImageSampler,
                RHI::ResourceBindType::ConstantBuffer,
                RHI::ResourceBindType::RWTexture,
                RHI::ResourceBindType::StructuredBuffer};
            const uint32_t bindingCount = bUseAlphaClip ? 6u : 5u;
            for (uint32_t bindingIndex = 0u; bindingIndex < bindingCount; ++bindingIndex)
            {
                RHI::DescriptorBinding binding;
                binding.binding = bindingIndex;
                binding.type = types[bindingIndex];
                binding.stages = stages;
                descriptorSetDesc.bindings.push_back(binding);
            }
            if (bUseAlphaClip)
            {
                descriptorSetDesc.bindings.push_back(MakeRayTracingAlphaTextureBinding(6u, stages, bUpdateAfterBind));
            }
            return descriptorSetDesc;
        }

        bool TryBuildRayTracingShadowInstanceData(const RayTracingSceneInstanceSnapshot& snapshot,
                                                  RayTracingShadowInstanceData& outInstance)
        {
            const RHI::BufferPtr& vertices = snapshot.AccelerationStructureVertexBuffer;
            const RHI::BufferPtr& indices = snapshot.AccelerationStructureIndexBuffer;
            if (!snapshot.BottomLevel || !vertices || !indices ||
                snapshot.VertexStride < RayTracingAlphaVertexMinimumStride ||
                snapshot.VertexStride % sizeof(float) != 0u ||
                snapshot.VertexCount < 3u || snapshot.IndexCount < 3u || snapshot.IndexCount % 3u != 0u)
            {
                return false;
            }

            const uint64_t vertexOffset = static_cast<uint64_t>(snapshot.VertexOffset) * snapshot.VertexStride;
            const uint64_t indexOffset = static_cast<uint64_t>(snapshot.IndexOffset) * sizeof(uint32_t);
            if (snapshot.VertexBufferOffsetBytes > UINT64_MAX - vertexOffset ||
                snapshot.IndexBufferOffsetBytes > UINT64_MAX - indexOffset)
            {
                return false;
            }
            const uint64_t vertexOffsetBytes = snapshot.VertexBufferOffsetBytes + vertexOffset;
            const uint64_t indexOffsetBytes = snapshot.IndexBufferOffsetBytes + indexOffset;
            const uint64_t vertexRangeBytes = static_cast<uint64_t>(snapshot.VertexCount) * snapshot.VertexStride;
            const uint64_t indexRangeBytes = static_cast<uint64_t>(snapshot.IndexCount) * sizeof(uint32_t);
            const uint64_t vertexBufferSize = vertices->GetSize();
            const uint64_t indexBufferSize = indices->GetSize();
            const uint64_t vertexBufferAddress = vertices->GetDeviceAddress();
            const uint64_t indexBufferAddress = indices->GetDeviceAddress();
            if (vertexRangeBytes > UINT32_MAX || indexRangeBytes > UINT32_MAX ||
                vertexOffsetBytes > vertexBufferSize || vertexRangeBytes > vertexBufferSize - vertexOffsetBytes ||
                indexOffsetBytes > indexBufferSize || indexRangeBytes > indexBufferSize - indexOffsetBytes ||
                vertexBufferAddress == 0u || indexBufferAddress == 0u ||
                vertexBufferAddress > UINT64_MAX - vertexOffsetBytes ||
                indexBufferAddress > UINT64_MAX - indexOffsetBytes)
            {
                return false;
            }
            const uint64_t vertexAddress = vertexBufferAddress + vertexOffsetBytes;
            const uint64_t indexAddress = indexBufferAddress + indexOffsetBytes;
            if (vertexAddress % sizeof(float) != 0u || indexAddress % sizeof(uint32_t) != 0u)
            {
                return false;
            }

            outInstance.VertexAddress = vertexAddress;
            outInstance.IndexAddress = indexAddress;
            outInstance.Geometry[0] = snapshot.VertexStride;
            outInstance.Geometry[1] = snapshot.VertexCount;
            outInstance.Geometry[2] = snapshot.IndexCount;
            return true;
        }

        bool TryGetDirectionalLightDirection(const ViewRenderContext& context,
                                             float (&outDirection)[3])
        {
            if (context.SnapshotLightProxies == nullptr)
            {
                return false;
            }

            // LightingはCSMと同じ規則で選んだ一灯だけへRT影の係数を掛ける。
            const LightProxy* shadowLight =
                SelectShadowedDirectionalLight(context.SnapshotLightProxies);
            if (shadowLight == nullptr)
            {
                return false;
            }

            const float lengthSquared = shadowLight->DirectionX * shadowLight->DirectionX +
                                        shadowLight->DirectionY * shadowLight->DirectionY +
                                        shadowLight->DirectionZ * shadowLight->DirectionZ;
            if (!std::isfinite(lengthSquared) || lengthSquared <= 1.0e-10f)
            {
                return false;
            }

            const float inverseLength = 1.0f / std::sqrt(lengthSquared);
            if (!std::isfinite(inverseLength))
            {
                return false;
            }

            outDirection[0] = -shadowLight->DirectionX * inverseLength;
            outDirection[1] = -shadowLight->DirectionY * inverseLength;
            outDirection[2] = -shadowLight->DirectionZ * inverseLength;
            return true;
        }
    }

    RayTracingShadowPass::RayTracingShadowPass() = default;
    RayTracingShadowPass::~RayTracingShadowPass() = default;

    bool RayTracingShadowPass::EnsurePipeline(ViewRenderContext& context)
    {
        if (m_Pipeline)
        {
            return true;
        }
        if (m_bPipelineAttempted || m_bPipelineUnavailable || context.Device == nullptr ||
            context.ShaderMgr == nullptr || context.CommandList == nullptr)
        {
            return false;
        }
        m_bPipelineAttempted = true;

        const RHI::RayTracingCapabilities& capabilities = context.Device->GetCapabilities().RayTracing;
        if (!capabilities.bAccelerationStructure || !capabilities.bRayTracingPipeline)
        {
            m_bPipelineUnavailable = true;
            return false;
        }

        m_RayGenerationShader = context.ShaderMgr->LoadShader(
            "RayTracing/RayTracingShadowRayGen.glsl", RHI::ShaderStage::RayGen);
        m_MissShader = context.ShaderMgr->LoadShader(
            "RayTracing/RayTracingShadowMiss.glsl", RHI::ShaderStage::Miss);
        m_ClosestHitShader = context.ShaderMgr->LoadShader(
            "RayTracing/RayTracingShadowClosestHit.glsl", RHI::ShaderStage::ClosestHit);
        if (!m_RayGenerationShader || !m_MissShader || !m_ClosestHitShader)
        {
            m_bPipelineUnavailable = true;
            return false;
        }

        try
        {
            m_DescriptorSetDesc = CreateRayTracingShadowDescriptorSetDesc(false);
            m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(m_DescriptorSetDesc);
        }
        catch (...)
        {
            m_bPipelineUnavailable = true;
            return false;
        }
        if (!m_DescriptorSetLayout)
        {
            m_bPipelineUnavailable = true;
            return false;
        }

        m_Pipeline = CreatePipeline(*context.Device, {});
        if (!m_Pipeline)
        {
            m_bPipelineUnavailable = true;
            return false;
        }

        RHI::SamplerDesc samplerDesc;
        samplerDesc.filterMin = RHI::FilterMode::Point;
        samplerDesc.filterMag = RHI::FilterMode::Point;
        samplerDesc.filterMip = RHI::FilterMode::Point;
        samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
        m_Sampler = context.Device->CreateSampler(samplerDesc);
        if (!m_Sampler)
        {
            m_Pipeline.reset();
            m_bPipelineUnavailable = true;
            return false;
        }
        return true;
    }

    RHI::PipelinePtr RayTracingShadowPass::CreatePipeline(RHI::IDevice& device,
                                                         const RHI::ShaderPtr& anyHitShader,
                                                         bool bUpdateAfterBind) const
    {
        RHI::RayTracingPipelineDesc pipelineDesc;
        RHI::RayTracingShaderGroupDesc rayGenerationGroup;
        rayGenerationGroup.type = RHI::RayTracingShaderGroupType::General;
        rayGenerationGroup.generalShader = m_RayGenerationShader;
        pipelineDesc.shaderGroups.push_back(rayGenerationGroup);

        RHI::RayTracingShaderGroupDesc missGroup;
        missGroup.type = RHI::RayTracingShaderGroupType::General;
        missGroup.generalShader = m_MissShader;
        pipelineDesc.shaderGroups.push_back(missGroup);

        RHI::RayTracingShaderGroupDesc hitGroup;
        hitGroup.type = RHI::RayTracingShaderGroupType::TrianglesHit;
        hitGroup.closestHitShader = m_ClosestHitShader;
        hitGroup.anyHitShader = anyHitShader;
        pipelineDesc.shaderGroups.push_back(hitGroup);
        pipelineDesc.descriptorSetLayouts.push_back(
            CreateRayTracingShadowDescriptorSetDesc(anyHitShader != nullptr, bUpdateAfterBind));

        if (!RHI::IsValidRayTracingPipelineDesc(pipelineDesc))
        {
            return {};
        }
        return device.CreateRayTracingPipeline(pipelineDesc);
    }

    bool RayTracingShadowPass::TryCreateUpdateAfterBindPipeline(ViewRenderContext& context)
    {
        try
        {
            const RHI::ShaderPtr anyHitShader = context.ShaderMgr->LoadShader(
                "RayTracing/RayTracingShadowAnyHitUpdateAfterBind.glsl", RHI::ShaderStage::AnyHit);
            if (!anyHitShader)
            {
                return false;
            }

            auto desc = CreateRayTracingShadowDescriptorSetDesc(true, true);
            auto layout = context.Device->GetOrCreateDescriptorSetLayout(desc);
            if (!layout)
            {
                return false;
            }

            m_AlphaClipPipeline = CreatePipeline(*context.Device, anyHitShader, true);
            if (!m_AlphaClipPipeline)
            {
                return false;
            }
            m_AlphaClipDescriptorSetLayout = std::move(layout);
            m_AlphaClipDescriptorSetDesc = std::move(desc);
            m_bAlphaClipUpdateAfterBind = true;
            return true;
        }
        catch (const std::exception&)
        {
            return false;
        }
    }

    bool RayTracingShadowPass::SwitchAlphaClipToFallback(ViewRenderContext& context)
    {
        try
        {
            if (!context.ShaderMgr || !context.Device)
            {
                return DisableAlphaClip("シェーダーマネージャーまたはデバイスがありません");
            }
            const RHI::ShaderPtr anyHitShader = context.ShaderMgr->LoadShader(
                "RayTracing/RayTracingShadowAnyHit.glsl", RHI::ShaderStage::AnyHit);
            if (!anyHitShader)
            {
                return DisableAlphaClip("any-hit シェーダーを読み込めません");
            }

            auto desc = CreateRayTracingShadowDescriptorSetDesc(true, false);
            auto layout = context.Device->GetOrCreateDescriptorSetLayout(desc);
            if (!layout)
            {
                return DisableAlphaClip("印なしの記述子セットのレイアウトを作成できません");
            }

            auto pipeline = CreatePipeline(*context.Device, anyHitShader);
            if (!pipeline)
            {
                return DisableAlphaClip("パイプラインを作成できません");
            }

            m_AlphaClipPipeline = std::move(pipeline);
            m_AlphaClipDescriptorSetLayout = std::move(layout);
            m_AlphaClipDescriptorSetDesc = std::move(desc);
            const bool bWasUpdateAfterBind = m_bAlphaClipUpdateAfterBind;
            m_bAlphaClipUpdateAfterBind = false;
            if (bWasUpdateAfterBind)
            {
                NORVES_LOG_WARNING("RayTracingShadowPass",
                                   "RT影の切り抜きに印付きの記述子セットを借りられないため、1024枠の構成に切り替えます");
            }
            return true;
        }
        catch (...)
        {
            return DisableAlphaClip("印なしの切り抜き用パイプラインを作成できません");
        }
    }

    template <typename T>
    RayTracingShadowPass::BufferRange RayTracingShadowPass::UploadFrameData(
        ViewRenderContext& context, const T* data, uint64_t count)
    {
        constexpr bool bStorage = std::is_same_v<T, RayTracingShadowInstanceData>;
        static_assert(bStorage || std::is_same_v<T, RayTracingShadowParameters>);
        if (!data || (!bStorage && count != 1u))
        {
            return {};
        }
        const uint64_t size = count * sizeof(T);
        if (context.FrameResources)
        {
            const FrameUploadAllocation allocation = bStorage
                ? context.FrameResources->AllocateUploadData(data, size, FrameUploadUsage::Storage)
                : context.FrameResources->AllocateConstants(*data);
            if (!allocation.IsValid())
            {
                return {};
            }
            return {allocation.Buffer, allocation.GetOffset32(), allocation.GetSize32()};
        }

        if (!context.Device || size == 0u || size > UINT32_MAX)
        {
            return {};
        }
        try
        {
            RHI::BufferPtr buffer = context.Device->CreateBuffer(RHI::BufferDesc(
                size,
                bStorage ? (RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst)
                         : RHI::ResourceUsage::ConstantBuffer,
                true,
                bStorage ? "RayTracingShadow.AlphaClipInstances" : "RayTracingShadow.Parameters"));
            if (!buffer)
            {
                return {};
            }
            buffer->Update(data, size);
            m_UnownedBuffers.push_back(buffer);
            return {buffer, 0u, static_cast<uint32_t>(size)};
        }
        catch (...)
        {
            return {};
        }
    }

    RHI::DescriptorSetPtr RayTracingShadowPass::BorrowDescriptorSet(
        ViewRenderContext& context, const RHI::DescriptorSetLayoutPtr& layout, const RHI::DescriptorSetDesc& desc)
    {
        try
        {
            if (context.FrameResources)
            {
                return context.FrameResources->AllocateDescriptorSet(layout).Set;
            }
            if (!context.Device)
            {
                return {};
            }
            RHI::DescriptorSetPtr descriptorSet = context.Device->CreateDescriptorSet(desc);
            if (descriptorSet)
            {
                m_UnownedDescriptorSets.push_back(descriptorSet);
            }
            return descriptorSet;
        }
        catch (...)
        {
            return {};
        }
    }

    bool RayTracingShadowPass::EnsureAlphaClipResources(ViewRenderContext& context)
    {
        if (m_bAlphaClipUnavailable)
        {
            return false;
        }

        try
        {
            if (!m_AlphaClipPipeline || !m_AlphaClipDescriptorSetLayout ||
                !m_MaterialSampler || !m_DefaultWhiteTexture)
            {
                const RHI::DeviceCapabilities& capabilities = context.Device->GetCapabilities();
                if (!capabilities.bBufferDeviceAddress || !capabilities.bShaderInt64 ||
                    !capabilities.bSampledImageArrayNonUniformIndexing)
                {
                    return DisableAlphaClip("デバイスが必要な機能に対応していません");
                }

                if (CanUseUpdateAfterBindTextureArray(
                        capabilities, {CreateRayTracingShadowDescriptorSetDesc(true, true)}) &&
                    !TryCreateUpdateAfterBindPipeline(context))
                {
                    NORVES_LOG_WARNING("RayTracingShadowPass",
                                       "印付きの記述子でRT影の切り抜きの構成を作れないため、1024枠の構成を使います");
                }
                if (!m_AlphaClipPipeline && !SwitchAlphaClipToFallback(context))
                {
                    return false;
                }

                RHI::SamplerDesc materialSamplerDesc;
                materialSamplerDesc.filterMin = RHI::FilterMode::Linear;
                materialSamplerDesc.filterMag = RHI::FilterMode::Linear;
                materialSamplerDesc.filterMip = RHI::FilterMode::Linear;
                materialSamplerDesc.addressU = RHI::TextureAddressMode::Wrap;
                materialSamplerDesc.addressV = RHI::TextureAddressMode::Wrap;
                materialSamplerDesc.addressW = RHI::TextureAddressMode::Wrap;
                m_MaterialSampler = context.Device->CreateSampler(materialSamplerDesc);

                RHI::TextureDesc whiteTextureDesc;
                whiteTextureDesc.Width = 1u;
                whiteTextureDesc.Height = 1u;
                whiteTextureDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
                whiteTextureDesc.Usage = RHI::ResourceUsage::ShaderRead;
                whiteTextureDesc.DebugName = "RayTracingShadow.DefaultWhite";
                m_DefaultWhiteTexture = context.Device->CreateTexture(whiteTextureDesc);
                if (!m_MaterialSampler || !m_DefaultWhiteTexture)
                {
                    return DisableAlphaClip("材質用のサンプラーまたは既定の白テクスチャを作成できません");
                }

                const uint8_t whitePixel[4] = {255u, 255u, 255u, 255u};
                m_DefaultWhiteTexture->Update(whitePixel, sizeof(whitePixel), sizeof(whitePixel));
            }
        }
        catch (const std::exception&)
        {
            return DisableAlphaClip("切り抜き用の資源を作成できません");
        }
        return true;
    }

    bool RayTracingShadowPass::DisableAlphaClip(const char* reason)
    {
        m_bAlphaClipUnavailable = true;
        NORVES_LOG_WARNING("RayTracingShadowPass", "RT影の切り抜きを無効にして従来構成を使います。%s", reason);
        return false;
    }

    RayTracingShadowPass::FrameResources* RayTracingShadowPass::FindOrCreateFrameResources(
        ViewRenderContext& context,
        uint32_t width,
        uint32_t height)
    {
        // 飛行中のフレームの番号で引く枠の資源なので、守られていない上書きの見張りへ「守られている」と登録する
        RHI::FrameResourceProtectedCreationScope protectedCreation;
        const uint32_t viewId = context.PhysicalLighting.ViewId;
        const uint32_t viewportId = context.PhysicalLighting.ViewportId;
        for (FrameResources& resources : m_FrameResources)
        {
            if (resources.FrameIndex == context.FrameIndex && resources.ViewId == viewId &&
                resources.ViewportId == viewportId)
            {
                if (resources.Width != width || resources.Height != height)
                {
                    resources.VisibilityTexture.reset();
                    resources.Width = 0u;
                    resources.Height = 0u;
                    resources.VisibilityState = RHI::ResourceState::Undefined;
                }
                if (!resources.VisibilityTexture)
                {
                    RHI::TextureDesc visibilityDesc;
                    visibilityDesc.Width = width;
                    visibilityDesc.Height = height;
                    visibilityDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
                    visibilityDesc.Usage = RHI::ResourceUsage::ShaderRead |
                                           RHI::ResourceUsage::ShaderWrite;
                    visibilityDesc.DebugName = "RayTracingShadow.Visibility";
                    resources.VisibilityTexture = context.Device->CreateTexture(visibilityDesc);
                    if (!resources.VisibilityTexture)
                    {
                        return nullptr;
                    }
                    resources.Width = width;
                    resources.Height = height;
                    resources.VisibilityState = RHI::ResourceState::Undefined;
                }
                return &resources;
            }
        }

        FrameResources resources;
        resources.FrameIndex = context.FrameIndex;
        resources.ViewId = viewId;
        resources.ViewportId = viewportId;
        resources.Width = width;
        resources.Height = height;

        RHI::TextureDesc visibilityDesc;
        visibilityDesc.Width = width;
        visibilityDesc.Height = height;
        visibilityDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
        visibilityDesc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::ShaderWrite;
        visibilityDesc.DebugName = "RayTracingShadow.Visibility";
        resources.VisibilityTexture = context.Device->CreateTexture(visibilityDesc);
        if (!resources.VisibilityTexture)
        {
            return nullptr;
        }

        m_FrameResources.push_back(std::move(resources));
        return &m_FrameResources.back();
    }

    bool RayTracingShadowPass::Execute(ViewRenderContext& context,
                                      const RHI::TexturePtr& depthTexture,
                                      const RHI::TexturePtr& normalTexture,
                                      bool bEnabled,
                                      RHI::TexturePtr& outVisibilityTexture)
    {
        outVisibilityTexture.reset();
        if (!bEnabled || !EnsurePipeline(context) ||
            !context.SnapshotRayTracingScene ||
            !context.SnapshotRayTracingScene->TopLevel ||
            !context.SnapshotRayTracingScene->HasRayTracingShadowCasters() || !depthTexture || !normalTexture ||
            depthTexture->GetWidth() == 0u || depthTexture->GetHeight() == 0u ||
            depthTexture->GetWidth() != normalTexture->GetWidth() ||
            depthTexture->GetHeight() != normalTexture->GetHeight() ||
            context.FrameIndex >= FRAME_PACKET_BUFFER_COUNT)
        {
            return false;
        }

        float lightDirection[3] = {};
        if (!TryGetDirectionalLightDirection(context, lightDirection))
        {
            return false;
        }

        const CameraProxy* activeCamera = context.GetActiveCamera();
        if (activeCamera == nullptr)
        {
            return false;
        }

        const auto failFrameResources = [this]()
        {
            if (!m_bFailureReported)
            {
                NORVES_LOG_WARNING("RayTracingShadowPass",
                                   "RT影のフレーム資源を作成できずラスタ影へ戻ります");
                m_bFailureReported = true;
            }
            return false;
        };
        FrameResources* frameResources = FindOrCreateFrameResources(
            context, depthTexture->GetWidth(), depthTexture->GetHeight());
        if (frameResources == nullptr || !frameResources->VisibilityTexture)
        {
            return failFrameResources();
        }

        const RayTracingSceneSnapshot& scene = *context.SnapshotRayTracingScene;
        const uint32_t sceneMaskedBits = scene.GetMaskedInstanceBits();
        const bool bNeedsAlphaClip = RayTracingPassNeedsAlphaClip(RayTracingShadowOpaqueCullMask, sceneMaskedBits);
        RHI::DescriptorSetPtr descriptorSet;
        if (bNeedsAlphaClip && EnsureAlphaClipResources(context))
        {
            descriptorSet = BorrowDescriptorSet(
                context, m_AlphaClipDescriptorSetLayout, m_AlphaClipDescriptorSetDesc);
            if (!descriptorSet && m_bAlphaClipUpdateAfterBind && SwitchAlphaClipToFallback(context))
            {
                descriptorSet = BorrowDescriptorSet(
                    context, m_AlphaClipDescriptorSetLayout, m_AlphaClipDescriptorSetDesc);
            }
            if (!descriptorSet && !m_bAlphaClipUnavailable)
            {
                DisableAlphaClip("印なしの切り抜き用の記述子セットを確保できません");
            }
        }
        bool bUseAlphaClip = descriptorSet != nullptr;
        if (bUseAlphaClip)
        {
            const uint32_t capacity = m_bAlphaClipUpdateAfterBind
                ? RayTracingAlphaTextureUpdateAfterBindCapacity
                : RayTracingAlphaTextureFallbackCapacity;
            RayTracingAlphaTextureTable alphaTextures;
            alphaTextures.Reset(m_DefaultWhiteTexture, capacity);
            Container::VariableArray<RayTracingShadowInstanceData> instances;
            instances.resize(scene.Instances.size());
            for (const RayTracingSceneInstanceSnapshot& snapshot : scene.Instances)
            {
                const uint32_t customIndex = snapshot.Instance.customIndex;
                if ((snapshot.Instance.mask & RayTracingInstanceMaskMaskedAll) == 0u ||
                    customIndex >= instances.size() ||
                    !TryBuildRayTracingShadowInstanceData(snapshot, instances[customIndex]))
                {
                    continue;
                }

                const TextureHandle& albedoHandle = snapshot.Material.AlbedoTexture;
                const RHI::TexturePtr albedo = context.Resources.Textures && albedoHandle.IsValid()
                    ? context.Resources.Textures->GetRHITexturePtr(albedoHandle)
                    : nullptr;
                instances[customIndex].AlphaClip = MakeRayTracingAlphaClipGpuData(snapshot, albedo, alphaTextures);
            }
            if (alphaTextures.HasOverflowed() && !m_bAlphaTextureOverflowReported)
            {
                NORVES_LOG_WARNING("RayTracingShadowPass",
                                   "RT影の切り抜き用テクスチャ表が満杯です。表に入らない材質は遮蔽物として扱います");
                m_bAlphaTextureOverflowReported = true;
            }

            const BufferRange instanceAllocation = UploadFrameData(context, instances.data(), instances.size());
            if (!instanceAllocation.Buffer)
            {
                return false;
            }

            RayTracingAlphaTextureBindings bindings;
            if (bindings.Bind(descriptorSet, 6u, alphaTextures, m_MaterialSampler,
                              capacity, m_bAlphaClipUpdateAfterBind))
            {
                descriptorSet->BindStorageBuffer(5u, instanceAllocation.Buffer,
                                                 instanceAllocation.Offset, instanceAllocation.Size);
            }
            else
            {
                bUseAlphaClip = DisableAlphaClip("切り抜き用のテクスチャ表を束縛できません");
            }
        }

        if (!bUseAlphaClip)
        {
            descriptorSet = BorrowDescriptorSet(context, m_DescriptorSetLayout, m_DescriptorSetDesc);
            if (!descriptorSet)
            {
                return failFrameResources();
            }
        }

        RayTracingShadowParameters parameters;
        const CameraViewConstants cameraConstants = CameraViewConstants::BuildForDevice(
            *activeCamera, context.GetActiveAspectRatio(), context.Device);
        cameraConstants.CopyShaderInverseViewProjection(parameters.InverseViewProjection);
        parameters.LightDirectionAndBias[0] = lightDirection[0];
        parameters.LightDirectionAndBias[1] = lightDirection[1];
        parameters.LightDirectionAndBias[2] = lightDirection[2];
        parameters.LightDirectionAndBias[3] = 0.005f;
        const uint32_t activeMaskedBits = bUseAlphaClip ? sceneMaskedBits : 0u;
        parameters.Flags[0] = activeMaskedBits;
        const BufferRange parameterAllocation = UploadFrameData(context, &parameters, 1u);
        if (!parameterAllocation.Buffer)
        {
            return false;
        }

        if (!descriptorSet->BindAccelerationStructure(0u, scene.TopLevel))
        {
            return false;
        }
        descriptorSet->BindTexture(1u, depthTexture);
        descriptorSet->BindSampler(1u, m_Sampler);
        descriptorSet->BindTexture(2u, normalTexture);
        descriptorSet->BindSampler(2u, m_Sampler);
        descriptorSet->BindConstantBuffer(3u, parameterAllocation.Buffer,
                                          parameterAllocation.Offset, parameterAllocation.Size);
        descriptorSet->BindStorageTexture(4u, frameResources->VisibilityTexture);
        descriptorSet->Update();

        const RHI::ResourceState previousState = frameResources->VisibilityState;
        TransitionPassOwnedTexture(*context.CommandList,
                                   frameResources->VisibilityTexture,
                                   previousState,
                                   RHI::ResourceState::RayTracingStorage);
        context.CommandList->SetPipeline(bUseAlphaClip ? m_AlphaClipPipeline : m_Pipeline);
        context.CommandList->SetDescriptorSet(descriptorSet, 0u);
        if (!context.CommandList->TraceRays(frameResources->Width, frameResources->Height, 1u))
        {
            TransitionPassOwnedTexture(*context.CommandList,
                                       frameResources->VisibilityTexture,
                                       RHI::ResourceState::RayTracingStorage,
                                       RHI::ResourceState::ShaderResource);
            frameResources->VisibilityState = RHI::ResourceState::ShaderResource;
            return false;
        }
        TransitionPassOwnedTexture(*context.CommandList,
                                   frameResources->VisibilityTexture,
                                   RHI::ResourceState::RayTracingStorage,
                                   RHI::ResourceState::ShaderResource);
        frameResources->VisibilityState = RHI::ResourceState::ShaderResource;
        outVisibilityTexture = frameResources->VisibilityTexture;
        return true;
    }

    void RayTracingShadowPass::Shutdown()
    {
        m_FrameResources.clear();
        m_UnownedDescriptorSets.clear();
        m_UnownedBuffers.clear();
        m_Sampler.reset();
        m_MaterialSampler.reset();
        m_DefaultWhiteTexture.reset();
        m_AlphaClipPipeline.reset();
        m_AlphaClipDescriptorSetLayout.reset();
        m_AlphaClipDescriptorSetDesc = {};
        m_Pipeline.reset();
        m_DescriptorSetLayout.reset();
        m_DescriptorSetDesc = {};
        m_RayGenerationShader.reset();
        m_MissShader.reset();
        m_ClosestHitShader.reset();
        m_bPipelineAttempted = false;
        m_bPipelineUnavailable = false;
        m_bAlphaClipUnavailable = false;
        m_bAlphaClipUpdateAfterBind = false;
        m_bFailureReported = false;
        m_bAlphaTextureOverflowReported = false;
    }

}
