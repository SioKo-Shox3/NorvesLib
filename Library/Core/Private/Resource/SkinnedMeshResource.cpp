#include "Resource/SkinnedMeshResource.h"
#include "Asset/CookedSkinMeshV1.h"
#include "Asset/RigSplitWire.h"
#include "Resource/SkeletalSubmeshLayout.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "Logging/LogMacros.h"
#include "Thread/Atomic.h"

#include <utility>

namespace NorvesLib::Core
{
    namespace
    {
        // 全インスタンスで採番を共有し、0 は未設定値として予約する。
        Thread::Atomic<uint64_t> g_NextPoseRevision{1};
    }

    IMPLEMENT_CLASS(SkinnedMeshResource, Resource)

    uint64_t SkinnedMeshResource::AcquirePoseRevision() noexcept
    {
        return g_NextPoseRevision.FetchAdd(1);
    }

    SkinnedMeshResource::SkinnedMeshResource() = default;

    SkinnedMeshResource::SkinnedMeshResource(const FieldInitializer* initializer)
        : Resource(initializer)
    {
    }

    SkinnedMeshResource::SkinnedMeshResource(const IUnknown* sourceObject)
        : Resource(sourceObject)
    {
    }

    SkinnedMeshResource::~SkinnedMeshResource()
    {
        Finalize();
    }

    void SkinnedMeshResource::Initialize()
    {
        Resource::Initialize();
    }

    void SkinnedMeshResource::Finalize()
    {
        Unload();
        Resource::Finalize();
    }

    bool SkinnedMeshResource::Load()
    {
        if (m_bSplitV1)
        {
            // split の頂点・索引・submesh と MATS 順の slot 名から描画 lease を作る。
            // lease を作れなければ読み込みを失敗にする。
            RefreshRenderAssetLease();
            if (!m_SplitMesh || !m_RenderAssetLease)
            {
                SetResourceState(ResourceState::Failed);
                return false;
            }
            SetResourceState(ResourceState::Loaded);
            return true;
        }
        RefreshRenderAssetLease();
        if (!m_RenderAssetLease)
        {
            SetResourceState(ResourceState::Failed);
            return false;
        }
        SetResourceState(ResourceState::Loaded);
        return true;
    }

    void SkinnedMeshResource::Unload()
    {
        m_PoseRevision = AcquirePoseRevision();
        ++m_SplitMeshGeneration;
        m_PoseBounds = {};
        m_SplitMesh.reset();
        ReleaseRenderAssetLease();
        m_Vertices.clear();
        m_VertexExtras.clear();
        m_VertexExtraFlags = 0;
        m_SurfaceSamples.clear();
        m_Indices.clear();
        m_SubMeshes.clear();
        m_MaterialSlots.clear();
        m_SlotMaterialSources.clear();
        SetResourceState(ResourceState::Unloaded);
    }

    size_t SkinnedMeshResource::GetMemorySize() const
    {
        size_t size = sizeof(SkinnedMeshResource) + m_Vertices.size() * sizeof(Skeletal::SkeletalVertex) +
            m_VertexExtras.size() * sizeof(Rendering::MeshVertexExtra) +
            m_SurfaceSamples.size() * sizeof(Skeletal::SurfaceSampleRecord) +
            m_Indices.size() * sizeof(uint32_t) + m_SubMeshes.size() * sizeof(Skeletal::SkeletalSubMesh) +
            m_MaterialSlots.size() * sizeof(Skeletal::SkeletalMaterialSlot) +
            m_SlotMaterialSources.size() * sizeof(Skeletal::SkeletalSlotMaterialSource);
        size += m_PoseBounds.AllocatedBytes();
        for (const auto& slot : m_MaterialSlots)
        {
            size += slot.Name.size() * sizeof(Container::String::value_type);
        }
        for (const auto& source : m_SlotMaterialSources)
        {
            size += source.SlotName.size() * sizeof(Container::String::value_type);
            for (const auto& path : source.Textures)
            {
                size += path.size() * sizeof(Container::AnsiString::value_type);
            }
        }
        if (m_SplitMesh)
        {
            size += sizeof(Skeletal::SkinMeshV1Data) + m_SplitMesh->Vertices.size() * sizeof(Skeletal::SkeletalVertex) +
                    m_SplitMesh->VertexExtras.size() * sizeof(Rendering::MeshVertexExtra) +
                    (m_SplitMesh->Indices.size() + m_SplitMesh->LodIndices.size()) * sizeof(uint32_t);
            size += m_SplitMesh->LodTables.Lods.size() * sizeof(Skeletal::SkinLodV1) +
                    m_SplitMesh->LodTables.Parts.size() * sizeof(Skeletal::SkinPartV1);
            for (const auto& part : m_SplitMesh->LodTables.Parts)
            {
                size += part.JointBounds.size() * sizeof(Skeletal::SkinPartJointBoundsV1);
            }
            size += m_SplitMesh->InverseBindMatrices.size() * sizeof(Container::FixedArray<float, 16>);
            size += m_SplitMesh->Topology.CanonicalBytes.size() + m_SplitMesh->SkeletonPath.size();
            size += m_SplitMesh->SubMeshes.size() * sizeof(Skeletal::SkeletalSubMesh);
            size += m_SplitMesh->SurfaceSamples.size() * sizeof(Skeletal::SurfaceSampleRecord);
            for (const auto& slot : m_SplitMesh->Slots)
            {
                size += sizeof(slot) + slot.Name.size();
            }
            for (const auto& material : m_SplitMesh->Materials)
            {
                size += sizeof(material);
                for (const auto& path : material.Textures)
                {
                    size += path.size();
                }
            }
        }
        if (m_RenderAssetLease)
        {
            size += m_RenderAssetLease->GetVertexExtras().size() * sizeof(Rendering::MeshVertexExtra);
            size += m_RenderAssetLease->GetSurfaceSamples().size() * sizeof(Skeletal::SurfaceSampleRecord);
        }
        return size;
    }

    bool SkinnedMeshResource::SetSplitMesh(const Skeletal::SkinMeshV1& mesh)
    {
        if (IsLoaded() || !mesh.m_Data)
        {
            return false;
        }
        Container::VariableArray<Skeletal::SkeletalMaterialSlot> slots;
        Container::VariableArray<Skeletal::SkeletalSlotMaterialSource> sources;
        slots.reserve(mesh.m_Data->Slots.size());
        sources.reserve(mesh.m_Data->Slots.size());
        for (const auto& slot : mesh.m_Data->Slots)
        {
            if (slot.MaterialIndex >= mesh.m_Data->Materials.size())
            {
                return false;
            }
            Skeletal::SkeletalMaterialSlot native;
            if (!Skeletal::SplitWire::NativeName(slot.Name, native.Name))
            {
                return false;
            }
            const auto& material = mesh.m_Data->Materials[slot.MaterialIndex];
            Skeletal::SkeletalSlotMaterialSource source;
            source.SlotName = native.Name;
            source.MaterialIndex = slot.MaterialIndex;
            source.Record = material.Record;
            source.Record.Albedo = {};
            source.Record.Normal = {};
            source.Record.Arm = {};
            source.Record.Emissive = {};
            for (size_t i = 0; i < 4; ++i)
            {
                source.Textures[i] = material.Textures[i];
            }
            slots.push_back(std::move(native));
            sources.push_back(std::move(source));
        }
        ReleaseRenderAssetLease();
        m_Vertices.clear();
        m_VertexExtras.clear();
        m_VertexExtraFlags = 0;
        m_SurfaceSamples.clear();
        m_Indices.clear();
        m_SubMeshes.clear();
        m_MaterialSlots = std::move(slots);
        m_SlotMaterialSources = std::move(sources);
        m_PoseRevision = AcquirePoseRevision();
        m_SplitMesh = mesh.m_Data;
        m_bSplitV1 = true;
        Animation::BuildMeshPoseBounds(m_SplitMesh->Vertices, 0, m_PoseBounds);
        ++m_SplitMeshGeneration;
        return true;
    }
    bool SkinnedMeshResource::IsSplitV1() const noexcept
    {
        return m_bSplitV1;
    }
    const Skeletal::SkinMeshV1Data* SkinnedMeshResource::GetSplitMesh() const noexcept
    {
        return m_SplitMesh.get();
    }
    const Container::VariableArray<Skeletal::SkeletalSlotMaterialSource>&
    SkinnedMeshResource::GetSlotMaterialSources() const noexcept
    {
        return m_SlotMaterialSources;
    }
    uint64_t SkinnedMeshResource::GetSplitMeshGeneration() const noexcept
    {
        return m_SplitMeshGeneration;
    }
    void SkinnedMeshResource::SetVertices(Container::VariableArray<Skeletal::SkeletalVertex>&& vertices)
    {
        if (m_bSplitV1)
        {
            return;
        }
        m_PoseRevision = AcquirePoseRevision();
        m_Vertices = std::move(vertices);
        m_SurfaceSamples.clear();
        if (m_VertexExtras.size() != m_Vertices.size())
        {
            m_VertexExtras.clear();
            m_VertexExtraFlags = 0;
        }
        Animation::BuildMeshPoseBounds(m_Vertices, 0, m_PoseBounds);
    }

    void SkinnedMeshResource::SetVertexExtras(Container::VariableArray<Rendering::MeshVertexExtra>&& extras, uint32_t flags)
    {
        if (m_bSplitV1 || extras.empty() != (flags == 0) || (flags & ~Skeletal::SkeletalVertexExtraFlags::Known) != 0 ||
            (!extras.empty() && extras.size() != m_Vertices.size()))
        {
            return;
        }
        m_VertexExtras = std::move(extras);
        m_VertexExtraFlags = flags;
    }

    void SkinnedMeshResource::SetSurfaceSamples(Container::VariableArray<Skeletal::SurfaceSampleRecord>&& samples)
    {
        if (m_bSplitV1)
        {
            return;
        }
        m_SurfaceSamples = std::move(samples);
    }

    void SkinnedMeshResource::SetIndices(Container::VariableArray<uint32_t>&& indices)
    {
        if (m_bSplitV1)
        {
            return;
        }
        m_PoseRevision = AcquirePoseRevision();
        m_Indices = std::move(indices);
    }

    void SkinnedMeshResource::SetSubmeshTables(Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes,
        Container::VariableArray<Skeletal::SkeletalMaterialSlot>&& slots)
    {
        if (m_bSplitV1)
        {
            return;
        }
        m_SubMeshes = std::move(submeshes);
        m_MaterialSlots = std::move(slots);
    }

    const Container::VariableArray<Skeletal::SkeletalSubMesh>& SkinnedMeshResource::GetSubMeshes() const
    {
        return m_SplitMesh ? m_SplitMesh->SubMeshes : m_SubMeshes;
    }

    const Container::VariableArray<Skeletal::SkeletalMaterialSlot>& SkinnedMeshResource::GetMaterialSlots() const
    {
        return m_MaterialSlots;
    }

    void SkinnedMeshResource::SetMeshNodeGlobalTransform(const Container::FixedArray<float, 16>& transform)
    {
        if (m_bSplitV1)
        {
            return;
        }
        m_PoseRevision = AcquirePoseRevision();
        m_MeshNodeGlobalTransform = transform;
    }

    const Container::VariableArray<Skeletal::SkeletalVertex>& SkinnedMeshResource::GetVertices() const
    {
        return m_SplitMesh ? m_SplitMesh->Vertices : m_Vertices;
    }

    const Container::VariableArray<Rendering::MeshVertexExtra>& SkinnedMeshResource::GetVertexExtras() const
    {
        return m_SplitMesh ? m_SplitMesh->VertexExtras : m_VertexExtras;
    }

    uint32_t SkinnedMeshResource::GetVertexExtraFlags() const
    {
        return m_SplitMesh ? m_SplitMesh->VertexExtraFlags : m_VertexExtraFlags;
    }

    const Container::VariableArray<uint32_t>& SkinnedMeshResource::GetIndices() const
    {
        return m_SplitMesh ? m_SplitMesh->Indices : m_Indices;
    }

    const Container::FixedArray<float, 16>& SkinnedMeshResource::GetMeshNodeGlobalTransform() const
    {
        return m_SplitMesh ? m_SplitMesh->MeshTransform : m_MeshNodeGlobalTransform;
    }

    Rendering::SkinnedMeshHandle SkinnedMeshResource::GetRenderMeshHandle() const
    {
        return m_RenderAssetLease ? m_RenderAssetLease->GetHandle() : Rendering::SkinnedMeshHandle::Invalid();
    }

    const Container::TSharedPtr<Rendering::SkinnedMeshAssetLease>& SkinnedMeshResource::GetRenderAssetLease() const
    {
        return m_RenderAssetLease;
    }

    void SkinnedMeshResource::RefreshRenderAssetLease()
    {
        ReleaseRenderAssetLease();
        if (m_bSplitV1 && !m_SplitMesh)
        {
            return;
        }
        const auto& vertices = GetVertices();
        const auto& indices = GetIndices();
        const auto& submeshes = GetSubMeshes();
        if (GetResourceId() == 0 || vertices.empty() || indices.empty())
        {
            return;
        }
        if (!Skeletal::ValidateSkeletalSubmeshData({submeshes.data(), submeshes.size()},
                {indices.data(), indices.size()}, vertices.size(), m_MaterialSlots.size()).Succeeded())
        {
            return;
        }
        Container::VariableArray<Container::String> slotNames;
        slotNames.reserve(m_MaterialSlots.size());
        for (const auto& slot : m_MaterialSlots)
        {
            if (!Asset::MeasureSkeletalNameEncoding<Container::String::value_type>(2,
                    {slot.Name.data(), slot.Name.size()}).Succeeded())
            {
                return;
            }
            slotNames.push_back(slot.Name);
        }

        Container::VariableArray<Rendering::SkinnedMeshVertex> renderVertices;
        renderVertices.resize(vertices.size());
        for (size_t vertexIndex = 0; vertexIndex < vertices.size(); ++vertexIndex)
        {
            const Skeletal::SkeletalVertex& source = vertices[vertexIndex];
            Rendering::SkinnedMeshVertex& destination = renderVertices[vertexIndex];
            destination.Position[0] = source.Position.X;
            destination.Position[1] = source.Position.Y;
            destination.Position[2] = source.Position.Z;
            destination.Normal[0] = source.Normal.X;
            destination.Normal[1] = source.Normal.Y;
            destination.Normal[2] = source.Normal.Z;
            destination.TexCoord[0] = source.TexCoord.U;
            destination.TexCoord[1] = source.TexCoord.V;
            for (uint32_t influenceIndex = 0; influenceIndex < 4; ++influenceIndex)
            {
                destination.BoneIndices[influenceIndex] = source.JointIndices[influenceIndex];
                destination.BoneWeights[influenceIndex] = source.JointWeights[influenceIndex];
            }
        }

        Container::VariableArray<Rendering::MeshVertexExtra> renderExtras = GetVertexExtras();
        Container::VariableArray<uint32_t> renderIndices = indices;
        Container::VariableArray<Skeletal::SkeletalSubMesh> renderSubmeshes = submeshes;
        Container::VariableArray<Skeletal::SurfaceSampleRecord> surfaceSamples;
        Skeletal::SkinLodTablesV1 lodTables;
        if (m_SplitMesh)
        {
            surfaceSamples = m_SplitMesh->SurfaceSamples;
            // LOD0 だけを焼いた資産でも、LOD と部位の表を検査する。
            if (!m_SplitMesh->LodTables.IsEmpty())
            {
                renderIndices.insert(renderIndices.end(), m_SplitMesh->LodIndices.begin(), m_SplitMesh->LodIndices.end());
                const auto status = Skeletal::SplitWire::ValidateSkinLodTables(m_SplitMesh->LodTables,
                    {renderIndices.data(), renderIndices.size()}, {submeshes.data(), submeshes.size()},
                    vertices.size(), static_cast<uint32_t>(m_SplitMesh->Topology.Joints.size()));
                if (status == Skeletal::RigV1Status::Success)
                {
                    lodTables = m_SplitMesh->LodTables;
                }
                else
                {
                    renderIndices.resize(indices.size());
                    NORVES_LOG_WARNING("SkinnedMeshResource", "LOD 表と索引の整合性を確認できなかったため、LOD0 だけを使います。");
                }
            }
        }
        else if (!m_SurfaceSamples.empty())
        {
            const auto status = Skeletal::SplitWire::ValidateSurfaceSampleTable(
                {m_SurfaceSamples.data(), m_SurfaceSamples.size()}, static_cast<uint32_t>(vertices.size()));
            if (status == Skeletal::RigV1Status::Success)
            {
                surfaceSamples = m_SurfaceSamples;
            }
            else
            {
                m_SurfaceSamples.clear();
                NORVES_LOG_WARNING("SkinnedMeshResource", "表面の標本に誤りがあるため、表を使わずに描画します。");
            }
        }

        Rendering::SkinnedMeshHandle handle;
        handle.Id = GetResourceId();
        ++m_RenderAssetGeneration;
        if (m_RenderAssetGeneration == 0)
        {
            ++m_RenderAssetGeneration;
        }
        handle.Generation = m_RenderAssetGeneration;
        m_RenderAssetLease = Container::MakeShared<Rendering::SkinnedMeshAssetLease>(
            handle,
            std::move(renderVertices),
            std::move(renderIndices),
            std::move(renderSubmeshes),
            std::move(slotNames),
            std::move(surfaceSamples),
            std::move(lodTables),
            std::move(renderExtras));
    }

    void SkinnedMeshResource::ReleaseRenderAssetLease()
    {
        if (m_RenderAssetLease)
        {
            m_RenderAssetLease->ReleaseAssetLease();
            m_RenderAssetLease.reset();
        }
    }
} // namespace NorvesLib::Core
