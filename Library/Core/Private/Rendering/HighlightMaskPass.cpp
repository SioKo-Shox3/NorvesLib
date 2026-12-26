// メッシュと MegaGeometry のタグと深度を対にして書き、シーンの深度は遮蔽の判定にだけ使う。
#include "Rendering/HighlightMaskPass.h"

#include "Logging/LogMacros.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/Wind.h"
#include "Resource/SkeletalDrawRange.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/IRenderPass.h"
#include "RHI/ITexture.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <exception>

namespace NorvesLib::Core::Rendering
{
    // マスク用シェーダーの HighlightMaskData（std140）と同じ並び。
    struct alignas(16) HighlightMaskPass::MaskUniform
    {
        float View[16] = {};
        float Projection[16] = {};
        float VertexAnimInstanceParams[4] = {};
        float VertexAnimTime[4] = {};
        float VertexAnimMaterial0[4] = {};
        float VertexAnimMaterial1[4] = {};
        float WindA[4] = {};
        float WindB[4] = {};
        float TagValue = 0.0f;
        float CompareSceneDepth = 0.0f;
        float JitterDirection[2] = {};
    };

    struct HighlightMaskPass::MegaDraw
    {
        struct OutputSection
        {
            uint32_t Base;
            uint32_t Capacity;
        };
        static_assert(sizeof(OutputSection) == 2 * sizeof(uint32_t));

        struct Group
        {
            uint32_t FirstSection = 0;
            uint32_t EndSection = 0;
            uint32_t Capacity = 0;
            RHI::DescriptorSetPtr ComputeSet;
        };

        const MegaGeometryPass::HighlightDrawPlan* Plan = nullptr;
        Container::VariableArray<OutputSection> Sections;
        Container::VariableArray<Group> Groups;
        uint32_t MaxGroupCapacity = 0;
        bool bOneSided = false;
        bool bTwoSided = false;
        bool bUseIndirectCount = false;
        uint32_t BatchSize = 1;
        RHI::DescriptorSetPtr DrawSet;

        bool BuildSections(const RHI::DeviceCapabilities& caps);
    };

    namespace
    {
        constexpr uint32_t MegaCommandLimit = 1u << 20;
        constexpr uint32_t IndirectCommandBytes = sizeof(MegaGeometry::DrawIndexedIndirectCommand);
        static_assert(IndirectCommandBytes == 20);

        RHI::RenderPassPtr CreateMaskRenderPass(RHI::IDevice& device, RHI::Format colorFormat, RHI::Format depthFormat,
                                                RHI::AttachmentLoadOp loadOp, bool bFinal)
        {
            RHI::RenderPassDesc desc;
            RHI::AttachmentDesc color;
            color.format = colorFormat;
            color.clear = loadOp == RHI::AttachmentLoadOp::Clear;
            color.loadOp = loadOp;
            color.storeOp = RHI::AttachmentStoreOp::Store;
            color.initialState = RHI::ResourceState::RenderTarget;
            color.finalState = bFinal ? RHI::ResourceState::ShaderResource : color.initialState;
            desc.colorAttachments.push_back(color);
            desc.hasDepthStencil = true;
            auto& depthAttachment = desc.depthStencilAttachment;
            depthAttachment.format = depthFormat;
            depthAttachment.isDepthStencil = true;
            depthAttachment.clear = color.clear;
            depthAttachment.clearDepth = DepthConvention::ClearDepth();
            depthAttachment.clearStencil = 0;
            depthAttachment.loadOp = loadOp;
            depthAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            depthAttachment.initialState = RHI::ResourceState::DepthWrite;
            depthAttachment.finalState = bFinal ? RHI::ResourceState::ShaderResource : depthAttachment.initialState;
            return device.CreateRenderPass(desc);
        }

        // 通常のメッシュで描画ごとに変わる定数だけを比較する。
        struct MeshSetKey
        {
            HighlightTag Tag;
            float TestDisplacement;
            float Material0[4] = {};
            float Material1[4] = {};

            bool operator==(const MeshSetKey&) const = default;
        };

        struct MeshSet
        {
            MeshSetKey Key;
            RHI::DescriptorSetPtr DescriptorSet;
        };

        enum class MaskInput
        {
            Mesh,
            Skinned,
            Mega
        };

        RHI::DescriptorSetDesc MakeMaskLayout(MaskInput input)
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings.push_back({0, RHI::ResourceBindType::ConstantBuffer,
                                     RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel});
            desc.bindings.push_back({1, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            if (input == MaskInput::Mega)
            {
                for (uint32_t binding = 2; binding <= 5; ++binding)
                {
                    desc.bindings.push_back({binding, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex});
                }
            }
            else if (input == MaskInput::Skinned)
            {
                desc.bindings.push_back({8, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex});
                desc.bindings.push_back({9, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex});
            }
            else
            {
                desc.bindings.push_back({7, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex});
            }
            return desc;
        }

        RHI::GraphicsPipelineDesc MakeMaskPipelineDesc(const RHI::ShaderPtr& vertex, const RHI::ShaderPtr& fragment,
                                                      const RHI::RenderPassPtr& renderPass,
                                                      const RHI::DescriptorSetDesc& layout, bool bSkinned)
        {
            RHI::GraphicsPipelineDesc desc;
            desc.vertexShader = vertex;
            desc.pixelShader = fragment;
            desc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            const uint32_t stride = bSkinned ? sizeof(SkinnedMeshVertex) : sizeof(Mesh3DVertex);
            desc.vertexBindings.push_back({0, stride, RHI::VertexInputRate::Vertex});
            desc.vertexAttributes.push_back({0, 0, RHI::Format::R32G32B32_FLOAT, 0});
            if (bSkinned)
            {
                desc.vertexAttributes.push_back({1, 0, RHI::Format::R32G32B32_FLOAT, 3 * sizeof(float)});
            }

            // シーンに隠れた部分を見せる場合も、タグ同士の重なりは専用の深度で判定する。
            const auto mode = DepthConvention::GetMode();
            desc.rasterState.cullMode = RHI::CullMode::None;
            desc.depthStencilState.depthTestEnable = true;
            desc.depthStencilState.depthWriteEnable = true;
            desc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOpOrEqual(mode);
            desc.blendState.attachments.push_back(RHI::BlendAttachmentDesc{});
            desc.renderPass = renderPass;
            desc.descriptorSetLayouts.push_back(layout);
            return desc;
        }

        bool IsMaskTarget(const DrawCommand& command)
        {
            const auto& draw = command.Draw;
            return SanitizeHighlightTag(draw.Highlight) != HighlightTag::None &&
                   (draw.PayloadKind == DrawPayloadKind::Mesh || draw.PayloadKind == DrawPayloadKind::Skinned);
        }

        struct MaskDraw
        {
            RHI::PipelinePtr Pipeline;
            RHI::DescriptorSetPtr DescriptorSet;
            RHI::BufferPtr VertexBuffer;
            RHI::BufferPtr IndexBuffer;
            uint32_t IndexCount = 0;
            uint32_t IndexOffset = 0;
            int32_t VertexOffset = 0;
            uint32_t InstanceCount = 0; // 通常のメッシュは 1 以上。スキンメッシュは部位ごとに描く。
            uint32_t FirstInstance = 0;
            Container::VariableArray<SkinnedPartDraw> PartDraws;
        };

        void RecordMaskDraws(RHI::ICommandList* commandList, const Container::VariableArray<MaskDraw>& draws)
        {
            const RHI::IPipeline* currentPipeline = nullptr;
            for (const auto& draw : draws)
            {
                if (draw.Pipeline.get() != currentPipeline)
                {
                    commandList->SetPipeline(draw.Pipeline);
                    currentPipeline = draw.Pipeline.get();
                }
                commandList->SetDescriptorSet(draw.DescriptorSet, 0);
                commandList->SetVertexBuffer(draw.VertexBuffer, 0, 0);
                commandList->SetIndexBuffer(draw.IndexBuffer, 0, RHI::IndexType::Uint32);
                if (draw.InstanceCount != 0)
                {
                    commandList->DrawIndexedInstanced(draw.IndexCount, draw.InstanceCount, draw.IndexOffset,
                                                       draw.VertexOffset, draw.FirstInstance);
                }
                else if (draw.PartDraws.empty())
                {
                    commandList->DrawIndexed(draw.IndexCount, draw.IndexOffset, 0);
                }
                else
                {
                    for (const auto& part : draw.PartDraws)
                    {
                        if (part.IndexCount != 0)
                        {
                            commandList->DrawIndexed(part.IndexCount, part.FirstIndex, 0);
                        }
                    }
                }
            }
        }

        bool PrepareMesh(const ViewRenderContext& context, const DrawParams& source,
                         uint64_t instanceBytes, MaskDraw& draw)
        {
            const uint32_t count = std::max(1u, source.InstanceCount);
            if (!context.Resources.Meshes || instanceBytes > UINT32_MAX ||
                static_cast<uint64_t>(source.FirstInstance) + count > instanceBytes / sizeof(GPUSceneInstanceData))
            {
                return false;
            }

            const auto* mesh = context.Resources.Meshes->GetGPUData(source.MeshHandle);
            if (!mesh || !mesh->VertexBuffer || !mesh->IndexBuffer)
            {
                return false;
            }
            draw.VertexBuffer = mesh->VertexBuffer;
            draw.IndexBuffer = mesh->IndexBuffer;
            draw.InstanceCount = count;
            draw.FirstInstance = source.FirstInstance;
            // 範囲の指定が無いときは SceneRenderer と同じく先頭から全体を描く。
            draw.IndexCount = source.IndexCount ? source.IndexCount : mesh->IndexCount;
            draw.IndexOffset = source.IndexCount ? source.IndexOffset : 0;
            draw.VertexOffset = source.IndexCount ? static_cast<int32_t>(source.VertexOffset) : 0;
            return draw.IndexCount != 0;
        }

        bool PrepareSkinned(ViewRenderContext& context, const DrawCommand& source,
                            const SkinnedLodView& lodView, const SkinnedViewFrustum& frustum,
                            DrawCommand& command, MaskDraw& draw)
        {
            if (!context.SkinnedMeshes || !context.SnapshotSkinnedMeshFrameLeases ||
                source.Draw.bInstanced || source.Draw.InstanceCount != 1 ||
                !IsSkinnedDrawInView(source, frustum, context.bVertexAnimationTestDisplacement) ||
                source.Skinned.FrameLeaseIndex >= context.SnapshotSkinnedMeshFrameLeases->size())
            {
                return false;
            }
            const auto& lease = (*context.SnapshotSkinnedMeshFrameLeases)[source.Skinned.FrameLeaseIndex];
            if (!lease || !lease->IsValid() ||
                (lease->ComponentId != 0 && lease->ComponentId != source.Draw.SourceMeshComponentId))
            {
                return false;
            }

            command = source;
            auto& skinned = command.Skinned;
            skinned.PassKind = SkinnedMeshPassKind::Overlay;
            skinned.FrameLease = lease;
            if (!context.SkinnedMeshes->PrepareDraw(lease, source.Skinned.BonePalette, source.Draw.WorldMatrix,
                                                     skinned.Prepared))
            {
                return false;
            }
            const auto& prepared = skinned.Prepared;
            const auto& asset = lease->AssetLease;
            Skeletal::SkeletalDrawRange range;
            if (!prepared.IsValid() || prepared.PaletteBuffer->GetSize() > UINT32_MAX ||
                prepared.VertexBuffer->GetSize() > UINT32_MAX ||
                prepared.MeshHandle != asset->GetHandle() || prepared.IndexCount != asset->GetIndices().size() ||
                !Skeletal::ResolveSkeletalDrawRange({asset->GetSubMeshes().data(), asset->GetSubMeshes().size()},
                                                    asset->GetIndices().size(), source.Draw.SubMeshIndex,
                                                    source.Draw.MaterialIndex, source.Draw.IndexOffset,
                                                    source.Draw.IndexCount, source.Draw.VertexOffset,
                                                    false, source.Draw.bCastShadow, range))
            {
                return false;
            }
            // LOD 表がある場合は、選択した部位の範囲だけを描く。
            if (context.SkinnedMeshes->ResolvePartDraws(lease, command, lodView, 0.0f, skinned.PartDraws) &&
                skinned.PartDraws.empty())
            {
                return false;
            }
            draw.VertexBuffer = prepared.VertexBuffer;
            draw.IndexBuffer = prepared.IndexBuffer;
            draw.IndexCount = range.IndexCount;
            draw.IndexOffset = range.IndexOffset;
            draw.PartDraws = std::move(skinned.PartDraws);
            return true;
        }
    }

    struct HighlightMaskPass::DrawList
    {
        Container::VariableArray<MaskDraw> Meshes;
        MegaDraw Mega;
    };

    bool HighlightMaskPass::Initialize(ViewRenderContext& context)
    {
        if (m_bInitialized)
        {
            return true;
        }
        if (!context.Device || !context.ShaderMgr)
        {
            return false;
        }

        RHI::SamplerDesc sampler;
        sampler.addressU = sampler.addressV = sampler.addressW = RHI::TextureAddressMode::Clamp;
        m_PointSampler = context.Device->CreateSampler(sampler);
        m_bInitialized = m_PointSampler != nullptr;
        return m_bInitialized;
    }

    void HighlightMaskPass::Shutdown()
    {
        m_Mask = {};
        m_Depth = {};
        m_SceneDepth = {};
        m_Mesh.Uniforms.Shutdown();
        m_Skinned.Uniforms.Shutdown();
        m_Mesh = {};
        m_Skinned = {};
        m_Mega = {};
        m_MegaGeometryPass = nullptr;
        m_bHasMegaTargets = false;
        m_FragmentShader.reset();
        m_PointSampler.reset();
        m_Framebuffer.reset();
        m_RenderPasses = {};
        m_bInitialized = false;
    }

    void HighlightMaskPass::Declare(RenderGraphBuilder& builder)
    {
        m_bHasMegaTargets = false;
        DeclareTargets(builder);
        if (m_MegaGeometryPass)
        {
            // 途中で宣言を見送ったビューにも、写しが不要なことを伝える。
            m_MegaGeometryPass->SetHighlightPlanEnabled(m_bHasMegaTargets);
        }
    }

    void HighlightMaskPass::DeclareTargets(RenderGraphBuilder& builder)
    {
        // 有効なマスクのハンドルが、このフレームで宣言した印になる。
        m_Mask = {};
        m_Depth = {};
        m_SceneDepth = {};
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

        const uint32_t width = context->GetActiveRenderWidth();
        const uint32_t height = context->GetActiveRenderHeight();
        if (!width || !height || !builder.TryGetTexture(RenderGraphResourceNames::SceneDepth, m_SceneDepth))
        {
            return;
        }
        const bool bHasMega = m_MegaGeometryPass && MegaGeometryPass::HasHighlightInstances(*context);
        const auto commands = context->GetActiveDrawCommands();
        if (!bHasMega && std::none_of(commands.begin(), commands.end(), IsMaskTarget))
        {
            return;
        }

        if (!builder.TryReadTexture(RenderGraphResourceNames::SceneDepth, m_SceneDepth, RHI::ResourceState::ShaderResource))
        {
            return;
        }
        m_bOccludedVisible = outline.bOccludedVisible;
        m_Mask = builder.WriteTextureAttachment(
            RenderGraphResourceNames::HighlightMask,
            RGTextureDesc::RenderTarget(width, height, RHI::Format::R8_UNORM, "Highlight.Mask"),
            RGAttachmentKind::Color, RHI::AttachmentLoadOp::Clear, RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
        m_Depth = builder.WriteTextureAttachment(
            RenderGraphResourceNames::HighlightDepth,
            RGTextureDesc::DepthStencil(width, height, RHI::Format::D32_FLOAT, "Highlight.Depth"),
            RGAttachmentKind::DepthStencil, RHI::AttachmentLoadOp::Clear, RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::DepthWrite, RHI::ResourceState::ShaderResource);
        m_bHasMegaTargets = bHasMega && m_Mask.IsValid() && m_Depth.IsValid();
        if (m_bHasMegaTargets)
        {
            const auto complete = m_MegaGeometryPass->GetMegaGeometryCompleteHandle();
            if (complete.IsValid())
            {
                builder.Read(complete, RHI::ResourceState::Common);
            }
        }
        builder.PreserveInsertionOrder();
    }

    bool HighlightMaskPass::PrepareTargets(RenderGraphResources& resources, RHI::IDevice& device,
                                           const RHI::TexturePtr& sceneDepth)
    {
        const auto mask = resources.GetTexture(m_Mask);
        const auto depth = resources.GetTexture(m_Depth);
        if (!mask || !depth || !sceneDepth || !mask->GetWidth() || !mask->GetHeight() ||
            mask->GetWidth() != sceneDepth->GetWidth() || mask->GetHeight() != sceneDepth->GetHeight() ||
            mask->GetWidth() != depth->GetWidth() || mask->GetHeight() != depth->GetHeight())
        {
            return false;
        }

        auto& clearFinal = m_RenderPasses.ClearFinal;
        if (!clearFinal || clearFinal->GetColorAttachmentFormat(0) != mask->GetFormat() ||
            clearFinal->GetDepthStencilFormat() != depth->GetFormat())
        {
            m_Mesh.Pipeline.reset();
            m_Skinned.Pipeline.reset();
            m_Mega.OneSidedPipeline.reset();
            m_Mega.TwoSidedPipeline.reset();
            m_Framebuffer.reset();

            m_RenderPasses = {};
            clearFinal = CreateMaskRenderPass(device, mask->GetFormat(), depth->GetFormat(), RHI::AttachmentLoadOp::Clear, true);
            if (!clearFinal)
            {
                return false;
            }
        }

        if (!m_Framebuffer || m_Framebuffer->GetColorAttachment(0).get() != mask.get() ||
            m_Framebuffer->GetDepthStencilAttachment().get() != depth.get() ||
            m_Framebuffer->GetWidth() != mask->GetWidth() || m_Framebuffer->GetHeight() != mask->GetHeight())
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = clearFinal;
            desc.colorTargets.push_back(mask);
            desc.depthStencilTarget = depth;
            desc.width = mask->GetWidth();
            desc.height = mask->GetHeight();
            m_Framebuffer = device.CreateFramebuffer(desc);
        }
        return m_Framebuffer != nullptr;
    }

    bool HighlightMaskPass::PrepareGroupPasses(RHI::IDevice& device, size_t groupCount)
    {
        if (groupCount <= 1)
        {
            return true;
        }

        // 添付の構成と形式が同じなので、フレームバッファとパイプラインは全組で共有する。
        auto& passes = m_RenderPasses;
        const auto ensurePass = [&](RHI::RenderPassPtr& pass, RHI::AttachmentLoadOp loadOp, bool bFinal)
        {
            if (!pass)
            {
                pass = CreateMaskRenderPass(device, passes.ClearFinal->GetColorAttachmentFormat(0),
                                            passes.ClearFinal->GetDepthStencilFormat(), loadOp, bFinal);
            }
            return pass != nullptr;
        };
        return ensurePass(passes.ClearIntermediate, RHI::AttachmentLoadOp::Clear, false) &&
               ensurePass(passes.LoadFinal, RHI::AttachmentLoadOp::Load, true) &&
               (groupCount == 2 || ensurePass(passes.LoadIntermediate, RHI::AttachmentLoadOp::Load, false));
    }

    RHI::PipelinePtr HighlightMaskPass::GetPipeline(ViewRenderContext& context, bool bSkinned)
    {
        auto& program = bSkinned ? m_Skinned : m_Mesh;
        auto& pipeline = program.Pipeline;
        if (pipeline)
        {
            return pipeline;
        }

        if (!program.VertexShader)
        {
            const char* name = bSkinned ? "highlight_mask_skinned.vert" : "highlight_mask.vert";
            program.VertexShader = context.ShaderMgr->LoadShader(name, RHI::ShaderStage::Vertex);
        }
        if (!m_FragmentShader)
        {
            m_FragmentShader = context.ShaderMgr->LoadShader("highlight_mask.frag", RHI::ShaderStage::Pixel);
        }
        const auto layout = MakeMaskLayout(bSkinned ? MaskInput::Skinned : MaskInput::Mesh);
        if (!program.VertexShader || !m_FragmentShader ||
            (!program.Uniforms.IsInitialized() && !program.Uniforms.Initialize(context.Device, sizeof(MaskUniform), layout)))
        {
            return {};
        }

        const auto desc = MakeMaskPipelineDesc(program.VertexShader, m_FragmentShader, m_RenderPasses.ClearFinal, layout, bSkinned);
        pipeline = context.Device->CreateGraphicsPipeline(desc);
        return pipeline;
    }

    bool HighlightMaskPass::MegaDraw::BuildSections(const RHI::DeviceCapabilities& caps)
    {
        bUseIndirectCount = caps.bDrawIndirectCount;
        BatchSize = caps.bMultiDrawIndirect ? std::max(1u, caps.MaxDrawIndirectCount) : 1u;
        Sections.resize(Plan->Draw.SectionCount, OutputSection{});
        for (uint32_t i = 0; i < Plan->Draw.SectionCount; ++i)
        {
            const uint32_t capacity = Plan->SectionCapacities[i];
            if (!capacity)
            {
                continue;
            }
            const auto& section = Plan->Draw.Sections[i];
            if (!section.VertexBuffer || !section.IndexBuffer)
            {
                return false;
            }
            bOneSided |= !section.Material.bTwoSided;
            bTwoSided |= section.Material.bTwoSided;
            if (capacity > caps.MaxDrawIndirectCount)
            {
                bUseIndirectCount = false;
            }

            // 上限を単独で超える区間も分割せず、その区間だけで一組にする。
            if (Groups.empty() || static_cast<uint64_t>(Groups.back().Capacity) + capacity > MegaCommandLimit)
            {
                Groups.emplace_back().FirstSection = i;
            }
            auto& group = Groups.back();
            Sections[i] = {group.Capacity, capacity};
            group.EndSection = i + 1;
            group.Capacity += capacity;
            MaxGroupCapacity = std::max(MaxGroupCapacity, group.Capacity);
        }
        return !Groups.empty();
    }

    bool HighlightMaskPass::PrepareMegaPipelines(ViewRenderContext& context, const MegaDraw& draw)
    {
        if (!m_Mega.ArgsPipeline || !m_Mega.SelectPipeline)
        {
            // 引数を作る計算も同じセットの 0・2・3・8 を使う。
            RHI::DescriptorSetDesc layout;
            layout.bindings.push_back({0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Compute});
            for (uint32_t binding = 1; binding <= 9; ++binding)
            {
                const auto type = binding >= 7 ? RHI::ResourceBindType::RWBuffer : RHI::ResourceBindType::StructuredBuffer;
                layout.bindings.push_back({binding, type, RHI::ShaderStage::Compute});
            }
            m_Mega.ComputeLayout = context.Device->GetOrCreateDescriptorSetLayout(layout);
            const auto ensurePipeline = [&](RHI::PipelinePtr& pipeline, const char* name)
            {
                if (!pipeline)
                {
                    RHI::ComputePipelineDesc desc;
                    desc.computeShader = context.ShaderMgr->LoadShader(name, RHI::ShaderStage::Compute);
                    if (!desc.computeShader)
                    {
                        return false;
                    }
                    desc.descriptorSetLayouts.push_back(layout);
                    pipeline = context.Device->CreateComputePipeline(desc);
                }
                return pipeline != nullptr;
            };
            if (!m_Mega.ComputeLayout || !ensurePipeline(m_Mega.ArgsPipeline, "visbuffer_records_args.comp") ||
                !ensurePipeline(m_Mega.SelectPipeline, "highlight_mask_mega.comp"))
            {
                return false;
            }
        }

        if ((!draw.bOneSided || m_Mega.OneSidedPipeline) && (!draw.bTwoSided || m_Mega.TwoSidedPipeline))
        {
            return true;
        }
        if (!m_Mega.VertexShader)
        {
            m_Mega.VertexShader = context.ShaderMgr->LoadShader("highlight_mask_mega.vert", RHI::ShaderStage::Vertex);
        }
        if (!m_FragmentShader)
        {
            m_FragmentShader = context.ShaderMgr->LoadShader("highlight_mask.frag", RHI::ShaderStage::Pixel);
        }
        const auto layout = MakeMaskLayout(MaskInput::Mega);
        if (!m_Mega.DrawLayout)
        {
            m_Mega.DrawLayout = context.Device->GetOrCreateDescriptorSetLayout(layout);
        }
        if (!m_Mega.VertexShader || !m_FragmentShader || !m_Mega.DrawLayout)
        {
            return false;
        }

        auto desc = MakeMaskPipelineDesc(m_Mega.VertexShader, m_FragmentShader, m_RenderPasses.ClearFinal, layout, false);
        desc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        if (draw.bOneSided && !m_Mega.OneSidedPipeline)
        {
            desc.rasterState.cullMode = RHI::CullMode::Back;
            m_Mega.OneSidedPipeline = context.Device->CreateGraphicsPipeline(desc);
        }
        if (draw.bTwoSided && !m_Mega.TwoSidedPipeline)
        {
            desc.rasterState.cullMode = RHI::CullMode::None;
            m_Mega.TwoSidedPipeline = context.Device->CreateGraphicsPipeline(desc);
        }
        return (!draw.bOneSided || m_Mega.OneSidedPipeline) && (!draw.bTwoSided || m_Mega.TwoSidedPipeline);
    }

    bool HighlightMaskPass::PrepareMegaResources(ViewRenderContext& context, const RHI::TexturePtr& sceneDepth,
                                                 const MaskUniform& frame, MegaDraw& draw)
    {
        const auto& plan = *draw.Plan;
        const auto& source = plan.Draw;
        auto* resources = context.FrameResources;
        if (!resources || !source.IndirectBuffer || !source.CountBuffer || !source.DrawInfoBuffer ||
            !source.RecordSectionBuffer || !source.InstanceBuffer || !source.MeshBuffer ||
            source.SectionCount != plan.SectionCapacities.size() || source.SectionCount != source.Sections.size() ||
            !source.PassCount || !plan.RowCount || source.RecordSectionOffset > UINT32_MAX)
        {
            return false;
        }

        const auto& caps = context.Device->GetCapabilities();
        if (!draw.BuildSections(caps))
        {
            return false;
        }

        // 先頭の 4 語は間接 dispatch の引数と総数。各区間の開始位置の末尾にも総数を置く。
        const uint64_t slots = static_cast<uint64_t>(source.SectionCount) * source.PassCount;
        const uint64_t argsWords = 4 + slots + 1;
        const uint64_t maxRange = caps.MaxStorageBufferRange ? std::min<uint64_t>(caps.MaxStorageBufferRange, UINT32_MAX)
                                                            : UINT32_MAX;
        if (source.IndirectBuffer->GetSize() > maxRange || source.CountBuffer->GetSize() > maxRange ||
            source.DrawInfoBuffer->GetSize() > maxRange || source.RecordSectionBytes > maxRange ||
            source.InstanceBufferBytes > maxRange || source.MeshBufferBytes > maxRange ||
            argsWords > maxRange / sizeof(uint32_t) || draw.MaxGroupCapacity > maxRange / IndirectCommandBytes ||
            !PrepareMegaPipelines(context, draw) || !PrepareGroupPasses(*context.Device, draw.Groups.size()))
        {
            return false;
        }

        const auto ensureBuffer = [&](RHI::BufferPtr& buffer, uint64_t count, uint32_t stride, const char* name)
        {
            if (buffer && buffer->GetSize() >= count * stride)
            {
                return true;
            }
            const auto usage = RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer |
                               RHI::ResourceUsage::TransferDst;
            // 大きな区間では、次の 2 の累乗まで余分なコマンド領域を確保しない。
            const uint64_t capacity = count > MegaCommandLimit
                ? (count + MegaCommandLimit - 1) / MegaCommandLimit * MegaCommandLimit
                : std::bit_ceil(count);
            auto replacement = context.Device->CreateBuffer({capacity * stride, usage, false, name});
            if (!replacement)
            {
                return false;
            }
            buffer = std::move(replacement);
            return true;
        };
        if (!ensureBuffer(m_Mega.Commands, draw.MaxGroupCapacity, IndirectCommandBytes, "Highlight.MegaCommands") ||
            !ensureBuffer(m_Mega.Counts, source.SectionCount, sizeof(uint32_t), "Highlight.MegaCounts") ||
            !ensureBuffer(m_Mega.Args, argsWords, sizeof(uint32_t), "Highlight.MegaArgs"))
        {
            return false;
        }

        const uint64_t tagWords = (static_cast<uint64_t>(plan.RowCount) + 3) / 4;
        const auto tags = resources->AllocateUpload(tagWords * sizeof(uint32_t), FrameUploadUsage::Storage);
        const uint64_t sectionBytes = draw.Sections.size() * sizeof(MegaDraw::OutputSection);
        const uint32_t params[4] = {source.SectionCount, static_cast<uint32_t>(slots), source.RecordCommandBase,
                                    source.bCompactRecords ? 1u : 0u};
        const auto record = resources->AllocateConstants(params);
        const auto mask = resources->AllocateConstants(frame);
        const auto graphics = resources->AllocateDescriptorSet(m_Mega.DrawLayout);
        if (!tags.IsValid() || !record.IsValid() || !mask.IsValid() || !graphics.IsValid())
        {
            return false;
        }
        auto* words = static_cast<uint32_t*>(tags.CPUAddress);
        std::fill_n(words, tagWords, 0u);
        for (const auto& entry : plan.TaggedRows)
        {
            if (entry.Row >= plan.RowCount)
            {
                return false;
            }
            words[entry.Row >> 2] |= static_cast<uint32_t>(entry.Tag) << ((entry.Row & 3u) * 8u);
        }

        const auto infoBytes = static_cast<uint32_t>(source.DrawInfoBuffer->GetSize());
        for (auto& group : draw.Groups)
        {
            const auto sections = resources->AllocateUpload(sectionBytes, FrameUploadUsage::Storage);
            const auto compute = resources->AllocateDescriptorSet(m_Mega.ComputeLayout);
            if (!sections.IsValid() || !compute.IsValid())
            {
                return false;
            }

            // シェーダーは元の区間番号で表を引く。組の外は容量を 0 にして読み飛ばす。
            auto* output = static_cast<MegaDraw::OutputSection*>(sections.CPUAddress);
            std::fill_n(output, group.FirstSection, MegaDraw::OutputSection{});
            std::copy(draw.Sections.begin() + group.FirstSection, draw.Sections.begin() + group.EndSection,
                      output + group.FirstSection);
            std::fill(output + group.EndSection, output + source.SectionCount, MegaDraw::OutputSection{});

            compute.Set->BindConstantBuffer(0, record.Buffer, record.GetOffset32(), record.GetSize32());
            compute.Set->BindStorageBuffer(1, source.IndirectBuffer, 0, static_cast<uint32_t>(source.IndirectBuffer->GetSize()));
            compute.Set->BindStorageBuffer(2, source.CountBuffer, 0, static_cast<uint32_t>(source.CountBuffer->GetSize()));
            compute.Set->BindStorageBuffer(3, source.RecordSectionBuffer, static_cast<uint32_t>(source.RecordSectionOffset),
                                           static_cast<uint32_t>(source.RecordSectionBytes));
            compute.Set->BindStorageBuffer(4, source.DrawInfoBuffer, 0, infoBytes);
            compute.Set->BindStorageBuffer(5, tags.Buffer, tags.GetOffset32(), tags.GetSize32());
            compute.Set->BindStorageBuffer(6, sections.Buffer, sections.GetOffset32(), sections.GetSize32());
            compute.Set->BindStorageBuffer(7, m_Mega.Commands, 0, group.Capacity * IndirectCommandBytes);
            compute.Set->BindStorageBuffer(8, m_Mega.Args, 0, static_cast<uint32_t>(argsWords * sizeof(uint32_t)));
            compute.Set->BindStorageBuffer(9, m_Mega.Counts, 0, source.SectionCount * sizeof(uint32_t));
            compute.Set->Update();
            group.ComputeSet = compute.Set;
        }

        graphics.Set->BindConstantBuffer(0, mask.Buffer, mask.GetOffset32(), mask.GetSize32());
        graphics.Set->BindTexture(1, sceneDepth);
        graphics.Set->BindSampler(1, m_PointSampler);
        graphics.Set->BindStorageBuffer(2, source.DrawInfoBuffer, 0, infoBytes);
        graphics.Set->BindStorageBuffer(3, source.InstanceBuffer, 0, static_cast<uint32_t>(source.InstanceBufferBytes));
        graphics.Set->BindStorageBuffer(4, source.MeshBuffer, 0, static_cast<uint32_t>(source.MeshBufferBytes));
        graphics.Set->BindStorageBuffer(5, tags.Buffer, tags.GetOffset32(), tags.GetSize32());
        graphics.Set->Update();
        draw.DrawSet = graphics.Set;
        return true;
    }

    HighlightMaskPass::MegaDraw HighlightMaskPass::PrepareMega(ViewRenderContext& context, const RHI::TexturePtr& sceneDepth,
                                                               const MaskUniform& frame)
    {
        MegaDraw draw;
        draw.Plan = m_MegaGeometryPass->FindHighlightDrawPlan(context);
        if (!draw.Plan || std::none_of(draw.Plan->SectionCapacities.begin(), draw.Plan->SectionCapacities.end(),
                                       [](uint32_t capacity) { return capacity != 0; }))
        {
            return {};
        }

        // 資源の作成と借用は、写しと出力の状態を変える前にすべて済ませる。
        try
        {
            if (!PrepareMegaResources(context, sceneDepth, frame, draw))
            {
                NORVES_LOG_WARNING("HighlightMaskPass", "輪郭用の資源を用意できないため MegaGeometry の描画を飛ばします");
                return {};
            }
        }
        catch (const std::exception&)
        {
            NORVES_LOG_WARNING("HighlightMaskPass", "輪郭用の資源の準備に失敗したため MegaGeometry の描画を飛ばします");
            return {};
        }

        return draw;
    }

    bool HighlightMaskPass::SelectMegaGroup(RHI::ICommandList& commands, const MegaDraw& draw, size_t groupIndex) const
    {
        using RHI::ResourceState;
        const auto& group = draw.Groups[groupIndex];
        const bool bFirst = groupIndex == 0;
        const auto before = bFirst ? ResourceState::Common : ResourceState::IndirectArgument;
        const auto clearOutput = [&](const RHI::BufferPtr& buffer, uint64_t bytes)
        {
            commands.BufferBarrier(buffer, before, ResourceState::CopyDest);
            commands.FillBuffer(buffer, 0, bytes, 0);
            commands.BufferBarrier(buffer, ResourceState::CopyDest, ResourceState::UnorderedAccess);
        };
        if (bFirst)
        {
            const auto& source = draw.Plan->Draw;
            m_MegaGeometryPass->ReleaseVisibilityDrawBuffers(&commands);
            // Vulkan の Common は書き込み元の段もアクセスも引き継がない。カリングの書き込みを
            // 計算と頂点シェーダーの両方から読めるよう、Common からの遷移の前に同期する。
            commands.GlobalMemoryBarrier();
            commands.BufferBarrier(source.IndirectBuffer, ResourceState::Common, ResourceState::GenericRead);
            commands.BufferBarrier(source.CountBuffer, ResourceState::Common, ResourceState::GenericRead);
            commands.BufferBarrier(source.DrawInfoBuffer, ResourceState::Common, ResourceState::GenericRead);
            // RecordSectionBuffer は CountBuffer の一部か、ホストが書いた区間の表。
            clearOutput(m_Mega.Counts, source.SectionCount * sizeof(uint32_t));
        }
        else
        {
            // 件数は区間ごとに別の欄を使うので、次の組でも最初のゼロ埋めが有効。
            commands.BufferBarrier(m_Mega.Counts, before, ResourceState::UnorderedAccess);
        }
        if (draw.bUseIndirectCount)
        {
            commands.BufferBarrier(m_Mega.Commands, before, ResourceState::UnorderedAccess);
        }
        else
        {
            clearOutput(m_Mega.Commands, static_cast<uint64_t>(group.Capacity) * IndirectCommandBytes);
        }

        if (bFirst)
        {
            commands.BufferBarrier(m_Mega.Args, ResourceState::Common, ResourceState::UnorderedAccess);
            commands.SetPipeline(m_Mega.ArgsPipeline);
            commands.SetDescriptorSet(group.ComputeSet, 0);
            commands.Dispatch(1, 1, 1);
            commands.BufferBarrier(m_Mega.Args, ResourceState::UnorderedAccess, ResourceState::GenericRead);
        }

        commands.SetPipeline(m_Mega.SelectPipeline);
        commands.SetDescriptorSet(group.ComputeSet, 0);
        if (!commands.DispatchIndirect(m_Mega.Args, 0))
        {
            NORVES_LOG_ERROR("HighlightMaskPass", "MegaGeometry の輪郭を選ぶ間接ディスパッチを実行できませんでした");
            return false;
        }
        commands.BufferBarrier(m_Mega.Commands, ResourceState::UnorderedAccess, ResourceState::IndirectArgument);
        commands.BufferBarrier(m_Mega.Counts, ResourceState::UnorderedAccess, ResourceState::IndirectArgument);
        return true;
    }

    void HighlightMaskPass::RecordMegaDraws(RHI::ICommandList& commands, const MegaDraw& draw, size_t groupIndex) const
    {
        const auto& group = draw.Groups[groupIndex];
        const RHI::IPipeline* bound = nullptr;
        for (uint32_t i = group.FirstSection; i < group.EndSection; ++i)
        {
            const auto& range = draw.Sections[i];
            if (!range.Capacity)
            {
                continue;
            }
            const auto& section = draw.Plan->Draw.Sections[i];
            const auto& pipeline = section.Material.bTwoSided ? m_Mega.TwoSidedPipeline : m_Mega.OneSidedPipeline;
            if (pipeline.get() != bound)
            {
                commands.SetPipeline(pipeline);
                commands.SetDescriptorSet(draw.DrawSet, 0);
                bound = pipeline.get();
            }
            commands.SetVertexBuffer(section.VertexBuffer, 0, 0);
            commands.SetIndexBuffer(section.IndexBuffer, 0, RHI::IndexType::Uint32);
            const uint64_t offset = static_cast<uint64_t>(range.Base) * IndirectCommandBytes;
            if (draw.bUseIndirectCount)
            {
                commands.DrawIndexedIndirectCount(m_Mega.Commands, offset, m_Mega.Counts, i * sizeof(uint32_t),
                                                  range.Capacity, IndirectCommandBytes);
                continue;
            }

            // 多重描画に対応しない装置では、同じ範囲を 1 件ずつ発行する。
            for (uint32_t first = 0; first < range.Capacity;)
            {
                const uint32_t count = std::min(draw.BatchSize, range.Capacity - first);
                commands.DrawIndexedIndirect(m_Mega.Commands, offset + first * IndirectCommandBytes, count,
                                             IndirectCommandBytes);
                first += count;
            }
        }
    }

    void HighlightMaskPass::RestoreMegaBuffers(RHI::ICommandList& commands, const MegaDraw& draw,
                                               RHI::ResourceState outputState) const
    {
        using RHI::ResourceState;
        const auto& source = draw.Plan->Draw;
        commands.BufferBarrier(source.IndirectBuffer, ResourceState::GenericRead, ResourceState::Common);
        commands.BufferBarrier(source.CountBuffer, ResourceState::GenericRead, ResourceState::Common);
        commands.BufferBarrier(source.DrawInfoBuffer, ResourceState::GenericRead, ResourceState::Common);
        commands.BufferBarrier(m_Mega.Commands, outputState, ResourceState::Common);
        commands.BufferBarrier(m_Mega.Counts, outputState, ResourceState::Common);
        commands.BufferBarrier(m_Mega.Args, ResourceState::GenericRead, ResourceState::Common);
    }

    void HighlightMaskPass::RecordPasses(ViewRenderContext& context, const DrawList& draws) const
    {
        auto& commands = *context.CommandList;
        const auto& mega = draws.Mega;
        const auto& passes = m_RenderPasses;
        // 描画が 0 件でもマスクと専用の深度を消去し、輪郭のパスに渡す。
        for (size_t i = 0; ; ++i)
        {
            const bool bFirst = i == 0;
            if (!bFirst)
            {
                // Vulkan のレンダーパスの入りの依存には添付の読み取りが含まれない。
                // レイアウトを保ったまま、次の Load が前の色と深度の書き込みを待つようにする。
                commands.GlobalMemoryBarrier();
            }

            const bool bSelected = !mega.Groups.empty() && SelectMegaGroup(commands, mega, i);
            // 選択に失敗しても最後のパスを通し、両方の添付を ShaderResource にする。
            const bool bFinal = !bSelected || i + 1 == mega.Groups.size();
            const auto& pass = bFirst ? (bFinal ? passes.ClearFinal : passes.ClearIntermediate)
                                      : (bFinal ? passes.LoadFinal : passes.LoadIntermediate);
            commands.BeginRenderPass(pass, m_Framebuffer);
            commands.SetViewport(context.GetActiveLocalViewport());
            commands.SetScissor(context.GetActiveLocalScissor());
            if (bFirst)
            {
                RecordMaskDraws(&commands, draws.Meshes);
            }
            if (bSelected)
            {
                RecordMegaDraws(commands, mega, i);
            }
            commands.EndRenderPass();
            if (bFinal)
            {
                if (!mega.Groups.empty())
                {
                    RestoreMegaBuffers(commands, mega, bSelected ? RHI::ResourceState::IndirectArgument
                                                               : RHI::ResourceState::UnorderedAccess);
                }
                return;
            }
        }
    }

    void HighlightMaskPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_Mask.IsValid())
        {
            return;
        }
        const auto sceneDepth = resources.GetTexture(m_SceneDepth);
        if (!context.CommandList || !context.Device || !PrepareTargets(resources, *context.Device, sceneDepth))
        {
            NORVES_LOG_ERROR("HighlightMaskPass", "輪郭のマスクの描画先を用意できませんでした");
            return;
        }

        static_assert(sizeof(MaskUniform) == 240);
        DrawList draws;
        const CameraProxy* activeCamera = context.GetActiveCamera();
        if (activeCamera && context.ShaderMgr)
        {
            // 両軸とも NDC と画素の正方向が一致する。投影からジッタを外す前に向きを残す。
            const auto sign = [](float value) { return value > 0.0f ? 1.0f : (value < 0.0f ? -1.0f : 0.0f); };
            MaskUniform frame;
            frame.CompareSceneDepth = m_bOccludedVisible ? 0.0f : 1.0f;
            frame.JitterDirection[0] = sign(activeCamera->ProjectionJitterNdcX);
            frame.JitterDirection[1] = sign(activeCamera->ProjectionJitterNdcY);

            CameraProxy camera = *activeCamera;
            camera.ProjectionJitterNdcX = 0.0f;
            camera.ProjectionJitterNdcY = 0.0f;
            const auto constants = CameraViewConstants::BuildForDevice(camera, context.GetActiveAspectRatio(), context.Device);
            const auto lodView = MakeSkinnedLodView(constants, context.GetActiveRenderHeight());
            SkinnedViewFrustum frustum;
            if (context.SnapshotScene && context.SnapshotScene->bSkinnedViewCulling)
            {
                frustum = MakeSkinnedViewFrustum(constants.ViewProjectionMatrix);
            }
            constants.CopyShaderView(frame.View);
            constants.CopyShaderProjection(frame.Projection);
            MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                             frame.VertexAnimTime);
            PackVertexAnimationWindConstants(context.Wind, frame.WindA, frame.WindB);

            Container::VariableArray<MeshSet> meshSets;
            const uint64_t instanceBytes = context.InstanceDataBuffer ? context.InstanceDataBuffer->GetSize() : 0;
            DrawCommand skinnedCommand;
            for (const auto& source : context.GetActiveDrawCommands())
            {
                if (!IsMaskTarget(source))
                {
                    continue;
                }
                const bool bSkinned = source.Draw.PayloadKind == DrawPayloadKind::Skinned;
                MaskDraw draw;
                if (bSkinned)
                {
                    if (!PrepareSkinned(context, source, lodView, frustum, skinnedCommand, draw))
                    {
                        continue;
                    }
                }
                else if (!PrepareMesh(context, source.Draw, instanceBytes, draw))
                {
                    continue;
                }

                draw.Pipeline = GetPipeline(context, bSkinned);
                if (!draw.Pipeline)
                {
                    NORVES_LOG_WARNING("HighlightMaskPass", "輪郭のパイプラインを作れないため残りの描画を飛ばします");
                    break;
                }
                MeshSetKey key{source.Draw.Highlight, frame.VertexAnimTime[2]};
                if (!bSkinned)
                {
                    const auto blend = source.Draw.MaterialBlendMode;
                    if (blend != BlendMode::Opaque && blend != BlendMode::Masked)
                    {
                        // 半透明は forward_transparent.vert に合わせ、風も試験の揺れも掛けない。
                        key.TestDisplacement = 0.0f;
                    }
                    else if (context.Resources.Materials)
                    {
                        if (const auto* material = context.Resources.Materials->GetData(source.Draw.MaterialHandle))
                        {
                            PackVertexAnimationMaterialConstants(material->VertexAnimation, key.Material0, key.Material1);
                        }
                    }
                    for (const auto& entry : meshSets)
                    {
                        if (entry.Key == key)
                        {
                            draw.DescriptorSet = entry.DescriptorSet;
                            break;
                        }
                    }
                }
                if (!draw.DescriptorSet)
                {
                    auto& program = bSkinned ? m_Skinned : m_Mesh;
                    const auto allocation = program.Uniforms.Allocate(context.FrameResources);
                    if (!allocation.IsValid())
                    {
                        NORVES_LOG_WARNING("HighlightMaskPass", "定数を確保できないため残りの描画を飛ばします");
                        break;
                    }
                    draw.DescriptorSet = allocation.DescriptorSet;
                    draw.DescriptorSet->BindTexture(1, sceneDepth);
                    draw.DescriptorSet->BindSampler(1, m_PointSampler);
                    MaskUniform uniform = frame;
                    uniform.TagValue = static_cast<float>(key.Tag) / 255.0f;
                    if (bSkinned)
                    {
                        const auto& prepared = skinnedCommand.Skinned.Prepared;
                        std::memcpy(uniform.VertexAnimInstanceParams, source.Draw.ShadingParams,
                                    sizeof(uniform.VertexAnimInstanceParams));
                        draw.DescriptorSet->BindStorageBuffer(8, prepared.PaletteBuffer, 0,
                                                              static_cast<uint32_t>(prepared.PaletteBuffer->GetSize()));
                        draw.DescriptorSet->BindStorageBuffer(9, prepared.VertexBuffer, 0,
                                                              static_cast<uint32_t>(prepared.VertexBuffer->GetSize()));
                    }
                    else
                    {
                        uniform.VertexAnimTime[2] = key.TestDisplacement;
                        std::memcpy(uniform.VertexAnimMaterial0, key.Material0, sizeof(key.Material0));
                        std::memcpy(uniform.VertexAnimMaterial1, key.Material1, sizeof(key.Material1));
                        draw.DescriptorSet->BindStorageBuffer(7, context.InstanceDataBuffer, 0,
                                                              static_cast<uint32_t>(instanceBytes));
                        meshSets.push_back({key, draw.DescriptorSet});
                    }
                    allocation.Write(&uniform, sizeof(uniform));
                    draw.DescriptorSet->Update();
                }
                if (bSkinned && !context.SkinnedMeshes->MarkLastUse(skinnedCommand.Skinned.Prepared,
                                                                    skinnedCommand.Skinned.FrameLease))
                {
                    continue;
                }
                draws.Meshes.push_back(std::move(draw));
            }
            if (m_bHasMegaTargets && m_MegaGeometryPass)
            {
                draws.Mega = PrepareMega(context, sceneDepth, frame);
            }
        }
#if NORVES_ENABLE_LOGGING
        else if (m_bHasMegaTargets && m_MegaGeometryPass && m_MegaGeometryPass->FindHighlightDrawPlan(context))
        {
            NORVES_LOG_WARNING("HighlightMaskPass", "カメラかシェーダーを利用できないため MegaGeometry の輪郭を描けません");
        }
#endif

        RecordPasses(context, draws);
    }
}
