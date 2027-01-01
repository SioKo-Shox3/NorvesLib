#include "Asset/CollisionAsset.h"

#include "Asset/AssetPath.h"
#include "Asset/AssetSystem.h"
#include "Logging/LogMacros.h"
#include "Object/ResourceRegistry.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Core::Asset
{
    IMPLEMENT_CLASS(CollisionAssetResource, Resource)

    CollisionAssetResource::CollisionAssetResource() = default;

    CollisionAssetResource::CollisionAssetResource(const FieldInitializer* initializer)
        : Resource(initializer)
    {
    }

    CollisionAssetResource::CollisionAssetResource(const IUnknown* sourceObject)
        : Resource(sourceObject)
    {
    }

    CollisionAssetResource::~CollisionAssetResource()
    {
        Finalize();
    }

    void CollisionAssetResource::Finalize()
    {
        Unload();
        Resource::Finalize();
    }

    void CollisionAssetResource::SetData(CookedCollisionData&& data)
    {
        const size_t boneCount = static_cast<size_t>(std::count_if(data.Shapes.begin(), data.Shapes.end(),
            [](const CookedCollisionShape& shape)
            {
                return !shape.JointName.empty();
            }));
        m_Shapes.reserve(data.Shapes.size() - boneCount);
        m_BoneShapes.reserve(boneCount);
        for (auto& shape : data.Shapes)
        {
            auto& shapes = shape.JointName.empty() ? m_Shapes : m_BoneShapes;
            shapes.push_back(std::move(shape));
        }

        // どちらの一覧の凸包も資産内の同じ表を参照する。
        m_ConvexVertices = std::move(data.ConvexVertices);
        m_ConvexPlanes = std::move(data.ConvexPlanes);
        m_TriangleMeshes.reserve(data.TriangleMeshes.size());
        for (auto& mesh : data.TriangleMeshes)
        {
            m_TriangleMeshes.push_back(Container::MakeShared<const Math::TriangleMesh>(std::move(mesh)));
        }
        SetResourceState(ResourceState::Loaded);
    }

    bool CollisionAssetResource::HasShapes() const noexcept
    {
        return !m_Shapes.empty() || !m_BoneShapes.empty();
    }

    bool CollisionAssetResource::Load()
    {
        const bool bHasShapes = HasShapes();
        SetResourceState(bHasShapes ? ResourceState::Loaded : ResourceState::Failed);
        return bHasShapes;
    }

    void CollisionAssetResource::Unload()
    {
        Container::VariableArray<CookedCollisionShape>().swap(m_Shapes);
        Container::VariableArray<CookedCollisionShape>().swap(m_BoneShapes);
        Container::VariableArray<Math::Vector3>().swap(m_ConvexVertices);
        Container::VariableArray<Math::Vector4>().swap(m_ConvexPlanes);
        Container::VariableArray<Container::TSharedPtr<const Math::TriangleMesh>>().swap(m_TriangleMeshes);
        SetResourceState(ResourceState::Unloaded);
    }

    bool CollisionAssetResource::IsValid() const
    {
        return IsLoaded() && HasShapes();
    }

    size_t CollisionAssetResource::GetMemorySize() const
    {
        size_t bytes = sizeof(*this) + (m_Shapes.capacity() + m_BoneShapes.capacity()) * sizeof(CookedCollisionShape)
            + m_ConvexVertices.capacity() * sizeof(Math::Vector3) + m_ConvexPlanes.capacity() * sizeof(Math::Vector4);
        for (const auto& shape : m_BoneShapes)
        {
            bytes += (shape.JointName.capacity() + 1) * sizeof(Container::String::value_type);
        }
        bytes += m_TriangleMeshes.capacity() * sizeof(Container::TSharedPtr<const Math::TriangleMesh>);
        for (const auto& mesh : m_TriangleMeshes)
        {
            bytes += mesh->GetMemorySize();
        }
        return bytes;
    }

    Container::Span<const CookedCollisionShape> CollisionAssetResource::GetShapes() const noexcept
    {
        return m_Shapes;
    }

    Container::Span<const CookedCollisionShape> CollisionAssetResource::GetBoneShapes() const noexcept
    {
        return m_BoneShapes;
    }

    bool CollisionAssetResource::HasConvexRanges(const CookedCollisionShape& shape) const noexcept
    {
        return shape.Kind == CookedCollisionShapeKind::Convex
            && shape.ConvexVertexFirst < m_ConvexVertices.size()
            && shape.ConvexVertexCount <= m_ConvexVertices.size() - shape.ConvexVertexFirst
            && shape.ConvexPlaneFirst < m_ConvexPlanes.size()
            && shape.ConvexPlaneCount <= m_ConvexPlanes.size() - shape.ConvexPlaneFirst;
    }

    Container::Span<const Math::Vector3> CollisionAssetResource::GetConvexVertices(const CookedCollisionShape& shape) const noexcept
    {
        if (!HasConvexRanges(shape))
        {
            return {};
        }
        return {m_ConvexVertices.data() + shape.ConvexVertexFirst, shape.ConvexVertexCount};
    }

    Container::Span<const Math::Vector4> CollisionAssetResource::GetConvexPlanes(const CookedCollisionShape& shape) const noexcept
    {
        if (!HasConvexRanges(shape))
        {
            return {};
        }
        return {m_ConvexPlanes.data() + shape.ConvexPlaneFirst, shape.ConvexPlaneCount};
    }

    Container::TSharedPtr<const Math::TriangleMesh> CollisionAssetResource::GetTriangleMesh(
        const CookedCollisionShape& shape) const noexcept
    {
        if (shape.Kind != CookedCollisionShapeKind::TriangleMesh || shape.TriangleMeshIndex >= m_TriangleMeshes.size())
        {
            return nullptr;
        }
        return m_TriangleMeshes[shape.TriangleMeshIndex];
    }

    const char* GetCollisionAssetLoadStatusName(CollisionAssetLoadStatus status) noexcept
    {
        switch (status)
        {
        case CollisionAssetLoadStatus::Success: return "Success";
        case CollisionAssetLoadStatus::InvalidPath: return "InvalidPath";
        case CollisionAssetLoadStatus::NotCooked: return "NotCooked";
        case CollisionAssetLoadStatus::InvalidManifest: return "InvalidManifest";
        case CollisionAssetLoadStatus::PackageFailed: return "PackageFailed";
        case CollisionAssetLoadStatus::FormatMismatch: return "FormatMismatch";
        case CollisionAssetLoadStatus::ParseFailed: return "ParseFailed";
        case CollisionAssetLoadStatus::RegistrationFailed: return "RegistrationFailed";
        }
        return "Unknown";
    }

    CollisionAssetLoadResult LoadCollisionAsset(
        ResourceRegistry& registry, const AssetSystem& assets, Container::AnsiStringView logicalPath)
    {
        using Status = CollisionAssetLoadStatus;
        const AssetPath path = AssetPath::Normalize(logicalPath);
        if (!path.IsValid() || path.IsAbsolute() || !path.HasLogicalPath())
        {
            return {.Status = Status::InvalidPath};
        }

        const auto& key = path.GetLogicalPath();
        auto resource = registry.Find<CollisionAssetResource>(key);
        if (resource && resource->IsValid())
        {
            return {.Status = Status::Success, .Resource = std::move(resource)};
        }

        CollisionAssetLoadResult result;
        const auto fail = [&](Status status, const char* detail, const char* message)
        {
            result.Status = status;
            NORVES_LOG_WARNING("Asset", "COLLISION_ASSET_LOAD_FAILED logical=\"%s\" status=%s detail=%s %s",
                               key.c_str(), GetCollisionAssetLoadStatusName(status), detail, message);
            return result;
        };

        // AssetSystem がパスを正規化するので、検索と読み込みには元の入力を渡す。
        const auto variant = assets.FindCookedVariant(logicalPath, AssetKind::Collision);
        if (variant.Status == AssetManifestResolveStatus::InvalidRequest)
        {
            return {.Status = Status::InvalidPath};
        }
        if (variant.ShouldUseLooseFallback())
        {
            return {.Status = Status::NotCooked};
        }
        if (!variant.ShouldUseCooked())
        {
            return fail(Status::InvalidManifest, "InvalidManifest", "衝突形状のマニフェストが不正です。");
        }
        const auto& reference = variant.Reference;
        if (reference.Format != CookedCollisionFormatV0::ManifestFormat)
        {
            return fail(Status::FormatMismatch, "Format", "マニフェストの形式が NVCOL v0 と一致しません。");
        }
        if (reference.EntryType != CookedCollisionFormatV0::PackageEntryType)
        {
            return fail(Status::FormatMismatch, "EntryType", "衝突形状のエントリ種別が Col0 と一致しません。");
        }

        const auto resolved = assets.ResolveAsset(logicalPath, AssetKind::Collision);
        if (!resolved.UsedCooked())
        {
            result.ResolveStatus = resolved.Status;
            return fail(Status::PackageFailed, resolved.Reason.c_str(), "パッケージから衝突形状を読み込めません。");
        }
        auto parsed = ParseCookedCollision(resolved.Blob.GetSpan());
        if (!parsed.Succeeded())
        {
            result.ParseStatus = parsed.Status;
            return fail(Status::ParseFailed, GetCookedCollisionParseStatusName(parsed.Status), "衝突形状のデータが不正です。");
        }

        // Unload 済みの登録があれば、同じ Resource に読み直す。
        const bool bNew = !resource;
        if (bNew)
        {
            resource = registry.CreateResource<CollisionAssetResource>(key);
            if (!resource)
            {
                return fail(Status::RegistrationFailed, "CreateResource", "衝突形状のリソースを作成できません。");
            }
        }
        resource->SetData(std::move(parsed.Collision));
        if (bNew && !registry.Register(resource, key).IsValid())
        {
            return fail(Status::RegistrationFailed, "Register", "衝突形状を登録できません。");
        }
        return {.Status = Status::Success, .Resource = std::move(resource)};
    }
} // namespace NorvesLib::Core::Asset
