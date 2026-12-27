#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetPath.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Rendering/FurTypes.h"

#include <cstddef>
#include <cstdint>

// ファーの材質と cook 済み形式 NVMAT v0 の読み書き。
namespace NorvesLib::Core::Asset
{
    enum class FurMaterialTextureSlot : uint32_t
    {
        Albedo = 0,
        Normal = 1,
        Length = 2,
        Flow = 3,
        DensityClump = 4,
        Region = 5,
    };

    inline constexpr uint32_t FurMaterialTextureSlotCount = 6;

    struct FurMaterialTextureReference
    {
        Container::AnsiString LogicalPath; // 正規化済みの論理パス。空なら参照なし。
        uint64_t CookedHash = 0; // cook 済みのテクスチャを参照するときだけ設定する。
    };

    struct FurMaterialDesc
    {
        Rendering::FurParams Params;
        Rendering::FurRegion Regions[Rendering::FurMaxRegionCount];
        uint32_t RegionCount = 0;
        FurMaterialTextureReference Textures[FurMaterialTextureSlotCount];
    };

    // テクスチャの参照を除き、描画時と同じ条件で値を検査する。
    [[nodiscard]] bool IsValidFurMaterialValues(const FurMaterialDesc& desc);

    namespace CookedFurMaterialFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'M', 'A', 'T', 'v', '0', 0};
        inline constexpr size_t MagicSize = sizeof(Magic);
        inline constexpr uint16_t VersionMajor = 0;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t MaterialClass = 1;
        inline constexpr uint32_t HeaderSize = 96;
        inline constexpr uint32_t ParamsSize = 160;
        inline constexpr uint32_t LodLevelSize = 8;
        inline constexpr uint32_t RegionRecordSize = 48;
        inline constexpr uint32_t TextureRecordSize = 32;
        inline constexpr uint32_t TextureCount = FurMaterialTextureSlotCount;
        inline constexpr AssetPackageFourCC PackageEntryType = MakeAssetPackageFourCC('M', 'a', 't', '0');
        inline constexpr const char* ManifestFormat = "nvmat.v0.fur";

        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t HeaderSize = 8;
            inline constexpr size_t VersionMajor = 12;
            inline constexpr size_t VersionMinor = 14;
            inline constexpr size_t EndianMarker = 16;
            inline constexpr size_t MaterialClass = 20;
            inline constexpr size_t FileSize = 24;
            inline constexpr size_t PayloadHash = 32;
            inline constexpr size_t ParamsOffset = 40;
            inline constexpr size_t ParamsSize = 44;
            inline constexpr size_t RegionTableOffset = 48;
            inline constexpr size_t RegionCount = 52;
            inline constexpr size_t RegionRecordSize = 56;
            inline constexpr size_t TextureTableOffset = 60;
            inline constexpr size_t TextureCount = 64;
            inline constexpr size_t TextureRecordSize = 68;
            inline constexpr size_t StringTableOffset = 72;
            inline constexpr size_t StringTableSize = 76;
            inline constexpr size_t Reserved0 = 80;
            inline constexpr size_t Reserved1 = 88;
        }

        namespace ParamsOffset
        {
            inline constexpr size_t LayerCount = 0;
            inline constexpr size_t MaxLengthMeters = 4;
            inline constexpr size_t LengthScale = 8;
            inline constexpr size_t StrandDensity = 12;
            inline constexpr size_t ClumpSize = 16;
            inline constexpr size_t ClumpStrength = 20;
            inline constexpr size_t RootRadius = 24;
            inline constexpr size_t TipRadius = 28;
            inline constexpr size_t ThicknessExponent = 32;
            inline constexpr size_t UndercoatColor = 36;
            inline constexpr size_t UndercoatAlbedoMix = 48;
            inline constexpr size_t AoRoot = 52;
            inline constexpr size_t AoExponent = 56;
            inline constexpr size_t Tilt = 60;
            inline constexpr size_t LodLevelCount = 64;
            inline constexpr size_t LodLevels = 68;
            inline constexpr size_t WetDarken = 100;
            inline constexpr size_t WetDesaturate = 104;
            inline constexpr size_t WetRoughness = 108;
            inline constexpr size_t WetGloss = 112;
            inline constexpr size_t WetLengthCollapse = 116;
            inline constexpr size_t WetThicken = 120;
            inline constexpr size_t WetClump = 124;
            inline constexpr size_t WetSag = 128;
            inline constexpr size_t WindResponse = 132;
            inline constexpr size_t Reserved = 136;
        }

        namespace LodLevelOffset
        {
            inline constexpr size_t StartDistanceMeters = 0;
            inline constexpr size_t LayerCount = 4;
        }

        namespace RegionRecordOffset
        {
            inline constexpr size_t RootDarkness = 0;
            inline constexpr size_t TipBrightness = 4;
            inline constexpr size_t LengthScale = 8;
            inline constexpr size_t ThicknessScale = 12;
            inline constexpr size_t WetSusceptibility = 16;
            inline constexpr size_t PrimaryShift = 20;
            inline constexpr size_t SecondaryShift = 24;
            inline constexpr size_t PrimaryExponent = 28;
            inline constexpr size_t SecondaryExponent = 32;
            inline constexpr size_t Reserved = 36;
        }

        namespace TextureRecordOffset
        {
            inline constexpr size_t Slot = 0;
            inline constexpr size_t Reserved0 = 4;
            inline constexpr size_t PathOffset = 8;
            inline constexpr size_t PathLength = 12;
            inline constexpr size_t CookedHash = 16;
            inline constexpr size_t Reserved1 = 24;
        }

        static_assert(MagicSize == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::Reserved1 + 8 == HeaderSize);
        static_assert(ParamsOffset::LodLevels + Rendering::FurMaxLodLevelCount * LodLevelSize == ParamsOffset::WetDarken);
        static_assert(ParamsOffset::Reserved + 24 == ParamsSize);
        static_assert(LodLevelOffset::LayerCount + 4 == LodLevelSize);
        static_assert(RegionRecordOffset::Reserved + 12 == RegionRecordSize);
        static_assert(TextureRecordOffset::Reserved1 + 8 == TextureRecordSize);
        static_assert(Rendering::FurMaxRegionCount == 8 && TextureCount == 6);

        // 領域数を検査した後に、隙間のない各表の先頭を求める。
        inline constexpr uint32_t RegionTableOffset = HeaderSize + ParamsSize;

        [[nodiscard]] constexpr uint32_t GetTextureTableOffset(uint32_t regionCount) noexcept
        {
            return RegionTableOffset + regionCount * RegionRecordSize;
        }

        [[nodiscard]] constexpr uint32_t GetStringTableOffset(uint32_t regionCount) noexcept
        {
            return GetTextureTableOffset(regionCount) + TextureCount * TextureRecordSize;
        }

        [[nodiscard]] inline bool IsValidTexturePath(Container::AnsiStringView path)
        {
            for (char byte : path)
            {
                if (byte < 0x20 || byte > 0x7e)
                {
                    return false;
                }
            }
            const auto normalized = AssetPath::Normalize(path);
            return normalized.HasLogicalPath() && Container::AnsiStringView(normalized.GetLogicalPath()) == path;
        }
    } // namespace CookedFurMaterialFormatV0

    enum class CookedFurMaterialParseStatus : uint8_t
    {
        Success,
        InvalidBlob,
        TruncatedHeader,
        BadMagic,
        UnsupportedVersion,
        EndianMismatch,
        HeaderSizeMismatch,
        UnsupportedMaterialClass,
        FileSizeMismatch,
        ReservedFieldNonZero,
        SectionOutOfRange,
        PayloadHashMismatch,
        InvalidMaterialValues,
        InvalidTextureRecord,
        PathOutOfRange,
        InvalidStringTable,
    };

    struct CookedFurMaterialParseResult
    {
        CookedFurMaterialParseStatus Status = CookedFurMaterialParseStatus::InvalidBlob;
        FurMaterialDesc Material;
        uint64_t PayloadHash = 0;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedFurMaterialParseStatus::Success;
        }
    };

    [[nodiscard]] CookedFurMaterialParseResult ParseCookedFurMaterial(AssetBlob sourceBlob);
    [[nodiscard]] const char* GetCookedFurMaterialParseStatusName(CookedFurMaterialParseStatus status) noexcept;

    enum class CookedFurMaterialWriteStatus : uint8_t
    {
        Success,
        InvalidMaterialValues,
        InvalidTexturePath,
        MissingTextureHash,
        TooLarge,
    };

    // 失敗時は outBytes を空にする。
    [[nodiscard]] CookedFurMaterialWriteStatus WriteCookedFurMaterial(const FurMaterialDesc& desc,
                                                                    Container::VariableArray<uint8_t>& outBytes);
} // namespace NorvesLib::Core::Asset
