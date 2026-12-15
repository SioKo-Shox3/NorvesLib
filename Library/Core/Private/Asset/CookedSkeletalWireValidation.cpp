#include "Asset/CookedSkeletalWireValidation.h"
#include "Resource/SkeletalLimits.h"
#include <limits>
#include <bit>
#include <cmath>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        uint32_t ReadU32(const uint8_t* bytes)
        {
            return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
        }
        uint64_t ReadU64(const uint8_t* bytes)
        {
            return uint64_t(ReadU32(bytes)) | (uint64_t(ReadU32(bytes + 4)) << 32);
        }
        bool ValidSection(const CookedSkeletalWireSection& section, uint64_t fileSize, uint64_t headerSize)
        {
            return section.Offset >= headerSize && section.Offset % 16 == 0 && section.Offset <= fileSize && section.Size <= fileSize - section.Offset;
        }
        bool ValidExtraVertexPlacement(const CookedSkeletalWireSection& section, uint64_t stringEnd, uint64_t fileSize)
        {
            return stringEnd <= UINT64_MAX - 15 && section.Offset == ((stringEnd + 15) & ~uint64_t{15}) &&
                   section.Offset <= fileSize && section.Size == fileSize - section.Offset;
        }
        bool ValidExtraVertexSize(const CookedSkeletalWireSection& section, uint64_t vertexCount)
        {
            return vertexCount != 0 && vertexCount <= UINT64_MAX / SkeletalVertexExtraWire::RecordSize &&
                   section.Size == vertexCount * SkeletalVertexExtraWire::RecordSize;
        }
    }

    CookedSkeletalWireStatus ReadCookedSkeletalV02Submesh(Container::Span<const uint8_t> record,
        uint64_t totalVertices, Skeletal::SkeletalSubMesh& outSubmesh) noexcept
    {
        if (!record.data() || record.size() != CookedSkeletalFormatV02::SubmeshRecordSize ||
            totalVertices == 0 || totalVertices > UINT32_MAX)
        {
            return CookedSkeletalWireStatus::InvalidInput;
        }
        const auto* data = record.data();
        Skeletal::SkeletalSubMesh submesh;
        submesh.IndexStart = ReadU32(data);
        submesh.IndexCount = ReadU32(data + 4);
        submesh.VertexCount = ReadU32(data + 12);
        submesh.MaterialSlot = ReadU32(data + 16);
        const uint32_t flags = ReadU32(data + 20);
        submesh.bNoShadow = (flags & CookedSkeletalFormatV02::SubmeshFlagNoShadow) != 0;
        submesh.BoundsRadius = std::bit_cast<float>(ReadU32(data + 36));
        if (ReadU32(data + 8) != 0 || submesh.VertexCount > totalVertices ||
            (flags & ~CookedSkeletalFormatV02::SubmeshFlagNoShadow) != 0 ||
            !std::isfinite(submesh.BoundsRadius) || submesh.BoundsRadius < 0.0f)
        {
            return CookedSkeletalWireStatus::InvalidRecord;
        }
        for (size_t index = 40; index < 64; ++index)
        {
            if (data[index] != 0)
            {
                return CookedSkeletalWireStatus::InvalidRecord;
            }
        }
        for (size_t axis = 0; axis < 3; ++axis)
        {
            submesh.BoundsCenter[axis] = std::bit_cast<float>(ReadU32(data + 24 + axis * 4));
            if (!std::isfinite(submesh.BoundsCenter[axis]))
            {
                return CookedSkeletalWireStatus::InvalidRecord;
            }
        }
        outSubmesh = submesh;
        return CookedSkeletalWireStatus::Success;
    }

    CookedSkeletalWireStatus ResolveCookedSkeletalWireProfile(uint16_t major, uint16_t minor,
        uint32_t headerSize, CookedSkeletalWireProfile& outProfile) noexcept
    {
        if (major != 0 || minor > 2)
        {
            return CookedSkeletalWireStatus::UnsupportedVersion;
        }
        const uint32_t expected = minor == 2 ? CookedSkeletalFormatV02::HeaderSize : CookedSkeletalFormatV0::HeaderSize;
        if (headerSize != expected)
        {
            return CookedSkeletalWireStatus::InvalidHeaderSize;
        }
        outProfile = {minor, expected, minor == 2, minor == 2};
        return CookedSkeletalWireStatus::Success;
    }

    CookedSkeletalWireStatus ValidateCookedSkeletalWireCounts(uint16_t minor, const CookedSkeletalWireCounts& counts) noexcept
    {
        if (minor > 2)
        {
            return CookedSkeletalWireStatus::UnsupportedVersion;
        }
        const uint64_t all[] = {counts.Vertices, counts.Indices, counts.Joints, counts.Clips, counts.Channels, counts.Samples};
        for (const auto value : all)
        {
            if (value == 0 || value > UINT32_MAX)
            {
                return CookedSkeletalWireStatus::InvalidCount;
            }
        }
        if (counts.Indices % 3 != 0 || counts.Joints > Skeletal::LegacyMaximumJointCount ||
            counts.Clips > counts.Channels || counts.Channels > counts.Samples || (minor < 2 && counts.Clips != 1))
        {
            return CookedSkeletalWireStatus::InvalidCount;
        }
        if (minor == 2)
        {
            if (counts.Submeshes == 0 || counts.Submeshes > Skeletal::MaximumSubmeshCount ||
                counts.MaterialSlots == 0 || counts.MaterialSlots > Skeletal::MaximumMaterialSlotCount || counts.Submeshes > counts.Indices / 3)
            {
                return CookedSkeletalWireStatus::InvalidCount;
            }
        }
        else if (counts.Submeshes != 0 || counts.MaterialSlots != 0)
        {
            return CookedSkeletalWireStatus::InvalidCount;
        }
        return CookedSkeletalWireStatus::Success;
    }

    CookedSkeletalWireStatus ValidateCookedSkeletalWireSections(uint16_t minor, uint64_t fileSize,
        Container::Span<const CookedSkeletalWireSection> sections, const CookedSkeletalWireCounts& counts) noexcept
    {
        const auto status = ValidateCookedSkeletalWireCounts(minor, counts);
        if (status != CookedSkeletalWireStatus::Success)
        {
            return status;
        }
        const uint64_t headerSize = minor == 2 ? CookedSkeletalFormatV02::HeaderSize : CookedSkeletalFormatV0::HeaderSize;
        const size_t sectionCount = minor == 2 ? 9 : 7; // string までの節数
        const bool bHasExtraVertex = minor == 2 && sections.size() == sectionCount + 1;
        if (!sections.data() || (!bHasExtraVertex && sections.size() != sectionCount))
        {
            return CookedSkeletalWireStatus::InvalidInput;
        }
        if (fileSize < headerSize)
        {
            return CookedSkeletalWireStatus::InvalidSectionRange;
        }
        // 各数量は先行検査済みu32なので、u64積のoverflowは起きない。
        const uint64_t sizes[] = {counts.Vertices * 64, counts.Indices * 4, counts.Joints * 80,
            counts.Clips * 32, counts.Channels * 32, counts.Samples * 32, counts.Submeshes * 64, counts.MaterialSlots * 64};
        uint64_t expectedOffset = headerSize;
        for (size_t index = 0; index < sectionCount; ++index)
        {
            const auto& section = sections[index];
            if (section.Offset != expectedOffset || !ValidSection(section, fileSize, headerSize) ||
                (index + 1 < sectionCount && section.Size != sizes[index]))
            {
                return CookedSkeletalWireStatus::InvalidSectionRange;
            }
            const uint64_t end = section.Offset + section.Size; // ValidSectionでfileSize内と確認済み。
            if (index + 1 == sectionCount)
            {
                if (bHasExtraVertex)
                {
                    const auto& extra = sections[sectionCount];
                    if (!ValidExtraVertexPlacement(extra, end, fileSize))
                    {
                        return CookedSkeletalWireStatus::InvalidSectionRange;
                    }
                    if (!ValidExtraVertexSize(extra, counts.Vertices))
                    {
                        return CookedSkeletalWireStatus::UnsupportedExtraVertex;
                    }
                }
                else if (end != fileSize)
                {
                    return CookedSkeletalWireStatus::InvalidSectionRange;
                }
            }
            else
            {
                if (end > UINT64_MAX - 15)
                {
                    return CookedSkeletalWireStatus::InvalidSectionRange;
                }
                expectedOffset = (end + 15) & ~uint64_t{15};
            }
        }
        return CookedSkeletalWireStatus::Success;
    }

    CookedSkeletalWireStatus ReadCookedSkeletalV02Extension(Container::Span<const uint8_t> blob,
        CookedSkeletalV02Extension& outExtension) noexcept
    {
        if (!blob.data() || blob.size() < CookedSkeletalFormatV02::HeaderSize)
        {
            return CookedSkeletalWireStatus::InvalidInput;
        }
        const uint64_t fileSize = blob.size();
        const auto* bytes = blob.data() + CookedSkeletalFormatV0::HeaderSize;
        if (ReadU32(bytes) != CookedSkeletalFormatV02::SubmeshRecordSize || ReadU32(bytes + 4) != CookedSkeletalFormatV02::MaterialSlotRecordSize)
        {
            return CookedSkeletalWireStatus::InvalidRecordSize;
        }
        CookedSkeletalV02Extension result;
        namespace Offset = CookedSkeletalFormatV02::HeaderOffset;
        const uint64_t extraOffset = ReadU64(blob.data() + Offset::ExtraVertexOffset);
        const uint32_t recordSize = ReadU32(blob.data() + Offset::ExtraVertexRecordSize);
        const uint32_t flags = ReadU32(blob.data() + Offset::ExtraVertexFlags);
        if (extraOffset != 0 || recordSize != 0 || flags != 0)
        {
            if (extraOffset == 0 || recordSize != SkeletalVertexExtraWire::RecordSize ||
                flags == 0 || (flags & ~SkeletalVertexExtraWire::KnownFlags) != 0)
            {
                return CookedSkeletalWireStatus::UnsupportedExtraVertex;
            }
            namespace BaseOffset = CookedSkeletalFormatV0::HeaderOffset;
            const uint32_t vertexCount = ReadU32(blob.data() + BaseOffset::VertexCount);
            const CookedSkeletalWireSection strings{ReadU64(blob.data() + BaseOffset::StringOffset),
                                                    ReadU64(blob.data() + BaseOffset::StringSize)};
            if (!ValidSection(strings, fileSize, CookedSkeletalFormatV02::HeaderSize) || extraOffset > fileSize)
            {
                return CookedSkeletalWireStatus::InvalidSectionRange;
            }
            const uint64_t stringEnd = strings.Offset + strings.Size;
            result.ExtraVertex = {extraOffset, fileSize - extraOffset};
            if (!ValidExtraVertexPlacement(result.ExtraVertex, stringEnd, fileSize))
            {
                return CookedSkeletalWireStatus::InvalidSectionRange;
            }
            for (uint64_t i = stringEnd; i < extraOffset; ++i)
            {
                if (blob[i] != 0)
                {
                    return CookedSkeletalWireStatus::InvalidSectionRange;
                }
            }
            if (!ValidExtraVertexSize(result.ExtraVertex, vertexCount))
            {
                return CookedSkeletalWireStatus::UnsupportedExtraVertex;
            }
            result.ExtraVertexFlags = flags;
        }
        result.Submeshes = {ReadU64(bytes + 8), ReadU64(bytes + 16)};
        result.MaterialSlots = {ReadU64(bytes + 24), ReadU64(bytes + 32)};
        result.SubmeshCount = ReadU32(bytes + 40);
        result.MaterialSlotCount = ReadU32(bytes + 44);
        if (result.SubmeshCount == 0 || result.SubmeshCount > Skeletal::MaximumSubmeshCount ||
            result.MaterialSlotCount == 0 || result.MaterialSlotCount > Skeletal::MaximumMaterialSlotCount)
        {
            return CookedSkeletalWireStatus::InvalidCount;
        }
        if (!ValidSection(result.Submeshes, fileSize, CookedSkeletalFormatV02::HeaderSize) ||
            !ValidSection(result.MaterialSlots, fileSize, CookedSkeletalFormatV02::HeaderSize) ||
            result.Submeshes.Size != uint64_t(result.SubmeshCount) * 64 ||
            result.MaterialSlots.Size != uint64_t(result.MaterialSlotCount) * 64 ||
            result.MaterialSlots.Offset != result.Submeshes.Offset + result.Submeshes.Size)
        {
            return CookedSkeletalWireStatus::InvalidSectionRange;
        }
        outExtension = result;
        return CookedSkeletalWireStatus::Success;
    }

    CookedSkeletalWireStatus TryComputeCookedSkeletalWireHash(uint16_t major, uint16_t minor, uint32_t headerSize,
        Container::Span<const uint8_t> blob, uint64_t& outHash) noexcept
    {
        CookedSkeletalWireProfile profile;
        const auto status = ResolveCookedSkeletalWireProfile(major, minor, headerSize, profile);
        if (status != CookedSkeletalWireStatus::Success)
        {
            return status;
        }
        if (!blob.data() || blob.size() < profile.HeaderSize)
        {
            return CookedSkeletalWireStatus::InvalidInput;
        }
        const uint8_t* payload = blob.data() + profile.HeaderSize;
        const size_t size = blob.size() - profile.HeaderSize;
        if (minor == 0)
        {
            outHash = ComputeCookedSkeletalPayloadHash(payload, size);
        }
        else if (minor == 1)
        {
            outHash = ComputeCookedSkeletalV01Hash(blob.data() + 192, payload, size);
        }
        else
        {
            outHash = ComputeCookedSkeletalV02Hash(blob.data() + 192, blob.data() + 256, payload, size);
        }
        return CookedSkeletalWireStatus::Success;
    }
} // namespace NorvesLib::Core::Asset
