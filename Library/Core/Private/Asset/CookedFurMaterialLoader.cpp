#include "Asset/CookedFurMaterialFormat.h"

#include <bit>
#include <cstring>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedFurMaterialFormatV0;
        using Status = CookedFurMaterialParseStatus;

        uint16_t ReadLe16(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8));
        }

        uint32_t ReadLe32(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint32_t>(data[offset]) |
                   (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) |
                   (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        uint64_t ReadLe64(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint64_t>(ReadLe32(data, offset)) |
                   (static_cast<uint64_t>(ReadLe32(data, offset + 4)) << 32);
        }

        float ReadFloat(const uint8_t* data, size_t offset) noexcept
        {
            return std::bit_cast<float>(ReadLe32(data, offset));
        }

        bool IsZero(const uint8_t* data, size_t begin, size_t end) noexcept
        {
            for (size_t i = begin; i < end; ++i)
            {
                if (data[i] != 0)
                {
                    return false;
                }
            }
            return true;
        }

        Status ReadParams(const uint8_t* data, Rendering::FurParams& params)
        {
            if (!IsZero(data, ParamsOffset::Reserved, ParamsSize))
            {
                return Status::ReservedFieldNonZero;
            }
            params.LayerCount = ReadLe32(data, ParamsOffset::LayerCount);
            params.MaxLengthMeters = ReadFloat(data, ParamsOffset::MaxLengthMeters);
            params.LengthScale = ReadFloat(data, ParamsOffset::LengthScale);
            params.StrandDensity = ReadFloat(data, ParamsOffset::StrandDensity);
            params.ClumpSize = ReadFloat(data, ParamsOffset::ClumpSize);
            params.ClumpStrength = ReadFloat(data, ParamsOffset::ClumpStrength);
            params.RootRadius = ReadFloat(data, ParamsOffset::RootRadius);
            params.TipRadius = ReadFloat(data, ParamsOffset::TipRadius);
            params.ThicknessExponent = ReadFloat(data, ParamsOffset::ThicknessExponent);
            for (size_t i = 0; i < 3; ++i)
            {
                params.UndercoatColor[i] = ReadFloat(data, ParamsOffset::UndercoatColor + i * sizeof(float));
            }
            params.UndercoatAlbedoMix = ReadFloat(data, ParamsOffset::UndercoatAlbedoMix);
            params.AoRoot = ReadFloat(data, ParamsOffset::AoRoot);
            params.AoExponent = ReadFloat(data, ParamsOffset::AoExponent);
            params.Tilt = ReadFloat(data, ParamsOffset::Tilt);
            params.LodLevelCount = ReadLe32(data, ParamsOffset::LodLevelCount);
            for (uint32_t i = 0; i < Rendering::FurMaxLodLevelCount; ++i)
            {
                const uint8_t* level = data + ParamsOffset::LodLevels + i * LodLevelSize;
                if (i < params.LodLevelCount)
                {
                    params.LodLevels[i].StartDistanceMeters = ReadFloat(level, LodLevelOffset::StartDistanceMeters);
                    params.LodLevels[i].LayerCount = ReadLe32(level, LodLevelOffset::LayerCount);
                }
                else if (!IsZero(level, 0, LodLevelSize))
                {
                    return Status::InvalidMaterialValues;
                }
            }
            params.WetDarken = ReadFloat(data, ParamsOffset::WetDarken);
            params.WetDesaturate = ReadFloat(data, ParamsOffset::WetDesaturate);
            params.WetRoughness = ReadFloat(data, ParamsOffset::WetRoughness);
            params.WetGloss = ReadFloat(data, ParamsOffset::WetGloss);
            params.WetLengthCollapse = ReadFloat(data, ParamsOffset::WetLengthCollapse);
            params.WetThicken = ReadFloat(data, ParamsOffset::WetThicken);
            params.WetClump = ReadFloat(data, ParamsOffset::WetClump);
            params.WetSag = ReadFloat(data, ParamsOffset::WetSag);
            params.WindResponse = ReadFloat(data, ParamsOffset::WindResponse);
            return Status::Success;
        }

        void ReadRegion(const uint8_t* data, Rendering::FurRegion& region)
        {
            region.RootDarkness = ReadFloat(data, RegionRecordOffset::RootDarkness);
            region.TipBrightness = ReadFloat(data, RegionRecordOffset::TipBrightness);
            region.LengthScale = ReadFloat(data, RegionRecordOffset::LengthScale);
            region.ThicknessScale = ReadFloat(data, RegionRecordOffset::ThicknessScale);
            region.WetSusceptibility = ReadFloat(data, RegionRecordOffset::WetSusceptibility);
            region.PrimaryShift = ReadFloat(data, RegionRecordOffset::PrimaryShift);
            region.SecondaryShift = ReadFloat(data, RegionRecordOffset::SecondaryShift);
            region.PrimaryExponent = ReadFloat(data, RegionRecordOffset::PrimaryExponent);
            region.SecondaryExponent = ReadFloat(data, RegionRecordOffset::SecondaryExponent);
        }

        Status ReadTextures(const uint8_t* table, const uint8_t* strings, uint32_t stringTableSize,
                            FurMaterialDesc& material)
        {
            uint32_t nextOffset = 0;
            for (uint32_t i = 0; i < TextureCount; ++i)
            {
                const uint8_t* record = table + i * TextureRecordSize;
                if (ReadLe32(record, TextureRecordOffset::Reserved0) != 0 ||
                    ReadLe64(record, TextureRecordOffset::Reserved1) != 0)
                {
                    return Status::ReservedFieldNonZero;
                }
                if (ReadLe32(record, TextureRecordOffset::Slot) != i)
                {
                    return Status::InvalidTextureRecord;
                }

                const uint32_t offset = ReadLe32(record, TextureRecordOffset::PathOffset);
                const uint32_t length = ReadLe32(record, TextureRecordOffset::PathLength);
                const uint64_t hash = ReadLe64(record, TextureRecordOffset::CookedHash);
                if (length == 0)
                {
                    if (offset != 0 || hash != 0)
                    {
                        return Status::InvalidTextureRecord;
                    }
                    continue;
                }
                if (hash == 0)
                {
                    return Status::InvalidTextureRecord;
                }
                if (offset > stringTableSize || length > stringTableSize - offset)
                {
                    return Status::PathOutOfRange;
                }
                const Container::AnsiStringView path(reinterpret_cast<const char*>(strings + offset), length);
                if (offset != nextOffset || !IsValidTexturePath(path))
                {
                    return Status::InvalidStringTable;
                }
                material.Textures[i].LogicalPath = Container::AnsiString(path);
                material.Textures[i].CookedHash = hash;
                nextOffset = offset + length;
            }
            return nextOffset == stringTableSize ? Status::Success : Status::InvalidStringTable;
        }

        CookedFurMaterialParseResult Fail(Status status)
        {
            return {status, {}, 0};
        }
    } // namespace

    bool IsValidFurMaterialValues(const FurMaterialDesc& desc)
    {
        Rendering::FurMaterialData data;
        data.Params = desc.Params;
        data.RegionCount = desc.RegionCount;
        for (uint32_t i = 0; i < Rendering::FurMaxRegionCount; ++i)
        {
            data.Regions[i] = desc.Regions[i];
        }
        return Rendering::IsValidFurMaterialData(data);
    }

    CookedFurMaterialParseResult ParseCookedFurMaterial(AssetBlob sourceBlob)
    {
        using namespace CookedFurMaterialFormatV0;
        if (!sourceBlob.IsValid())
        {
            return Fail(Status::InvalidBlob);
        }
        const auto bytes = sourceBlob.GetSpan();
        if (bytes.size() < HeaderSize)
        {
            return Fail(Status::TruncatedHeader);
        }
        const uint8_t* data = bytes.data();
        if (std::memcmp(data + HeaderOffset::Magic, Magic, MagicSize) != 0)
        {
            return Fail(Status::BadMagic);
        }
        if (ReadLe16(data, HeaderOffset::VersionMajor) != VersionMajor ||
            ReadLe16(data, HeaderOffset::VersionMinor) != VersionMinor)
        {
            return Fail(Status::UnsupportedVersion);
        }
        if (ReadLe32(data, HeaderOffset::EndianMarker) != EndianMarker)
        {
            return Fail(Status::EndianMismatch);
        }
        if (ReadLe32(data, HeaderOffset::HeaderSize) != HeaderSize)
        {
            return Fail(Status::HeaderSizeMismatch);
        }
        if (ReadLe32(data, HeaderOffset::MaterialClass) != MaterialClass)
        {
            return Fail(Status::UnsupportedMaterialClass);
        }
        if (ReadLe64(data, HeaderOffset::FileSize) != bytes.size())
        {
            return Fail(Status::FileSizeMismatch);
        }
        if (ReadLe64(data, HeaderOffset::Reserved0) != 0 || ReadLe64(data, HeaderOffset::Reserved1) != 0)
        {
            return Fail(Status::ReservedFieldNonZero);
        }

        // 領域数だけで文字列表までの配置が決まる。残りの長さと照合してから各節を読む。
        const uint32_t regionCount = ReadLe32(data, HeaderOffset::RegionCount);
        if (regionCount > Rendering::FurMaxRegionCount)
        {
            return Fail(Status::SectionOutOfRange);
        }
        const uint32_t textureOffset = GetTextureTableOffset(regionCount);
        const uint32_t stringOffset = GetStringTableOffset(regionCount);
        const uint32_t stringSize = ReadLe32(data, HeaderOffset::StringTableSize);
        if (ReadLe32(data, HeaderOffset::ParamsOffset) != HeaderSize ||
            ReadLe32(data, HeaderOffset::ParamsSize) != ParamsSize ||
            ReadLe32(data, HeaderOffset::RegionTableOffset) != RegionTableOffset ||
            ReadLe32(data, HeaderOffset::RegionRecordSize) != RegionRecordSize ||
            ReadLe32(data, HeaderOffset::TextureTableOffset) != textureOffset ||
            ReadLe32(data, HeaderOffset::TextureCount) != TextureCount ||
            ReadLe32(data, HeaderOffset::TextureRecordSize) != TextureRecordSize ||
            ReadLe32(data, HeaderOffset::StringTableOffset) != stringOffset ||
            stringOffset > bytes.size() || stringSize != bytes.size() - stringOffset)
        {
            return Fail(Status::SectionOutOfRange);
        }
        const uint64_t payloadHash = ReadLe64(data, HeaderOffset::PayloadHash);
        if (ComputeAssetPackagePayloadHash(data + HeaderSize, bytes.size() - HeaderSize) != payloadHash)
        {
            return Fail(Status::PayloadHashMismatch);
        }

        CookedFurMaterialParseResult result;
        auto& material = result.Material;
        const Status paramsStatus = ReadParams(data + HeaderSize, material.Params);
        if (paramsStatus != Status::Success)
        {
            return Fail(paramsStatus);
        }
        material.RegionCount = regionCount;
        for (uint32_t i = 0; i < regionCount; ++i)
        {
            const uint8_t* record = data + RegionTableOffset + i * RegionRecordSize;
            if (!IsZero(record, RegionRecordOffset::Reserved, RegionRecordSize))
            {
                return Fail(Status::ReservedFieldNonZero);
            }
            ReadRegion(record, material.Regions[i]);
        }
        if (!IsValidFurMaterialValues(material))
        {
            return Fail(Status::InvalidMaterialValues);
        }
        const Status textureStatus = ReadTextures(data + textureOffset, data + stringOffset, stringSize, material);
        if (textureStatus != Status::Success)
        {
            return Fail(textureStatus);
        }
        result.Status = Status::Success;
        result.PayloadHash = payloadHash;
        return result;
    }

    const char* GetCookedFurMaterialParseStatusName(CookedFurMaterialParseStatus status) noexcept
    {
        switch (status)
        {
        case Status::Success: return "Success";
        case Status::InvalidBlob: return "InvalidBlob";
        case Status::TruncatedHeader: return "TruncatedHeader";
        case Status::BadMagic: return "BadMagic";
        case Status::UnsupportedVersion: return "UnsupportedVersion";
        case Status::EndianMismatch: return "EndianMismatch";
        case Status::HeaderSizeMismatch: return "HeaderSizeMismatch";
        case Status::UnsupportedMaterialClass: return "UnsupportedMaterialClass";
        case Status::FileSizeMismatch: return "FileSizeMismatch";
        case Status::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case Status::SectionOutOfRange: return "SectionOutOfRange";
        case Status::PayloadHashMismatch: return "PayloadHashMismatch";
        case Status::InvalidMaterialValues: return "InvalidMaterialValues";
        case Status::InvalidTextureRecord: return "InvalidTextureRecord";
        case Status::PathOutOfRange: return "PathOutOfRange";
        case Status::InvalidStringTable: return "InvalidStringTable";
        }
        return "Unknown";
    }
} // namespace NorvesLib::Core::Asset
