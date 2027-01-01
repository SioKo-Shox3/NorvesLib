#pragma once

// クック済みの衝突形状を論理パスから読み込み、形状、凸包の表、三角形メッシュを保持する。
#include "Asset/AssetResolveResult.h"
#include "Asset/CookedCollisionFormat.h"
#include "Container/PointerTypes.h"
#include "Container/StringView.h"
#include "Object/Resource.h"

namespace NorvesLib::Core
{
    class ResourceRegistry;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
    struct CollisionAssetLoadResult;

    class CollisionAssetResource final : public Resource
    {
        REFLECTION_CLASS(CollisionAssetResource, Resource)

    public:
        CollisionAssetResource();
        explicit CollisionAssetResource(const FieldInitializer* initializer);
        explicit CollisionAssetResource(const IUnknown* sourceObject);
        ~CollisionAssetResource() override;

        void Finalize() override;
        bool Load() override;
        void Unload() override;
        [[nodiscard]] bool IsValid() const override;
        [[nodiscard]] size_t GetMemorySize() const override;

        // 各 Span はこの Resource が生きていて、Unload されるまで有効。
        // GetShapes は関節名のない形、GetBoneShapes は関節名のある形を資産内の順に返す。
        [[nodiscard]] Container::Span<const CookedCollisionShape> GetShapes() const noexcept;
        [[nodiscard]] Container::Span<const CookedCollisionShape> GetBoneShapes() const noexcept;
        // 凸包以外の形や、頂点または平面の範囲が表から外れる形には空の Span を返す。
        [[nodiscard]] Container::Span<const Math::Vector3> GetConvexVertices(const CookedCollisionShape& shape) const noexcept;
        [[nodiscard]] Container::Span<const Math::Vector4> GetConvexPlanes(const CookedCollisionShape& shape) const noexcept;
        // 受け取った側が共有ポインタを持つ間は、Unload 後もメッシュを参照できる。
        // 三角形メッシュ以外の形や、番号が範囲外の形には null を返す。
        [[nodiscard]] Container::TSharedPtr<const Math::TriangleMesh> GetTriangleMesh(const CookedCollisionShape& shape) const noexcept;

    private:
        friend CollisionAssetLoadResult LoadCollisionAsset(
            ResourceRegistry& registry, const AssetSystem& assets, Container::AnsiStringView logicalPath);

        void SetData(CookedCollisionData&& data);
        [[nodiscard]] bool HasShapes() const noexcept;
        [[nodiscard]] bool HasConvexRanges(const CookedCollisionShape& shape) const noexcept;

        Container::VariableArray<CookedCollisionShape> m_Shapes;
        Container::VariableArray<CookedCollisionShape> m_BoneShapes;
        Container::VariableArray<Math::Vector3> m_ConvexVertices;
        Container::VariableArray<Math::Vector4> m_ConvexPlanes;
        Container::VariableArray<Container::TSharedPtr<const Math::TriangleMesh>> m_TriangleMeshes;
    };

    enum class CollisionAssetLoadStatus : uint8_t
    {
        Success,
        InvalidPath,
        NotCooked,
        InvalidManifest,
        PackageFailed,
        FormatMismatch,
        ParseFailed,
        RegistrationFailed,
    };

    struct CollisionAssetLoadResult
    {
        CollisionAssetLoadStatus Status = CollisionAssetLoadStatus::InvalidPath;
        AssetResolveStatus ResolveStatus = AssetResolveStatus::InvalidRequest; // PackageFailed のときだけ有効。
        CookedCollisionParseStatus ParseStatus = CookedCollisionParseStatus::InvalidBlob; // ParseFailed のときだけ有効。
        Container::TSharedPtr<CollisionAssetResource> Resource; // 失敗時は null。

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CollisionAssetLoadStatus::Success && Resource != nullptr;
        }
    };

    // GameThread 専用。クック済みの衝突形状を同期で読み込み、正規化した論理パスごとに共有する。
    [[nodiscard]] CollisionAssetLoadResult LoadCollisionAsset(
        ResourceRegistry& registry, const AssetSystem& assets, Container::AnsiStringView logicalPath);
    [[nodiscard]] const char* GetCollisionAssetLoadStatusName(CollisionAssetLoadStatus status) noexcept;
} // namespace NorvesLib::Core::Asset
