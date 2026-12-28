// 環境マップの原画・拡散照度・鏡面のプリフィルタを同じパッケージから読み込む。
#include "Asset/CookedEnvironmentFormat.h"

#include "Asset/AssetSystem.h"

#include <cstdio>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        Container::AnsiString DescribeMetadataMismatch(const AssetCookedReference& reference,
                                                        const AssetEnvironmentMetadata& expected)
        {
            const auto& actual = reference.EnvironmentMetadata;
            char values[256];
            std::snprintf(values, sizeof(values),
                          "の環境照明の設定が一致しません。輝度倍率は %.9g（期待値 %.9g）、版は %u（期待値 %u）です。",
                          actual.LuminanceScaleNits, expected.LuminanceScaleNits, actual.IblVersion, expected.IblVersion);
            return reference.LogicalPath + values;
        }
    }

    CookedEnvironmentLoadResult LoadCookedEnvironment(
        const AssetSystem& assets, Container::AnsiStringView logicalPath,
        float expectedLuminanceScaleNits, uint32_t expectedIblVersion, Container::AnsiStringView variant)
    {
        using Status = CookedEnvironmentLoadStatus;
        using namespace CookedEnvironmentFormatV0;

        const auto radiance = assets.FindCookedVariant(logicalPath, AssetKind::Environment, variant);
        if (radiance.ShouldUseLooseFallback())
        {
            return {.Status = Status::NotCooked};
        }
        if (radiance.Status == AssetManifestResolveStatus::InvalidRequest)
        {
            return {.Status = Status::InvalidPath, .Reason = "環境マップの論理パスまたはバリアントが不正です。"};
        }
        if (!radiance.ShouldUseCooked())
        {
            return {.Status = Status::InvalidManifest, .Reason = "環境マップのマニフェストが不正です。"};
        }

        const auto& source = radiance.Reference;
        const auto diffuse = assets.FindCookedVariant(source.LogicalPath + DiffuseSuffix, AssetKind::Environment, variant);
        if (!diffuse.ShouldUseCooked())
        {
            return {.Status = Status::EntryNotRegistered,
                    .Reason = source.LogicalPath + DiffuseSuffix + " がマニフェストに登録されていません。"};
        }
        const auto prefilter = assets.FindCookedVariant(source.LogicalPath + PrefilterSuffix, AssetKind::Environment, variant);
        if (!prefilter.ShouldUseCooked())
        {
            return {.Status = Status::EntryNotRegistered,
                    .Reason = source.LogicalPath + PrefilterSuffix + " がマニフェストに登録されていません。"};
        }

        CookedEnvironmentData environment;
        struct Entry
        {
            const AssetCookedReference& Reference;
            CookedTexturePixelFormat PixelFormat;
            CookedTextureData& Texture;
        };
        const Entry entries[] =
        {
            {source, CookedTexturePixelFormat::BC6H, environment.Radiance},
            {diffuse.Reference, CookedTexturePixelFormat::RGBA16F, environment.Diffuse},
            {prefilter.Reference, CookedTexturePixelFormat::RGBA16F, environment.Prefilter}
        };

        // パッケージを開く前に、3 行とも同じ原画と照明設定に対応することを確かめる。
        const AssetEnvironmentMetadata expected{expectedLuminanceScaleNits, expectedIblVersion};
        for (const auto& entry : entries)
        {
            const auto& reference = entry.Reference;
            if (reference.Format != ManifestFormat || reference.EntryType != PackageEntryType || reference.CookedVersion != 0)
            {
                return {.Status = Status::FormatMismatch,
                        .Reason = reference.LogicalPath + " の形式、エントリ種別または版が環境マップの仕様と一致しません。"};
            }
            if (reference.CookedPackage != source.CookedPackage || reference.SourceHash != source.SourceHash)
            {
                return {.Status = Status::MetadataMismatch,
                        .Reason = reference.LogicalPath + " のパッケージまたは元ファイルのハッシュが原画の登録内容と異なります。"};
            }
            if (!reference.bHasEnvironmentMetadata)
            {
                return {.Status = Status::MetadataMismatch,
                        .Reason = reference.LogicalPath + " に環境のメタデータがありません。"};
            }
            if (reference.EnvironmentMetadata != expected)
            {
                return {.Status = Status::MetadataMismatch, .Reason = DescribeMetadataMismatch(reference, expected)};
            }
        }

        for (const auto& entry : entries)
        {
            const auto& reference = entry.Reference;
            auto opened = assets.OpenCookedEntry(reference);
            if (!opened.Succeeded())
            {
                return {.Status = Status::PackageFailed,
                        .Reason = "パッケージのエントリ「" + reference.EntryName + "」を読み込めません。" + opened.Reason};
            }
            auto parsed = ParseCookedTexture(std::move(opened.Blob));
            if (!parsed.Succeeded())
            {
                return {.Status = Status::ParseFailed,
                        .Reason = reference.LogicalPath + " を NVTEX として解析できません。"};
            }
            const auto& texture = parsed.Texture;
            if (texture.PixelFormat != entry.PixelFormat || texture.ColorSpace != CookedTextureColorSpace::Linear ||
                texture.LayerCount != 1)
            {
                return {.Status = Status::FormatMismatch,
                        .Reason = reference.LogicalPath + " の画素形式、色空間またはレイヤー数が環境マップの仕様と一致しません。"};
            }
            entry.Texture = std::move(parsed.Texture);
        }

        environment.Metadata = source.EnvironmentMetadata;
        return {.Status = Status::Success, .Environment = std::move(environment)};
    }
} // namespace NorvesLib::Core::Asset
