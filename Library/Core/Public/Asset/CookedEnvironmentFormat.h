// 正距円筒図法の環境マップを構成する 3 枚のテクスチャと読み込み結果を定義する。
#pragma once

#include "Asset/AssetManifest.h"
#include "Asset/CookedTextureFormat.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;

    namespace CookedEnvironmentFormatV0
    {
        inline constexpr const char* ManifestFormat = "nvenv.v0.equirect";
        inline constexpr const char* EntryTypeText = "Tex0";
        inline constexpr AssetPackageFourCC PackageEntryType = MakeAssetPackageFourCC('T', 'e', 'x', '0');
        inline constexpr const char* DiffuseSuffix = ".diffuse";
        inline constexpr const char* PrefilterSuffix = ".prefilter";
    }

    struct CookedEnvironmentData
    {
        AssetEnvironmentMetadata Metadata;
        CookedTextureData Radiance;  // 原画。BC6H
        CookedTextureData Diffuse;   // 拡散照度。RGBA16F
        CookedTextureData Prefilter; // 鏡面のプリフィルタ。RGBA16F
    };

    enum class CookedEnvironmentLoadStatus : uint8_t
    {
        Success,
        InvalidPath,
        NotCooked,
        InvalidManifest,
        EntryNotRegistered,
        FormatMismatch,
        MetadataMismatch,
        PackageFailed,
        ParseFailed
    };

    struct CookedEnvironmentLoadResult
    {
        CookedEnvironmentLoadStatus Status = CookedEnvironmentLoadStatus::InvalidPath;
        Container::AnsiString Reason; // 失敗の理由。Success と NotCooked では空。
        CookedEnvironmentData Environment;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedEnvironmentLoadStatus::Success;
        }
    };

    [[nodiscard]] CookedEnvironmentLoadResult LoadCookedEnvironment(
        const AssetSystem& assets, Container::AnsiStringView logicalPath,
        float expectedLuminanceScaleNits, uint32_t expectedIblVersion,
        Container::AnsiStringView variant = AssetManifest::DefaultVariant);
} // namespace NorvesLib::Core::Asset
