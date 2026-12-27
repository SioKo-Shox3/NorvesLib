#include "Asset/CookedFurMaterialFormat.h"

#include <bit>
#include <cstring>
#include <limits>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedFurMaterialFormatV0;

        template <typename UInt>
        void WriteLe(uint8_t* data, size_t offset, UInt value) noexcept
        {
            for (size_t i = 0; i < sizeof(UInt); ++i)
            {
                data[offset + i] = static_cast<uint8_t>(value >> (i * 8));
            }
        }

        void WriteFloat(uint8_t* data, size_t offset, float value) noexcept
        {
            WriteLe(data, offset, std::bit_cast<uint32_t>(value));
        }

        void WriteParams(uint8_t* data, const Rendering::FurParams& params)
        {
            WriteLe(data, ParamsOffset::LayerCount, params.LayerCount);
            WriteFloat(data, ParamsOffset::MaxLengthMeters, params.MaxLengthMeters);
            WriteFloat(data, ParamsOffset::LengthScale, params.LengthScale);
            WriteFloat(data, ParamsOffset::StrandDensity, params.StrandDensity);
            WriteFloat(data, ParamsOffset::ClumpSize, params.ClumpSize);
            WriteFloat(data, ParamsOffset::ClumpStrength, params.ClumpStrength);
            WriteFloat(data, ParamsOffset::RootRadius, params.RootRadius);
            WriteFloat(data, ParamsOffset::TipRadius, params.TipRadius);
            WriteFloat(data, ParamsOffset::ThicknessExponent, params.ThicknessExponent);
            for (size_t i = 0; i < 3; ++i)
            {
                WriteFloat(data, ParamsOffset::UndercoatColor + i * sizeof(float), params.UndercoatColor[i]);
            }
            WriteFloat(data, ParamsOffset::UndercoatAlbedoMix, params.UndercoatAlbedoMix);
            WriteFloat(data, ParamsOffset::AoRoot, params.AoRoot);
            WriteFloat(data, ParamsOffset::AoExponent, params.AoExponent);
            WriteFloat(data, ParamsOffset::Tilt, params.Tilt);
            WriteLe(data, ParamsOffset::LodLevelCount, params.LodLevelCount);
            for (uint32_t i = 0; i < params.LodLevelCount; ++i)
            {
                uint8_t* level = data + ParamsOffset::LodLevels + i * LodLevelSize;
                WriteFloat(level, LodLevelOffset::StartDistanceMeters, params.LodLevels[i].StartDistanceMeters);
                WriteLe(level, LodLevelOffset::LayerCount, params.LodLevels[i].LayerCount);
            }
            WriteFloat(data, ParamsOffset::WetDarken, params.WetDarken);
            WriteFloat(data, ParamsOffset::WetDesaturate, params.WetDesaturate);
            WriteFloat(data, ParamsOffset::WetRoughness, params.WetRoughness);
            WriteFloat(data, ParamsOffset::WetGloss, params.WetGloss);
            WriteFloat(data, ParamsOffset::WetLengthCollapse, params.WetLengthCollapse);
            WriteFloat(data, ParamsOffset::WetThicken, params.WetThicken);
            WriteFloat(data, ParamsOffset::WetClump, params.WetClump);
            WriteFloat(data, ParamsOffset::WetSag, params.WetSag);
            WriteFloat(data, ParamsOffset::WindResponse, params.WindResponse);
        }

        void WriteRegion(uint8_t* data, const Rendering::FurRegion& region)
        {
            WriteFloat(data, RegionRecordOffset::RootDarkness, region.RootDarkness);
            WriteFloat(data, RegionRecordOffset::TipBrightness, region.TipBrightness);
            WriteFloat(data, RegionRecordOffset::LengthScale, region.LengthScale);
            WriteFloat(data, RegionRecordOffset::ThicknessScale, region.ThicknessScale);
            WriteFloat(data, RegionRecordOffset::WetSusceptibility, region.WetSusceptibility);
            WriteFloat(data, RegionRecordOffset::PrimaryShift, region.PrimaryShift);
            WriteFloat(data, RegionRecordOffset::SecondaryShift, region.SecondaryShift);
            WriteFloat(data, RegionRecordOffset::PrimaryExponent, region.PrimaryExponent);
            WriteFloat(data, RegionRecordOffset::SecondaryExponent, region.SecondaryExponent);
        }
    } // namespace

    CookedFurMaterialWriteStatus WriteCookedFurMaterial(const FurMaterialDesc& desc,
                                                      Container::VariableArray<uint8_t>& outBytes)
    {
        using namespace CookedFurMaterialFormatV0;
        using Status = CookedFurMaterialWriteStatus;

        outBytes.clear();
        if (!IsValidFurMaterialValues(desc))
        {
            return Status::InvalidMaterialValues;
        }

        uint32_t stringSize = 0;
        for (const auto& texture : desc.Textures)
        {
            const auto& path = texture.LogicalPath;
            if (path.empty())
            {
                if (texture.CookedHash != 0)
                {
                    return Status::InvalidTexturePath;
                }
                continue;
            }
            if (path.size() > (std::numeric_limits<uint32_t>::max)() - stringSize)
            {
                return Status::TooLarge;
            }
            if (!IsValidTexturePath(path))
            {
                return Status::InvalidTexturePath;
            }
            if (texture.CookedHash == 0)
            {
                return Status::MissingTextureHash;
            }
            stringSize += static_cast<uint32_t>(path.size());
        }

        const uint32_t textureOffset = GetTextureTableOffset(desc.RegionCount);
        const uint32_t stringOffset = GetStringTableOffset(desc.RegionCount);
        const uint64_t fileSize = static_cast<uint64_t>(stringOffset) + stringSize;
        if (fileSize > outBytes.max_size())
        {
            return Status::TooLarge;
        }

        // 予約欄、未使用の距離段、参照のないスロットのパスとハッシュは 0 のままにする。
        outBytes.resize(static_cast<size_t>(fileSize), 0);
        uint8_t* data = outBytes.data();
        std::memcpy(data + HeaderOffset::Magic, Magic, MagicSize);
        WriteLe(data, HeaderOffset::HeaderSize, HeaderSize);
        WriteLe(data, HeaderOffset::VersionMajor, VersionMajor);
        WriteLe(data, HeaderOffset::VersionMinor, VersionMinor);
        WriteLe(data, HeaderOffset::EndianMarker, EndianMarker);
        WriteLe(data, HeaderOffset::MaterialClass, MaterialClass);
        WriteLe(data, HeaderOffset::FileSize, fileSize);
        WriteLe(data, HeaderOffset::ParamsOffset, HeaderSize);
        WriteLe(data, HeaderOffset::ParamsSize, ParamsSize);
        WriteLe(data, HeaderOffset::RegionTableOffset, RegionTableOffset);
        WriteLe(data, HeaderOffset::RegionCount, desc.RegionCount);
        WriteLe(data, HeaderOffset::RegionRecordSize, RegionRecordSize);
        WriteLe(data, HeaderOffset::TextureTableOffset, textureOffset);
        WriteLe(data, HeaderOffset::TextureCount, TextureCount);
        WriteLe(data, HeaderOffset::TextureRecordSize, TextureRecordSize);
        WriteLe(data, HeaderOffset::StringTableOffset, stringOffset);
        WriteLe(data, HeaderOffset::StringTableSize, stringSize);

        WriteParams(data + HeaderSize, desc.Params);
        for (uint32_t i = 0; i < desc.RegionCount; ++i)
        {
            WriteRegion(data + RegionTableOffset + i * RegionRecordSize, desc.Regions[i]);
        }
        uint32_t pathOffset = 0;
        for (uint32_t i = 0; i < TextureCount; ++i)
        {
            uint8_t* record = data + textureOffset + i * TextureRecordSize;
            WriteLe(record, TextureRecordOffset::Slot, i);
            const auto& texture = desc.Textures[i];
            const auto& path = texture.LogicalPath;
            if (!path.empty())
            {
                const uint32_t length = static_cast<uint32_t>(path.size());
                WriteLe(record, TextureRecordOffset::PathOffset, pathOffset);
                WriteLe(record, TextureRecordOffset::PathLength, length);
                WriteLe(record, TextureRecordOffset::CookedHash, texture.CookedHash);
                std::memcpy(data + stringOffset + pathOffset, path.data(), length);
                pathOffset += length;
            }
        }
        WriteLe(data, HeaderOffset::PayloadHash, ComputeAssetPackagePayloadHash(data + HeaderSize, outBytes.size() - HeaderSize));
        return Status::Success;
    }
} // namespace NorvesLib::Core::Asset
