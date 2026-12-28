// 焼いた散布用インポスターのメタデータを検証し、アトラスを描画用に登録する。
#include "Rendering/LayerImpostorAsset.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetSystem.h"
#include "Asset/CookedTextureFormat.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Rendering/CookedTextureUpload.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/RenderingCoordinator.h"
#include "Text/JsonDocument.h"

#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        struct AtlasSlot
        {
            const char* FileKey;
            const char* Name;
            TextureHandle MegaMeshImpostorDesc::* Handle;
        };

        constexpr AtlasSlot AtlasSlots[] = {
            {"albedoNvtex", "albedo", &MegaMeshImpostorDesc::AlbedoAtlas},
            {"normalNvtex", "normal", &MegaMeshImpostorDesc::NormalAtlas},
            {"ormNvtex", "orm", &MegaMeshImpostorDesc::OrmAtlas},
            {"depthNvtex", "depth", &MegaMeshImpostorDesc::DepthAtlas},
        };
        constexpr size_t AtlasCount = sizeof(AtlasSlots) / sizeof(AtlasSlots[0]);

        struct AtlasResources
        {
            Container::TSharedPtr<const void> Owners[AtlasCount];
        };

        bool TryReadFiniteFloat(JsonValue value, float& outValue)
        {
            constexpr double maxFloat = std::numeric_limits<float>::max();
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || number < -maxFloat || number > maxFloat)
            {
                return false;
            }

            outValue = static_cast<float>(number);
            return true;
        }

        // 区切り文字を拒むため、名前の途中の .. は親ディレクトリを指さない。
        // Baker の命名条件に合わせ、名前全体が .. の場合だけ拒む。
        bool IsAtlasFilename(Container::AnsiStringView name)
        {
            return !name.empty() && name.compare(".") != 0 &&
                   name.find_first_of("/\\:") == name.npos &&
                   name.compare("..") != 0 && name.find('\0') == name.npos;
        }
    }

    Container::AnsiString MakeLayerImpostorMetadataPath(Container::AnsiStringView meshLogicalPath)
    {
        const size_t separator = meshLogicalPath.find_last_of("/\\");
        const size_t filenameStart = separator == meshLogicalPath.npos ? 0 : separator + 1;
        const size_t extension = meshLogicalPath.rfind('.');
        const bool bHasExtension = extension != meshLogicalPath.npos && extension > filenameStart;
        Container::AnsiString path(meshLogicalPath.substr(0, bHasExtension ? extension : meshLogicalPath.size()));
        path += ".impostor.json";
        return path;
    }

    LayerImpostorAssetStatus LoadLayerImpostorAsset(const Asset::AssetSystem& assets,
                                                   Container::AnsiStringView metadataPath,
                                                   const LayerImpostorAssetParams& params,
                                                   TextureResources& textures,
                                                   LayerImpostorAsset& outAsset)
    {
        const Container::AnsiString path(metadataPath);
        const auto fail = [&path](const char* reason)
        {
            LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s %s", path.c_str(), reason);
            return LayerImpostorAssetStatus::Failed;
        };

        const Asset::AssetFileReader reader(assets.GetLooseAssetRoot());
        Asset::AssetReadRequest request;
        request.InputPath = path;
        request.bAllowAbsolutePath = false;
        const auto metadata = reader.Read(request);
        if (metadata.Status == Asset::AssetReadStatus::FileNotFound)
        {
            return LayerImpostorAssetStatus::NotFound;
        }
        if (!metadata.Succeeded())
        {
            LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s status=%u JSON を読めません",
                          path.c_str(), static_cast<uint32_t>(metadata.Status));
            return LayerImpostorAssetStatus::Failed;
        }

        auto bytes = metadata.Blob.GetSpan();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = {bytes.data() + 3, bytes.size() - 3};
        }

        JsonDocument document;
        if (!JsonDocument::TryParseUtf8(bytes, document))
        {
            return fail("JSON を解析できません");
        }
        const auto root = document.GetRoot();
        if (!root.IsObject())
        {
            return fail("JSON の最上位がオブジェクトではありません");
        }
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsUInt32() != 1)
        {
            return fail("version が整数の 1 ではありません");
        }

        LayerImpostorAsset loaded;
        auto& desc = loaded.Desc;
        const auto& layout = root.FindMember("layout").AsString();
        if (layout == "hemi-octahedral")
        {
            desc.Layout = ImpostorOctahedralLayout::HemiOctahedral;
        }
        else if (layout == "full-octahedral")
        {
            desc.Layout = ImpostorOctahedralLayout::FullOctahedral;
        }
        else
        {
            return fail("layout の方式が不正です");
        }

        struct DimensionField
        {
            const char* Name;
            uint32_t& Value;
        };
        const DimensionField dimensions[] = {
            {"cellsX", desc.AxisCellCountX},
            {"cellsY", desc.AxisCellCountY},
            {"cellResolution", desc.CellResolution},
            {"atlasWidth", desc.AtlasWidth},
            {"atlasHeight", desc.AtlasHeight},
        };
        for (const auto& field : dimensions)
        {
            const auto value = root.FindMember(field.Name);
            const uint32_t dimension = value.IsIntegerLiteral() ? value.AsUInt32() : 0;
            if (dimension == 0)
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s field=%s 32 ビットの正の整数が必要です",
                              path.c_str(), field.Name);
                return LayerImpostorAssetStatus::Failed;
            }
            field.Value = dimension;
        }
        if (desc.AtlasWidth != static_cast<uint64_t>(desc.AxisCellCountX) * desc.CellResolution ||
            desc.AtlasHeight != static_cast<uint64_t>(desc.AxisCellCountY) * desc.CellResolution)
        {
            return fail("アトラス寸法がセル数とセル解像度の積に一致しません");
        }

        const auto center = root.FindMember("boundsCenter");
        if (!center.IsArray() || center.GetArraySize() != 3 ||
            !TryReadFiniteFloat(center.GetArrayElement(0), desc.BoundsCenter.x) ||
            !TryReadFiniteFloat(center.GetArrayElement(1), desc.BoundsCenter.y) ||
            !TryReadFiniteFloat(center.GetArrayElement(2), desc.BoundsCenter.z))
        {
            return fail("boundsCenter に float で表せる有限の数が 3 つ必要です");
        }
        if (!TryReadFiniteFloat(root.FindMember("boundsRadius"), desc.BoundsRadius) || desc.BoundsRadius <= 0.0f)
        {
            return fail("boundsRadius に float で表せる有限の正の数が必要です");
        }

        const auto files = root.FindMember("files");
        if (!files.IsObject())
        {
            return fail("files にアトラスのファイル名を持つオブジェクトが必要です");
        }
        Container::AnsiStringView filenames[AtlasCount];
        for (size_t i = 0; i < AtlasCount; ++i)
        {
            const auto& name = files.FindMember(AtlasSlots[i].FileKey).AsString();
            filenames[i] = {name.data(), name.size()};
            if (!IsAtlasFilename(filenames[i]))
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s field=files.%s 同じディレクトリ内のファイル名が必要です",
                              path.c_str(), AtlasSlots[i].FileKey);
                return LayerImpostorAssetStatus::Failed;
            }
        }

        if (!std::isfinite(params.SwitchScreenSize) || params.SwitchScreenSize <= 0.0f)
        {
            return fail("SwitchScreenSize に有限の正の値が必要です");
        }
        if (!std::isfinite(params.ShadowDistance) || params.ShadowDistance < 0.0f)
        {
            return fail("ShadowDistance に有限の 0 以上の値が必要です");
        }
        desc.SwitchScreenSize = params.SwitchScreenSize;
        desc.ShadowDistance = params.ShadowDistance;
        desc.bCastShadow = params.bCastShadow;

        const auto device = Engine::GEngine
            ? Engine::GEngine->GetRenderWorld().GetRenderingCoordinator().GetDevice()
            : nullptr;
        if (!device)
        {
            return fail("描画デバイスがありません");
        }

        const Container::AnsiStringView logicalPath(metadata.Path.GetLogicalPath());
        const size_t lastSlash = logicalPath.rfind('/');
        const auto directory = logicalPath.substr(0, lastSlash == logicalPath.npos ? 0 : lastSlash + 1);
        // ばらのファイルから読んだ JSON と同じフォルダーの論理パスで、マニフェストの NVTEX を探す。
        // 開発時の既定設定では、登録がない場合だけ同じ場所のばらの NVTEX を読む。
        Container::AnsiString directoryPath("Assets/");
        directoryPath.append(directory.data(), directory.size());

        auto resources = Container::MakeShared<AtlasResources>();
        for (size_t i = 0; i < AtlasCount; ++i)
        {
            const auto& atlas = AtlasSlots[i];
            Container::AnsiString texturePath = directoryPath;
            texturePath.append(filenames[i].data(), filenames[i].size());
            const auto resolved = assets.ResolveAsset(texturePath, Asset::AssetKind::Texture);
            if (!resolved.Succeeded())
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s texture=%s status=%u reason=%s NVTEX を読めません",
                              path.c_str(), atlas.Name, texturePath.c_str(),
                              static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
                return LayerImpostorAssetStatus::Failed;
            }

            auto parsed = Asset::ParseCookedTexture(resolved.Blob);
            if (!parsed.Succeeded())
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s texture=%s status=%u NVTEX を解析できません",
                              path.c_str(), atlas.Name, texturePath.c_str(), static_cast<uint32_t>(parsed.Status));
                return LayerImpostorAssetStatus::Failed;
            }
            auto& texture = parsed.Texture;
            if (texture.Width != desc.AtlasWidth || texture.Height != desc.AtlasHeight || texture.LayerCount != 1)
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s width=%u height=%u layers=%u "
                              "NVTEX の寸法またはレイヤー数がアトラスの記述に一致しません",
                              path.c_str(), atlas.Name, texture.Width, texture.Height, texture.LayerCount);
                return LayerImpostorAssetStatus::Failed;
            }

            if (atlas.Handle == &MegaMeshImpostorDesc::AlbedoAtlas)
            {
                // 実行時ベイクと同様に、シェーダーでアルベドの標本値をそのまま使う。
                texture.ColorSpace = Asset::CookedTextureColorSpace::Linear;
            }
            Container::String debugName = path;
            debugName += '#';
            debugName += atlas.Name;
            auto uploaded = CreateAndUploadCookedTexture(device.get(), texture, debugName);
            if (!uploaded.Succeeded())
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s status=%u テクスチャをアップロードできません",
                              path.c_str(), atlas.Name, static_cast<uint32_t>(uploaded.Status));
                return LayerImpostorAssetStatus::Failed;
            }

            const auto handle = textures.RegisterExternalTexture(std::move(uploaded.Texture), debugName);
            if (!handle.IsValid())
            {
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s テクスチャを登録できません",
                              path.c_str(), atlas.Name);
                return LayerImpostorAssetStatus::Failed;
            }
            resources->Owners[i] = textures.AdoptAnonymousTexture(handle);
            if (!resources->Owners[i])
            {
                textures.ReleaseTexture(handle);
                LOG_WARNING_F("LAYER_IMPOSTOR_ASSET path=%s atlas=%s テクスチャの所有を取得できません",
                              path.c_str(), atlas.Name);
                return LayerImpostorAssetStatus::Failed;
            }
            desc.*atlas.Handle = handle;
        }

        if (!desc.IsValid())
        {
            return fail("インポスターの登録情報が不正です");
        }

        loaded.Resources = std::move(resources);
        LOG_INFO_F("LAYER_IMPOSTOR_ASSET path=%s width=%u height=%u layout=%s インポスターを読み込みました",
                   path.c_str(), desc.AtlasWidth, desc.AtlasHeight, layout.c_str());
        outAsset = std::move(loaded);
        return LayerImpostorAssetStatus::Loaded;
    }
} // 名前空間 NorvesLib::Core::Rendering
