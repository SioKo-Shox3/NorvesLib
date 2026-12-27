#include "Rendering/SceneRenderer.h"
#include "Resource/SkeletalDrawRange.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/SceneView.h"
#include "Rendering/PersistentResourceCache.h"
#include "Rendering/RenderResources.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IBuffer.h"
#include "RHI/IPipeline.h"
#include "RHI/TransientResourcePool.h"
#include "Logging/LogMacros.h"
#include <chrono>

namespace NorvesLib::Core::Rendering
{

    SceneRenderer::~SceneRenderer()
    {
        Shutdown();
    }

    bool SceneRenderer::Initialize(RHI::IDevice *device,
                                   PersistentResourceCache *resourceCache,
                                   RHI::TransientResourcePool *transientPool)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!device)
        {
            NORVES_LOG_ERROR("SceneRenderer", "Device is null");
            return false;
        }

        // ResourceCacheはオプション（なくてもDrawDirectモードで動作可能）
        if (!resourceCache)
        {
            NORVES_LOG_WARNING("SceneRenderer", "ResourceCache is null - mesh-based DrawCommands will not work");
        }

        m_Device = device;
        m_ResourceCache = resourceCache;
        m_TransientPool = transientPool;
        m_bInitialized = true;

        NORVES_LOG_INFO("SceneRenderer", "SceneRenderer initialized");
        return true;
    }

    void SceneRenderer::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_DefaultPipeline.reset();
        m_RecordState.BoundPipeline.reset();
        m_Device = nullptr;
        m_ResourceCache = nullptr;
        m_TransientPool = nullptr;
        m_SkinnedMeshResources = nullptr;
        m_bInitialized = false;

        NORVES_LOG_INFO("SceneRenderer", "SceneRenderer shutdown");
    }

    void SceneRenderer::BeginFrame()
    {
        ++m_CurrentFrame;
        ResetStats();

        if (m_ResourceCache)
        {
            m_ResourceCache->BeginFrame(m_CurrentFrame);
        }

    }

    void SceneRenderer::EndFrame()
    {
        // 定期的に未使用リソースを解放（例: 300フレームごと）
        if (m_CurrentFrame % 300 == 0 && m_ResourceCache)
        {
            m_ResourceCache->ReleaseUnused(300);
        }
    }

    void SceneRenderer::Render(SceneView *sceneView, RHI::ICommandList *commandList)
    {
        if (!sceneView || !commandList)
        {
            return;
        }

        auto startTime = std::chrono::high_resolution_clock::now();

        // SceneViewからDrawCommandを取得
        const auto &drawCommands = sceneView->GetDrawCommands();

        // DrawCommandを実行
        ExecuteDrawCommands(drawCommands, commandList);

        auto endTime = std::chrono::high_resolution_clock::now();
        m_RecordState.Stats.RenderTimeMs = std::chrono::duration<float, std::milli>(endTime - startTime).count();
    }

    void SceneRenderer::ExecuteDrawCommands(const Container::VariableArray<DrawCommand> &commands,
                                            RHI::ICommandList *commandList)
    {
        ExecuteDrawCommands(DrawCommandView::FromArray(commands), commandList);
    }

    void SceneRenderer::ExecuteDrawCommands(DrawCommandView commands,
                                            RHI::ICommandList *commandList)
    {
        if (commands.empty() || !commandList)
        {
            return;
        }

        // TODO: バッチング最適化
        // 現時点では単純に順次実行
        for (const DrawCommand &command : commands)
        {
            ExecuteDrawCommand(command, commandList, m_RecordState);
        }
    }

    void SceneRenderer::ExecuteFrameCommands(const Container::VariableArray<FrameCommand> &commands,
                                             RHI::ICommandList *commandList)
    {
        if (commands.empty() || !commandList)
        {
            return;
        }

        for (const FrameCommand &command : commands)
        {
            ExecuteFrameCommand(command, commandList, m_RecordState);
        }
    }

    void SceneRenderer::ExecuteFrameCommands(const Container::VariableArray<FrameCommand> &commands,
                                             RHI::ICommandList *commandList,
                                             SceneRendererRecordState &state) const
    {
        if (commands.empty() || !commandList)
        {
            return;
        }

        for (const FrameCommand &command : commands)
        {
            ExecuteFrameCommand(command, commandList, state);
        }
    }

    bool SceneRenderer::CanExecuteFrameCommandsConcurrently(const Container::VariableArray<FrameCommand> &commands)
    {
        for (const FrameCommand &command : commands)
        {
            if (command.Type == FrameCommandType::MegaGeometryPass)
            {
                return false;
            }
            if (command.Type != FrameCommandType::GeometryPass || !command.GeometryPass.DrawCommands)
            {
                continue;
            }
            for (const DrawCommand &drawCommand : *command.GeometryPass.DrawCommands)
            {
                if (drawCommand.Draw.PayloadKind == DrawPayloadKind::Skinned)
                {
                    return false;
                }
            }
        }
        return true;
    }

    void SceneRenderer::MergeStats(const SceneRendererStats &stats)
    {
        SceneRendererStats &total = m_RecordState.Stats;
        total.DrawCallCount += stats.DrawCallCount;
        total.SkinnedGBufferDrawCallCount += stats.SkinnedGBufferDrawCallCount;
        total.SkinnedShadowDrawCallCount += stats.SkinnedShadowDrawCallCount;
        total.DispatchCount += stats.DispatchCount;
        total.TriangleCount += stats.TriangleCount;
    }

    void SceneRenderer::ExecuteDrawCommand(const DrawCommand &command,
                                           RHI::ICommandList *commandList,
                                           SceneRendererRecordState &state) const
    {
        if (!commandList)
        {
            return;
        }

        // ========================================
        // Dispatchコマンド
        // ========================================
        if (command.IsComputeCommand())
        {
            // パイプラインをバインド
            RHI::PipelinePtr pipeline = command.Pipeline;
            if (!pipeline)
            {
                return;
            }

            commandList->SetPipeline(pipeline);

            // ディスクリプタセットをバインド
            if (command.DescriptorSet)
            {
                commandList->SetDescriptorSet(command.DescriptorSet, command.DescriptorSetSlot);
            }

            // Dispatch実行
            commandList->Dispatch(
                command.Compute.ThreadGroupCountX,
                command.Compute.ThreadGroupCountY,
                command.Compute.ThreadGroupCountZ);

            ++state.Stats.DispatchCount;
            return;
        }

        // ========================================
        // グラフィックス描画コマンド
        // ========================================

        // パイプラインをバインド（コマンド指定があれば優先、なければデフォルト）
        RHI::PipelinePtr pipeline = command.Pipeline ? command.Pipeline : m_DefaultPipeline;
        if (!pipeline)
        {
            return;
        }

        if (pipeline != state.BoundPipeline)
        {
            commandList->SetPipeline(pipeline);
            state.BoundPipeline = pipeline;
        }

        // ディスクリプタセットをバインド
        if (command.DescriptorSet)
        {
            commandList->SetDescriptorSet(command.DescriptorSet, command.DescriptorSetSlot);
        }

        // ========================================
        // 汎用2Dメッシュ描画（任意の頂点/インデックスバッファをバインド）
        // ========================================
        if (command.Draw.PayloadKind == DrawPayloadKind::Mesh2D)
        {
            const Mesh2DDrawParams &mesh2D = command.Mesh2D;
            if (!mesh2D.VertexBuffer || !mesh2D.IndexBuffer || mesh2D.IndexCount == 0)
            {
                return;
            }

            if (command.HasScissor)
            {
                commandList->SetScissor(command.Scissor);
            }

            commandList->SetVertexBuffer(mesh2D.VertexBuffer, mesh2D.VertexBufferOffsetBytes, 0);
            commandList->SetIndexBuffer(mesh2D.IndexBuffer, mesh2D.IndexBufferOffsetBytes, mesh2D.IndexType);
            commandList->DrawIndexed(mesh2D.IndexCount, mesh2D.IndexOffset, mesh2D.VertexOffset);

            ++state.Stats.DrawCallCount;
            state.Stats.TriangleCount += mesh2D.IndexCount / 3;
            return;
        }

        const auto &draw = command.Draw;

        // MeshHandleからGPUデータを解決
        if (draw.MeshHandle.IsValid() && m_ResourceCache)
        {
            // PersistentResourceCache経由でGPUバッファを取得
        }

        // 頂点/インデックスバッファがある場合のインデックス描画
        if (draw.IndexCount > 0 && draw.MeshHandle.IsValid())
        {
            commandList->DrawIndexedInstanced(
                draw.IndexCount,
                std::max(1u, draw.InstanceCount),
                draw.IndexOffset,
                static_cast<int32_t>(draw.VertexOffset),
                draw.FirstInstance);
        }
        else
        {
            // 頂点バッファなし描画（シェーダー内蔵の頂点データ）
            uint32_t vertexCount = draw.VertexOffset > 0 ? draw.VertexOffset : 3;
            if (draw.bInstanced && draw.InstanceCount > 0)
            {
                commandList->DrawInstanced(vertexCount,
                                           std::max(1u, draw.InstanceCount),
                                           0,
                                           draw.FirstInstance);
            }
            else
            {
                commandList->Draw(vertexCount, 0);
            }
        }

        // 統計更新
        ++state.Stats.DrawCallCount;
        if (draw.IndexCount > 0)
        {
            state.Stats.TriangleCount += draw.IndexCount / 3;
        }
    }

    void SceneRenderer::ExecuteFrameCommand(const FrameCommand &command,
                                            RHI::ICommandList *commandList,
                                            SceneRendererRecordState &state) const
    {
        if (!commandList)
        {
            return;
        }

        switch (command.Type)
        {
        case FrameCommandType::GeometryPass:
        {
            const GeometryPassCommand &geometryPass = command.GeometryPass;
            if (!geometryPass.RenderPass || !geometryPass.Framebuffer || !geometryPass.DrawCommands)
            {
                return;
            }

            commandList->BeginRenderPass(geometryPass.RenderPass, geometryPass.Framebuffer);
            commandList->SetViewport(geometryPass.Viewport);
            commandList->SetScissor(geometryPass.Scissor);
            state.BoundPipeline = nullptr;

            for (const DrawCommand &drawCommand : *geometryPass.DrawCommands)
            {
                RHI::PipelinePtr pipeline = drawCommand.Pipeline ? drawCommand.Pipeline : m_DefaultPipeline;
                if (pipeline && pipeline != state.BoundPipeline)
                {
                    commandList->SetPipeline(pipeline);
                    state.BoundPipeline = pipeline;
                }

                if (drawCommand.Draw.PayloadKind == DrawPayloadKind::Skinned)
                {
                    RecordSkinnedDrawCall(drawCommand,
                                          commandList,
                                          m_SkinnedMeshResources,
                                          drawCommand.DescriptorSet,
                                          drawCommand.DescriptorSetSlot,
                                          state.Stats);
                    continue;
                }

                if (drawCommand.Draw.MeshHandle.IsValid() && geometryPass.Meshes)
                {
                    RecordMeshDrawCall(drawCommand,
                                       commandList,
                                       geometryPass.Meshes,
                                       drawCommand.DescriptorSet,
                                       drawCommand.DescriptorSetSlot,
                                       state.Stats);
                    continue;
                }

                ExecuteDrawCommand(drawCommand, commandList, state);
            }

            commandList->EndRenderPass();
            return;
        }

        case FrameCommandType::FullscreenPass:
        {
            const FullscreenPassCommand &fullscreenPass = command.FullscreenPass;
            if (!fullscreenPass.RenderPass || !fullscreenPass.Framebuffer)
            {
                return;
            }

            commandList->BeginRenderPass(fullscreenPass.RenderPass, fullscreenPass.Framebuffer);
            commandList->SetViewport(fullscreenPass.Viewport);
            commandList->SetScissor(fullscreenPass.Scissor);
            state.BoundPipeline = nullptr;

            if (fullscreenPass.Pipeline && fullscreenPass.VertexCount > 0)
            {
                commandList->SetPipeline(fullscreenPass.Pipeline);
                if (fullscreenPass.DescriptorSet)
                {
                    commandList->SetDescriptorSet(fullscreenPass.DescriptorSet,
                                                  fullscreenPass.DescriptorSetSlot);
                }

                commandList->Draw(fullscreenPass.VertexCount, 0);
                ++state.Stats.DrawCallCount;
                state.Stats.TriangleCount += fullscreenPass.VertexCount / 3;
            }

            commandList->EndRenderPass();
            return;
        }

        case FrameCommandType::DebugDrawLineList:
        {
            const DebugDrawLineListPassCommand &debugDraw = command.DebugDrawLineList;
            if (!debugDraw.RenderPass ||
                !debugDraw.Framebuffer ||
                !debugDraw.Pipeline ||
                !debugDraw.DescriptorSet ||
                !debugDraw.VertexBuffer ||
                debugDraw.VertexCount == 0)
            {
                return;
            }

            commandList->BeginRenderPass(debugDraw.RenderPass, debugDraw.Framebuffer);
            commandList->SetViewport(debugDraw.Viewport);
            commandList->SetScissor(debugDraw.Scissor);
            state.BoundPipeline = nullptr;

            commandList->SetPipeline(debugDraw.Pipeline);
            commandList->SetDescriptorSet(debugDraw.DescriptorSet, 0);
            commandList->SetVertexBuffer(debugDraw.VertexBuffer, debugDraw.VertexBufferOffset, 0);
            commandList->Draw(debugDraw.VertexCount, 0);

            ++state.Stats.DrawCallCount;

            commandList->EndRenderPass();
            return;
        }

        case FrameCommandType::TextureBarrier:
        {
            const TextureBarrierCommand &barrier = command.TextureBarrier;
            if (!barrier.Texture)
            {
                return;
            }

            commandList->TextureBarrier(barrier.Texture,
                                        barrier.BeforeState,
                                        barrier.AfterState,
                                        barrier.MipLevel,
                                        barrier.ArrayIndex,
                                        barrier.MipCount,
                                        barrier.ArrayCount);
            return;
        }

        case FrameCommandType::BufferBarrier:
        {
            const BufferBarrierCommand &barrier = command.BufferBarrier;
            if (!barrier.Buffer)
            {
                return;
            }

            commandList->BufferBarrier(barrier.Buffer, barrier.BeforeState, barrier.AfterState);
            return;
        }

        case FrameCommandType::MegaGeometryPass:
        {
            const MegaGeometryPassCommand &megaGeometryPass = command.MegaGeometry;
            if (!megaGeometryPass.Pass)
            {
                return;
            }

            megaGeometryPass.Pass->RecordFrameCommand(megaGeometryPass, commandList);
            return;
        }
        }

        return;
    }

    void SceneRenderer::ExecuteBatch(const Container::VariableArray<DrawCommand> &commands,
                                     size_t startIndex, size_t count,
                                     RHI::ICommandList *commandList)
    {
        // バッチ実行（同じマテリアル/パイプラインのコマンドをまとめて処理）
        for (size_t i = startIndex; i < startIndex + count && i < commands.size(); ++i)
        {
            ExecuteDrawCommand(commands[i], commandList, m_RecordState);
        }
    }

    void SceneRenderer::ResetStats()
    {
        m_RecordState.Stats = SceneRendererStats{};

        if (m_ResourceCache)
        {
            m_RecordState.Stats.GPUMemoryUsed = m_ResourceCache->GetGPUMemoryUsage();
        }
    }

    bool SceneRenderer::RecordMeshDrawCall(const DrawCommand &command,
                                           RHI::ICommandList *commandList,
                                           MeshResources *meshResources,
                                           RHI::DescriptorSetPtr descriptorSet,
                                           uint32_t descriptorSetSlot)
    {
        return RecordMeshDrawCall(command, commandList, meshResources, descriptorSet, descriptorSetSlot, m_RecordState.Stats);
    }

    bool SceneRenderer::RecordMeshDrawCall(const DrawCommand &command,
                                           RHI::ICommandList *commandList,
                                           MeshResources *meshResources,
                                           RHI::DescriptorSetPtr descriptorSet,
                                           uint32_t descriptorSetSlot,
                                           SceneRendererStats &stats) const
    {
        if (!commandList || !meshResources)
        {
            return false;
        }

        // MeshHandleからGPUデータを解決
        const auto *gpuData = meshResources->GetGPUData(command.Draw.MeshHandle);
        if (!gpuData || !gpuData->VertexBuffer || !gpuData->IndexBuffer)
        {
            return false;
        }

        // ディスクリプタセット設定
        if (descriptorSet)
        {
            commandList->SetDescriptorSet(descriptorSet, descriptorSetSlot);
        }

        // 頂点・インデックスバッファ設定
        commandList->SetVertexBuffer(gpuData->VertexBuffer, 0, 0);
        if (gpuData->ExtraVertexBuffer)
        {
            commandList->SetVertexBuffer(gpuData->ExtraVertexBuffer, 0, 1);
        }
        commandList->SetIndexBuffer(gpuData->IndexBuffer, 0);

        const bool bHasRange = command.Draw.IndexCount > 0;
        const uint32_t indexCount = bHasRange ? command.Draw.IndexCount : gpuData->IndexCount;
        const uint32_t firstIndex = bHasRange ? command.Draw.IndexOffset : 0u;
        const uint32_t vertexOffset = bHasRange ? command.Draw.VertexOffset : 0u;

        // 描画
        commandList->DrawIndexedInstanced(
            indexCount,
            std::max(1u, command.Draw.InstanceCount),
            firstIndex,
            static_cast<int32_t>(vertexOffset),
            command.Draw.FirstInstance);

        // 統計更新
        ++stats.DrawCallCount;
        stats.TriangleCount += indexCount / 3;

        return true;
    }

    bool SceneRenderer::RecordSkinnedDrawCall(
        const DrawCommand& command,
        RHI::ICommandList* commandList,
        SkinnedMeshResources* skinnedMeshResources,
        RHI::DescriptorSetPtr descriptorSet,
        uint32_t descriptorSetSlot)
    {
        return RecordSkinnedDrawCall(command, commandList, skinnedMeshResources, descriptorSet, descriptorSetSlot,
                                     m_RecordState.Stats);
    }

    bool SceneRenderer::RecordSkinnedDrawCall(
        const DrawCommand& command,
        RHI::ICommandList* commandList,
        SkinnedMeshResources* skinnedMeshResources,
        RHI::DescriptorSetPtr descriptorSet,
        uint32_t descriptorSetSlot,
        SceneRendererStats& stats) const
    {
        if (!commandList || !skinnedMeshResources ||
            command.Draw.PayloadKind != DrawPayloadKind::Skinned ||
            command.Draw.bInstanced || command.Draw.InstanceCount != 1 ||
            command.Skinned.ShellCount == 0 || command.Skinned.ShellCount > FurMaxLayerCount ||
            (command.Skinned.PassKind != SkinnedMeshPassKind::GBuffer && command.Skinned.PassKind != SkinnedMeshPassKind::Shadow) ||
            !command.Pipeline || !descriptorSet ||
            !command.Skinned.FrameLease || !command.Skinned.FrameLease->IsValid() ||
            !command.Skinned.Prepared.IsValid())
        {
            return false;
        }

        const auto& asset = command.Skinned.FrameLease->AssetLease;
        Skeletal::SkeletalDrawRange range;
        if (command.Skinned.Prepared.MeshHandle != asset->GetHandle() ||
            command.Skinned.Prepared.IndexCount != asset->GetIndices().size() ||
            (command.Skinned.FrameLease->ComponentId != 0 && command.Skinned.FrameLease->ComponentId != command.Draw.SourceMeshComponentId) ||
            !Skeletal::ResolveSkeletalDrawRange({asset->GetSubMeshes().data(),asset->GetSubMeshes().size()},
                asset->GetIndices().size(),command.Draw.SubMeshIndex,command.Draw.MaterialIndex,
                command.Draw.IndexOffset,command.Draw.IndexCount,command.Draw.VertexOffset,
                command.Skinned.PassKind == SkinnedMeshPassKind::Shadow,command.Draw.bCastShadow,range))
        {
            return false;
        }

        // tagged preparedはパスの使用契約も照合する。旧匿名GBufferは従来互換を保つ。
        if (command.Skinned.Prepared.ComponentId != 0 &&
            (command.Skinned.Prepared.bUsesPreviousPalette != (command.Skinned.PassKind == SkinnedMeshPassKind::GBuffer)))
        {
            return false;
        }

        const bool bHasLodTables = asset->HasLodTables();
        const auto& partDraws = command.Skinned.PartDraws;
        if (bHasLodTables)
        {
            if (partDraws.empty())
            {
                return false;
            }
            for (const SkinnedPartDraw& part : partDraws)
            {
                if (part.IndexCount == 0u || part.IndexCount % 3u != 0u ||
                    static_cast<uint64_t>(part.FirstIndex) + part.IndexCount > asset->GetIndices().size())
                {
                    return false;
                }
            }
        }

        if (!skinnedMeshResources->MarkLastUse(command.Skinned.Prepared, command.Skinned.FrameLease))
        {
            return false;
        }

        commandList->SetDescriptorSet(descriptorSet, descriptorSetSlot);
        commandList->SetVertexBuffer(command.Skinned.Prepared.VertexBuffer, 0, 0);
        if (command.Skinned.Prepared.ExtraVertexBuffer)
        {
            commandList->SetVertexBuffer(command.Skinned.Prepared.ExtraVertexBuffer, 0, 1);
        }
        commandList->SetIndexBuffer(command.Skinned.Prepared.IndexBuffer, 0, RHI::IndexType::Uint32);
        const bool bGBuffer = command.Skinned.PassKind == SkinnedMeshPassKind::GBuffer;
        const uint32_t drawnShellCount = bGBuffer ? command.Skinned.ShellCount : 1u;
        const auto recordIndexedDraw = [&](uint32_t indexCount, uint32_t firstIndex)
        {
            if (drawnShellCount > 1u)
            {
                commandList->DrawIndexedInstanced(indexCount, drawnShellCount, firstIndex, 0, 0);
            }
            else
            {
                commandList->DrawIndexed(indexCount, firstIndex, 0);
            }

            ++stats.DrawCallCount;
            stats.TriangleCount += (indexCount / 3u) * drawnShellCount;
            if (bGBuffer)
            {
                ++stats.SkinnedGBufferDrawCallCount;
            }
            else
            {
                ++stats.SkinnedShadowDrawCallCount;
            }
        };

        if (bHasLodTables)
        {
            for (const SkinnedPartDraw& part : partDraws)
            {
                recordIndexedDraw(part.IndexCount, part.FirstIndex);
            }
        }
        else
        {
            recordIndexedDraw(range.IndexCount, range.IndexOffset);
        }
        return true;
    }

} // namespace NorvesLib::Core::Rendering
