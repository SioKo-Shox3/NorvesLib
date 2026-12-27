#pragma once

#include "Asset/SkinnedMeshLodTables.h"
#include "Asset/SurfaceSampleTable.h"
#include "Container/PointerTypes.h"
#include "Container/Containers.h"
#include "Math/GeometryTypes.h"
#include "Math/Matrix4x4.h"
#include "Rendering/HighlightTag.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MeshVertexExtra.h"
#include "Rendering/RenderTypes.h"
#include "RHI/RHITypes.h"
#include "Thread/Atomic.h"
#include "Resource/SkeletalSubMesh.h"

#include <cstdint>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    /** @brief 不透明度が 1 未満のスキンを残像とし、ハッシュによる切り抜きで描画して影を落とさない */
    inline constexpr bool IsSkinnedGhostOpacity(float opacity) { return opacity < 1.0f; }

    struct SkinnedMeshHandle
    {
        uint64_t Id = 0;
        uint64_t Generation = 0;

        [[nodiscard]] constexpr bool IsValid() const
        {
            return Id != 0 && Generation != 0;
        }

        static constexpr SkinnedMeshHandle Invalid()
        {
            return {};
        }

        constexpr bool operator==(const SkinnedMeshHandle& other) const
        {
            return Id == other.Id && Generation == other.Generation;
        }

        constexpr bool operator!=(const SkinnedMeshHandle& other) const
        {
            return !(*this == other);
        }

        constexpr bool operator<(const SkinnedMeshHandle& other) const
        {
            return Id < other.Id || (Id == other.Id && Generation < other.Generation);
        }
    };

    struct SkinnedMeshVertex
    {
        float Position[3] = {};
        float Normal[3] = {};
        float TexCoord[2] = {};
        uint32_t BoneIndices[4] = {};
        float BoneWeights[4] = {};
    };

    static_assert(sizeof(SkinnedMeshVertex) == 64, "Skinned vertex ABI must remain 64 bytes");

    class SkinnedMeshAssetLease final
    {
    public:
        SkinnedMeshAssetLease(SkinnedMeshHandle handle,
                              Container::VariableArray<SkinnedMeshVertex>&& vertices,
                              Container::VariableArray<uint32_t>&& indices);
        SkinnedMeshAssetLease(SkinnedMeshHandle handle,
                              Container::VariableArray<SkinnedMeshVertex>&& vertices,
                              Container::VariableArray<uint32_t>&& indices,
                              Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes,
                              Container::VariableArray<Container::String>&& slotNames);
        SkinnedMeshAssetLease(SkinnedMeshHandle handle,
                              Container::VariableArray<SkinnedMeshVertex>&& vertices,
                              Container::VariableArray<uint32_t>&& indices,
                              Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes,
                              Container::VariableArray<Container::String>&& slotNames,
                              Container::VariableArray<Skeletal::SurfaceSampleRecord>&& surfaceSamples);
        SkinnedMeshAssetLease(SkinnedMeshHandle handle,
                              Container::VariableArray<SkinnedMeshVertex>&& vertices,
                              Container::VariableArray<uint32_t>&& indices,
                              Container::VariableArray<Skeletal::SkeletalSubMesh>&& submeshes,
                              Container::VariableArray<Container::String>&& slotNames,
                              Container::VariableArray<Skeletal::SurfaceSampleRecord>&& surfaceSamples,
                              Skeletal::SkinLodTablesV1&& lodTables,
                              Container::VariableArray<MeshVertexExtra>&& vertexExtras = {});

        [[nodiscard]] bool HasValidRenderData() const
        {
            return m_bValidRenderData;
        }

        [[nodiscard]] const Container::VariableArray<Skeletal::SkeletalSubMesh>& GetSubMeshes() const
        {
            return m_SubMeshes;
        }

        [[nodiscard]] const Container::VariableArray<Container::String>& GetMaterialSlotNames() const
        {
            return m_MaterialSlotNames;
        }

        [[nodiscard]] SkinnedMeshHandle GetHandle() const
        {
            return m_Handle;
        }

        [[nodiscard]] const Container::VariableArray<SkinnedMeshVertex>& GetVertices() const
        {
            return m_Vertices;
        }

        [[nodiscard]] const Container::VariableArray<MeshVertexExtra>& GetVertexExtras() const
        {
            return m_VertexExtras;
        }

        [[nodiscard]] bool HasVertexExtras() const
        {
            return !m_VertexExtras.empty() && m_VertexExtras.size() == m_Vertices.size();
        }

        // 索引は LOD0 の後ろに LOD1 以降が続き、部位ごとの各 LOD の FirstIndex はこの全体での位置を示す。
        // サブメッシュの範囲は LOD0 だけを覆う。
        [[nodiscard]] const Container::VariableArray<uint32_t>& GetIndices() const
        {
            return m_Indices;
        }

        [[nodiscard]] const Skeletal::SkinLodTablesV1& GetLodTables() const
        {
            return m_LodTables;
        }

        [[nodiscard]] bool HasLodTables() const
        {
            return !m_LodTables.IsEmpty();
        }

        [[nodiscard]] const Container::VariableArray<Skeletal::SurfaceSampleRecord>& GetSurfaceSamples() const
        {
            return m_SurfaceSamples;
        }

        [[nodiscard]] bool IsAssetLeaseActive() const
        {
            return m_bAssetLeaseActive.Load(std::memory_order_acquire);
        }

        void ReleaseAssetLease()
        {
            m_bAssetLeaseActive.Store(false, std::memory_order_release);
        }

    private:
        SkinnedMeshHandle m_Handle;
        Container::VariableArray<SkinnedMeshVertex> m_Vertices;
        Container::VariableArray<MeshVertexExtra> m_VertexExtras;
        Container::VariableArray<uint32_t> m_Indices;
        Container::VariableArray<Skeletal::SkeletalSubMesh> m_SubMeshes;
        Container::VariableArray<Container::String> m_MaterialSlotNames;
        Container::VariableArray<Skeletal::SurfaceSampleRecord> m_SurfaceSamples;
        Skeletal::SkinLodTablesV1 m_LodTables;
        bool m_bValidRenderData = false;
        Thread::Atomic<bool> m_bAssetLeaseActive{true};
    };

    // 粒のパスが表面の点を読むための頂点と表面の標本のバッファ。
    // 表が無ければ SurfaceSampleBuffer は空で点の数は 0。
    struct SkinnedSurfaceGpuSource
    {
        RHI::BufferPtr VertexBuffer;
        RHI::BufferPtr SurfaceSampleBuffer;
        uint32_t VertexCount = 0;
        uint32_t SurfaceSampleCount = 0;
    };

    struct SkinnedMeshFrameLease
    {
        explicit SkinnedMeshFrameLease(Container::TSharedPtr<const SkinnedMeshAssetLease> assetLease, uint64_t componentId = 0)
            : AssetLease(std::move(assetLease)), ComponentId(componentId)
        {
        }

        [[nodiscard]] bool IsValid() const
        {
            // 完了待ちのframeはasset非active化後も値を保持する。
            return AssetLease && AssetLease->GetHandle().IsValid() && AssetLease->HasValidRenderData();
        }

        Container::TSharedPtr<const SkinnedMeshAssetLease> AssetLease;
        uint64_t ComponentId = 0; // 0は従来の手組みframe互換。
    };

    enum class SkinnedMeshPassKind : uint8_t
    {
        None,
        GBuffer,
        Shadow,
        Overlay // SceneDepth の上に重ねる描画（主人公のシルエット）。
    };

    struct SkinnedMeshPreparedDraw
    {
        SkinnedMeshHandle MeshHandle;
        RHI::BufferPtr VertexBuffer;
        RHI::BufferPtr IndexBuffer;
        RHI::BufferPtr PaletteBuffer;
        // 直前のフレームの変換と骨ごとの位置の行列（mat4 previousWorld; mat4 previousPalette[]）。
        // 前の値を求めなかった描画（影など）では空。
        RHI::BufferPtr PreviousPaletteBuffer;
        uint32_t IndexCount = 0;
        // 非0 componentだけフレーム内共有する。旧匿名preparedの跨フレーム互換は維持する。
        uint64_t ComponentId = 0;
        uint64_t PreparationEpoch = 0;
        bool bUsesPreviousPalette = false;
        // 頂点ごとの拡張データ。資産に拡張がない場合は空。
        RHI::BufferPtr ExtraVertexBuffer;

        [[nodiscard]] bool IsValid() const
        {
            return MeshHandle.IsValid() && VertexBuffer && IndexBuffer && PaletteBuffer && IndexCount > 0;
        }
    };

    struct SkinnedMeshGpuLifetimeSnapshot
    {
        SkinnedMeshHandle MeshHandle;
        uint32_t FrameLeaseCount = 0;
        uint64_t LastSubmittedSerial = 0;
        uint64_t CompletedSubmissionSerial = 0;
        bool bAssetLeaseActive = false;
    };

    // ファーの材質を付けた slot 1 つ分の値の写し。RenderThread は材質の店を読まず、これを読む。
    struct SkinnedMeshFurSlot
    {
        uint32_t Slot = 0;        // 材質の slot の番号
        MaterialHandle Material; // 写した元の材質
        uint64_t Revision = 0;    // 写したときの MaterialResourceData::Revision
        FurMaterialData Fur;     // 値・領域の表・4 枚のマップの handle の写し
        Math::Vector3 Force{};   // 世界空間の毛の力（毛先の変位の比。0 は曲げない）。
        float Wetness = -1.0f;   // 毛の濡れ度。未指定なら描画命令の P0 を上書きしない。
    };

    struct SkinnedMeshProxy
    {
        SkinnedMeshHandle MeshHandle;
        MaterialHandle Material;
        float ShadingParams[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        float Opacity = 1.0f; // 0〜1。1 未満は残像として描き、影を落とさない
        // componentから値コピーしたslot材質。未設定はslot0を解決済み。
        MaterialHandle Materials[MAX_MATERIAL_SLOTS]{};
        uint32_t MaterialCount = 0;
        // Shading が Fur の材質を付けた slot だけ、slot の昇順。ファーの材質が無ければ空。
        Container::VariableArray<SkinnedMeshFurSlot> FurSlots;
        Container::TWeakPtr<const SkinnedMeshAssetLease> AssetLease;
        uint64_t ObjectId = 0;
        uint64_t ComponentId = 0;
        Math::Matrix4x4 WorldTransform;
        Container::VariableArray<Math::Matrix4x4> BonePalette;
        Math::AABB AnimatedBounds;
        // 姿勢の評価が求めた部位ごとの境界。LOD 表の部位順で AnimatedBounds と同じ空間。
        // 空なら部位の境界なし(描画全体の境界を使う)。
        Container::VariableArray<Math::AABB> PartBounds;
        bool bCastShadow = true;
        HighlightTag Highlight = HighlightTag::None; // 輪郭で強調する分類。None は強調しない。
        bool bHasAnimatedBounds = false;
        bool bVisible = true;
        uint32_t MinLod = 0; // これより細かい LOD にしない。
        int32_t ForcedLod = -1; // 0 以上ならこの LOD に固定する。-1 は固定しない。

        [[nodiscard]] bool IsValid() const
        {
            return ComponentId != 0 && MeshHandle.IsValid() && !AssetLease.expired() &&
                   !BonePalette.empty() && bHasAnimatedBounds && bVisible;
        }
    };
} // namespace NorvesLib::Core::Rendering
