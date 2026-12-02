// 撮影の AOV 用に、可視バッファの解決と不透明メッシュの再描画で画素ごとの連番を Capture.ObjectId へ書く。
#include "ObjectIdExportPass.h"

#if NORVES_ENABLE_STATS

#include "Logging/LogMacros.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FramePacket.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinningComputePass.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VisibilityRasterPass.h"
#include "Rendering/Wind.h"
#include "RHI/IRenderPass.h"

#include <algorithm>
#include <cstddef>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr RHI::Format ObjectIdFormat = RHI::Format::R32_FLOAT;
        constexpr uint32_t MegaRange = 0;
        constexpr uint32_t ProceduralRange = 2;
        constexpr uint32_t SkinnedRange = 4;
        constexpr uint32_t LookupHeaderWords = 6;

        // GBufferVertex.glsl の MVPData と同じ std140 の配置。再描画で使わない欄は 0 にする。
        struct alignas(16) ObjectIdVertexUniform
        {
            float view[16];
            float projection[16];
            float previousView[16];
            float previousProjection[16];
            float cameraPosition[4];
            float unused[7][4];
            float vertexAnimTime[4];
            float specularAAParams[4];
            float vertexAnimMaterial0[4];
            float vertexAnimMaterial1[4];
        };
        static_assert(offsetof(ObjectIdVertexUniform, cameraPosition) == 256u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimTime) == 384u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimMaterial0) == 416u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimMaterial1) == 432u);
        static_assert(sizeof(ObjectIdVertexUniform) == 448u);

        struct alignas(16) VertexAnimationWindFrame
        {
            float windA[4];
            float windB[4];
        };
        static_assert(sizeof(VertexAnimationWindFrame) == 32u);

        RHI::DescriptorSetDesc MakeRedrawDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings = {
                {0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel},
                {7, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex},
                {12, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Vertex},
                {13, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel},
            };
            return desc;
        }

        uint32_t GetMeshInstanceCount(const DrawParams& draw, uint64_t instanceCapacity)
        {
            if (draw.PayloadKind != DrawPayloadKind::Mesh || !draw.MeshHandle.IsValid())
            {
                return 0u;
            }
            const uint32_t count = std::max(1u, draw.InstanceCount);
            return static_cast<uint64_t>(draw.FirstInstance) + count <= instanceCapacity ? count : 0u;
        }

        bool CanRedrawMesh(const DrawParams& draw, uint64_t instanceCapacity, const MeshResources& meshes)
        {
            if (GetMeshInstanceCount(draw, instanceCapacity) == 0u)
            {
                return false;
            }
            const auto* mesh = meshes.GetGPUData(draw.MeshHandle);
            return mesh && mesh->VertexBuffer && mesh->IndexBuffer;
        }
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

            m_RedrawVertexShader = context.ShaderMgr->LoadShader("object_id.vert", RHI::ShaderStage::Vertex);
            m_RedrawPixelShader = context.ShaderMgr->LoadShader("object_id.frag", RHI::ShaderStage::Pixel);
            m_RedrawDescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(MakeRedrawDescriptorSetDesc());
        }

        if (!m_Pipeline)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の全画面解決に必要な描画資源を作れませんでした");
        }
        if (!m_RedrawVertexShader || !m_RedrawPixelShader || !m_RedrawDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の再描画に必要なシェーダーや記述子の形を作れませんでした");
        }
        return true;
    }

    void ObjectIdExportPass::Shutdown()
    {
        m_Pipeline.reset();
        m_DescriptorSetLayout.reset();
        m_Sampler.reset();
        m_RenderPass.reset();
        m_RedrawPipeline.reset();
        m_RedrawRenderPass.reset();
        m_RedrawVertexShader.reset();
        m_RedrawPixelShader.reset();
        m_RedrawDescriptorSetLayout.reset();
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        m_DepthHandle = {};
        m_Table.Reset();
        m_TableFrameNumber = UINT64_MAX;
        m_bInitialized = false;
    }

    void ObjectIdExportPass::Declare(RenderGraphBuilder& builder)
    {
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        m_DepthHandle = {};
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
        builder.TryUseAttachment(RenderGraphResourceNames::GBufferDepth, m_DepthHandle,
                                 RGAttachmentKind::DepthStencil, RGAttachmentMutability::ReadOnly,
                                 RHI::AttachmentLoadOp::Load, RHI::AttachmentStoreOp::Store,
                                 RHI::ResourceState::DepthRead, RHI::ResourceState::DepthRead);
        builder.PreserveInsertionOrder();
    }

    RHI::FramebufferPtr ObjectIdExportPass::PrepareRedrawFramebuffer(
        ViewRenderContext& context, const RHI::TexturePtr& color, const RHI::TexturePtr& depth)
    {
        if (!depth || color->GetWidth() != depth->GetWidth() || color->GetHeight() != depth->GetHeight() ||
            !m_RedrawVertexShader || !m_RedrawPixelShader || !m_RedrawDescriptorSetLayout)
        {
            return {};
        }

        if (!m_RedrawPipeline || m_RedrawRenderPass->GetDepthStencilFormat() != depth->GetFormat())
        {
            m_RedrawPipeline.reset();

            RHI::RenderPassDesc renderPassDesc;
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.format = ObjectIdFormat;
            colorAttachment.clear = false;
            colorAttachment.loadOp = RHI::AttachmentLoadOp::Load;
            colorAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            colorAttachment.initialState = RHI::ResourceState::ShaderResource;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            renderPassDesc.colorAttachments.push_back(colorAttachment);
            renderPassDesc.hasDepthStencil = true;
            auto& depthAttachment = renderPassDesc.depthStencilAttachment;
            depthAttachment.format = depth->GetFormat();
            depthAttachment.isDepthStencil = true;
            depthAttachment.clear = false;
            depthAttachment.loadOp = RHI::AttachmentLoadOp::Load;
            depthAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            depthAttachment.initialState = RHI::ResourceState::DepthRead;
            depthAttachment.finalState = RHI::ResourceState::DepthRead;
            m_RedrawRenderPass = context.Device->CreateRenderPass(renderPassDesc);
            if (!m_RedrawRenderPass)
            {
                return {};
            }

            RHI::GraphicsPipelineDesc pipelineDesc;
            pipelineDesc.vertexShader = m_RedrawVertexShader;
            pipelineDesc.pixelShader = m_RedrawPixelShader;
            pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            pipelineDesc.vertexBindings.push_back({0, sizeof(Mesh3DVertex), RHI::VertexInputRate::Vertex});
            pipelineDesc.vertexAttributes = {
                {0, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Mesh3DVertex, Position)},
                {1, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Mesh3DVertex, Normal)},
                {2, 0, RHI::Format::R32G32_FLOAT, offsetof(Mesh3DVertex, TexCoord)},
            };
            pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
            pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
            pipelineDesc.depthStencilState.depthTestEnable = true;
            pipelineDesc.depthStencilState.depthWriteEnable = false;
            pipelineDesc.depthStencilState.depthCompareOp = RHI::CompareOp::Equal;
            pipelineDesc.blendState.attachments.push_back(RHI::BlendAttachmentDesc{});
            pipelineDesc.renderPass = m_RedrawRenderPass;
            pipelineDesc.descriptorSetLayouts.push_back(MakeRedrawDescriptorSetDesc());
            m_RedrawPipeline = context.Device->CreateGraphicsPipeline(pipelineDesc);
            if (!m_RedrawPipeline)
            {
                return {};
            }
        }

        RHI::FramebufferDesc framebufferDesc;
        framebufferDesc.renderPass = m_RedrawRenderPass;
        framebufferDesc.colorTargets.push_back(color);
        framebufferDesc.depthStencilTarget = depth;
        framebufferDesc.width = color->GetWidth();
        framebufferDesc.height = color->GetHeight();
        return context.Device->CreateFramebuffer(framebufferDesc);
    }

    bool ObjectIdExportPass::EnqueueRedraw(ViewRenderContext& context, const RHI::FramebufferPtr& framebuffer,
                                         const FrameUploadAllocation& lookup)
    {
        VertexAnimationWindFrame windFrame{};
        PackVertexAnimationWindConstants(context.Wind, windFrame.windA, windFrame.windB);
        const FrameUploadAllocation wind = context.FrameResources->AllocateConstants(windFrame);
        if (!wind.IsValid())
        {
            return false;
        }

        ObjectIdVertexUniform frameUniform{};
        CameraViewConstants cameraConstants;
        if (const CameraProxy* camera = context.GetActiveCamera())
        {
            cameraConstants = CameraViewConstants::BuildForDevice(*camera, context.GetActiveAspectRatio(), context.Device);
            cameraConstants.CopyCameraPosition(frameUniform.cameraPosition);
        }
        else
        {
            frameUniform.cameraPosition[1] = 1.5f;
            frameUniform.cameraPosition[2] = 4.0f;
            frameUniform.cameraPosition[3] = 1.0f;
        }
        cameraConstants.CopyShaderView(frameUniform.view);
        cameraConstants.CopyShaderProjection(frameUniform.projection);
        cameraConstants.CopyShaderView(frameUniform.previousView);
        cameraConstants.CopyShaderProjection(frameUniform.previousProjection);
        MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                         frameUniform.vertexAnimTime);

        auto* meshes = context.Resources.Meshes;
        const auto* materials = context.Resources.Materials;
        const uint64_t instanceBytes = context.InstanceDataBuffer->GetSize();
        const uint64_t instanceCapacity = instanceBytes / sizeof(GPUSceneInstanceData);
        auto draws = MakeShared<Container::VariableArray<DrawCommand>>();
        Container::UnorderedMap<uint64_t, RHI::DescriptorSetPtr> materialDescriptors;
        for (const DrawCommand& source : context.GetActiveOpaqueCommands())
        {
            if (!CanRedrawMesh(source.Draw, instanceCapacity, *meshes))
            {
                continue;
            }

            const MaterialHandle material = source.Draw.MaterialHandle;
            const auto [entry, bInserted] = materialDescriptors.try_emplace(material.Id);
            auto& descriptorSet = entry->second;
            if (bInserted)
            {
                ObjectIdVertexUniform uniform = frameUniform;
                if (const auto* data = materials && material.IsValid() ? materials->GetData(material) : nullptr)
                {
                    PackVertexAnimationMaterialConstants(data->VertexAnimation,
                                                         uniform.vertexAnimMaterial0, uniform.vertexAnimMaterial1);
                }

                const FrameUploadAllocation constants = context.FrameResources->AllocateConstants(uniform);
                if (!constants.IsValid())
                {
                    continue;
                }
                const FrameDescriptorAllocation descriptor =
                    context.FrameResources->AllocateDescriptorSet(m_RedrawDescriptorSetLayout);
                if (!descriptor.IsValid())
                {
                    continue;
                }
                descriptorSet = descriptor.Set;
                descriptorSet->BindConstantBuffer(0, constants.Buffer, constants.GetOffset32(), constants.GetSize32());
                descriptorSet->BindStorageBuffer(7, context.InstanceDataBuffer, 0, static_cast<uint32_t>(instanceBytes));
                descriptorSet->BindConstantBuffer(12, wind.Buffer, wind.GetOffset32(), wind.GetSize32());
                descriptorSet->BindStorageBuffer(13, lookup.Buffer, lookup.GetOffset32(), lookup.GetSize32());
                descriptorSet->Update();
            }
            if (descriptorSet)
            {
                DrawCommand& draw = draws->emplace_back(source);
                draw.Pipeline = m_RedrawPipeline;
                draw.DescriptorSet = descriptorSet;
                draw.DescriptorSetSlot = 0;
            }
        }

        if (draws->empty())
        {
            return false;
        }
        // 直前の色の書き込みを、再描画の添付の読み込みから参照できるようにする。
        context.CommandList->GlobalMemoryBarrier();
        context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(m_RedrawRenderPass, framebuffer, draws,
                                                                      context.GetActiveLocalViewport(),
                                                                      context.GetActiveLocalScissor(), meshes));
        return true;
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
            const uint32_t instanceCount = GetMeshInstanceCount(draw, instanceCapacity);
            if (instanceCount == 0u)
            {
                continue;
            }
            const uint64_t end = static_cast<uint64_t>(draw.FirstInstance) + instanceCount;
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

        const RHI::TexturePtr visibility =
            m_VisibilityHandle.IsValid() ? resources.GetTexture(m_VisibilityHandle) : RHI::TexturePtr{};
        const RHI::BufferPtr records = m_RasterPass ? m_RasterPass->GetRecordTable() : RHI::BufferPtr{};
        const uint64_t recordBytes = records ? m_RasterPass->GetRecordTableBytes() : 0u;
        FrameDescriptorAllocation resolve;
        RHI::FramebufferPtr redrawFramebuffer;
        if (context.FrameResources)
        {
            if (m_Pipeline && visibility && records && recordBytes >= sizeof(VisibilityBuffer::DrawRecord) &&
                recordBytes <= UINT32_MAX)
            {
                resolve = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout);
                if (!resolve.IsValid())
                {
                    NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の全画面解決の記述子を借りられませんでした");
                }
            }

            const uint64_t instanceBytes = context.InstanceDataBuffer ? context.InstanceDataBuffer->GetSize() : 0u;
            const uint64_t instanceCapacity = instanceBytes / sizeof(GPUSceneInstanceData);
            const DrawCommandView commands = context.GetActiveOpaqueCommands();
            const auto* meshes = context.Resources.Meshes;
            if (m_DepthHandle.IsValid() && meshes && instanceBytes <= UINT32_MAX &&
                (context.PendingFrameCommands || context.Renderer) && !commands.empty() &&
                std::any_of(commands.begin(), commands.end(), [&](const DrawCommand& command)
                {
                    return CanRedrawMesh(command.Draw, instanceCapacity, *meshes);
                }))
            {
                redrawFramebuffer = PrepareRedrawFramebuffer(context, output, resources.GetTexture(m_DepthHandle));
            }
        }

        FrameUploadAllocation upload;
        if (resolve.IsValid() || redrawFramebuffer)
        {
            const auto lookup = BuildLookup(context);
            const uint64_t lookupBytes = lookup.size() * sizeof(uint32_t);
            if (lookupBytes <= UINT32_MAX)
            {
                upload = context.FrameResources->AllocateUploadData(lookup.data(), lookupBytes, FrameUploadUsage::Storage);
            }
            if (!upload.IsValid())
            {
                NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の連番表を GPU に渡せませんでした");
            }
        }

        const bool bResolve = resolve.IsValid() && upload.IsValid();
        if (bResolve)
        {
            resolve.Set->BindTexture(0, visibility);
            resolve.Set->BindSampler(0, m_Sampler);
            resolve.Set->BindStorageBuffer(1, records, 0, static_cast<uint32_t>(recordBytes));
            resolve.Set->BindStorageBuffer(2, upload.Buffer, upload.GetOffset32(), upload.GetSize32());
            resolve.Set->Update();
        }

        commandList->BeginRenderPass(m_RenderPass, framebuffer);
        if (bResolve)
        {
            commandList->SetViewport(context.GetActiveLocalViewport());
            commandList->SetScissor(context.GetActiveLocalScissor());
            commandList->SetPipeline(m_Pipeline);
            commandList->SetDescriptorSet(resolve.Set, 0);
            commandList->Draw(3, 0);
        }
        commandList->EndRenderPass();

        const bool bRedrawn = redrawFramebuffer && upload.IsValid() && EnqueueRedraw(context, redrawFramebuffer, upload);
        if (bResolve || bRedrawn)
        {
            m_TableFrameNumber = context.FrameNumber;
        }
        else
        {
            m_Table.Reset();
        }
    }
} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
