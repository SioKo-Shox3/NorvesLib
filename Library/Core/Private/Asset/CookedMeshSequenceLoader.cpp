// NVVAT v0 のヘッダとフレーム表を検査し、指定したフレームの頂点と三角形を復元する。
#include "Asset/CookedMeshSequenceFormat.h"

#include <bit>
#include <cstring>
#include <numeric>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedMeshSequenceFormatV0;
        using Status = CookedMeshSequenceParseStatus;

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

        void ReadFloat3(const uint8_t* data, size_t offset, float (&values)[3]) noexcept
        {
            for (size_t axis = 0; axis < 3; ++axis)
            {
                values[axis] = std::bit_cast<float>(ReadLe32(data, offset + axis * sizeof(float)));
            }
        }

        uint64_t AlignFrame(uint64_t offset) noexcept
        {
            constexpr uint64_t mask = FrameAlignment - 1;
            return (offset + mask) & ~mask;
        }

        uint64_t FrameSize(const CookedMeshSequenceFrame& frame) noexcept
        {
            // 件数がどちらも uint32_t の最大値でも、積と和は uint64_t に収まる。
            return static_cast<uint64_t>(frame.VertexCount) * VertexStride +
                   static_cast<uint64_t>(frame.TriangleCount) * TriangleStride;
        }

        Status ReadHeader(Container::Span<const uint8_t> bytes, CookedMeshSequenceInfo& info)
        {
            const uint8_t* data = bytes.data();
            if (data == nullptr || bytes.empty())
            {
                return Status::InvalidBlob;
            }
            if (bytes.size() < HeaderSize)
            {
                return Status::TruncatedHeader;
            }
            if (std::memcmp(data, Magic, sizeof(Magic)) != 0)
            {
                return Status::BadMagic;
            }
            if (ReadLe32(data, HeaderOffset::Version) != Version)
            {
                return Status::UnsupportedVersion;
            }
            if (ReadLe32(data, HeaderOffset::EndianMarker) != EndianMarker)
            {
                return Status::EndianMismatch;
            }
            if (ReadLe32(data, HeaderOffset::HeaderSize) != HeaderSize)
            {
                return Status::HeaderSizeMismatch;
            }
            if (ReadLe32(data, HeaderOffset::FrameRecordSize) != FrameRecordSize)
            {
                return Status::RecordSizeMismatch;
            }
            if (ReadLe32(data, HeaderOffset::Reserved0) != 0 || ReadLe64(data, HeaderOffset::Reserved1) != 0)
            {
                return Status::ReservedFieldNonZero;
            }
            const uint32_t flags = ReadLe32(data, HeaderOffset::Flags);
            if ((flags & ~FlagHasVelocity) != 0)
            {
                return Status::UnknownFlags;
            }
            info.bHasVelocity = (flags & FlagHasVelocity) != 0;
            const uint32_t frameCount = ReadLe32(data, HeaderOffset::FrameCount);
            if (frameCount == 0 || frameCount > MaxFrameCount)
            {
                return Status::FrameCountOutOfRange;
            }
            info.FpsNumerator = ReadLe32(data, HeaderOffset::FpsNumerator);
            info.FpsDenominator = ReadLe32(data, HeaderOffset::FpsDenominator);
            if (info.FpsNumerator == 0 || info.FpsDenominator == 0 ||
                std::gcd(info.FpsNumerator, info.FpsDenominator) != 1)
            {
                return Status::InvalidFrameRate;
            }
            info.Material = static_cast<CookedMeshSequenceMaterial>(ReadLe32(data, HeaderOffset::Material));
            if (info.Material > CookedMeshSequenceMaterial::Refraction)
            {
                return Status::UnknownMaterial;
            }

            const uint64_t tableEnd = HeaderSize + static_cast<uint64_t>(frameCount) * FrameRecordSize;
            info.FileSize = ReadLe64(data, HeaderOffset::FileSize);
            info.PayloadOffset = ReadLe64(data, HeaderOffset::PayloadOffset);
            info.PayloadSize = ReadLe64(data, HeaderOffset::PayloadSize);
            if (ReadLe64(data, HeaderOffset::FrameTableOffset) != HeaderSize ||
                info.PayloadOffset != AlignFrame(tableEnd) || info.PayloadOffset > info.FileSize ||
                info.PayloadSize != info.FileSize - info.PayloadOffset)
            {
                return Status::SectionOutOfRange;
            }
            return Status::Success;
        }

        bool IsValidRange(const float (&minimum)[3], const float (&maximum)[3], float limit) noexcept
        {
            for (size_t axis = 0; axis < 3; ++axis)
            {
                if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis]) ||
                    minimum[axis] < -limit || maximum[axis] > limit || minimum[axis] > maximum[axis])
                {
                    return false;
                }
            }
            return true;
        }

        Status ValidateFrameInfo(const CookedMeshSequenceFrame& frame, bool bHasVelocity) noexcept
        {
            if (frame.VertexCount > MaxFrameVertexCount || frame.TriangleCount > MaxFrameTriangleCount ||
                (!frame.IsEmpty() && (frame.VertexCount < 3 || frame.TriangleCount == 0)))
            {
                return Status::InvalidFrameCounts;
            }
            if (!IsValidRange(frame.BoundsMin, frame.BoundsMax, frame.IsEmpty() ? 0.0f : MaxAbsolutePosition))
            {
                return Status::InvalidBounds;
            }
            const float velocityLimit = bHasVelocity && !frame.IsEmpty() ? MaxAbsoluteVelocity : 0.0f;
            if (!IsValidRange(frame.VelocityMin, frame.VelocityMax, velocityLimit))
            {
                return Status::InvalidVelocityRange;
            }
            return Status::Success;
        }

        Status ReadFrames(const uint8_t* data, CookedMeshSequenceInfo& info, uint32_t& outFrame)
        {
            const uint32_t count = ReadLe32(data, HeaderOffset::FrameCount);
            info.Frames.reserve(count);
            uint64_t expectedOffset = info.PayloadOffset;
            uint32_t maxVertices = 0;
            uint32_t maxTriangles = 0;
            float minimum[3] = {};
            float maximum[3] = {};
            const uint8_t* record = data + HeaderSize;
            for (uint32_t i = 0; i < count; ++i, record += FrameRecordSize)
            {
                auto& frame = info.Frames.emplace_back();
                frame.Offset = ReadLe64(record, FrameRecordOffset::Offset);
                frame.Size = ReadLe64(record, FrameRecordOffset::Size);
                frame.Hash = ReadLe64(record, FrameRecordOffset::Hash);
                frame.VertexCount = ReadLe32(record, FrameRecordOffset::VertexCount);
                frame.TriangleCount = ReadLe32(record, FrameRecordOffset::TriangleCount);
                ReadFloat3(record, FrameRecordOffset::BoundsMin, frame.BoundsMin);
                ReadFloat3(record, FrameRecordOffset::BoundsMax, frame.BoundsMax);
                ReadFloat3(record, FrameRecordOffset::VelocityMin, frame.VelocityMin);
                ReadFloat3(record, FrameRecordOffset::VelocityMax, frame.VelocityMax);

                const Status status = ValidateFrameInfo(frame, info.bHasVelocity);
                if (status != Status::Success)
                {
                    outFrame = i;
                    return status;
                }
                if (frame.Offset != expectedOffset || frame.Size != FrameSize(frame) ||
                    frame.Offset > info.FileSize || frame.Size > info.FileSize - frame.Offset)
                {
                    outFrame = i;
                    return Status::FrameRangeMismatch;
                }
                // 先頭から上限内のフレームだけを積み上げるので、末尾の切り上げも uint64_t に収まる。
                expectedOffset = AlignFrame(frame.Offset + frame.Size);
                if (frame.IsEmpty())
                {
                    continue;
                }
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    minimum[axis] = maxVertices == 0 ? frame.BoundsMin[axis] : (std::min)(minimum[axis], frame.BoundsMin[axis]);
                    maximum[axis] = maxVertices == 0 ? frame.BoundsMax[axis] : (std::max)(maximum[axis], frame.BoundsMax[axis]);
                }
                maxVertices = (std::max)(maxVertices, frame.VertexCount);
                maxTriangles = (std::max)(maxTriangles, frame.TriangleCount);
            }
            if (expectedOffset != info.FileSize)
            {
                outFrame = count - 1;
                return Status::FrameRangeMismatch;
            }
            if (maxVertices == 0)
            {
                return Status::EmptySequence;
            }
            if (info.MaxVertexCount != maxVertices || info.MaxTriangleCount != maxTriangles)
            {
                return Status::SummaryMismatch;
            }
            for (size_t axis = 0; axis < 3; ++axis)
            {
                if (minimum[axis] != info.BoundsMin[axis] || maximum[axis] != info.BoundsMax[axis])
                {
                    return Status::SummaryMismatch;
                }
            }
            return Status::Success;
        }

        CookedMeshSequenceIndexParseResult ReadIndex(Container::Span<const uint8_t> bytes, bool bWholeFile)
        {
            CookedMeshSequenceIndexParseResult result;
            CookedMeshSequenceInfo info;
            result.Status = ReadHeader(bytes, info);
            if (!result.Succeeded())
            {
                return result;
            }
            if (bWholeFile && info.FileSize != bytes.size())
            {
                result.Status = Status::FileSizeMismatch;
                return result;
            }
            if (info.PayloadOffset > bytes.size())
            {
                result.Status = Status::SectionOutOfRange;
                return result;
            }
            const uint8_t* data = bytes.data();
            const auto index = bytes.first(static_cast<size_t>(info.PayloadOffset));
            if (ComputeCookedMeshSequenceIndexHash(index) != ReadLe64(data, HeaderOffset::IndexHash))
            {
                result.Status = Status::IndexHashMismatch;
                return result;
            }
            ReadFloat3(data, HeaderOffset::BoundsMin, info.BoundsMin);
            ReadFloat3(data, HeaderOffset::BoundsMax, info.BoundsMax);
            if (!IsValidRange(info.BoundsMin, info.BoundsMax, MaxAbsolutePosition))
            {
                result.Status = Status::InvalidBounds;
                return result;
            }
            info.MaxVertexCount = ReadLe32(data, HeaderOffset::MaxVertexCount);
            info.MaxTriangleCount = ReadLe32(data, HeaderOffset::MaxTriangleCount);
            result.Status = ReadFrames(data, info, result.Frame);
            if (result.Succeeded())
            {
                result.Info = std::move(info);
            }
            return result;
        }

        // 検査だけのときは復元用の領域を確保せず、復元時も頂点と番号を一度ずつ読む。
        template<bool bDecode>
        Status ReadFrame(const CookedMeshSequenceInfo& info, uint32_t frameIndex, Container::Span<const uint8_t> bytes,
                         bool bVerifyHash, CookedMeshSequenceDecodedFrame* output) noexcept(!bDecode)
        {
            if (frameIndex >= info.Frames.size())
            {
                return Status::FrameIndexOutOfRange;
            }
            const auto& frame = info.Frames[frameIndex];
            if (frame.Size != bytes.size() || frame.Size != FrameSize(frame) ||
                (!bytes.empty() && bytes.data() == nullptr))
            {
                return Status::FrameSizeMismatch;
            }
            if (bVerifyHash && ComputeAssetPackagePayloadHash(bytes.data(), bytes.size()) != frame.Hash)
            {
                return Status::FrameHashMismatch;
            }
            // 表を経由せずに渡された値でも、復元式の上下限と確保量を保証する。
            const Status status = ValidateFrameInfo(frame, info.bHasVelocity);
            if (status != Status::Success)
            {
                return status;
            }
            const uint64_t indexCount = static_cast<uint64_t>(frame.TriangleCount) * 3;
            if constexpr (bDecode)
            {
                output->Vertices.reserve(frame.VertexCount);
                output->Indices.reserve(static_cast<size_t>(indexCount));
            }

            const uint8_t* cursor = bytes.data();
            for (uint32_t i = 0; i < frame.VertexCount; ++i, cursor += VertexStride)
            {
                CookedMeshSequenceVertex vertex;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const uint16_t position = ReadLe16(cursor, VertexOffset::Position + axis * sizeof(uint16_t));
                    const uint16_t velocity = ReadLe16(cursor, VertexOffset::Velocity + axis * sizeof(uint16_t));
                    if ((frame.BoundsMin[axis] == frame.BoundsMax[axis] && position != 0) ||
                        (frame.VelocityMin[axis] == frame.VelocityMax[axis] && velocity != 0))
                    {
                        return Status::InvalidQuantizedValue;
                    }
                    if constexpr (bDecode)
                    {
                        vertex.Position[axis] = DequantizeCookedMeshSequenceValue(position, frame.BoundsMin[axis], frame.BoundsMax[axis]);
                        vertex.Velocity[axis] = DequantizeCookedMeshSequenceValue(velocity, frame.VelocityMin[axis], frame.VelocityMax[axis]);
                    }
                }
                const int16_t normal[2] =
                {
                    std::bit_cast<int16_t>(ReadLe16(cursor, VertexOffset::Normal)),
                    std::bit_cast<int16_t>(ReadLe16(cursor, VertexOffset::Normal + sizeof(int16_t))),
                };
                if constexpr (bDecode)
                {
                    if (!DecodeCookedMeshSequenceNormal(normal, vertex.Normal))
                    {
                        return Status::InvalidNormal;
                    }
                    output->Vertices.push_back(vertex);
                }
                else if (normal[0] == INT16_MIN || normal[1] == INT16_MIN)
                {
                    return Status::InvalidNormal;
                }
            }
            for (uint64_t i = 0; i < indexCount; ++i, cursor += sizeof(uint32_t))
            {
                const uint32_t index = ReadLe32(cursor, 0);
                if (index >= frame.VertexCount)
                {
                    return Status::IndexOutOfRange;
                }
                if constexpr (bDecode)
                {
                    output->Indices.push_back(index);
                }
            }
            return Status::Success;
        }
    } // namespace

    uint64_t ComputeCookedMeshSequenceIndexHash(Container::Span<const uint8_t> headerAndTable) noexcept
    {
        using namespace CookedMeshSequenceFormatV0;
        uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
        if (headerAndTable.data() == nullptr)
        {
            return hash;
        }
        for (size_t i = 0; i < headerAndTable.size(); ++i)
        {
            if (i < HeaderOffset::IndexHash || i >= HeaderOffset::IndexHash + sizeof(uint64_t))
            {
                hash ^= headerAndTable[i];
            }
            hash *= AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    CookedMeshSequenceParseStatus TryGetCookedMeshSequenceIndexSize(
        Container::Span<const uint8_t> headerBytes, uint64_t& outSize)
    {
        CookedMeshSequenceInfo info;
        const Status status = ReadHeader(headerBytes, info);
        if (status == Status::Success)
        {
            outSize = info.PayloadOffset;
        }
        return status;
    }

    CookedMeshSequenceIndexParseResult ParseCookedMeshSequenceIndex(Container::Span<const uint8_t> headerAndTable)
    {
        return ReadIndex(headerAndTable, false);
    }

    CookedMeshSequenceParseStatus ValidateCookedMeshSequenceFrame(
        const CookedMeshSequenceInfo& info, uint32_t frame, Container::Span<const uint8_t> frameBytes, bool bVerifyHash) noexcept
    {
        return ReadFrame<false>(info, frame, frameBytes, bVerifyHash, nullptr);
    }

    CookedMeshSequenceParseStatus DecodeCookedMeshSequenceFrame(
        const CookedMeshSequenceInfo& info, uint32_t frame, Container::Span<const uint8_t> frameBytes,
        bool bVerifyHash, CookedMeshSequenceDecodedFrame& outFrame)
    {
        outFrame.Vertices.clear();
        outFrame.Indices.clear();
        const Status status = ReadFrame<true>(info, frame, frameBytes, bVerifyHash, &outFrame);
        if (status != Status::Success)
        {
            outFrame.Vertices.clear();
            outFrame.Indices.clear();
        }
        return status;
    }

    Container::Span<const uint8_t> CookedMeshSequenceData::GetFrameBytes(uint32_t frame) const noexcept
    {
        if (!Source.IsValid() || frame >= Info.Frames.size())
        {
            return {};
        }
        const auto bytes = Source.GetSpan();
        const auto& entry = Info.Frames[frame];
        if (bytes.data() == nullptr || entry.Offset < Info.PayloadOffset ||
            entry.Offset > Info.FileSize || entry.Size > Info.FileSize - entry.Offset ||
            entry.Offset > bytes.size() || entry.Size > bytes.size() - entry.Offset)
        {
            return {};
        }
        return bytes.subspan(static_cast<size_t>(entry.Offset), static_cast<size_t>(entry.Size));
    }

    CookedMeshSequenceParseResult ParseCookedMeshSequence(AssetBlob sourceBlob)
    {
        CookedMeshSequenceParseResult result;
        const auto bytes = sourceBlob.GetSpan();
        auto index = ReadIndex(bytes, true);
        if (!index.Succeeded())
        {
            result.Status = index.Status;
            result.Frame = index.Frame;
            return result;
        }

        const bool bVerifyHash = !sourceBlob.IsPackageVerified();
        for (uint32_t i = 0; i < index.Info.Frames.size(); ++i)
        {
            const auto& frame = index.Info.Frames[i];
            const uint64_t end = frame.Offset + frame.Size;
            const uint64_t alignedEnd = AlignFrame(end);
            for (uint64_t offset = end; offset < alignedEnd; ++offset)
            {
                if (bytes[static_cast<size_t>(offset)] != 0)
                {
                    result.Status = Status::PaddingNonZero;
                    result.Frame = i;
                    return result;
                }
            }
            const auto body = bytes.subspan(static_cast<size_t>(frame.Offset), static_cast<size_t>(frame.Size));
            const Status status = ValidateCookedMeshSequenceFrame(index.Info, i, body, bVerifyHash);
            if (status != Status::Success)
            {
                result.Status = status;
                result.Frame = i;
                return result;
            }
        }
        result.Data.Source = std::move(sourceBlob);
        result.Data.Info = std::move(index.Info);
        result.Status = Status::Success;
        return result;
    }

    const char* GetCookedMeshSequenceParseStatusName(CookedMeshSequenceParseStatus status) noexcept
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
        case Status::RecordSizeMismatch: return "RecordSizeMismatch";
        case Status::UnknownFlags: return "UnknownFlags";
        case Status::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case Status::FrameCountOutOfRange: return "FrameCountOutOfRange";
        case Status::InvalidFrameRate: return "InvalidFrameRate";
        case Status::UnknownMaterial: return "UnknownMaterial";
        case Status::SectionOutOfRange: return "SectionOutOfRange";
        case Status::FileSizeMismatch: return "FileSizeMismatch";
        case Status::IndexHashMismatch: return "IndexHashMismatch";
        case Status::InvalidFrameCounts: return "InvalidFrameCounts";
        case Status::InvalidBounds: return "InvalidBounds";
        case Status::InvalidVelocityRange: return "InvalidVelocityRange";
        case Status::FrameRangeMismatch: return "FrameRangeMismatch";
        case Status::EmptySequence: return "EmptySequence";
        case Status::SummaryMismatch: return "SummaryMismatch";
        case Status::PaddingNonZero: return "PaddingNonZero";
        case Status::FrameIndexOutOfRange: return "FrameIndexOutOfRange";
        case Status::FrameSizeMismatch: return "FrameSizeMismatch";
        case Status::FrameHashMismatch: return "FrameHashMismatch";
        case Status::InvalidQuantizedValue: return "InvalidQuantizedValue";
        case Status::InvalidNormal: return "InvalidNormal";
        case Status::IndexOutOfRange: return "IndexOutOfRange";
        }
        return "Unknown";
    }
} // namespace NorvesLib::Core::Asset
