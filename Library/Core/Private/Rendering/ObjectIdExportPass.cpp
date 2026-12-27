// 撮影用に可視バッファを解決し、不透明物を GBuffer の順で再描画して、深度と一致した最初の ID を保持する。
#include "ObjectIdExportPass.h"

#if NORVES_ENABLE_STATS

#include "Logging/LogMacros.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/FurShellLod.h"
#include "Rendering/GBufferPass.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/SkinningComputePass.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VisibilityRasterPass.h"
#include "Rendering/VisibilityResolvePass.h"
#include "Rendering/Wind.h"
#include "RHI/IRenderPass.h"

#include <algorithm>
#include <cstddef>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr RHI::Format ObjectIdFormat = RHI::Format::R32G32B32A32_FLOAT;
        constexpr RHI::Format VisDepthSnapshotFormat = RHI::Format::R32_FLOAT;
        constexpr uint32_t MegaRange = 0;
        constexpr uint32_t ProceduralRange = 2;
        constexpr uint32_t SkinnedRange = 4;
        constexpr uint32_t LookupHeaderWords = 6;

        RHI::RenderPassPtr CreateObjectIdClearRenderPass(RHI::IDevice& device, RHI::Format format)
        {
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.format = format;
            colorAttachment.clearColor[3] = format == ObjectIdFormat ? 0.0f : 1.0f;
            colorAttachment.initialState = RHI::ResourceState::RenderTarget;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            RHI::RenderPassDesc desc;
            desc.colorAttachments.push_back(colorAttachment);
            return device.CreateRenderPass(desc);
        }

        RHI::FramebufferPtr CreateObjectIdColorFramebuffer(RHI::IDevice& device, const RHI::RenderPassPtr& renderPass,
                                                           const RHI::TexturePtr& color)
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = renderPass;
            desc.colorTargets.push_back(color);
            desc.width = color->GetWidth();
            desc.height = color->GetHeight();
            return device.CreateFramebuffer(desc);
        }

        RHI::SamplerPtr CreateObjectIdSampler(RHI::IDevice& device)
        {
            RHI::SamplerDesc desc;
            desc.filterMin = RHI::FilterMode::Point;
            desc.filterMag = RHI::FilterMode::Point;
            desc.filterMip = RHI::FilterMode::Point;
            desc.addressU = RHI::TextureAddressMode::Clamp;
            desc.addressV = RHI::TextureAddressMode::Clamp;
            desc.addressW = RHI::TextureAddressMode::Clamp;
            return device.CreateSampler(desc);
        }

        RHI::PipelinePtr CreateObjectIdFullscreenPipeline(RHI::IDevice& device, const RHI::RenderPassPtr& renderPass,
                                                           const RHI::ShaderPtr& vertexShader, const RHI::ShaderPtr& pixelShader,
                                                           const RHI::DescriptorSetLayoutPtr& layout, bool bCompareDepth)
        {
            RHI::GraphicsPipelineDesc desc;
            desc.vertexShader = vertexShader;
            desc.pixelShader = pixelShader;
            desc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            desc.rasterState.cullMode = RHI::CullMode::None;
            desc.depthStencilState.depthTestEnable = bCompareDepth;
            desc.depthStencilState.depthWriteEnable = false;
            desc.depthStencilState.depthCompareOp = RHI::CompareOp::Equal;
            desc.blendState.attachments.push_back(bCompareDepth ? ObjectIdBlendAttachment : RHI::BlendAttachmentDesc{});
            desc.renderPass = renderPass;
            desc.descriptorSetLayouts.push_back(layout->GetDesc());
            return device.CreateGraphicsPipeline(desc);
        }

        // GBufferVertex.glsl の MVPData と同じ std140 の配置。再描画で使わない欄は 0 にする。
        struct alignas(16) ObjectIdVertexUniform
        {
            float view[16];
            float projection[16];
            float previousView[16];
            float previousProjection[16];
            float cameraPosition[4];
            float unused[6][4];
            float vertexAnimInstanceParams[4];
            float vertexAnimTime[4];
            float specularAAParams[4];
            float vertexAnimMaterial0[4];
            float vertexAnimMaterial1[4];
        };
        static_assert(offsetof(ObjectIdVertexUniform, cameraPosition) == 256u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimInstanceParams) == 368u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimTime) == 384u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimMaterial0) == 416u);
        static_assert(offsetof(ObjectIdVertexUniform, vertexAnimMaterial1) == 432u);
        static_assert(sizeof(ObjectIdVertexUniform) == 448u);

        // FurStrand.glsl の MVPData に合わせ、通常の頂点定数の後ろに毛の定数を並べる。
        struct FurObjectIdVertexUniform
        {
            ObjectIdVertexUniform Object;
            float unusedViewClearanceAndDissolve[8][4];
            FurMaterialGpuParams Material;
            FurShellDrawGpuParams Draw;
        };
        static_assert(offsetof(FurObjectIdVertexUniform, Material) == 576u);
        static_assert(offsetof(FurObjectIdVertexUniform, Draw) == 1072u);
        static_assert(sizeof(FurObjectIdVertexUniform) == 1104u);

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

        RHI::DescriptorSetDesc MakeSkinnedRedrawDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings = {
                {0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Vertex},
                {8, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex},
                {9, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex},
                {10, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex},
                {12, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Vertex},
                {14, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel},
            };
            return desc;
        }

        template <typename Vertex>
        const RHI::PipelinePtr& GetOrCreateRedrawPipeline(RHI::PipelinePtr& pipeline, RHI::IDevice& device,
                                                          const RHI::RenderPassPtr& renderPass,
                                                          const RHI::ShaderPtr& vertexShader, const RHI::ShaderPtr& pixelShader,
                                                          const RHI::DescriptorSetLayoutPtr& layout, RHI::CullMode cull)
        {
            if (pipeline || !vertexShader || !pixelShader || !layout)
            {
                return pipeline;
            }
            RHI::GraphicsPipelineDesc desc;
            desc.vertexShader = vertexShader;
            desc.pixelShader = pixelShader;
            desc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            desc.vertexBindings.push_back({0, sizeof(Vertex), RHI::VertexInputRate::Vertex});
            desc.vertexAttributes = {
                {0, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Vertex, Position)},
                {1, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Vertex, Normal)},
                {2, 0, RHI::Format::R32G32_FLOAT, offsetof(Vertex, TexCoord)},
            };
            desc.rasterState.cullMode = cull;
            desc.rasterState.frontFace = RHI::FrontFace::Clockwise;
            desc.depthStencilState.depthTestEnable = true;
            desc.depthStencilState.depthWriteEnable = false;
            desc.depthStencilState.depthCompareOp = RHI::CompareOp::Equal;
            desc.blendState.attachments.push_back(ObjectIdBlendAttachment);
            desc.renderPass = renderPass;
            desc.descriptorSetLayouts.push_back(layout->GetDesc());
            pipeline = device.CreateGraphicsPipeline(desc);
            return pipeline;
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

        bool IsFurShellDraw(const DrawCommand& command)
        {
            return command.Draw.PayloadKind == DrawPayloadKind::Skinned && command.Skinned.Fur;
        }

        Container::TSharedPtr<const SkinnedMeshFrameLease> FindSkinnedRedrawLease(
            const ViewRenderContext& context, const DrawCommand& command, const GBufferProgramRegistry* programs)
        {
            const auto& skinned = command.Skinned;
            if (command.Draw.PayloadKind != DrawPayloadKind::Skinned || command.Draw.bInstanced ||
                command.Draw.InstanceCount != 1 || !context.SkinnedMeshes)
            {
                return {};
            }

            const bool bFurShell = IsFurShellDraw(command);
            if (bFurShell)
            {
                const auto* program = programs ? programs->Find(MakeGBufferProgramId(FurShellGBufferProgramName)) : nullptr;
                if (program && !program->SkinnedVertexShader.empty() &&
                    program->SkinnedVertexShader != "skinned_fur_gbuffer.vert")
                {
                    return {};
                }
            }
            else if (const auto* materials = context.Resources.Materials;
                     materials && command.Draw.MaterialHandle.IsValid())
            {
                const auto* material = materials->GetData(command.Draw.MaterialHandle);
                if (material && material->ProgramId != kStandardGBufferProgramId)
                {
                    const auto* program = programs ? programs->Find(material->ProgramId) : nullptr;
                    // ディゾルブは skinned_gbuffer.vert と同じ式で頂点位置を計算する。
                    if (!programs || (program && !program->SkinnedVertexShader.empty() &&
                                      program->SkinnedVertexShader != "skinned_gbuffer_dissolve.vert"))
                    {
                        return {};
                    }
                }
            }

            if (skinned.PassKind == SkinnedMeshPassKind::GBuffer)
            {
                return skinned.Prepared.IsValid() && skinned.Prepared.PreviousPaletteBuffer &&
                       skinned.FrameLease && skinned.FrameLease->IsValid() &&
                       (bFurShell || (skinned.ShellCount > 0 && skinned.ShellCount <= FurMaxLayerCount))
                    ? skinned.FrameLease : nullptr;
            }

            // FramePacket の描画は GPU 準備前なので、スナップショットから借用を確認する。
            if (skinned.PassKind != SkinnedMeshPassKind::None || skinned.BonePalette.empty() ||
                !context.SnapshotSkinnedMeshFrameLeases ||
                skinned.FrameLeaseIndex >= context.SnapshotSkinnedMeshFrameLeases->size())
            {
                return {};
            }
            const auto& lease = (*context.SnapshotSkinnedMeshFrameLeases)[skinned.FrameLeaseIndex];
            return lease && lease->IsValid() &&
                   (lease->ComponentId == 0 || lease->ComponentId == command.Draw.SourceMeshComponentId)
                ? lease : nullptr;
        }

        bool PrepareSkinnedRedraw(ViewRenderContext& context, DrawCommand& command,
                                  const Container::TSharedPtr<const SkinnedMeshFrameLease>& lease,
                                  const SkinnedLodView& skinnedLodView)
        {
            auto& skinned = command.Skinned;
            if (skinned.PassKind == SkinnedMeshPassKind::None)
            {
                // GBuffer と同じ姿勢と変換を渡し、GPU ストアが保持するパレットを使う。
                const bool bHasPrevious = skinned.bHasPrevious &&
                                          skinned.PreviousBonePalette.size() == skinned.BonePalette.size();
                if (!context.SkinnedMeshes->PrepareDraw(lease, skinned.BonePalette, command.Draw.WorldMatrix,
                                                        skinned.Prepared,
                                                        bHasPrevious ? &skinned.PreviousBonePalette : &skinned.BonePalette,
                                                        bHasPrevious ? &skinned.PreviousWorldMatrix : &command.Draw.WorldMatrix) ||
                    !skinned.Prepared.IsValid() || !skinned.Prepared.PreviousPaletteBuffer)
                {
                    return false;
                }
                skinned.PassKind = SkinnedMeshPassKind::GBuffer;
                skinned.FrameLease = lease;
                skinned.ShellCount = 1u;
            }
            if (context.SkinnedMeshes->ResolvePartDraws(lease, command, skinnedLodView, 0.0f, skinned.PartDraws) &&
                skinned.PartDraws.empty())
            {
                return false;
            }
            return true;
        }
    }

    bool ObjectIdVisDepthSnapshotPass::Initialize(ViewRenderContext& context)
    {
        if (!context.Device)
        {
            return false;
        }

        m_RenderPass = CreateObjectIdClearRenderPass(*context.Device, VisDepthSnapshotFormat);
        if (!m_RenderPass)
        {
            return false;
        }

        if (context.ShaderMgr)
        {
            const auto vertex = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
            const auto pixel = context.ShaderMgr->LoadShader("object_id_depth_snapshot.frag", RHI::ShaderStage::Pixel);
            RHI::DescriptorSetDesc desc;
            desc.bindings.push_back({0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(desc);
            m_Sampler = CreateObjectIdSampler(*context.Device);
            if (vertex && pixel && m_DescriptorSetLayout && m_Sampler)
            {
                m_Pipeline = CreateObjectIdFullscreenPipeline(*context.Device, m_RenderPass, vertex, pixel,
                                                               m_DescriptorSetLayout, false);
            }
        }
        if (!m_Pipeline)
        {
            NORVES_LOG_WARNING("ObjectIdVisDepthSnapshotPass", "撮影用の可視バッファ深度を保存する描画資源を作れませんでした");
        }
        m_bInitialized = true;
        return true;
    }

    void ObjectIdVisDepthSnapshotPass::Shutdown()
    {
        m_Pipeline.reset();
        m_DescriptorSetLayout.reset();
        m_Sampler.reset();
        m_RenderPass.reset();
        m_DepthHandle = {};
        m_OutputHandle = {};
        m_SnapshotFrameNumber = UINT64_MAX;
        m_bInitialized = false;
    }

    void ObjectIdVisDepthSnapshotPass::Declare(RenderGraphBuilder& builder)
    {
        m_DepthHandle = {};
        m_OutputHandle = {};
        m_SnapshotFrameNumber = UINT64_MAX;
        const ViewRenderContext* context = builder.GetContext();
        const uint32_t width = context ? context->GetActiveRenderWidth() : 0;
        const uint32_t height = context ? context->GetActiveRenderHeight() : 0;
        if (width == 0 || height == 0)
        {
            return;
        }

        builder.TryReadTexture(RenderGraphResourceNames::GBufferDepth, m_DepthHandle,
                               RHI::ResourceState::ShaderResource);
        m_OutputHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::CaptureObjectIdVisDepth,
            RGTextureDesc::RenderTarget(width, height, VisDepthSnapshotFormat, "Capture_ObjectIdVisDepth"),
            RGAttachmentKind::Color, RHI::AttachmentLoadOp::Clear, RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
        builder.PreserveInsertionOrder();
    }

    void ObjectIdVisDepthSnapshotPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        m_SnapshotFrameNumber = UINT64_MAX;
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
        const RHI::FramebufferPtr framebuffer = CreateObjectIdColorFramebuffer(*context.Device, m_RenderPass, output);
        if (!framebuffer)
        {
            return;
        }

        FrameDescriptorAllocation copy;
        if (m_Pipeline && context.FrameResources && m_DepthHandle.IsValid() && m_ResolvePass &&
            m_ResolvePass->CanResolve(context.Device, context.GetActiveDebugMode()))
        {
            const RHI::TexturePtr depth = resources.GetTexture(m_DepthHandle);
            if (depth && depth->GetWidth() == output->GetWidth() && depth->GetHeight() == output->GetHeight())
            {
                copy = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout);
                if (copy.IsValid())
                {
                    copy.Set->BindTexture(0, depth);
                    copy.Set->BindSampler(0, m_Sampler);
                    copy.Set->Update();
                }
                else
                {
                    NORVES_LOG_WARNING("ObjectIdVisDepthSnapshotPass", "撮影用の可視バッファ深度を保存する記述子を借りられませんでした");
                }
            }
        }

        commandList->BeginRenderPass(m_RenderPass, framebuffer);
        if (copy.IsValid())
        {
            commandList->SetViewport(context.GetActiveLocalViewport());
            commandList->SetScissor(context.GetActiveLocalScissor());
            commandList->SetPipeline(m_Pipeline);
            commandList->SetDescriptorSet(copy.Set, 0);
            commandList->Draw(3, 0);
        }
        commandList->EndRenderPass();
        if (copy.IsValid())
        {
            m_SnapshotFrameNumber = context.FrameNumber;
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
        if (objectId == 0u)
        {
            return 0u;
        }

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

        m_RenderPass = CreateObjectIdClearRenderPass(*device, ObjectIdFormat);
        if (!m_RenderPass)
        {
            return false;
        }

        m_bInitialized = true;
        if (context.ShaderMgr)
        {
            if (m_VisDepthSnapshotPass)
            {
                m_ResolveVertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
                m_ResolvePixelShader = context.ShaderMgr->LoadShader("object_id_resolve.frag", RHI::ShaderStage::Pixel);
                RHI::DescriptorSetDesc descriptorDesc;
                descriptorDesc.bindings = {
                    {0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel},
                    {1, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel},
                    {2, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel},
                    {3, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel},
                };
                m_ResolveDescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(descriptorDesc);
                m_ResolveSampler = CreateObjectIdSampler(*device);
            }

            m_RedrawVertexShader = context.ShaderMgr->LoadShader("object_id.vert", RHI::ShaderStage::Vertex);
            m_RedrawPixelShader = context.ShaderMgr->LoadShader("object_id.frag", RHI::ShaderStage::Pixel);
            m_RedrawDescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(MakeRedrawDescriptorSetDesc());
            m_SkinnedRedrawVertexShader = context.ShaderMgr->LoadShader("object_id_skinned.vert", RHI::ShaderStage::Vertex);
            m_FurRedrawVertexShader = context.ShaderMgr->LoadShader("object_id_skinned_fur.vert", RHI::ShaderStage::Vertex);
            m_SkinnedRedrawPixelShader = context.ShaderMgr->LoadShader("object_id_constant.frag", RHI::ShaderStage::Pixel);
            m_SkinnedRedrawDescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(MakeSkinnedRedrawDescriptorSetDesc());
        }

        RHI::DescriptorSetDesc megaLookupLayout;
        megaLookupLayout.bindings.push_back({0, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel});
        m_MegaRedrawDescriptorSetLayout = device->GetOrCreateDescriptorSetLayout(megaLookupLayout);
        if (!m_MegaRedrawDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の MegaGeometry 再描画に必要な記述子の形を作れませんでした");
        }

        if (m_VisDepthSnapshotPass &&
            (!m_ResolveVertexShader || !m_ResolvePixelShader || !m_ResolveDescriptorSetLayout || !m_ResolveSampler))
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の全画面解決に必要な描画資源を作れませんでした");
        }
        if (!m_RedrawVertexShader || !m_RedrawPixelShader || !m_RedrawDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の再描画に必要なシェーダーや記述子の形を作れませんでした");
        }
        if (!m_SkinnedRedrawVertexShader || !m_SkinnedRedrawPixelShader || !m_SkinnedRedrawDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID のスキン再描画に必要なシェーダーや記述子の形を作れませんでした");
        }
        if (!m_FurRedrawVertexShader || !m_SkinnedRedrawPixelShader || !m_SkinnedRedrawDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の毛の殻の再描画に必要なシェーダーや記述子の形を作れませんでした");
        }
        return true;
    }

    void ObjectIdExportPass::Shutdown()
    {
        m_ResolvePipeline.reset();
        m_ResolveVertexShader.reset();
        m_ResolvePixelShader.reset();
        m_ResolveDescriptorSetLayout.reset();
        m_ResolveSampler.reset();
        m_RenderPass.reset();
        m_MegaRedrawLookupSet.reset();
        m_MegaRedrawFramebuffer.reset();
        m_RedrawRenderPass.reset();
        m_RedrawVertexShader.reset();
        m_RedrawPixelShader.reset();
        m_RedrawDescriptorSetLayout.reset();
        m_RedrawPipelines = {};
        m_SkinnedRedrawPipelines = {};
        m_FurRedrawPipelines = {};
        m_FurRedrawVertexShader.reset();
        m_SkinnedRedrawVertexShader.reset();
        m_SkinnedRedrawPixelShader.reset();
        m_SkinnedRedrawDescriptorSetLayout.reset();
        m_MegaRedrawDescriptorSetLayout.reset();
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        m_VisDepthSnapshotHandle = {};
        m_DepthHandle = {};
        m_Table.Reset();
        m_TableFrameNumber = UINT64_MAX;
        m_bInitialized = false;
    }

    void ObjectIdExportPass::Declare(RenderGraphBuilder& builder)
    {
        m_OutputHandle = {};
        m_VisibilityHandle = {};
        m_VisDepthSnapshotHandle = {};
        m_DepthHandle = {};
        m_MegaRedrawLookupSet.reset();
        m_MegaRedrawFramebuffer.reset();
        const ViewRenderContext* context = builder.GetContext();
        const uint32_t width = context ? context->GetActiveRenderWidth() : 0;
        const uint32_t height = context ? context->GetActiveRenderHeight() : 0;
        if (width == 0 || height == 0)
        {
            return;
        }

        if (m_VisDepthSnapshotPass &&
            builder.TryReadTexture(RenderGraphResourceNames::CaptureObjectIdVisDepth, m_VisDepthSnapshotHandle,
                                   RHI::ResourceState::ShaderResource))
        {
            builder.TryReadTexture(RenderGraphResourceNames::VisBufferId, m_VisibilityHandle,
                                   RHI::ResourceState::ShaderResource);
        }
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
        ViewRenderContext& context, const RHI::TexturePtr& color, const RHI::TexturePtr& depth,
        bool bResolve)
    {
        if (!depth || color->GetWidth() != depth->GetWidth() || color->GetHeight() != depth->GetHeight())
        {
            return {};
        }

        if (!m_RedrawRenderPass || m_RedrawRenderPass->GetDepthStencilFormat() != depth->GetFormat())
        {
            m_ResolvePipeline.reset();
            m_RedrawPipelines = {};
            m_SkinnedRedrawPipelines = {};
            m_FurRedrawPipelines = {};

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
        }

        if (bResolve && !m_ResolvePipeline)
        {
            m_ResolvePipeline = CreateObjectIdFullscreenPipeline(*context.Device, m_RedrawRenderPass,
                m_ResolveVertexShader, m_ResolvePixelShader, m_ResolveDescriptorSetLayout, true);
            if (!m_ResolvePipeline)
            {
                NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の深度照合に使う全画面パイプラインを作れませんでした");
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
                                         const FrameUploadAllocation& lookup, bool bRedrawMesh, bool bRedrawSkinned)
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
        const CameraProxy* activeCamera = context.GetActiveCamera();
        if (activeCamera)
        {
            cameraConstants =
                CameraViewConstants::BuildForDevice(*activeCamera, context.GetActiveAspectRatio(), context.Device);
            cameraConstants.CopyCameraPosition(frameUniform.cameraPosition);
        }
        else
        {
            frameUniform.cameraPosition[1] = 1.5f;
            frameUniform.cameraPosition[2] = 4.0f;
            frameUniform.cameraPosition[3] = 1.0f;
        }

        const SkinnedLodView skinnedLodView = activeCamera
            ? MakeSkinnedLodView(cameraConstants, context.GetActiveRenderHeight())
            : SkinnedLodView{};
        SkinnedViewFrustum skinnedViewFrustum;
        if (activeCamera && context.SnapshotScene && context.SnapshotScene->bSkinnedViewCulling)
        {
            skinnedViewFrustum = MakeSkinnedViewFrustum(cameraConstants.ViewProjectionMatrix);
        }

        cameraConstants.CopyShaderView(frameUniform.view);
        cameraConstants.CopyShaderProjection(frameUniform.projection);
        cameraConstants.CopyShaderView(frameUniform.previousView);
        cameraConstants.CopyShaderProjection(frameUniform.previousProjection);
        MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                         frameUniform.vertexAnimTime);

        auto* meshes = context.Resources.Meshes;
        const auto* materials = context.Resources.Materials;
        const uint64_t instanceBytes = context.InstanceDataBuffer ? context.InstanceDataBuffer->GetSize() : 0u;
        const uint64_t instanceCapacity = instanceBytes / sizeof(GPUSceneInstanceData);
        auto MakeVertexUniform = [&](const MaterialResourceData* material)
        {
            ObjectIdVertexUniform uniform = frameUniform;
            if (material)
            {
                PackVertexAnimationMaterialConstants(material->VertexAnimation,
                                                     uniform.vertexAnimMaterial0, uniform.vertexAnimMaterial1);
            }
            return uniform;
        };

        struct OverlayDraw
        {
            const DrawCommand* Source;
            DrawCommand Command;
        };

        auto draws = MakeShared<Container::VariableArray<DrawCommand>>();
        Container::VariableArray<OverlayDraw> overlayDraws;
        Container::UnorderedMap<uint64_t, RHI::DescriptorSetPtr> materialDescriptors;
        const auto prepareDraw = [&](const DrawCommand& source, const MaterialResourceData* materialData, bool bOverlay)
        {
            const auto appendDraw = [&](DrawCommand&& draw)
            {
                if (bOverlay)
                {
                    overlayDraws.push_back({&source, std::move(draw)});
                }
                else
                {
                    draws->push_back(std::move(draw));
                }
            };

            if (source.Draw.PayloadKind == DrawPayloadKind::Skinned)
            {
                if (!bRedrawSkinned)
                {
                    return;
                }
                // GBuffer と同じ視錐台判定で、GBuffer が描かなかったスキンと毛を描き直さない。
                if (!IsGBufferSkinnedDrawInView(source, skinnedViewFrustum, context.bVertexAnimationTestDisplacement))
                {
                    return;
                }
                const bool bFurShell = IsFurShellDraw(source);
                const auto cull = MakeGBufferPipelineKey(materialData, true, false, source.Skinned.Opacity).Cull;
                auto& variant = (bFurShell ? m_FurRedrawPipelines : m_SkinnedRedrawPipelines)[static_cast<size_t>(cull)];
                const auto& pipeline = GetOrCreateRedrawPipeline<SkinnedMeshVertex>(variant, *context.Device,
                    m_RedrawRenderPass, bFurShell ? m_FurRedrawVertexShader : m_SkinnedRedrawVertexShader,
                    m_SkinnedRedrawPixelShader, m_SkinnedRedrawDescriptorSetLayout, cull);
                if (!pipeline)
                {
                    return;
                }
                const auto lease = FindSkinnedRedrawLease(context, source, m_GBufferPrograms);
                if (!lease)
                {
                    return;
                }
                DrawCommand draw = source;
                if (!PrepareSkinnedRedraw(context, draw, lease, skinnedLodView))
                {
                    return;
                }

                const auto& prepared = draw.Skinned.Prepared;
                const uint64_t paletteBytes = prepared.PaletteBuffer->GetSize();
                const uint64_t vertexBytes = prepared.VertexBuffer->GetSize();
                const uint64_t previousBytes = prepared.PreviousPaletteBuffer->GetSize();
                if (paletteBytes > UINT32_MAX || vertexBytes > UINT32_MAX || previousBytes > UINT32_MAX)
                {
                    return;
                }
                const uint32_t id = m_Table.Assign(draw.Draw.ObjectId);
                if (id == 0u)
                {
                    return;
                }

                ObjectIdVertexUniform uniform = MakeVertexUniform(materialData);
                for (uint32_t i = 0; i < ShadingParamCount; ++i)
                {
                    uniform.vertexAnimInstanceParams[i] = draw.Draw.ShadingParams[i];
                }
                FrameUploadAllocation constants;
                if (bFurShell)
                {
                    const Math::Vector3 cameraPosition(uniform.cameraPosition[0], uniform.cameraPosition[1],
                                                       uniform.cameraPosition[2]);
                    auto& skinned = draw.Skinned;
                    const FurShellSelection shells = SelectFurShellsForDraw(skinned.Fur->Params, draw.Draw.WorldMatrix,
                        skinned.bHasLocalBounds, skinned.LocalBounds, cameraPosition);
                    skinned.ShellCount = shells.ShellCount;
                    skinned.LastShellFraction = shells.LastShellFraction;

                    float wetness = materialData ? materialData->ShadingParams[0] : -1.0f;
                    if (draw.Draw.ShadingParams[0] >= 0.0f)
                    {
                        wetness = draw.Draw.ShadingParams[0];
                    }
                    const float roughness = materialData ? materialData->Roughness : -1.0f;
                    FurObjectIdVertexUniform furUniform{};
                    furUniform.Object = uniform;
                    furUniform.Material = PackFurMaterialGpuParams(*skinned.Fur, std::max(wetness, 0.0f));
                    furUniform.Draw.Force[0] = skinned.FurForce.x;
                    furUniform.Draw.Force[1] = skinned.FurForce.y;
                    furUniform.Draw.Force[2] = skinned.FurForce.z;
                    furUniform.Draw.Force[3] = 0.0f;
                    furUniform.Draw.Shell[0] = static_cast<float>(skinned.ShellCount);
                    furUniform.Draw.Shell[1] = skinned.LastShellFraction;
                    furUniform.Draw.Shell[2] = static_cast<float>(skinned.ShellCount - 1u) + skinned.LastShellFraction;
                    furUniform.Draw.Shell[3] = roughness >= 0.0f ? roughness : 0.5f;
                    constants = context.FrameResources->AllocateConstants(furUniform);
                }
                else
                {
                    constants = context.FrameResources->AllocateConstants(uniform);
                }
                const uint32_t objectId[4] = {id};
                const FrameUploadAllocation idConstants = context.FrameResources->AllocateConstants(objectId);
                if (!constants.IsValid() || !idConstants.IsValid())
                {
                    return;
                }
                const FrameDescriptorAllocation descriptor =
                    context.FrameResources->AllocateDescriptorSet(m_SkinnedRedrawDescriptorSetLayout);
                if (!descriptor.IsValid())
                {
                    return;
                }

                descriptor.Set->BindConstantBuffer(0, constants.Buffer, constants.GetOffset32(), constants.GetSize32());
                descriptor.Set->BindStorageBuffer(8, prepared.PaletteBuffer, 0, static_cast<uint32_t>(paletteBytes));
                descriptor.Set->BindStorageBuffer(9, prepared.VertexBuffer, 0, static_cast<uint32_t>(vertexBytes));
                descriptor.Set->BindStorageBuffer(10, prepared.PreviousPaletteBuffer, 0, static_cast<uint32_t>(previousBytes));
                descriptor.Set->BindConstantBuffer(12, wind.Buffer, wind.GetOffset32(), wind.GetSize32());
                descriptor.Set->BindConstantBuffer(14, idConstants.Buffer, idConstants.GetOffset32(), idConstants.GetSize32());
                descriptor.Set->Update();
                draw.Pipeline = pipeline;
                draw.DescriptorSet = descriptor.Set;
                draw.DescriptorSetSlot = 0;
                appendDraw(std::move(draw));
                return;
            }

            if (!bRedrawMesh || !CanRedrawMesh(source.Draw, instanceCapacity, *meshes))
            {
                return;
            }
            const auto cull = MakeGBufferPipelineKey(materialData, false, false, 1.0f).Cull;
            const auto& pipeline = GetOrCreateRedrawPipeline<Mesh3DVertex>(
                m_RedrawPipelines[static_cast<size_t>(cull)], *context.Device, m_RedrawRenderPass,
                m_RedrawVertexShader, m_RedrawPixelShader, m_RedrawDescriptorSetLayout, cull);
            if (!pipeline)
            {
                return;
            }

            const auto [entry, bInserted] = materialDescriptors.try_emplace(source.Draw.MaterialHandle.Id);
            auto& descriptorSet = entry->second;
            if (bInserted)
            {
                const ObjectIdVertexUniform uniform = MakeVertexUniform(materialData);
                const FrameUploadAllocation constants = context.FrameResources->AllocateConstants(uniform);
                if (!constants.IsValid())
                {
                    return;
                }
                const FrameDescriptorAllocation descriptor =
                    context.FrameResources->AllocateDescriptorSet(m_RedrawDescriptorSetLayout);
                if (!descriptor.IsValid())
                {
                    return;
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
                DrawCommand draw = source;
                draw.Pipeline = pipeline;
                draw.DescriptorSet = descriptorSet;
                draw.DescriptorSetSlot = 0;
                appendDraw(std::move(draw));
            }
        };

        // 連番は従来どおり入力順で割り当て、重ね描きの発行だけを 2 周目に回す。
        const DrawCommandView commands = context.GetActiveOpaqueCommands();
        for (const DrawCommand& source : commands)
        {
            const MaterialHandle material = source.Draw.MaterialHandle;
            const auto* materialData = materials && material.IsValid() ? materials->GetData(material) : nullptr;
            prepareDraw(source, materialData, IsGBufferOverlayDrawCommand(source, materialData));
        }

        auto overlay = overlayDraws.begin();
        for (const DrawCommand& source : commands)
        {
            if (overlay == overlayDraws.end())
            {
                break;
            }
            if (overlay->Source == &source)
            {
                draws->push_back(std::move(overlay->Command));
                ++overlay;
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
                lookup.push_back(valid[row] && objectIds[row] != 0u ? m_Table.Assign(objectIds[row]) : 0u);
            }
        }

        const size_t proceduralBase = lookup.size();
        lookup[ProceduralRange] = static_cast<uint32_t>(proceduralBase);
        const uint64_t instanceCapacity = context.InstanceDataBuffer
            ? context.InstanceDataBuffer->GetSize() / sizeof(GPUSceneInstanceData)
            : 0u;
        const DrawCommandView commands = context.GetActiveOpaqueCommands();
        const auto* instanceObjectIds = context.SnapshotInstanceObjectIds;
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

            for (uint32_t i = 0; i < instanceCount; ++i)
            {
                const uint64_t instanceIndex = static_cast<uint64_t>(draw.FirstInstance) + i;
                uint64_t objectId = draw.bInstanced ? 0u : draw.ObjectId;
                if (instanceObjectIds && instanceIndex < instanceObjectIds->size())
                {
                    objectId = (*instanceObjectIds)[instanceIndex];
                }
                lookup[proceduralBase + instanceIndex] = m_Table.Assign(objectId);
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
        m_MegaRedrawLookupSet.reset();
        m_MegaRedrawFramebuffer.reset();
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
        const RHI::FramebufferPtr framebuffer = CreateObjectIdColorFramebuffer(*context.Device, m_RenderPass, output);
        if (!framebuffer)
        {
            return;
        }
        commandList->BeginRenderPass(m_RenderPass, framebuffer);
        commandList->EndRenderPass();

        const bool bHasSnapshot = m_VisDepthSnapshotPass && m_VisDepthSnapshotHandle.IsValid() &&
            m_VisDepthSnapshotPass->HasSnapshot(context.FrameNumber);
        const RHI::TexturePtr visDepthSnapshot =
            bHasSnapshot ? resources.GetTexture(m_VisDepthSnapshotHandle) : RHI::TexturePtr{};
        const RHI::TexturePtr visibility = visDepthSnapshot && m_VisibilityHandle.IsValid()
            ? resources.GetTexture(m_VisibilityHandle) : RHI::TexturePtr{};
        const RHI::BufferPtr records = visibility && m_RasterPass ? m_RasterPass->GetRecordTable() : RHI::BufferPtr{};
        const uint64_t recordBytes = records ? m_RasterPass->GetRecordTableBytes() : 0u;
        const bool bPrepareResolve = m_DepthHandle.IsValid() && visibility && records &&
            recordBytes >= sizeof(VisibilityBuffer::DrawRecord) && recordBytes <= UINT32_MAX &&
            m_ResolveVertexShader && m_ResolvePixelShader && m_ResolveDescriptorSetLayout && m_ResolveSampler;
        FrameDescriptorAllocation resolve;
        RHI::FramebufferPtr redrawFramebuffer;
        const bool bRedrawMega = m_MegaGeometryPass && m_DepthHandle.IsValid() &&
            m_MegaGeometryPass->HasObjectIdRedrawRecord(context);
        bool bRedrawMesh = false;
        bool bRedrawSkinned = false;
        if (context.FrameResources)
        {
            const uint64_t instanceBytes = context.InstanceDataBuffer ? context.InstanceDataBuffer->GetSize() : 0u;
            const uint64_t instanceCapacity = instanceBytes / sizeof(GPUSceneInstanceData);
            const DrawCommandView commands = context.GetActiveOpaqueCommands();
            const auto* meshes = context.Resources.Meshes;
            if (m_DepthHandle.IsValid() && (context.PendingFrameCommands || context.Renderer) && !commands.empty())
            {
                bRedrawMesh = meshes && m_RedrawVertexShader && m_RedrawPixelShader && m_RedrawDescriptorSetLayout &&
                    instanceBytes <= UINT32_MAX &&
                    std::any_of(commands.begin(), commands.end(), [&](const DrawCommand& command)
                    {
                        return CanRedrawMesh(command.Draw, instanceCapacity, *meshes);
                    });
                if (context.SkinnedMeshes && m_SkinnedRedrawPixelShader && m_SkinnedRedrawDescriptorSetLayout &&
                    (m_SkinnedRedrawVertexShader || m_FurRedrawVertexShader))
                {
                    bRedrawSkinned = std::any_of(commands.begin(), commands.end(), [&](const DrawCommand& command)
                    {
                        return static_cast<bool>(FindSkinnedRedrawLease(context, command, m_GBufferPrograms));
                    });
                }
            }
            if (bPrepareResolve || bRedrawMesh || bRedrawSkinned || bRedrawMega)
            {
                redrawFramebuffer = PrepareRedrawFramebuffer(context, output, resources.GetTexture(m_DepthHandle),
                                                             bPrepareResolve);
            }
            if (bPrepareResolve && redrawFramebuffer && m_ResolvePipeline)
            {
                resolve = context.FrameResources->AllocateDescriptorSet(m_ResolveDescriptorSetLayout);
                if (!resolve.IsValid())
                {
                    NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の全画面解決の記述子を借りられませんでした");
                }
            }
        }

        FrameUploadAllocation upload;
        if (redrawFramebuffer)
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
            resolve.Set->BindSampler(0, m_ResolveSampler);
            resolve.Set->BindStorageBuffer(1, records, 0, static_cast<uint32_t>(recordBytes));
            resolve.Set->BindStorageBuffer(2, upload.Buffer, upload.GetOffset32(), upload.GetSize32());
            resolve.Set->BindTexture(3, visDepthSnapshot);
            resolve.Set->BindSampler(3, m_ResolveSampler);
            resolve.Set->Update();

            // クリアした色を、深度を読むレンダーパスの添付で読み込めるようにする。
            commandList->GlobalMemoryBarrier();
            commandList->BeginRenderPass(m_RedrawRenderPass, redrawFramebuffer);
            commandList->SetViewport(context.GetActiveLocalViewport());
            commandList->SetScissor(context.GetActiveLocalScissor());
            commandList->SetPipeline(m_ResolvePipeline);
            commandList->SetDescriptorSet(resolve.Set, 0);
            commandList->Draw(3, 0);
            commandList->EndRenderPass();
        }

        if (bRedrawMega && redrawFramebuffer && upload.IsValid() && m_MegaRedrawDescriptorSetLayout)
        {
            const FrameDescriptorAllocation lookupSet =
                context.FrameResources->AllocateDescriptorSet(m_MegaRedrawDescriptorSetLayout);
            if (lookupSet.IsValid())
            {
                lookupSet.Set->BindStorageBuffer(0, upload.Buffer, upload.GetOffset32(), upload.GetSize32());
                lookupSet.Set->Update();
                m_MegaRedrawFramebuffer = redrawFramebuffer;
                m_MegaRedrawLookupSet = lookupSet.Set;
            }
            else
            {
                NORVES_LOG_WARNING("ObjectIdExportPass", "撮影用 ID の MegaGeometry 再描画の記述子を借りられませんでした");
            }
        }

        const bool bRedrawn = (bRedrawMesh || bRedrawSkinned) && redrawFramebuffer && upload.IsValid() &&
            EnqueueRedraw(context, redrawFramebuffer, upload, bRedrawMesh, bRedrawSkinned);
        if (bResolve || bRedrawn)
        {
            m_TableFrameNumber = context.FrameNumber;
        }
        else if (!m_MegaRedrawLookupSet)
        {
            m_Table.Reset();
        }
    }

    void ObjectIdMegaRedrawPass::Declare(RenderGraphBuilder& builder)
    {
        RGTextureHandle color;
        RGTextureHandle depth;
        m_bAttachmentsDeclared = builder.TryUseAttachment(
            RenderGraphResourceNames::CaptureObjectId, color, RGAttachmentKind::Color, RGAttachmentMutability::Write,
            RHI::AttachmentLoadOp::Load, RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::ShaderResource, RHI::ResourceState::ShaderResource) &&
            builder.TryUseAttachment(
                RenderGraphResourceNames::GBufferDepth, depth, RGAttachmentKind::DepthStencil,
                RGAttachmentMutability::ReadOnly, RHI::AttachmentLoadOp::Load, RHI::AttachmentStoreOp::Store,
                RHI::ResourceState::DepthRead, RHI::ResourceState::DepthRead);
        builder.PreserveInsertionOrder();
    }

    void ObjectIdMegaRedrawPass::Execute(RenderGraphResources&, ViewRenderContext& context)
    {
        const auto framebuffer = std::move(m_ExportPass.m_MegaRedrawFramebuffer);
        const auto lookupSet = std::move(m_ExportPass.m_MegaRedrawLookupSet);
        if (m_bAttachmentsDeclared && framebuffer && lookupSet && context.CommandList)
        {
            // 通常メッシュの再描画が書いた色を、MegaGeometry の添付から読み込めるようにする。
            context.CommandList->GlobalMemoryBarrier();
            if (m_ExportPass.m_MegaGeometryPass->RecordObjectIdRedraw(
                    context, m_ExportPass.m_RedrawRenderPass, framebuffer, lookupSet))
            {
                m_ExportPass.m_TableFrameNumber = context.FrameNumber;
            }
        }
        if (m_ExportPass.m_TableFrameNumber == UINT64_MAX)
        {
            m_ExportPass.m_Table.Reset();
        }
    }
} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
