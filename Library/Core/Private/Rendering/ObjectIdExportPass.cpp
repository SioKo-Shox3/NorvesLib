// 撮影の AOV のフレームで物の連番を作り、可視バッファの記録から画素ごとの連番を R32F の Capture.ObjectId へ書く。
#include "ObjectIdExportPass.h"

#if NORVES_ENABLE_STATS

#include "Logging/LogMacros.h"
#include "Rendering/FramePacket.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinningComputePass.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VisibilityRasterPass.h"

#include <algorithm>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr RHI::Format ObjectIdFormat = RHI::Format::R32_FLOAT;
        constexpr uint32_t MegaRange = 0;
        constexpr uint32_t ProceduralRange = 2;
        constexpr uint32_t SkinnedRange = 4;
        constexpr uint32_t LookupHeaderWords = 6;
    }

    ObjectIdTable::ObjectIdTable(uint32_t maxId)
        : m_MaxId(std::min(maxId, MAX_ID))
    {
    }

    void ObjectIdTable::Reset()
    {
        m_Ids.clear();
        m_ObjectIds.clear();
        m_RejectedCount = 0;
    }

    uint32_t ObjectIdTable::Assign(uint64_t objectId)
    {
        const auto found = m_Ids.find(objectId);
        if (found != m_Ids.end())
        {
            return found->second;
        }
        if (GetCount() >= m_MaxId)
        {
            if (++m_RejectedCount == 1u)
            {
                NORVES_LOG_WARNING("ObjectIdExportPass",
                                   "OBJECT_ID_OVERFLOW limit=%u rejected=%u 撮影用のオブジェクト ID が上限を超えました",
                                   m_MaxId, m_RejectedCount);
            }
            return 0;
        }

        const uint32_t id = GetCount() + 1u;
        m_Ids.emplace(objectId, id);
        m_ObjectIds.push_back(objectId);
        return id;
    }

    bool ObjectIdExportPass::Initialize(ViewRenderContext& context)
    {
        RHI::IDevice* device = context.Device;
        if (!device)
        {
            return false;
        }

        RHI::AttachmentDesc colorAttachment;
        colorAttachment.format = ObjectIdFormat;
        colorAttachment.initialState = RHI::ResourceState::RenderTarget;
        colorAttachment.finalState = RHI::ResourceState::ShaderResource;
        RHI::RenderPassDesc renderPassDesc;
        renderPassDesc.colorAttachments.push_back(colorAttachment);
        m_RenderPass = device->CreateRenderPass(renderPassDesc);
        if (!m_RenderPass)
        {
            return false;
        }

        m_bInitialized = true;
        if (context.ShaderMgr)
        {
            RHI::GraphicsPipelineDesc pipelineDesc;
            pipelineDesc.vertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
            pipelineDesc.pixelShader = context.ShaderMgr->LoadShader("object_id_resolve.frag", RHI::ShaderStage::Pixel);
            pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
            pipelineDesc.depthStencilState.depthTestEnable = false;
            pipelineDesc.depthStencilState.depthWriteEnable = false;
            pipelineDesc.blendState.attachments.push_back(RHI::BlendAttachmentDesc{});
            pipelineDesc.renderPass = m_RenderPass;

            RHI::DescriptorSetDesc descriptorDesc;
            descriptorDesc.bindings = {
                {0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel},
                {1, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel},
                {2, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel},
            };
            pipelineDesc.descriptorSetLayouts.push_back(descriptorDesc);
            m_DescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(descriptorDesc);

            RHI::SamplerDesc samplerDesc;
            samplerDesc.filterMin = RHI::FilterMode::Point;
            samplerDesc.filterMag = RHI::FilterMode::Point;
            samplerDesc.filterMip = RHI::FilterMode::Point;
            samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
            samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
            samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
            m_Sampler = device->CreateSampler(samplerDesc);

            if (pipelineDesc.vertexShader && pipelineDesc.pixelShader && m_DescriptorSetLayout && m_Sampler)
            {
                m_Pipeline = device->CreateGraphicsPipeline(pipelineDesc);
            }
        }

        if (!m_Pipeline)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の描画資源を作れないため、画像を 0 でクリアします");
        }
        return true;
    }

    void ObjectIdExportPass::Shutdown()
    {
        m_Pipeline.reset();
        m_DescriptorSetLayout.reset();
        m_Sampler.reset();
        m_RenderPass.reset();
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        m_Table.Reset();
        m_TableFrameNumber = UINT64_MAX;
        m_bInitialized = false;
    }

    void ObjectIdExportPass::Declare(RenderGraphBuilder& builder)
    {
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        const ViewRenderContext* context = builder.GetContext();
        const uint32_t width = context ? context->GetActiveRenderWidth() : 0;
        const uint32_t height = context ? context->GetActiveRenderHeight() : 0;
        if (width == 0 || height == 0)
        {
            return;
        }

        builder.TryReadTexture(RenderGraphResourceNames::VisBufferId, m_VisibilityHandle,
                               RHI::ResourceState::ShaderResource);
        m_OutputHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::CaptureObjectId,
            RGTextureDesc::RenderTarget(width, height, ObjectIdFormat, "Capture_ObjectId"),
            RGAttachmentKind::Color, RHI::AttachmentLoadOp::Clear, RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
        builder.PreserveInsertionOrder();
    }

    Container::VariableArray<uint32_t> ObjectIdExportPass::BuildLookup(const ViewRenderContext& context)
    {
        // 種類ごとの (基点、要素数) に続けて、インスタンスの添字で引く連番を並べる。
        Container::VariableArray<uint32_t> lookup(LookupHeaderWords, 0u);
        lookup[MegaRange] = LookupHeaderWords;
        if (m_MegaGeometryPass)
        {
            Container::VariableArray<uint64_t> objectIds;
            Container::VariableArray<uint8_t> valid;
            m_MegaGeometryPass->CollectSceneRowObjectIds(objectIds, valid);
            lookup[MegaRange + 1] = static_cast<uint32_t>(objectIds.size());
            for (size_t row = 0; row < objectIds.size(); ++row)
            {
                lookup.push_back(valid[row] ? m_Table.Assign(objectIds[row]) : 0u);
            }
        }

        const size_t proceduralBase = lookup.size();
        lookup[ProceduralRange] = static_cast<uint32_t>(proceduralBase);
        const uint64_t instanceCapacity = context.InstanceDataBuffer
            ? context.InstanceDataBuffer->GetSize() / sizeof(GPUSceneInstanceData)
            : 0u;
        const DrawCommandView commands = context.GetActiveOpaqueCommands();
        Container::VariableArray<uint64_t> instanceObjectIds;
        for (uint32_t commandIndex = 0; commandIndex < commands.Count; ++commandIndex)
        {
            const DrawParams& draw = commands.Data[commandIndex].Draw;
            if (draw.PayloadKind != DrawPayloadKind::Mesh || !draw.MeshHandle.IsValid())
            {
                continue;
            }

            const uint32_t instanceCount = std::max(1u, draw.InstanceCount);
            const uint64_t end = static_cast<uint64_t>(draw.FirstInstance) + instanceCount;
            if (end > instanceCapacity)
            {
                continue;
            }
            lookup.resize(std::max<uint64_t>(lookup.size(), proceduralBase + end), 0u);

            instanceObjectIds.clear();
            if (draw.bInstanced && context.SnapshotMeshProxies && context.SnapshotInstanceData)
            {
                ResolveInstancedDrawObjectIds(*context.SnapshotMeshProxies, *context.SnapshotInstanceData,
                                              draw, instanceObjectIds);
            }
            for (uint32_t i = 0; i < instanceCount; ++i)
            {
                const uint64_t objectId = i < instanceObjectIds.size() ? instanceObjectIds[i] : 0u;
                lookup[proceduralBase + draw.FirstInstance + i] = m_Table.Assign(objectId != 0 ? objectId : draw.ObjectId);
            }
        }
        lookup[ProceduralRange + 1] = static_cast<uint32_t>(lookup.size() - proceduralBase);

        lookup[SkinnedRange] = static_cast<uint32_t>(lookup.size());
        if (m_SkinningComputePass)
        {
            const auto& instances = m_SkinningComputePass->GetInstances();
            lookup[SkinnedRange + 1] = static_cast<uint32_t>(instances.size());
            for (const SkinningComputeInstance& instance : instances)
            {
                lookup.push_back(m_Table.Assign(instance.ObjectId));
            }
        }
        return lookup;
    }

    void ObjectIdExportPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        m_Table.Reset();
        m_TableFrameNumber = UINT64_MAX;
        RHI::ICommandList* commandList = context.CommandList;
        if (!commandList || !context.Device || !m_OutputHandle.IsValid() ||
            (!m_bInitialized && !Initialize(context)))
        {
            return;
        }

        const RHI::TexturePtr output = resources.GetTexture(m_OutputHandle);
        if (!output)
        {
            return;
        }
        RHI::FramebufferDesc framebufferDesc;
        framebufferDesc.renderPass = m_RenderPass;
        framebufferDesc.colorTargets.push_back(output);
        framebufferDesc.width = output->GetWidth();
        framebufferDesc.height = output->GetHeight();
        const RHI::FramebufferPtr framebuffer = context.Device->CreateFramebuffer(framebufferDesc);
        if (!framebuffer)
        {
            return;
        }

        RHI::DescriptorSetPtr descriptorSet;
        const RHI::TexturePtr visibility =
            m_VisibilityHandle.IsValid() ? resources.GetTexture(m_VisibilityHandle) : RHI::TexturePtr{};
        const RHI::BufferPtr records = m_RasterPass ? m_RasterPass->GetRecordTable() : RHI::BufferPtr{};
        const uint64_t recordBytes = records ? m_RasterPass->GetRecordTableBytes() : 0u;
        if (m_Pipeline && visibility && records && recordBytes >= sizeof(VisibilityBuffer::DrawRecord) &&
            recordBytes <= UINT32_MAX && context.FrameResources)
        {
            const FrameDescriptorAllocation descriptor = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout);
            if (descriptor.IsValid())
            {
                const auto lookup = BuildLookup(context);
                const uint64_t lookupBytes = lookup.size() * sizeof(uint32_t);
                if (lookupBytes <= UINT32_MAX)
                {
                    const FrameUploadAllocation upload =
                        context.FrameResources->AllocateUploadData(lookup.data(), lookupBytes, FrameUploadUsage::Storage);
                    if (upload.IsValid())
                    {
                        descriptorSet = descriptor.Set;
                        descriptorSet->BindTexture(0, visibility);
                        descriptorSet->BindSampler(0, m_Sampler);
                        descriptorSet->BindStorageBuffer(1, records, 0, static_cast<uint32_t>(recordBytes));
                        descriptorSet->BindStorageBuffer(2, upload.Buffer, upload.GetOffset32(), upload.GetSize32());
                        descriptorSet->Update();
                    }
                }
            }
            if (!descriptorSet)
            {
                m_Table.Reset();
                NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID のフレーム資源を借りられないため、画像を 0 でクリアします");
            }
        }

        commandList->BeginRenderPass(m_RenderPass, framebuffer);
        if (descriptorSet)
        {
            commandList->SetViewport(context.GetActiveLocalViewport());
            commandList->SetScissor(context.GetActiveLocalScissor());
            commandList->SetPipeline(m_Pipeline);
            commandList->SetDescriptorSet(descriptorSet, 0);
            commandList->Draw(3, 0);
            m_TableFrameNumber = context.FrameNumber;
        }
        commandList->EndRenderPass();
    }
} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
