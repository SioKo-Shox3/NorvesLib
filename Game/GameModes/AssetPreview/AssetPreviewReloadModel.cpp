// 確認ビューアの試行専用のマニフェストから静的モデルと材質の画像を同期に読み込む。
#include "GameModes/AssetPreview/AssetPreviewReloadModel.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Private/Resource/ModelAssetLoader.h"
#include "Core/Private/Resource/ModelAssetResolver.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Asset/CookedTextureFormat.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "GameModes/AssetPreview/AssetPreviewLayout.h"

#include <chrono>
#include <cmath>

namespace Game::GameModes
{
    namespace
    {
        using namespace NorvesLib::Core;
        using namespace NorvesLib::Core::Container;
        namespace Math = NorvesLib::Math;
        namespace Staging = ResourceIO::ModelStaging;
        using TextureFormat = Rendering::TextureCreateInfo::Format;

        const char* ReadManifest(Asset::AssetSystem& assets, const String& manifestPath)
        {
            VariableArray<uint8_t> bytes;
            if (!Platform::ReadFileBytes(manifestPath, bytes).bSuccess)
            {
                return "manifest_read_failed";
            }

            const String text(StringView(bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            if (!assets.LoadManifestFromJsonText(text, AnsiStringView(manifestPath.data(), manifestPath.size())))
            {
                return "manifest_parse_failed";
            }
            return nullptr;
        }

        const char* StageMesh(const Asset::AssetSystem& assets, const String& logicalPath,
                              Staging::ModelStagingData& staging)
        {
            const auto resolved = ResourceIO::ResolveCookedModel(assets, logicalPath);
            if (!resolved.UsedCooked())
            {
                return "model_resolve_failed";
            }

            const auto parsed = Asset::ParseCookedMesh(resolved.Blob);
            const auto& reference = resolved.CookedReference;
            // 通常の読み込みと同じく、版番号が 0 でも形式名が v1 なら v0 として扱わない。
            if (!parsed.Succeeded() || parsed.Mesh.VersionMajor != 0 ||
                parsed.Mesh.Layout != Asset::CookedMeshLayout::LegacyV0 || reference.CookedVersion != 0 ||
                reference.Format == "nvmesh.v1.mesh3d.pnt.u32.clustered" ||
                reference.Format == "nvmesh.v1.mesh3d.pnt.u32.lodgraph")
            {
                return "model_parse_failed";
            }

            const auto& path = resolved.NormalizedLogicalPath;
            if (!ResourceIO::BuildModelStagingFromCookedMesh(
                    parsed.Mesh, logicalPath, String(StringView(path.data(), path.size())), staging))
            {
                return "model_staging_failed";
            }
            return nullptr;
        }

        bool StageTexture(const Asset::AssetSystem& assets, String& requestPath, const auto& storePixels)
        {
            if (requestPath.empty())
            {
                return true;
            }

            const AnsiStringView path(requestPath.data(), requestPath.size());
            const auto variant = assets.FindCookedVariant(path, Asset::AssetKind::Texture);
            if (variant.ShouldUseLooseFallback())
            {
                // 試行に含まれない画像は参照を残し、モデルの作成時に解決する。
                return true;
            }
            if (!variant.ShouldUseCooked())
            {
                return false;
            }

            const auto resolved = assets.ResolveAsset(path, Asset::AssetKind::Texture);
            if (!resolved.UsedCooked())
            {
                return false;
            }
            const auto parsed = Asset::ParseCookedTexture(resolved.Blob);
            const auto& texture = parsed.Texture;
            if (!parsed.Succeeded() || texture.PixelFormat != Asset::CookedTexturePixelFormat::RGBA8UNorm ||
                texture.LayerCount != 1)
            {
                return false;
            }

            const auto pixels = texture.GetMipBytes(0);
            if (pixels.empty() || pixels.size() % 4 != 0 ||
                pixels.size() / 4 != static_cast<uint64_t>(texture.Width) * texture.Height)
            {
                return false;
            }

            storePixels(texture, pixels);
            requestPath.clear();
            return true;
        }

        const char* StageMaterial(const Asset::AssetSystem& assets, Staging::ModelStagingData& staging)
        {
            auto& refs = staging.TextureReferences;
            // 共有設定と同じく、sRGB の色も標本値を変換せずに使う。
            const auto storeRgba = [&](Staging::StagedTextureData& target, const char* suffix)
            {
                return [&, suffix](const Asset::CookedTextureData& texture, Span<const uint8_t> pixels)
                {
                    target.Width = texture.Width;
                    target.Height = texture.Height;
                    target.Format = TextureFormat::RGBA8_UNORM;
                    target.DebugName = staging.DebugName + suffix;
                    target.PixelData.assign(pixels.begin(), pixels.end());
                };
            };
            if (!StageTexture(assets, refs.Albedo.RequestPath, storeRgba(staging.AlbedoTexture, "_Albedo")))
            {
                return "texture_decode_failed:albedo";
            }
            if (!StageTexture(assets, refs.Normal.RequestPath, storeRgba(staging.NormalTexture, "_Normal")))
            {
                return "texture_decode_failed:normal";
            }

            const auto storeArm = [&](const Asset::CookedTextureData& texture, Span<const uint8_t> pixels)
            {
                const size_t count = pixels.size() / 4;
                const auto prepare = [&](Staging::StagedTextureData& target, const char* suffix)
                {
                    target.Width = texture.Width;
                    target.Height = texture.Height;
                    target.Format = TextureFormat::R8_UNORM;
                    target.DebugName = staging.DebugName + suffix;
                    target.PixelData.resize(count);
                };
                prepare(staging.AOTexture, "_AO");
                prepare(staging.RoughnessTexture, "_Roughness");
                prepare(staging.MetallicTexture, "_Metallic");
                for (size_t i = 0; i < count; ++i)
                {
                    staging.AOTexture.PixelData[i] = pixels[4 * i];
                    staging.RoughnessTexture.PixelData[i] = pixels[4 * i + 1];
                    staging.MetallicTexture.PixelData[i] = pixels[4 * i + 2];
                }
            };
            if (!StageTexture(assets, refs.Arm.RequestPath, storeArm))
            {
                return "texture_decode_failed:arm";
            }
            return nullptr;
        }

        const char* LoadModelFromAttempt(Rendering::RenderResources& resources, const String& attemptDirectory,
                                         const String& manifestPath, const String& logicalPath,
                                         AssetPreviewReloadModelResult& out)
        {
            const auto assets = MakeShared<Asset::AssetSystem>(AnsiString(attemptDirectory.c_str()));
            if (const char* reason = ReadManifest(*assets, manifestPath))
            {
                return reason;
            }
            Staging::ModelStagingData staging;
            if (const char* reason = StageMesh(*assets, logicalPath, staging))
            {
                return reason;
            }
            if (const char* reason = StageMaterial(*assets, staging))
            {
                return reason;
            }

            auto& mega = resources.MegaGeometry();
            const Rendering::ModelLoadResourceContext context{resources.Textures(), mega};
            const auto model = Staging::FinalizeModelStaging(staging, context, "asset_viewer_reload", 0);
            if (!model.IsValid())
            {
                return "model_finalize_failed";
            }

            const auto mesh = mega.GetModelMegaMeshHandle(model);
            const auto* data = mesh.IsValid() ? mega.GetMegaMeshGPUData(mesh) : nullptr;
            Math::AABB bounds = Math::AABB::CreateInvalid();
            if (data && std::isfinite(data->TotalBounds.Radius) && data->TotalBounds.Radius > 0.0f)
            {
                const auto& sphere = data->TotalBounds;
                bounds = Math::AABB::FromCenterExtents(
                    Math::Vector3(sphere.CenterX, sphere.CenterY, sphere.CenterZ), Math::Vector3(sphere.Radius));
            }
            if (!IsValidAssetPreviewBounds(bounds))
            {
                mega.ReleaseModel(model);
                return "invalid_bounds";
            }

            out.Model = model;
            out.MegaMesh = mesh;
            out.Bounds = bounds;
            return nullptr;
        }
    } // namespace

    bool LoadAssetPreviewReloadModel(NorvesLib::Core::Rendering::RenderResources& resources,
                                     const NorvesLib::Core::Container::String& attemptDirectory,
                                     const NorvesLib::Core::Container::String& manifestPath,
                                     const NorvesLib::Core::Container::String& logicalPath,
                                     AssetPreviewReloadModelResult& out)
    {
        const auto start = std::chrono::steady_clock::now();
        out = {};
        const char* reason = LoadModelFromAttempt(resources, attemptDirectory, manifestPath, logicalPath, out);
        if (reason)
        {
            out.Reason = reason;
        }
        out.LoadMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return reason == nullptr;
    }
} // namespace Game::GameModes

#endif
