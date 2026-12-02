#include "SkinnedRtStore.h"

#include "Logging/LogMacros.h"
#include "RHI/IAccelerationStructure.h"
#include "RHI/ICommandList.h"
#include "RHI/IDevice.h"
#include "Rendering/RenderResources.h"

namespace NorvesLib::Core::Rendering
{
    bool SkinnedRtStore::BeginFrame(const SkinnedRtFrameContext& context)
    {
        EndFrame();
        AbortRecordedFrame();
        ++m_FrameSerial;
#if NORVES_ENABLE_STATS
        m_Stats = {};
#endif
        m_bFrameBegun = true;
        m_bReuseBarrierRecorded = false;

        if (!context.Device || !context.Shaders || !context.SkinnedMeshes ||
            context.FrameSlot >= FRAME_PACKET_BUFFER_COUNT ||
            context.InFlightFrameIndex >= FrameUseRingMaxInFlightSlots)
        {
            return false;
        }

        if (!m_bInitializeAttempted)
        {
            m_bInitializeAttempted = true;
            m_Device = context.Device;
            try
            {
                // false を返す経路の警告は SkinningCompute が出す。
                if (!m_Skinning.Initialize(context.Device, context.Shaders))
                {
                    return false;
                }
            }
            catch (...)
            {
                m_Skinning.Shutdown();
                NORVES_LOG_WARNING("SkinnedRtStore", "RT 用スキニングの初期化に失敗しました");
                return false;
            }
        }
        if (!m_Skinning.IsReady() || m_Device != context.Device)
        {
            return false;
        }

        m_Skinning.BeginFrame(context.InFlightFrameIndex, m_FrameSerial);
        m_IndexCopySources[context.InFlightFrameIndex].clear();
        m_Context = context;
        m_bRecording = true;
        return true;
    }

    bool SkinnedRtStore::RecordDraw(RHI::ICommandList& commandList,
                                    const SkinnedRtDrawRequest& request,
                                    SkinnedRtDrawResult& outResult)
    {
        outResult = {};
        if (!m_bRecording)
        {
            return false;
        }
        if (!request.FrameLease || !request.FrameLease->IsValid() ||
            request.ComponentId == 0 ||
            (request.FrameLease->ComponentId != 0 && request.FrameLease->ComponentId != request.ComponentId))
        {
#if NORVES_ENABLE_STATS
            ++m_Stats.Failures;
#endif
            return false;
        }

        const auto& asset = request.FrameLease->AssetLease;
        const auto indexCount = asset->GetIndices().size();
        if (request.IndexCount == 0 || request.IndexCount % 3u != 0 ||
            request.IndexOffset > indexCount || request.IndexCount > indexCount - request.IndexOffset)
        {
#if NORVES_ENABLE_STATS
            ++m_Stats.Failures;
#endif
            return false;
        }

        const SkinnedMeshHandle handle = asset->GetHandle();
        ComponentEntry& component = m_Components[request.ComponentId];
        if (component.MeshHandle != handle || component.AssetLease.lock().get() != asset.get())
        {
            component = {};
            component.MeshHandle = handle;
            component.AssetLease = asset;
        }

        Slot& slot = component.Slots[m_Context.FrameSlot];
        const auto vertexCount = asset->GetVertices().size();
        if (component.LastUsedFrame != m_FrameSerial)
        {
            component.LastUsedFrame = m_FrameSerial;
            component.FrameIndices.reset();
            try
            {
                if (request.BonePalette && request.WorldTransform && vertexCount > 0 &&
                    vertexCount <= SKINNING_MAX_BINDING_BYTES / sizeof(SkinnedMeshVertex))
                {
                    component.FrameIndices = PrepareComponent(
                        commandList, request, static_cast<uint32_t>(vertexCount), component, slot);
                }
            }
            catch (...)
            {
                // 資源の確保に失敗したときも、同じフレームの後続サブメッシュは省く。
            }
#if NORVES_ENABLE_STATS
            if (!component.FrameIndices)
            {
                ++m_Stats.Failures;
            }
#endif
        }
        if (!component.FrameIndices)
        {
            return false;
        }
        if (!request.BonePalette || !request.WorldTransform)
        {
#if NORVES_ENABLE_STATS
            ++m_Stats.Failures;
#endif
            return false;
        }

        RHI::AccelerationStructurePtr bottomLevel;
        try
        {
            bottomLevel = RecordBlas(commandList, request, static_cast<uint32_t>(vertexCount),
                                     component.FrameIndices, slot);
        }
        catch (...)
        {
            // 確保も構築も失敗したサブメッシュだけを省く。
        }
        if (!bottomLevel)
        {
#if NORVES_ENABLE_STATS
            ++m_Stats.Failures;
#endif
            return false;
        }

        outResult = {bottomLevel, slot.Vertices, component.FrameIndices,
                     static_cast<uint32_t>(vertexCount), sizeof(SkinnedOutputVertex)};
        return true;
    }

    RHI::BufferPtr SkinnedRtStore::PrepareComponent(RHI::ICommandList& commandList,
                                                     const SkinnedRtDrawRequest& request,
                                                     uint32_t vertexCount,
                                                     ComponentEntry& component,
                                                     Slot& slot)
    {
        SkinnedMeshPreparedDraw prepared;
        // 影と同じく現在の値だけを渡し、GBuffer が前の値を登録できるようにする。
        if (!m_Context.SkinnedMeshes->PrepareDraw(request.FrameLease, *request.BonePalette,
                                                  *request.WorldTransform, prepared) ||
            !prepared.IsValid() ||
            !m_Context.SkinnedMeshes->MarkLastUse(prepared, request.FrameLease))
        {
            return {};
        }

        using RHI::ResourceUsage;
        const uint64_t vertexBytes = static_cast<uint64_t>(vertexCount) * sizeof(SkinnedOutputVertex);
        const bool bReuseVertices = slot.Vertices && slot.Vertices->GetSize() == vertexBytes &&
            slot.Vertices->GetDeviceAddress() != 0;
        const bool bReuseDiscard = component.DiscardVertices && component.DiscardVertices->GetSize() == vertexBytes;
        if (!bReuseVertices)
        {
            slot.Blases.clear();
            slot.Vertices = m_Device->CreateBuffer(
                {vertexBytes, ResourceUsage::VertexBuffer | ResourceUsage::StorageBuffer |
                                  ResourceUsage::ShaderRead | ResourceUsage::BufferDeviceAddress,
                 false, "SkinnedRtVertices"});
        }
        if (!bReuseDiscard)
        {
            component.DiscardVertices = m_Device->CreateBuffer(
                {vertexBytes, ResourceUsage::StorageBuffer, false, "SkinnedRtDiscardVertices"});
        }
        if (!slot.Vertices || slot.Vertices->GetDeviceAddress() == 0 || !component.DiscardVertices)
        {
            return {};
        }

        if ((bReuseVertices || bReuseDiscard) && !m_bReuseBarrierRecorded)
        {
            // 同じキューの前の提出による頂点の読み取りと、捨てる出力への書き込みを待つ。
            // パケットのスロットと GPU の飛行中の枠は別なので、AS の構築も含めて待つ。
            commandList.GlobalMemoryBarrier();
            m_bReuseBarrierRecorded = true;
        }

        SkinningComputeDispatch dispatch;
        dispatch.SkinVertices = prepared.VertexBuffer;
        dispatch.Palette = prepared.PaletteBuffer;
        // 現在のパレットは前のパレットの読み取り範囲を覆う。前の出力は専用バッファへ捨てる。
        dispatch.PreviousPalette = prepared.PaletteBuffer;
        dispatch.CurrentVertices = slot.Vertices;
        dispatch.PreviousVertices = component.DiscardVertices;
        dispatch.VertexCount = vertexCount;
        dispatch.OutputVertexBase = 0;
        if (!m_Skinning.Record(&commandList, dispatch))
        {
            return {};
        }
#if NORVES_ENABLE_STATS
        ++m_Stats.SkinnedComponents;
#endif

        // RT のシェーダーによるアドレス読み取りに備える。AS の構築の読み取りに対する障壁は RHI が張る。
        commandList.BufferBarrier(slot.Vertices, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::GenericRead);
        return ResolveIndexBuffer(commandList, request.FrameLease->AssetLease, prepared);
    }

    RHI::BufferPtr SkinnedRtStore::ResolveIndexBuffer(RHI::ICommandList& commandList,
                                                      const Container::TSharedPtr<const SkinnedMeshAssetLease>& asset,
                                                      const SkinnedMeshPreparedDraw& prepared)
    {
        IndexEntry& entry = m_Indices[prepared.MeshHandle];
        if (entry.AssetLease.lock().get() != asset.get())
        {
            entry = {};
            entry.AssetLease = asset;
        }
        entry.LastUsedFrame = m_FrameSerial;
        if (entry.Buffer)
        {
            return entry.Buffer;
        }

        using RHI::ResourceUsage;
        const auto& indices = asset->GetIndices();
        const uint64_t indexBytes = static_cast<uint64_t>(indices.size()) * sizeof(uint32_t);
        RHI::BufferPtr source = prepared.IndexBuffer;
        if (prepared.IndexCount != indices.size() || source->GetSize() < indexBytes)
        {
            return {};
        }
        if ((source->GetUsage() & ResourceUsage::BufferDeviceAddress) == ResourceUsage::BufferDeviceAddress &&
            source->GetDeviceAddress() != 0)
        {
            entry.Buffer = source;
            return entry.Buffer;
        }

        auto addressable = m_Device->CreateBuffer(
            {indexBytes, ResourceUsage::IndexBuffer | ResourceUsage::BufferDeviceAddress | ResourceUsage::TransferDst,
             false, "SkinnedRtIndices"});
        if (!addressable || addressable->GetDeviceAddress() == 0)
        {
            return {};
        }
        if ((source->GetUsage() & ResourceUsage::TransferSrc) != ResourceUsage::TransferSrc)
        {
            // SkinnedMeshIB に転送元の用途が無ければ、同じアセットのインデックスを転送元へ載せる。
            source = m_Device->CreateBuffer({indexBytes, ResourceUsage::TransferSrc, true, "SkinnedRtIndexUpload"});
            if (!source)
            {
                return {};
            }
            source->Update(indices.data(), indexBytes, 0);
        }

        m_IndexCopySources[m_Context.InFlightFrameIndex].push_back(source);
        commandList.CopyBuffer(source, addressable, indexBytes);
        commandList.BufferBarrier(addressable, RHI::ResourceState::CopyDest, RHI::ResourceState::GenericRead);
        entry.Buffer = addressable;
        entry.bCopyPending = true;
        return entry.Buffer;
    }

    RHI::AccelerationStructurePtr SkinnedRtStore::RecordBlas(RHI::ICommandList& commandList,
                                                             const SkinnedRtDrawRequest& request,
                                                             uint32_t vertexCount,
                                                             const RHI::BufferPtr& indices,
                                                             Slot& slot)
    {
        const uint64_t range = (static_cast<uint64_t>(request.IndexOffset) << 32u) | request.IndexCount;
        auto& blas = slot.Blases[range];
        const auto& settings = m_Context.Settings;
        if (!blas || blas->Structure->GetDesc().allowUpdate != settings.bRefit ||
            blas->Structure->GetDesc().geometryCapacities.front().opaque != request.bOpaque ||
            !blas->Structure->GetDesc().preferFastBuild)
        {
            RHI::AccelerationStructureDesc desc;
            desc.type = RHI::AccelerationStructureType::BottomLevel;
            desc.geometryCapacities.push_back(
                {RHI::AccelerationStructureGeometryType::Triangles, request.IndexCount / 3u, request.bOpaque});
            desc.allowUpdate = settings.bRefit;
            // 毎フレーム、またはリフィットの間隔ごとに作り直すため、構築の速さを優先する。
            desc.preferFastBuild = true;
            auto structure = m_Device->CreateAccelerationStructure(desc);
            if (!structure)
            {
                return {};
            }
            blas = Container::MakeShared<BlasEntry>();
            blas->Structure = structure;
        }
        if (blas->Pending != PendingBuild::None)
        {
            return blas->Structure;
        }

        const bool bRefit = settings.bRefit && blas->bHasCommittedBuild &&
            settings.RebuildIntervalFrames > 1u && blas->RefitsSinceBuild < settings.RebuildIntervalFrames - 1u;
        RHI::AccelerationStructureGeometryDesc geometry;
        geometry.type = RHI::AccelerationStructureGeometryType::Triangles;
        geometry.opaque = request.bOpaque;
        geometry.triangles.vertexBuffer = slot.Vertices;
        geometry.triangles.vertexOffset = 0;
        geometry.triangles.vertexCount = vertexCount;
        geometry.triangles.vertexStride = sizeof(SkinnedOutputVertex);
        geometry.triangles.vertexFormat = RHI::Format::R32G32B32_FLOAT;
        geometry.triangles.indexBuffer = indices;
        geometry.triangles.indexOffset = static_cast<uint64_t>(request.IndexOffset) * sizeof(uint32_t);
        geometry.triangles.indexCount = request.IndexCount;
        geometry.triangles.indexFormat = RHI::IndexType::Uint32;

        RHI::AccelerationStructureBuildDesc build;
        build.type = RHI::AccelerationStructureType::BottomLevel;
        build.destination = blas->Structure;
        build.geometries.push_back(geometry);
        if (bRefit)
        {
            build.mode = RHI::AccelerationStructureBuildMode::Update;
            build.source = blas->Structure;
        }

        m_PendingBlases.push_back(blas);
        bool bRecorded = false;
        try
        {
            bRecorded = bRefit ? commandList.UpdateAccelerationStructure(build)
                               : commandList.BuildAccelerationStructure(build);
        }
        catch (...)
        {
            m_PendingBlases.pop_back();
            throw;
        }
        if (!bRecorded)
        {
            m_PendingBlases.pop_back();
            return {};
        }
        blas->Pending = bRefit ? PendingBuild::Update : PendingBuild::Build;
        return blas->Structure;
    }

    void SkinnedRtStore::EndFrame()
    {
        if (!m_bFrameBegun)
        {
            return;
        }
        m_bFrameBegun = false;
        m_bRecording = false;
        m_Context = {};
        for (auto it = m_Components.begin(); it != m_Components.end();)
        {
            if (it->second.LastUsedFrame != m_FrameSerial)
            {
                it = m_Components.erase(it);
            }
            else
            {
                it->second.FrameIndices.reset();
                ++it;
            }
        }
        for (auto it = m_Indices.begin(); it != m_Indices.end();)
        {
            if (it->second.LastUsedFrame != m_FrameSerial)
            {
                it = m_Indices.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void SkinnedRtStore::CommitRecordedFrame()
    {
        m_bRecording = false;
        for (const auto& blas : m_PendingBlases)
        {
            blas->bHasCommittedBuild = true;
            if (blas->Pending == PendingBuild::Update)
            {
                ++blas->RefitsSinceBuild;
#if NORVES_ENABLE_STATS
                ++m_Stats.RefittedBlases;
#endif
            }
            else
            {
                blas->RefitsSinceBuild = 0;
#if NORVES_ENABLE_STATS
                ++m_Stats.RebuiltBlases;
#endif
            }
            blas->Pending = PendingBuild::None;
        }
        m_PendingBlases.clear();
        for (auto& [handle, entry] : m_Indices)
        {
            entry.bCopyPending = false;
        }
    }

    void SkinnedRtStore::AbortRecordedFrame()
    {
        m_bRecording = false;
        for (const auto& blas : m_PendingBlases)
        {
            blas->bHasCommittedBuild = false;
            blas->RefitsSinceBuild = 0;
            blas->Pending = PendingBuild::None;
        }
        m_PendingBlases.clear();
        for (auto& [handle, entry] : m_Indices)
        {
            if (entry.bCopyPending)
            {
                entry.Buffer.reset();
                entry.bCopyPending = false;
            }
        }
    }

    void SkinnedRtStore::ReleaseEntries()
    {
        AbortRecordedFrame();
        if (!m_Components.empty())
        {
            m_Components.clear();
        }
        if (!m_Indices.empty())
        {
            m_Indices.clear();
        }
        m_Context = {};
#if NORVES_ENABLE_STATS
        m_Stats = {};
#endif
        m_bFrameBegun = false;
        // インデックスのコピー元は、飛行中の枠が完了するまでその枠に残す。
    }

    void SkinnedRtStore::Shutdown()
    {
        ReleaseEntries();
        for (auto& sources : m_IndexCopySources)
        {
            sources.clear();
        }
        m_Skinning.Shutdown();
        m_Device = nullptr;
        m_FrameSerial = 0;
        m_bInitializeAttempted = false;
        m_bReuseBarrierRecorded = false;
    }
} // namespace NorvesLib::Core::Rendering
