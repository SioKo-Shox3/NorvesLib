// 確認ビューアで試行ごとに焼いた画像から骨格付き資産の材質を作る。
#include "GameModes/AssetPreview/AssetPreviewSkinMaterials.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "GameModes/AssetPreview/AssetPreviewReloadTexture.h"
#include "GameModes/AssetPreview/AssetPreviewSkinMaterialPlan.h"

#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::Container;
    namespace ReloadTexture = AssetPreviewReloadTexture;
    using TextureFormat = Rendering::TextureCreateInfo::Format;

    bool BuildAssetPreviewSkinMaterials(GameMode::GameModeContext& ctx, const String& manifestPath,
                                        Span<const AssetPreviewSkinSlot> slots,
                                        VariableArray<Rendering::MaterialHandle>& outSlotMaterials, String& outReason)
    {
        outSlotMaterials.clear();
        outReason.clear();
        VariableArray<Rendering::MaterialHandle> materials(slots.size(), Rendering::MaterialHandle::Invalid());
        Asset::AssetSystem assets{Platform::GetParentPath(manifestPath)};
        bool bManifestLoaded = false;

        const auto readImage = [&](const String& path)
        {
            auto image = ReloadTexture::ReadRgba8(assets, path);
            if (image.State != ReloadTexture::Status::Loaded)
            {
                outReason = (image.State == ReloadTexture::Status::Missing ? "texture_missing:" : "texture_invalid:") + path;
            }
            return image;
        };

        for (size_t i = 0; i < slots.size(); ++i)
        {
            const auto& slot = slots[i];
            // 埋め込み画像には画像番号があっても、試行で焼いた画像の論理パスはない。
            if (slot.Albedo.LogicalPath.empty() && slot.Normal.LogicalPath.empty() && slot.Arm.LogicalPath.empty())
            {
                continue;
            }
            if (!bManifestLoaded)
            {
                if (const char* reason = ReloadTexture::ReadManifest(assets, manifestPath))
                {
                    outReason = reason;
                    return false;
                }
                bManifestLoaded = true;
            }

            Rendering::MaterialCreateData material;
            material.DebugName = "AssetPreviewReloadSkin_" + slot.Name;
            const auto createTexture = [&](const String& path, const Asset::CookedTextureData& source,
                                           TextureFormat format, Span<const uint8_t> pixels, const char* suffix,
                                           Rendering::TextureHandle& target)
            {
                Rendering::TextureCreateInfo info;
                info.Width = source.Width;
                info.Height = source.Height;
                info.MipLevels = Asset::ComputeCookedTextureFullMipCount(info.Width, info.Height);
                info.PixelFormat = format;
                info.DebugName = material.DebugName + suffix;
                target = ctx.RenderResourcesRef.Textures().CreateTexture(info, pixels.data(), pixels.size());
                if (!target.IsValid())
                {
                    outReason = "texture_create_failed:" + path;
                    return false;
                }
                ctx.ScopeRef.TrackTexture(target);
                return true;
            };

            const auto loadRgba = [&](const String& path, const char* suffix, Rendering::TextureHandle& target)
            {
                if (path.empty())
                {
                    return true;
                }
                const auto image = readImage(path);
                // 静的モデルと同じく、sRGB の色も標本値を変換せずに使う。
                return image.State == ReloadTexture::Status::Loaded &&
                       createTexture(path, image.Texture, TextureFormat::RGBA8_UNORM, image.Pixels(), suffix, target);
            };
            if (!loadRgba(slot.Albedo.LogicalPath, "_Albedo", material.AlbedoTexture) ||
                !loadRgba(slot.Normal.LogicalPath, "_Normal", material.NormalTexture))
            {
                return false;
            }

            const auto& armPath = slot.Arm.LogicalPath;
            if (armPath.empty())
            {
                material.Metallic = 0.0f;
                material.Roughness = 0.7f;
            }
            else
            {
                const auto image = readImage(armPath);
                if (image.State != ReloadTexture::Status::Loaded)
                {
                    return false;
                }
                VariableArray<uint8_t> ao, roughness, metallic;
                ReloadTexture::SplitArm(image.Pixels(), ao, roughness, metallic);
                if (!createTexture(armPath, image.Texture, TextureFormat::R8_UNORM, ao, "_AO", material.AOTexture) ||
                    !createTexture(armPath, image.Texture, TextureFormat::R8_UNORM, roughness, "_Roughness", material.RoughnessTexture) ||
                    !createTexture(armPath, image.Texture, TextureFormat::R8_UNORM, metallic, "_Metallic", material.MetallicTexture))
                {
                    return false;
                }
            }

            materials[i] = ctx.RenderResourcesRef.Materials().Create(material);
            if (!materials[i].IsValid())
            {
                outReason = "material_create_failed:" + slot.Name;
                return false;
            }
            ctx.ScopeRef.TrackMaterial(materials[i]);
        }

        outSlotMaterials = std::move(materials);
        return true;
    }
} // namespace Game::GameModes

#endif
