#include "Rendering/ProceduralMeshGpuStore.h"

#include "Rendering/MeshTypes.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "RHI/IBuffer.h"
#include "RHI/IDevice.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 描画に加えて、計算シェーダー（storage）とアドレス参照（BDA）から頂点・インデックスを読めるようにする。
        // BDA が使えないデバイスでは RHI 側が用途を無視する。
        const RHI::ResourceUsage kVertexBufferUsage = RHI::ResourceUsage::VertexBuffer |
                                                       RHI::ResourceUsage::StorageBuffer |
                                                       RHI::ResourceUsage::ShaderRead |
                                                       RHI::ResourceUsage::BufferDeviceAddress;
        const RHI::ResourceUsage kIndexBufferUsage = RHI::ResourceUsage::IndexBuffer |
                                                      RHI::ResourceUsage::StorageBuffer |
                                                      RHI::ResourceUsage::ShaderRead |
                                                      RHI::ResourceUsage::BufferDeviceAddress;

        // 頂点の位置からローカル空間のAABBを求める。GBufferPass はこの置き場のメッシュを Mesh3DVertex の並びで
        // 描くので、その大きさで割り切れるときだけ位置を読む。非有限の位置があれば求めない。
        bool ComputeMesh3DVertexBounds(const void *vertices, size_t vertexSize, BoundingBox &outBounds)
        {
            if (vertices == nullptr || vertexSize < sizeof(Mesh3DVertex) || vertexSize % sizeof(Mesh3DVertex) != 0)
            {
                return false;
            }
            const auto *meshVertices = static_cast<const Mesh3DVertex *>(vertices);
            const size_t vertexCount = vertexSize / sizeof(Mesh3DVertex);
            BoundingBox bounds;
            bounds.MinX = bounds.MaxX = meshVertices[0].Position[0];
            bounds.MinY = bounds.MaxY = meshVertices[0].Position[1];
            bounds.MinZ = bounds.MaxZ = meshVertices[0].Position[2];
            for (size_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex)
            {
                const float *position = meshVertices[vertexIndex].Position;
                if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]))
                {
                    return false;
                }
                bounds.Expand(position[0], position[1], position[2]);
            }
            outBounds = bounds;
            return true;
        }

        // インデックスを 384 個（128 三角形）ごとに区切ったブロックのローカル空間の AABB を求める。
        // 頂点の基点が 0 の描画が、塊のインデックスの値から頂点を引くのと同じ引き方で求める。
        // 範囲外のインデックス・非有限の位置があれば求めない（空にする）
        bool ComputeMesh3DBlockBounds(const void *vertices,
                                      size_t vertexSize,
                                      const uint32_t *indices,
                                      uint32_t indexCount,
                                      Container::VariableArray<BoundingBox> &outBlocks)
        {
            outBlocks.clear();
            if (vertices == nullptr || indices == nullptr || indexCount == 0 || vertexSize < sizeof(Mesh3DVertex) ||
                vertexSize % sizeof(Mesh3DVertex) != 0)
            {
                return false;
            }
            constexpr uint32_t blockIndices = 128u * 3u;
            const auto *meshVertices = static_cast<const Mesh3DVertex *>(vertices);
            const size_t vertexCount = vertexSize / sizeof(Mesh3DVertex);
            const uint32_t blockCount = (indexCount + blockIndices - 1u) / blockIndices;
            outBlocks.reserve(blockCount);
            for (uint32_t block = 0; block < blockCount; ++block)
            {
                const uint32_t begin = block * blockIndices;
                const uint32_t end = std::min(begin + blockIndices, indexCount);
                BoundingBox bounds = BoundingBox::CreateInvalid();
                for (uint32_t position = begin; position < end; ++position)
                {
                    const uint32_t vertexIndex = indices[position];
                    if (vertexIndex >= vertexCount)
                    {
                        outBlocks.clear();
                        return false;
                    }
                    const float *point = meshVertices[vertexIndex].Position;
                    if (!std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2]))
                    {
                        outBlocks.clear();
                        return false;
                    }
                    bounds.Expand(point[0], point[1], point[2]);
                }
                outBlocks.push_back(bounds);
            }
            return true;
        }
    }

    ProceduralMeshGpuStore::ProceduralMeshGpuStore(Container::TSharedPtr<RHI::IDevice> device)
        : m_Device(std::move(device))
    {
    }

    ProceduralMeshGpuStore::~ProceduralMeshGpuStore() = default;

    bool ProceduralMeshGpuStore::RegisterMesh(MeshDataHandle handle,
                                              const void *vertices,
                                              size_t vertexSize,
                                              const uint32_t *indices,
                                              uint32_t indexCount)
    {
        return RegisterMesh(handle, vertices, vertexSize, indices, indexCount, nullptr, 0);
    }

    bool ProceduralMeshGpuStore::RegisterMesh(MeshDataHandle handle,
                                              const void *vertices,
                                              size_t vertexSize,
                                              const uint32_t *indices,
                                              uint32_t indexCount,
                                              const SubMesh* subMeshes,
                                              uint32_t subMeshCount,
                                              const MeshVertexExtra* extras,
                                              uint32_t extraCount)
    {
        if (!m_Device ||
            !handle.IsValid() ||
            !vertices ||
            !indices ||
            indexCount == 0 ||
            (subMeshCount > 0 && subMeshes == nullptr))
        {
            return false;
        }

        if (extraCount > 0 && (!extras || vertexSize % sizeof(Mesh3DVertex) != 0 ||
                               extraCount != vertexSize / sizeof(Mesh3DVertex)))
        {
            NORVES_LOG_WARNING("MeshResources", "第 1 ストリームと拡張の頂点データが対応していません。vertexSize=%zu extraCount=%u",
                               vertexSize, extraCount);
            return false;
        }

        // 拡張がある場合は、すべてのバッファが揃ってから既存の登録を置き換える。
        if (extraCount == 0)
        {
            Thread::ScopedLock lock(m_Mutex);
            m_Meshes.erase(handle.Id);
        }

        RHI::BufferDesc vbDesc(
            static_cast<uint64_t>(vertexSize),
            kVertexBufferUsage,
            true,
            "MeshVB");
        auto vertexBuffer = m_Device->CreateBuffer(vbDesc);
        if (!vertexBuffer)
        {
            NORVES_LOG_ERROR("MeshResources", "Failed to create vertex buffer for mesh");
            return false;
        }
        vertexBuffer->Update(vertices, vertexSize);

        const size_t ibSize = static_cast<size_t>(indexCount) * sizeof(uint32_t);
        RHI::BufferDesc ibDesc(
            static_cast<uint64_t>(ibSize),
            kIndexBufferUsage,
            true,
            "MeshIB");
        auto indexBuffer = m_Device->CreateBuffer(ibDesc);
        if (!indexBuffer)
        {
            NORVES_LOG_ERROR("MeshResources", "Failed to create index buffer for mesh");
            return false;
        }
        indexBuffer->Update(indices, ibSize);

        ProceduralMeshGPUData gpuData;
        if (extraCount > 0)
        {
            const size_t extraSize = extraCount * sizeof(MeshVertexExtra);
            RHI::BufferDesc extraDesc(static_cast<uint64_t>(extraSize), kVertexBufferUsage, true, "MeshExtraVB");
            gpuData.ExtraVertexBuffer = m_Device->CreateBuffer(extraDesc);
            if (!gpuData.ExtraVertexBuffer)
            {
                NORVES_LOG_ERROR("MeshResources", "メッシュの拡張頂点バッファを作成できませんでした。");
                return false;
            }
            gpuData.ExtraVertexBuffer->Update(extras, extraSize);
        }
        gpuData.VertexBuffer = vertexBuffer;
        gpuData.IndexBuffer = indexBuffer;
        gpuData.IndexCount = indexCount;
        gpuData.bHasLocalBounds = ComputeMesh3DVertexBounds(vertices, vertexSize, gpuData.LocalBounds);
        ComputeMesh3DBlockBounds(vertices, vertexSize, indices, indexCount, gpuData.BlockBounds);
        gpuData.SubMeshCount = std::min(subMeshCount, MAX_MATERIAL_SLOTS);
        for (uint32_t i = 0; i < gpuData.SubMeshCount; ++i)
        {
            gpuData.SubMeshes[i].IndexStart = subMeshes[i].IndexStart;
            gpuData.SubMeshes[i].IndexCount = subMeshes[i].IndexCount;
            gpuData.SubMeshes[i].VertexStart = subMeshes[i].VertexStart;
            gpuData.SubMeshes[i].MaterialIndex = subMeshes[i].MaterialIndex;
        }

        NORVES_LOG_INFO("MeshResources", "メッシュを登録します。handle=%llu", static_cast<unsigned long long>(handle.Id));

        // 表に行を挿入した後は、ログ出力やメモリ確保など例外を出しうる処理を置かない。
        // 拡張頂点があるときは呼び出し元が true を受け取った後だけ行を外すため、挿入後に例外が抜けると行が残る。
        {
            Thread::ScopedLock lock(m_Mutex);
            m_Meshes.insert_or_assign(handle.Id, std::move(gpuData));
        }
        return true;
    }

    const ProceduralMeshGPUData *ProceduralMeshGpuStore::GetMeshGPUData(MeshDataHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Meshes.find(handle.Id);
        if (it != m_Meshes.end())
        {
            return &it->second;
        }
        return nullptr;
    }

    bool ProceduralMeshGpuStore::TryGetSubMeshRanges(
        MeshDataHandle handle,
        Container::FixedArray<SubMeshRange, MAX_MATERIAL_SLOTS>& out,
        uint32_t& outCount) const
    {
        outCount = 0;
        if (!handle.IsValid())
        {
            return false;
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Meshes.find(handle.Id);
        if (it == m_Meshes.end())
        {
            return false;
        }

        const ProceduralMeshGPUData& gpuData = it->second;
        outCount = gpuData.SubMeshCount;
        for (uint32_t i = 0; i < outCount; ++i)
        {
            out[i] = gpuData.SubMeshes[i];
        }

        return true;
    }

    bool ProceduralMeshGpuStore::TryGetLocalBounds(MeshDataHandle handle, BoundingBox &outBounds) const
    {
        if (!handle.IsValid())
        {
            return false;
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Meshes.find(handle.Id);
        if (it == m_Meshes.end() || !it->second.bHasLocalBounds)
        {
            return false;
        }
        outBounds = it->second.LocalBounds;
        return true;
    }

    void ProceduralMeshGpuStore::UnregisterMesh(MeshDataHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        Thread::ScopedLock lock(m_Mutex);
        m_Meshes.erase(handle.Id);
    }

    size_t ProceduralMeshGpuStore::GetMeshCount() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_Meshes.size();
    }

    void ProceduralMeshGpuStore::GetBufferUsage(uint32_t &outBufferCount, size_t &outBufferBytes) const
    {
        outBufferCount = 0;
        outBufferBytes = 0;
        Thread::ScopedLock lock(m_Mutex);
        for (const auto &entry : m_Meshes)
        {
            const ProceduralMeshGPUData &data = entry.second;
            if (data.VertexBuffer)
            {
                ++outBufferCount;
                outBufferBytes += static_cast<size_t>(data.VertexBuffer->GetSize());
            }
            if (data.ExtraVertexBuffer)
            {
                ++outBufferCount;
                outBufferBytes += static_cast<size_t>(data.ExtraVertexBuffer->GetSize());
            }
            if (data.IndexBuffer)
            {
                ++outBufferCount;
                outBufferBytes += static_cast<size_t>(data.IndexBuffer->GetSize());
            }
        }
    }

    void ProceduralMeshGpuStore::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Meshes.clear();
    }

} // namespace NorvesLib::Core::Rendering
