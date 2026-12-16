#include "Rendering/SkinnedMeshGpuStore.h"

#include "RHI/IBuffer.h"
#include "RHI/IDevice.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "Rendering/DrawCommand.h"

#include <cstring>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    SkinnedMeshGpuStore::SkinnedMeshGpuStore(Container::TSharedPtr<RHI::IDevice> device)
        : m_Device(std::move(device))
    {
    }

    void SkinnedMeshGpuStore::BeginFrame(uint64_t completedSubmissionSerial)
    {
        if (m_bFrameOpen)
        {
            AbortFrame();
        }
        if (completedSubmissionSerial > m_CompletedSubmissionSerial)
        {
            m_CompletedSubmissionSerial = completedSubmissionSerial;
        }
        m_ActivePalettes.clear();
        // epochを再利用すると古いpreparedが通るため、枯渇時は新規フレームを開かない。
        if (m_PreparationEpoch == UINT64_MAX)
        {
            m_bFrameOpen = false;
            return;
        }
        ++m_PreparationEpoch;
        m_bFrameOpen = true;
        CollectReleased();
    }

    void SkinnedMeshGpuStore::PreloadFrameLeases(
        const Container::VariableArray<Container::TSharedPtr<const SkinnedMeshFrameLease>>& frameLeases)
    {
        if (!m_Device || !m_bFrameOpen)
        {
            return;
        }
        for (const auto& frameLease : frameLeases)
        {
            if (!frameLease || !frameLease->IsValid())
            {
                continue;
            }
            if (Entry* entry = FindOrUpload(frameLease))
            {
                // 描画しないメッシュも、パケットが保持する間は回収しない。
                TrackFrameLease(*entry, frameLease);
            }
        }
    }

    bool SkinnedMeshGpuStore::PrepareDraw(
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
        const Container::VariableArray<Math::Matrix4x4>& bonePalette,
        const Math::Matrix4x4& worldTransform,
        SkinnedMeshPreparedDraw& outPrepared,
        const Container::VariableArray<Math::Matrix4x4>* previousBonePalette,
        const Math::Matrix4x4* previousWorldTransform)
    {
        outPrepared = SkinnedMeshPreparedDraw{};
        if (!m_Device || !m_bFrameOpen || !frameLease || !frameLease->IsValid() || bonePalette.empty() ||
            (previousBonePalette && previousBonePalette->size() != bonePalette.size()))
        {
            return false;
        }

        const bool wantsPrevious = previousBonePalette || previousWorldTransform;
        const auto& effectivePreviousBones = previousBonePalette ? *previousBonePalette : bonePalette;
        const auto& effectivePreviousWorld = previousWorldTransform ? *previousWorldTransform : worldTransform;
        const auto sameMatrix = [](const Math::Matrix4x4& lhs, const Math::Matrix4x4& rhs)
        {
            return std::memcmp(lhs.values,rhs.values,sizeof(lhs.values)) == 0;
        };
        const auto sameBones = [&](const auto& lhs, const auto& rhs)
        {
            if (lhs.size() != rhs.size())
            {
                return false;
            }
            for (size_t index = 0; index < lhs.size(); ++index)
            {
                if (!sameMatrix(lhs[index],rhs[index]))
                {
                    return false;
                }
            }
            return true;
        };
        Container::TSharedPtr<PaletteUse> use;
        bool createCurrent = true;
        if (frameLease->ComponentId != 0)
        {
            const auto found = m_ActivePalettes.find(frameLease->ComponentId);
            if (found != m_ActivePalettes.end())
            {
                use = found->second;
                if (use->Handle != frameLease->AssetLease->GetHandle() ||
                    !sameMatrix(use->World,worldTransform) || !sameBones(use->Bones,bonePalette))
                {
                    return false;
                }
                createCurrent = false;
            }
        }
        Entry* entry = FindOrUpload(frameLease);
        if (!entry)
        {
            return false;
        }
        if (createCurrent)
        {
            use = Container::MakeShared<PaletteUse>();
            use->ComponentId = frameLease->ComponentId;
            use->Epoch = m_PreparationEpoch;
            use->Handle = entry->Handle;
            use->World = worldTransform;
            use->Bones = bonePalette;
            entry->PaletteUses.push_back(use);
            if (use->ComponentId != 0)
            {
                m_ActivePalettes[use->ComponentId] = use;
            }
            Container::VariableArray<float> uploadMatrices;
            uploadMatrices.resize((2 + bonePalette.size() * 2) * 16);
            Math::MatrixUtils::CopyToShaderData(worldTransform, uploadMatrices.data());
            const Math::Matrix4x4 worldNormal = Math::MatrixUtils::CreateNormalMatrix(worldTransform);
            Math::MatrixUtils::CopyToShaderData(worldNormal, uploadMatrices.data() + 16);
            for (size_t matrixIndex = 0; matrixIndex < bonePalette.size(); ++matrixIndex)
            {
                const Math::Matrix4x4& source = bonePalette[matrixIndex];
                float* positionDestination = uploadMatrices.data() + (2 + matrixIndex * 2) * 16;
                float* normalDestination = positionDestination + 16;
                Math::MatrixUtils::CopyToShaderData(source, positionDestination);
                const Math::Matrix4x4 normal = Math::MatrixUtils::CreateNormalMatrix(source);
                Math::MatrixUtils::CopyToShaderData(normal, normalDestination);
            }

            RHI::BufferDesc paletteDesc;
            paletteDesc.Size = static_cast<uint64_t>(uploadMatrices.size() * sizeof(float));
            paletteDesc.Usage = RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::ShaderRead;
            paletteDesc.CPUAccessible = true;
            paletteDesc.DebugName = "SkinnedPalette";
            RHI::BufferPtr paletteBuffer = m_Device->CreateBuffer(paletteDesc);
            if (!paletteBuffer)
            {
                return false;
            }
            paletteBuffer->Update(uploadMatrices.data(), paletteDesc.Size, 0);
            use->Buffer = paletteBuffer;
        }
        if (!use->Buffer)
        {
            return false;
        }

        // GBufferが初めて要求した時だけpreviousを作る。影のpreparedは常にprevious無し。
        if (wantsPrevious)
        {
            if (use->bPreviousAttempted)
            {
                if (!use->PreviousBuffer || !sameMatrix(use->PreviousWorld,effectivePreviousWorld) ||
                    !sameBones(use->PreviousBones,effectivePreviousBones))
                {
                    return false;
                }
            }
            else
            {
                use->bPreviousAttempted = true;
                use->PreviousWorld = effectivePreviousWorld;
                use->PreviousBones = effectivePreviousBones;
                Container::VariableArray<float> previousMatrices;
                previousMatrices.resize((1 + effectivePreviousBones.size()) * 16);
                Math::MatrixUtils::CopyToShaderData(effectivePreviousWorld,previousMatrices.data());
                for (size_t index = 0; index < effectivePreviousBones.size(); ++index)
                {
                    Math::MatrixUtils::CopyToShaderData(effectivePreviousBones[index],previousMatrices.data() + (1 + index)*16);
                }
                RHI::BufferDesc desc;
                desc.Size = static_cast<uint64_t>(previousMatrices.size()*sizeof(float));
                desc.Usage = RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::ShaderRead;
                desc.CPUAccessible = true;
                desc.DebugName = "SkinnedPreviousPalette";
                use->PreviousBuffer = m_Device->CreateBuffer(desc);
                if (!use->PreviousBuffer)
                {
                    return false;
                }
                use->PreviousBuffer->Update(previousMatrices.data(),desc.Size,0);
            }
        }

        TrackFrameLease(*entry, frameLease);
        bool tracked = false;
        for (const auto& weak : use->FrameLeases)
        {
            tracked = tracked || weak.lock().get() == frameLease.get();
        }
        if (!tracked)
        {
            use->FrameLeases.push_back(frameLease);
        }

        outPrepared.MeshHandle = entry->Handle;
        outPrepared.VertexBuffer = entry->VertexBuffer;
        outPrepared.ExtraVertexBuffer = entry->ExtraVertexBuffer;
        outPrepared.IndexBuffer = entry->IndexBuffer;
        outPrepared.PaletteBuffer = use->Buffer;
        outPrepared.PreviousPaletteBuffer = wantsPrevious ? use->PreviousBuffer : RHI::BufferPtr{};
        outPrepared.ComponentId = use->ComponentId;
        outPrepared.PreparationEpoch = use->ComponentId != 0 ? use->Epoch : 0;
        outPrepared.bUsesPreviousPalette = wantsPrevious;
        outPrepared.IndexCount = entry->IndexCount;
        return true;
    }

    bool SkinnedMeshGpuStore::ResolvePartDraws(
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
        const DrawCommand& command,
        const SkinnedLodView& mainView,
        float shadowTexelWorldMeters,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        Container::VariableArray<uint8_t>* outPartLods,
        const SkinnedPartDrawOptions& options)
    {
        outPartDraws.clear();
        if (outPartLods)
        {
            outPartLods->clear();
        }
        if (!frameLease || !frameLease->IsValid() || !frameLease->AssetLease->HasLodTables())
        {
            return false;
        }

        const auto& assetLease = *frameLease->AssetLease;
        const uint32_t subMeshIndex = command.Draw.SubMeshIndex;
        if (subMeshIndex >= assetLease.GetSubMeshes().size())
        {
            return true;
        }

        // 部位の世界境界を求められない場合に備え、描画全体の境界までの距離を求める。
        const auto& skinned = command.Skinned;
        const auto& world = command.Draw.WorldMatrix;
        float wholeDistance = 0.0f;
        Math::AABB worldBounds;
        if (mainView.bValid && skinned.bHasLocalBounds &&
            ComputeSkinnedWorldBounds(skinned.LocalBounds, world, worldBounds))
        {
            wholeDistance = ComputeSkinnedBoundsDistance(worldBounds, mainView.CameraPosition);
        }
        const float maxScale = ComputeSkinnedMaxWorldScale(world);

        const auto& tables = assetLease.GetLodTables();
        const auto& parts = tables.Parts;
        const Container::Span<const Skeletal::SkinLodV1> lods(tables.Lods);
        const uint32_t lodCount = static_cast<uint32_t>(lods.size());
        const uint64_t componentId = frameLease->ComponentId != 0
            ? frameLease->ComponentId
            : command.Draw.SourceMeshComponentId;
        LodState* state = nullptr;
        if (componentId != 0)
        {
            state = &m_LodStates[componentId];
            const SkinnedMeshHandle handle = assetLease.GetHandle();
            if (state->MeshHandle != handle || state->PartLods.size() != parts.size())
            {
                state->PartLods.assign(parts.size(), 0);
                state->MeshHandle = handle;
            }
            state->LastEpoch = m_PreparationEpoch;
        }

        auto& partLods = outPartLods ? *outPartLods : m_PartLodScratch;
        partLods.assign(parts.size(), 0);
        if (options.bFrontToBack)
        {
            m_PartDistanceScratch.resize(parts.size());
        }

        // 可視の指定に関わらず、対象サブメッシュの全部位で LOD と状態を更新する。
        for (size_t partIndex = 0; partIndex < parts.size(); ++partIndex)
        {
            if (parts[partIndex].SubMeshIndex != subMeshIndex)
            {
                continue;
            }

            float distance = wholeDistance;
            Math::AABB partWorldBounds;
            if (mainView.bValid && ComputeSkinnedPartWorldBounds(command, parts.size(), partIndex, partWorldBounds))
            {
                distance = ComputeSkinnedBoundsDistance(partWorldBounds, mainView.CameraPosition);
            }
            if (options.bFrontToBack)
            {
                m_PartDistanceScratch[partIndex] = distance;
            }

            const uint32_t previousLod = state ? state->PartLods[partIndex] : 0;
            const uint32_t mainLod = UpdateSkinnedGBufferLod(previousLod, lods, maxScale, distance, mainView);
            if (state)
            {
                state->PartLods[partIndex] = static_cast<uint8_t>(mainLod);
            }

            const uint32_t gbufferLod = ApplySkinnedLodLimits(mainLod, lodCount, skinned.MinLod, skinned.ForcedLod);
            uint32_t drawLod = gbufferLod;
            if (shadowTexelWorldMeters > 0.0f)
            {
                const uint32_t shadowLod = SelectSkinnedShadowLod(gbufferLod, lods, maxScale, shadowTexelWorldMeters);
                drawLod = ApplySkinnedLodLimits(shadowLod, lodCount, skinned.MinLod, skinned.ForcedLod);
            }
            partLods[partIndex] = static_cast<uint8_t>(drawLod);
        }

        if (options.bFrontToBack)
        {
            BuildSkinnedPartDrawsFrontToBack(tables, subMeshIndex, partLods, options.PartVisible,
                m_PartDistanceScratch, m_PartOrderScratch, outPartDraws);
        }
        else
        {
            BuildSkinnedPartDraws(tables, subMeshIndex, partLods, outPartDraws, options.PartVisible);
        }
        return true;
    }

    bool SkinnedMeshGpuStore::MarkLastUse(
        const SkinnedMeshPreparedDraw& prepared,
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease)
    {
        if (!prepared.IsValid() || !frameLease || !frameLease->IsValid() || !m_bFrameOpen ||
            frameLease->AssetLease->GetHandle() != prepared.MeshHandle)
        {
            return false;
        }

        auto entryIt = m_Entries.find(prepared.MeshHandle);
        if (entryIt == m_Entries.end())
        {
            return false;
        }

        Entry& entry = entryIt->second;
        if (entry.VertexBuffer != prepared.VertexBuffer || entry.ExtraVertexBuffer != prepared.ExtraVertexBuffer ||
            entry.IndexBuffer != prepared.IndexBuffer || entry.IndexCount != prepared.IndexCount ||
            !entry.MatchesAsset(*frameLease->AssetLease))
        {
            return false;
        }
        for (const auto& palettePtr : entry.PaletteUses)
        {
            PaletteUse& paletteUse = *palettePtr;
            if (paletteUse.Buffer == prepared.PaletteBuffer)
            {
                bool registered = false;
                for (const auto& weak : paletteUse.FrameLeases)
                {
                    registered = registered || weak.lock().get() == frameLease.get();
                }
                if (paletteUse.ComponentId != frameLease->ComponentId || prepared.ComponentId != paletteUse.ComponentId ||
                    (paletteUse.ComponentId == 0 && paletteUse.PreviousBuffer != prepared.PreviousPaletteBuffer) ||
                    (paletteUse.ComponentId != 0 && (!registered || paletteUse.Epoch != m_PreparationEpoch ||
                        prepared.PreparationEpoch != paletteUse.Epoch)) ||
                    (prepared.bUsesPreviousPalette ? (!paletteUse.PreviousBuffer || paletteUse.PreviousBuffer != prepared.PreviousPaletteBuffer)
                        : bool(prepared.PreviousPaletteBuffer)))
                {
                    return false;
                }
                if (!registered)
                {
                    paletteUse.FrameLeases.push_back(frameLease);
                }
                TrackFrameLease(entry, frameLease);
                for (const PendingUse& pending : m_PendingUses)
                {
                    if (pending.Handle == prepared.MeshHandle &&
                        pending.PaletteBuffer == prepared.PaletteBuffer)
                    {
                        return true;
                    }
                }
                PendingUse pending;
                pending.Handle = prepared.MeshHandle;
                pending.PaletteBuffer = prepared.PaletteBuffer;
                pending.FrameLease = frameLease;
                m_PendingUses.push_back(std::move(pending));
                return true;
            }
        }
        return false;
    }

    bool SkinnedMeshGpuStore::CommitSubmittedFrame(uint64_t submissionSerial)
    {
        if (!m_bFrameOpen || submissionSerial == 0)
        {
            AbortFrame();
            return false;
        }

        for (const PendingUse& pending : m_PendingUses)
        {
            auto entryIt = m_Entries.find(pending.Handle);
            if (entryIt == m_Entries.end())
            {
                continue;
            }
            Entry& entry = entryIt->second;
            if (submissionSerial > entry.LastSubmittedSerial)
            {
                entry.LastSubmittedSerial = submissionSerial;
            }
            for (const auto& palettePtr : entry.PaletteUses)
            {
                PaletteUse& paletteUse = *palettePtr;
                if (paletteUse.Buffer == pending.PaletteBuffer)
                {
                    if (submissionSerial > paletteUse.LastSubmittedSerial)
                    {
                        paletteUse.LastSubmittedSerial = submissionSerial;
                    }
                    break;
                }
            }
        }
        m_PendingUses.clear();
        m_ActivePalettes.clear();
        m_bFrameOpen = false;
        return true;
    }

    void SkinnedMeshGpuStore::AbortFrame()
    {
        m_PendingUses.clear();
        m_ActivePalettes.clear();
        m_bFrameOpen = false;
        CollectReleased();
    }

    bool SkinnedMeshGpuStore::GetLifetimeSnapshot(
        SkinnedMeshHandle handle,
        SkinnedMeshGpuLifetimeSnapshot& outSnapshot) const
    {
        auto entryIt = m_Entries.find(handle);
        if (entryIt == m_Entries.end())
        {
            return false;
        }

        const Entry& entry = entryIt->second;
        outSnapshot = SkinnedMeshGpuLifetimeSnapshot{};
        outSnapshot.MeshHandle = entry.Handle;
        outSnapshot.LastSubmittedSerial = entry.LastSubmittedSerial;
        outSnapshot.CompletedSubmissionSerial = m_CompletedSubmissionSerial;
        const auto assetLease = entry.AssetLease.lock();
        outSnapshot.bAssetLeaseActive = assetLease && assetLease->IsAssetLeaseActive();
        for (const auto& frameLease : entry.FrameLeases)
        {
            if (!frameLease.expired())
            {
                ++outSnapshot.FrameLeaseCount;
            }
        }
        return true;
    }

    bool SkinnedMeshGpuStore::IsResident(SkinnedMeshHandle handle) const
    {
        return m_Entries.find(handle) != m_Entries.end();
    }

    bool SkinnedMeshGpuStore::TryGetChunks(SkinnedMeshHandle handle,
                                           Container::VariableArray<MeshIndexChunk>& out) const
    {
        out.clear();
        const auto entryIt = m_Entries.find(handle);
        if (entryIt == m_Entries.end() || !entryIt->second.bChunksValid)
        {
            return false;
        }
        out = entryIt->second.Chunks;
        return true;
    }

    bool SkinnedMeshGpuStore::TryGetSurfaceSource(SkinnedMeshHandle handle, SkinnedSurfaceGpuSource& out) const
    {
        out = {};
        const auto entryIt = m_Entries.find(handle);
        if (entryIt == m_Entries.end())
        {
            return false;
        }
        const Entry& entry = entryIt->second;
        out.VertexBuffer = entry.VertexBuffer;
        out.SurfaceSampleBuffer = entry.SurfaceSampleBuffer;
        out.VertexCount = entry.VertexCount;
        out.SurfaceSampleCount = entry.SurfaceSampleCount;
        return true;
    }

    void SkinnedMeshGpuStore::SetChunkBuilderForTesting(MeshIndexChunkBuilder builder)
    {
        m_ChunkBuilder = builder;
    }

    void SkinnedMeshGpuStore::CollectReleasedResources()
    {
        CollectReleased();
    }

    void SkinnedMeshGpuStore::ForceClearAfterWaitIdle()
    {
        m_PendingUses.clear();
        m_ActivePalettes.clear();
        m_Entries.clear();
        m_LodStates.clear();
        m_PartLodScratch.clear();
        m_PartDistanceScratch.clear();
        m_PartOrderScratch.clear();
        m_CompletedSubmissionSerial = 0;
        m_bFrameOpen = false;
    }

    SkinnedMeshGpuStore::Entry* SkinnedMeshGpuStore::FindOrUpload(
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease)
    {
        const Container::TSharedPtr<const SkinnedMeshAssetLease>& assetLease = frameLease->AssetLease;
        const SkinnedMeshHandle handle = assetLease->GetHandle();
        auto entryIt = m_Entries.find(handle);
        if (entryIt != m_Entries.end())
        {
            return entryIt->second.MatchesAsset(*assetLease) ? &entryIt->second : nullptr;
        }

        const auto& vertices = assetLease->GetVertices();
        const auto& indices = assetLease->GetIndices();
        RHI::BufferDesc vertexDesc;
        vertexDesc.Size = static_cast<uint64_t>(vertices.size() * sizeof(SkinnedMeshVertex));
        vertexDesc.Usage = RHI::ResourceUsage::VertexBuffer |
                           RHI::ResourceUsage::StorageBuffer |
                           RHI::ResourceUsage::ShaderRead |
                           RHI::ResourceUsage::BufferDeviceAddress;
        vertexDesc.CPUAccessible = false;
        vertexDesc.DebugName = "SkinnedMeshVB";
        RHI::BufferPtr vertexBuffer = m_Device->CreateBuffer(vertexDesc);
        if (!vertexBuffer)
        {
            return nullptr;
        }
        vertexBuffer->Update(vertices.data(), vertexDesc.Size, 0);

        RHI::BufferDesc indexDesc;
        indexDesc.Size = static_cast<uint64_t>(indices.size() * sizeof(uint32_t));
        // 頂点と同じく、描画に加えて計算シェーダー（storage）とアドレス参照（BDA）から読めるようにする。
        // BDA が使えないデバイスでは RHI 側が用途を無視する。
        indexDesc.Usage = RHI::ResourceUsage::IndexBuffer |
                          RHI::ResourceUsage::StorageBuffer |
                          RHI::ResourceUsage::ShaderRead |
                          RHI::ResourceUsage::BufferDeviceAddress;
        indexDesc.CPUAccessible = false;
        indexDesc.DebugName = "SkinnedMeshIB";
        RHI::BufferPtr indexBuffer = m_Device->CreateBuffer(indexDesc);
        if (!indexBuffer)
        {
            return nullptr;
        }
        indexBuffer->Update(indices.data(), indexDesc.Size, 0);

        RHI::BufferPtr extraVertexBuffer;
        uint64_t extraVertexBytes = 0;
        if (assetLease->HasVertexExtras())
        {
            const auto& extras = assetLease->GetVertexExtras();
            RHI::BufferDesc extraDesc = vertexDesc;
            extraDesc.Size = static_cast<uint64_t>(extras.size()) * sizeof(MeshVertexExtra);
            extraDesc.DebugName = "SkinnedMeshExtraVB";
            // 資産の拡張に合わせて描画パイプラインを選ぶため、拡張だけを省いて登録できない。
            try
            {
                extraVertexBuffer = m_Device->CreateBuffer(extraDesc);
                if (!extraVertexBuffer)
                {
                    return nullptr;
                }
                extraVertexBuffer->Update(extras.data(), extraDesc.Size, 0);
                extraVertexBytes = extraDesc.Size;
            }
            catch (...)
            {
                NORVES_LOG_ERROR("SkinnedMeshGpuStore", "拡張頂点バッファの作成または転送に失敗しました。");
                return nullptr;
            }
        }

        const auto& surfaceSamples = assetLease->GetSurfaceSamples();
        RHI::BufferPtr surfaceSampleBuffer;
        uint64_t surfaceSampleBytes = 0;
        if (!surfaceSamples.empty())
        {
            RHI::BufferDesc surfaceDesc;
            surfaceDesc.Size = static_cast<uint64_t>(surfaceSamples.size()) * sizeof(Skeletal::SurfaceSampleRecord);
            surfaceDesc.Usage = RHI::ResourceUsage::StorageBuffer |
                                RHI::ResourceUsage::ShaderRead |
                                RHI::ResourceUsage::BufferDeviceAddress;
            surfaceDesc.CPUAccessible = false;
            surfaceDesc.DebugName = "SkinnedSurfaceSamples";
            try
            {
                surfaceSampleBuffer = m_Device->CreateBuffer(surfaceDesc);
                if (surfaceSampleBuffer)
                {
                    surfaceSampleBuffer->Update(surfaceSamples.data(), surfaceDesc.Size, 0);
                    surfaceSampleBytes = surfaceDesc.Size;
                }
            }
            catch (...)
            {
                surfaceSampleBuffer.reset();
            }
            if (!surfaceSampleBuffer && !m_bLoggedSurfaceFailure)
            {
                m_bLoggedSurfaceFailure = true;
                NORVES_LOG_WARNING("SkinnedMeshGpuStore",
                                   "表面の標本のバッファを作成または転送できません。表なしでメッシュの描画を続けます");
            }
        }
        if (!m_bLoggedMeshMemory)
        {
            m_bLoggedMeshMemory = true;
            NORVES_LOG_INFO("SkinnedMeshGpuStore", "SKINNED_MESH_MEMORY vb=%s ib=%s surface_bytes=%llu extra_vb_bytes=%llu",
                            vertexDesc.CPUAccessible ? "HostVisible" : "DeviceLocal",
                            indexDesc.CPUAccessible ? "HostVisible" : "DeviceLocal",
                            static_cast<unsigned long long>(surfaceSampleBytes),
                            static_cast<unsigned long long>(extraVertexBytes));
        }

        Entry entry;
        entry.Handle = handle;
        entry.VertexBuffer = vertexBuffer;
        entry.ExtraVertexBuffer = std::move(extraVertexBuffer);
        entry.IndexBuffer = indexBuffer;
        entry.SurfaceSampleBuffer = surfaceSampleBuffer;
        entry.IndexCount = static_cast<uint32_t>(indices.size());
        entry.SurfaceSampleCount = surfaceSampleBuffer ? static_cast<uint32_t>(surfaceSamples.size()) : 0;
        entry.VertexCount = static_cast<uint32_t>(vertices.size());
        // 区切りの位置を与えないので失敗しないが、戻り値は必ず確かめる。
        // 失敗しても GBuffer・影の経路は頂点とインデックスだけで描けるので、メッシュは登録して塊だけを持たない
        // （登録しないと毎フレームやり直してエラーを出し、既定の GBuffer の経路からもメッシュが消える）。
        // 塊を使うビジビリティバッファの側は、TryGetChunks が false のメッシュの塊を分け直して描く（分け直しも失敗したときだけ飛ばす）。
        entry.bChunksValid = m_ChunkBuilder ? m_ChunkBuilder(entry.IndexCount, entry.Chunks)
                                            : BuildMeshIndexChunks(entry.IndexCount, nullptr, 0, entry.Chunks);
        if (!entry.bChunksValid)
        {
            entry.Chunks.clear();
            if (!m_bLoggedChunkFailure)
            {
                m_bLoggedChunkFailure = true;
                NORVES_LOG_WARNING("SkinnedMeshGpuStore",
                                   "インデックスを塊に分けられないメッシュがあります。GBuffer と影では描き続け、ビジビリティバッファは塊を分け直して描きます（分け直しも失敗したときだけ飛ばします）");
            }
        }
        entry.AssetLease = assetLease;
        m_Entries[handle] = std::move(entry);
        return &m_Entries.find(handle)->second;
    }

    void SkinnedMeshGpuStore::TrackFrameLease(
        Entry& entry,
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease)
    {
        for (const auto& trackedWeak : entry.FrameLeases)
        {
            if (trackedWeak.lock() == frameLease)
            {
                return;
            }
        }
        entry.FrameLeases.push_back(frameLease);
    }

    void SkinnedMeshGpuStore::CollectReleased()
    {
        for (auto entryIt = m_Entries.begin(); entryIt != m_Entries.end();)
        {
            Entry& entry = entryIt->second;
            for (auto leaseIt = entry.FrameLeases.begin(); leaseIt != entry.FrameLeases.end();)
            {
                if (leaseIt->expired())
                {
                    leaseIt = entry.FrameLeases.erase(leaseIt);
                }
                else
                {
                    ++leaseIt;
                }
            }

            for (auto paletteIt = entry.PaletteUses.begin(); paletteIt != entry.PaletteUses.end();)
            {
                auto& use = **paletteIt;
                bool hasLease = false;
                for (const auto& weak : use.FrameLeases)
                {
                    hasLease = hasLease || !weak.expired();
                }
                if (!hasLease && !(m_bFrameOpen && use.ComponentId != 0 && use.Epoch == m_PreparationEpoch) &&
                    IsSubmissionComplete(use.LastSubmittedSerial))
                {
                    paletteIt = entry.PaletteUses.erase(paletteIt);
                }
                else
                {
                    ++paletteIt;
                }
            }

            const auto assetLease = entry.AssetLease.lock();
            const bool bAssetLeaseActive = assetLease && assetLease->IsAssetLeaseActive();
            if (!bAssetLeaseActive && entry.FrameLeases.empty() && entry.PaletteUses.empty() &&
                IsSubmissionComplete(entry.LastSubmittedSerial))
            {
                entryIt = m_Entries.erase(entryIt);
            }
            else
            {
                ++entryIt;
            }
        }

        // 描かれなくなったコンポーネントの状態は、パレットと同じく CollectReleased で回収する。
        // PaletteUse は毎フレーム消えうるため、LOD の状態を最後に使ったフレームを基準にする。
        for (auto lodIt = m_LodStates.begin(); lodIt != m_LodStates.end();)
        {
            if (m_PreparationEpoch - lodIt->second.LastEpoch > 1)
            {
                lodIt = m_LodStates.erase(lodIt);
            }
            else
            {
                ++lodIt;
            }
        }
    }

    bool SkinnedMeshGpuStore::IsSubmissionComplete(uint64_t submissionSerial) const
    {
        return submissionSerial == 0 || submissionSerial <= m_CompletedSubmissionSerial;
    }
} // namespace NorvesLib::Core::Rendering
