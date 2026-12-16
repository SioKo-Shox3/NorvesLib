#include "GameModes/AssetPreview/AssetPreviewInspection.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/RHI/IGPUResourceAllocator.h"
#include "Core/Public/RHI/ITexture.h"
#include "Core/Public/Rendering/RenderResources.h"

#include <charconv>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Rendering = NorvesLib::Core::Rendering;
    namespace RHI = NorvesLib::RHI;

    namespace
    {
        void AppendTexture(const Rendering::TextureResources& textures, Rendering::TextureHandle handle,
                           const TCHAR* label, AssetViewerAssetInput& out)
        {
            if (!handle.IsValid())
            {
                return;
            }
            const auto texture = textures.GetRHITexturePtr(handle);
            if (!texture)
            {
                return;
            }

            RHI::TextureDesc desc;
            desc.Width = texture->GetWidth();
            desc.Height = texture->GetHeight();
            desc.Depth = texture->GetDepth();
            desc.MipLevels = texture->GetMipLevels();
            desc.ArraySize = texture->GetArraySize();
            desc.TextureFormat = texture->GetFormat();

            auto& input = out.Textures.emplace_back();
            input.Key = handle.Id;
            input.Label = label;
            input.Width = desc.Width;
            input.Height = desc.Height;
            input.Depth = desc.Depth;
            input.MipLevels = desc.MipLevels;
            input.ArrayLayers = desc.ArraySize;
            input.EstimatedBytes = RHI::EstimateTextureSize(desc);

            // RHI の形式表には名前がないので、列挙値を 10 進数で表示する。
            char number[12];
            const auto result = std::to_chars(number, number + sizeof(number) - 1, static_cast<int>(desc.TextureFormat));
            *result.ptr = '\0';
            input.FormatName = number;
        }

        // 静的モデルと骨格つき資産の材質は同じテクスチャ枠を持つ。
        template <typename TMaterial>
        void AppendMaterialTextures(const Rendering::TextureResources& textures, const TMaterial& material,
                                    AssetViewerAssetInput& out)
        {
            AppendTexture(textures, material.AlbedoTexture, TEXT("Albedo"), out);
            AppendTexture(textures, material.NormalTexture, TEXT("Normal"), out);
            AppendTexture(textures, material.MetallicTexture, TEXT("Metallic"), out);
            AppendTexture(textures, material.RoughnessTexture, TEXT("Roughness"), out);
            AppendTexture(textures, material.AOTexture, TEXT("AO"), out);
            AppendTexture(textures, material.ORMTexture, TEXT("ORM"), out);
            AppendTexture(textures, material.HeightTexture, TEXT("Height"), out);
            AppendTexture(textures, material.EmissiveTexture, TEXT("Emissive"), out);
        }
    } // namespace

    bool InspectAssetPreviewStaticModel(const Rendering::MegaGeometryResources& mega,
                                        Rendering::MegaGeometry::MegaMeshHandle mesh,
                                        const Rendering::RenderResources& resources, AssetViewerAssetInput& out)
    {
        out = {};
        const auto* data = mesh.IsValid() ? mega.GetMegaMeshGPUData(mesh) : nullptr;
        if (!data)
        {
            return false;
        }

        out.Vertices = MakeAssetViewerCount(data->VertexCount);
        out.Indices = MakeAssetViewerCount(data->IndexCount);
        // 描画データには材質が 1 つだけ残り、元のスロット表が空だったかは分からない。
        out.Submeshes = MakeAssetViewerCount(1);
        out.MaterialSlots = MakeAssetViewerCount(1);
        AppendMaterialTextures(resources.Textures(), data->Material, out);
        return true;
    }

    bool InspectAssetPreviewSkeletal(const Core::SkeletalAssetResource& asset,
                                     const Core::Component::SkinnedMeshComponent* component,
                                     const Rendering::RenderResources& resources, AssetViewerAssetInput& out)
    {
        out = {};
        const auto& mesh = asset.GetMesh();
        const auto& skeleton = asset.GetSkeleton();
        if (!mesh || !skeleton)
        {
            return false;
        }

        const auto& vertices = mesh->GetVertices();
        out.Vertices = MakeAssetViewerCount(vertices.size());
        out.Indices = MakeAssetViewerCount(mesh->GetIndices().size());
        out.Submeshes = MakeAssetViewerCount(mesh->GetSubMeshes().size());
        out.MaterialSlots = MakeAssetViewerCount(mesh->GetMaterialSlots().size());
        out.Joints = MakeAssetViewerCount(skeleton->GetPoseRuntime().Parents.size());

        uint32_t maxInfluences = 0;
        for (const auto& vertex : vertices)
        {
            uint32_t influences = 0;
            for (float weight : vertex.JointWeights)
            {
                if (weight > 0.0f)
                {
                    ++influences;
                }
            }
            if (influences > maxInfluences)
            {
                maxInfluences = influences;
            }
        }
        out.MaxInfluences = MakeAssetViewerCount(maxInfluences);

        const size_t clipCount = asset.GetClipCount();
        for (size_t i = 0; i < clipCount; ++i)
        {
            const auto clip = asset.GetClip(i);
            if (!clip)
            {
                continue;
            }
            const auto& name = clip->GetClip().Name;
            if (!name.empty())
            {
                out.ClipNames.push_back(name);
            }
        }

        const uint32_t slotCount = component ? component->GetMaterialSlotCount() : 0;
        for (uint32_t slot = 0; slot < slotCount; ++slot)
        {
            Rendering::MaterialHandle handle;
            if (!component->TryGetSlotMaterial(slot, handle) || !handle.IsValid())
            {
                continue;
            }
            if (const auto* material = resources.Materials().GetData(handle))
            {
                AppendMaterialTextures(resources.Textures(), *material, out);
            }
        }
        return true;
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
