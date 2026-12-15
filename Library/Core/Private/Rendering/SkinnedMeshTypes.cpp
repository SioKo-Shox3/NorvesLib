#include "Rendering/SkinnedMeshTypes.h"
#include "Resource/SkeletalSubmeshLayout.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool ValidateLodIndicesAndParts(const Skeletal::SkinLodTablesV1& tables,
                                        Container::Span<const uint32_t> indices, size_t lod0IndexCount,
                                        size_t submeshCount, size_t vertexCount)
        {
            if (tables.Lods.size() > Skeletal::MaximumSkinLodCount ||
                tables.Parts.empty() || tables.Parts.size() > Skeletal::MaximumSkinPartCount)
            {
                return false;
            }

            for (const auto& part : tables.Parts)
            {
                if (part.SubMeshIndex >= submeshCount)
                {
                    return false;
                }
                for (size_t lod = 0; lod < tables.Lods.size(); ++lod)
                {
                    const auto& range = part.LodRanges[lod];
                    if (range.FirstIndex % 3 != 0 || range.IndexCount % 3 != 0 ||
                        uint64_t{range.FirstIndex} + range.IndexCount > indices.size())
                    {
                        return false;
                    }
                }
            }

            for (size_t i = lod0IndexCount; i < indices.size(); ++i)
            {
                if (indices[i] >= vertexCount)
                {
                    return false;
                }
            }
            return true;
        }
    }

    SkinnedMeshAssetLease::SkinnedMeshAssetLease(SkinnedMeshHandle handle,
        Container::VariableArray<SkinnedMeshVertex>&& vertices, Container::VariableArray<uint32_t>&& indices)
        : SkinnedMeshAssetLease(handle, std::move(vertices), std::move(indices), {}, {})
    {
    }

    SkinnedMeshAssetLease::SkinnedMeshAssetLease(SkinnedMeshHandle handle,
        Container::VariableArray<SkinnedMeshVertex>&& vertices, Container::VariableArray<uint32_t>&& indices,
        Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes, Container::VariableArray<Container::String>&& slotNames)
        : SkinnedMeshAssetLease(handle, std::move(vertices), std::move(indices), std::move(submeshes),
                                std::move(slotNames), {})
    {
    }

    SkinnedMeshAssetLease::SkinnedMeshAssetLease(SkinnedMeshHandle handle,
        Container::VariableArray<SkinnedMeshVertex>&& vertices, Container::VariableArray<uint32_t>&& indices,
        Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes, Container::VariableArray<Container::String>&& slotNames,
        Container::VariableArray<Skeletal::SurfaceSampleRecord>&& surfaceSamples)
        : SkinnedMeshAssetLease(handle, std::move(vertices), std::move(indices), std::move(submeshes),
                                std::move(slotNames), std::move(surfaceSamples), {})
    {
    }

    SkinnedMeshAssetLease::SkinnedMeshAssetLease(SkinnedMeshHandle handle,
        Container::VariableArray<SkinnedMeshVertex>&& vertices, Container::VariableArray<uint32_t>&& indices,
        Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes, Container::VariableArray<Container::String>&& slotNames,
        Container::VariableArray<Skeletal::SurfaceSampleRecord>&& surfaceSamples, Skeletal::SkinLodTablesV1&& lodTables,
        Container::VariableArray<MeshVertexExtra>&& vertexExtras)
        : m_Handle(handle), m_Vertices(std::move(vertices)), m_Indices(std::move(indices)),
          m_SubMeshes(std::move(submeshes)), m_MaterialSlotNames(std::move(slotNames)),
          m_SurfaceSamples(std::move(surfaceSamples)), m_LodTables(std::move(lodTables))
    {
        if (!vertexExtras.empty() && vertexExtras.size() != m_Vertices.size())
        {
            NORVES_LOG_WARNING("SkinnedMeshAssetLease",
                               "拡張データの個数が頂点数と一致しないため、拡張なしで描画します。vertices=%zu extras=%zu",
                               m_Vertices.size(), vertexExtras.size());
        }
        else
        {
            m_VertexExtras = std::move(vertexExtras);
        }

        size_t lod0IndexCount = m_Indices.size();
        if (!m_LodTables.IsEmpty())
        {
            const uint64_t declaredLod0Count = m_LodTables.Lods.empty()
                ? 0 : uint64_t{m_LodTables.Lods[0].TriangleCount} * 3;
            const bool hasLod0Count = declaredLod0Count != 0 && declaredLod0Count <= m_Indices.size();
            if (hasLod0Count)
            {
                lod0IndexCount = static_cast<size_t>(declaredLod0Count);
            }
            else
            {
                // 表から LOD0 の末尾を得られなければ、サブメッシュが示す末尾を使う。
                lod0IndexCount = 0;
                if (!m_SubMeshes.empty())
                {
                    const auto& lastSubmesh = m_SubMeshes.back();
                    const uint64_t submeshEnd = uint64_t{lastSubmesh.IndexStart} + lastSubmesh.IndexCount;
                    if (submeshEnd <= m_Indices.size())
                    {
                        lod0IndexCount = static_cast<size_t>(submeshEnd);
                    }
                }
            }

            if (!hasLod0Count || !ValidateLodIndicesAndParts(m_LodTables, {m_Indices.data(), m_Indices.size()},
                                                            lod0IndexCount, m_SubMeshes.size(), m_Vertices.size()))
            {
                m_Indices.resize(lod0IndexCount);
                m_LodTables = {};
                NORVES_LOG_WARNING("SkinnedMeshAssetLease", "LOD 表または索引が不正なため、LOD0 の範囲だけを検査します。");
            }
        }

        if (!m_Handle.IsValid() || !Skeletal::ValidateSkeletalSubmeshData({m_SubMeshes.data(), m_SubMeshes.size()},
                {m_Indices.data(), lod0IndexCount}, m_Vertices.size(), m_MaterialSlotNames.size()).Succeeded())
        {
            return;
        }
        for (const auto& name : m_MaterialSlotNames)
        {
            if (!Asset::MeasureSkeletalNameEncoding<Container::String::value_type>(2,{name.data(),name.size()}).Succeeded())
            {
                return;
            }
        }
        m_bValidRenderData = true;
    }
} // namespace NorvesLib::Core::Rendering
