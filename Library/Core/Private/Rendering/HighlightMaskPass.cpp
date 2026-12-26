// 通常のメッシュとスキンメッシュのタグと深度を対にして書き、シーンの深度は遮蔽の判定にだけ使う。
#include "Rendering/HighlightMaskPass.h"

#include "Logging/LogMacros.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/MaterialTypes.h"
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
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 3 本のシェーダーの HighlightMaskData（std140）と同じ並び。
        struct alignas(16) MaskUniform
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
        static_assert(sizeof(MaskUniform) == 240);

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

        RHI::DescriptorSetDesc MakeMaskLayout(bool bSkinned)
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings.push_back({0, RHI::ResourceBindType::ConstantBuffer,
                                     RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel});
            desc.bindings.push_back({1, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            if (bSkinned)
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

        void RecordMaskDraws(ViewRenderContext& context, const RHI::RenderPassPtr& renderPass,
                             const RHI::FramebufferPtr& framebuffer, const Container::VariableArray<MaskDraw>& draws)
        {
            auto* commandList = context.CommandList;
            commandList->BeginRenderPass(renderPass, framebuffer);
            commandList->SetViewport(context.GetActiveLocalViewport());
            commandList->SetScissor(context.GetActiveLocalScissor());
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
            commandList->EndRenderPass();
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
        m_FragmentShader.reset();
        m_PointSampler.reset();
        m_Framebuffer.reset();
        m_RenderPass.reset();
        m_bInitialized = false;
    }

    void HighlightMaskPass::Declare(RenderGraphBuilder& builder)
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
        const auto commands = context->GetActiveDrawCommands();
        if (std::none_of(commands.begin(), commands.end(), IsMaskTarget))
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

        if (!m_RenderPass || m_RenderPass->GetColorAttachmentFormat(0) != mask->GetFormat() ||
            m_RenderPass->GetDepthStencilFormat() != depth->GetFormat())
        {
            m_Mesh.Pipeline.reset();
            m_Skinned.Pipeline.reset();
            m_Framebuffer.reset();

            RHI::RenderPassDesc desc;
            RHI::AttachmentDesc color;
            color.format = mask->GetFormat();
            color.clearColor[0] = 0.0f;
            color.loadOp = RHI::AttachmentLoadOp::Clear;
            color.storeOp = RHI::AttachmentStoreOp::Store;
            color.initialState = RHI::ResourceState::RenderTarget;
            color.finalState = RHI::ResourceState::ShaderResource;
            desc.colorAttachments.push_back(color);
            desc.hasDepthStencil = true;
            auto& depthAttachment = desc.depthStencilAttachment;
            depthAttachment.format = depth->GetFormat();
            depthAttachment.isDepthStencil = true;
            depthAttachment.clear = true;
            depthAttachment.clearDepth = DepthConvention::ClearDepth();
            depthAttachment.clearStencil = 0;
            depthAttachment.loadOp = RHI::AttachmentLoadOp::Clear;
            depthAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            depthAttachment.initialState = RHI::ResourceState::DepthWrite;
            depthAttachment.finalState = RHI::ResourceState::ShaderResource;
            m_RenderPass = device.CreateRenderPass(desc);
            if (!m_RenderPass)
            {
                return false;
            }
        }

        if (!m_Framebuffer || m_Framebuffer->GetColorAttachment(0).get() != mask.get() ||
            m_Framebuffer->GetDepthStencilAttachment().get() != depth.get() ||
            m_Framebuffer->GetWidth() != mask->GetWidth() || m_Framebuffer->GetHeight() != mask->GetHeight())
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = m_RenderPass;
            desc.colorTargets.push_back(mask);
            desc.depthStencilTarget = depth;
            desc.width = mask->GetWidth();
            desc.height = mask->GetHeight();
            m_Framebuffer = device.CreateFramebuffer(desc);
        }
        return m_Framebuffer != nullptr;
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
        const auto layout = MakeMaskLayout(bSkinned);
        if (!program.VertexShader || !m_FragmentShader ||
            (!program.Uniforms.IsInitialized() && !program.Uniforms.Initialize(context.Device, sizeof(MaskUniform), layout)))
        {
            return {};
        }

        RHI::GraphicsPipelineDesc desc;
        desc.vertexShader = program.VertexShader;
        desc.pixelShader = m_FragmentShader;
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
        desc.renderPass = m_RenderPass;
        desc.descriptorSetLayouts.push_back(layout);
        pipeline = context.Device->CreateGraphicsPipeline(desc);
        return pipeline;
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

        Container::VariableArray<MaskDraw> draws;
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
                draws.push_back(std::move(draw));
            }
        }

        // 描画が 0 件でもマスクと専用の深度を消去し、輪郭のパスに渡す。
        RecordMaskDraws(context, m_RenderPass, m_Framebuffer, draws);
    }
}
