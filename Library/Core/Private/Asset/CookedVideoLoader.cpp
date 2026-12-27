#include "Asset/CookedVideoFormat.h"
#include "Asset/AssetPath.h"

#include <bit>
#include <cstring>
#include <numeric>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        uint16_t ReadLe16(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint16_t>(data[offset]) |
                   static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1]) << 8);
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

        template<typename TResult>
        TResult Fail(CookedVideoParseStatus status)
        {
            TResult result;
            result.Status = status;
            return result;
        }

        bool ReadAudioReference(const uint8_t* data, CookedVideoInfo& info)
        {
            using namespace CookedVideoFormatV0;
            const uint32_t length = ReadLe32(data, HeaderOffset::AudioPathLength);
            const int64_t offset = std::bit_cast<int64_t>(ReadLe64(data, HeaderOffset::AudioOffsetMicroseconds));
            if (length > MaxAudioPathLength || offset < -MaxAudioOffsetMicroseconds ||
                offset > MaxAudioOffsetMicroseconds)
            {
                return false;
            }

            const uint8_t* path = data + HeaderOffset::AudioLogicalPath;
            for (size_t i = 0; i < length; ++i)
            {
                if (path[i] < 0x20 || path[i] >= 0x7f)
                {
                    return false;
                }
            }
            for (size_t i = length; i < MaxAudioPathLength; ++i)
            {
                if (path[i] != 0)
                {
                    return false;
                }
            }
            if (length == 0)
            {
                return offset == 0;
            }

            // 128 バイトちょうどのパスには終端文字がない。
            const Container::AnsiStringView input(reinterpret_cast<const char*>(path), length);
            const AssetPath normalized = AssetPath::Normalize(input);
            if (!normalized.HasLogicalPath() || normalized.IsAbsolute() ||
                normalized.GetLogicalPath() != normalized.GetOriginalPath())
            {
                return false;
            }
            info.AudioLogicalPath = normalized.GetLogicalPath();
            info.AudioOffsetMicroseconds = offset;
            return true;
        }

        CookedVideoParseStatus ReadHeader(Container::Span<const uint8_t> bytes, CookedVideoInfo& info)
        {
            using namespace CookedVideoFormatV0;
            if (bytes.empty())
            {
                return CookedVideoParseStatus::EmptyBlob;
            }
            const uint8_t* data = bytes.data();
            if (data == nullptr)
            {
                return CookedVideoParseStatus::InvalidBlob;
            }
            if (bytes.size() < HeaderSize)
            {
                return CookedVideoParseStatus::HeaderTooSmall;
            }
            if (std::memcmp(data, Magic, MagicSize) != 0)
            {
                return CookedVideoParseStatus::BadMagic;
            }
            if (ReadLe16(data, HeaderOffset::VersionMajor) != VersionMajor ||
                ReadLe16(data, HeaderOffset::VersionMinor) != VersionMinor)
            {
                return CookedVideoParseStatus::UnsupportedVersion;
            }
            if (ReadLe32(data, HeaderOffset::EndianMarker) != EndianMarker)
            {
                return CookedVideoParseStatus::EndianMismatch;
            }
            if (ReadLe32(data, HeaderOffset::HeaderSize) != HeaderSize)
            {
                return CookedVideoParseStatus::HeaderSizeMismatch;
            }
            if (ReadLe64(data, HeaderOffset::Reserved) != 0)
            {
                return CookedVideoParseStatus::ReservedFieldNonZero;
            }
            if (ReadLe32(data, HeaderOffset::Flags) != 0)
            {
                return CookedVideoParseStatus::UnknownFlags;
            }

            if (ReadLe32(data, HeaderOffset::FrameRecordSize) != FrameRecordSize)
            {
                return CookedVideoParseStatus::RecordSizeMismatch;
            }
            const uint32_t frameCount = ReadLe32(data, HeaderOffset::FrameCount);
            if (frameCount == 0 || frameCount > MaxFrameCount)
            {
                return CookedVideoParseStatus::FrameCountOutOfRange;
            }

            // 件数の上限を確認してから索引の終端を求め、ファイル内に収まることを確かめる。
            const uint64_t indexEnd = HeaderSize + static_cast<uint64_t>(frameCount) * FrameRecordSize;
            info.FileSize = ReadLe64(data, HeaderOffset::FileSize);
            info.PayloadOffset = ReadLe64(data, HeaderOffset::PayloadOffset);
            info.PayloadSize = ReadLe64(data, HeaderOffset::PayloadSize);
            if (ReadLe64(data, HeaderOffset::FrameIndexOffset) != HeaderSize ||
                info.PayloadOffset != indexEnd || info.PayloadOffset >= info.FileSize ||
                info.PayloadSize != info.FileSize - info.PayloadOffset)
            {
                return CookedVideoParseStatus::SectionOutOfRange;
            }
            info.PayloadHash = ReadLe64(data, HeaderOffset::PayloadHash);

            info.CodecFourCC = ReadLe32(data, HeaderOffset::CodecFourCC);
            if (info.CodecFourCC != CodecFourCC)
            {
                return CookedVideoParseStatus::UnsupportedCodec;
            }
            info.BitDepth = ReadLe16(data, HeaderOffset::BitDepth);
            info.ChromaFormat = ReadLe16(data, HeaderOffset::ChromaFormat);
            if (info.BitDepth != BitDepth || info.ChromaFormat != ChromaFormat)
            {
                return CookedVideoParseStatus::UnsupportedPixelFormat;
            }
            info.ColorPrimaries = data[HeaderOffset::ColorPrimaries];
            info.TransferCharacteristics = data[HeaderOffset::TransferCharacteristics];
            info.MatrixCoefficients = data[HeaderOffset::MatrixCoefficients];
            info.ColorRange = data[HeaderOffset::ColorRange];
            if (info.ColorPrimaries != ColorPrimaries || info.TransferCharacteristics != TransferCharacteristics ||
                info.MatrixCoefficients != MatrixCoefficients || info.ColorRange != ColorRange)
            {
                return CookedVideoParseStatus::UnsupportedColor;
            }
            info.Width = ReadLe32(data, HeaderOffset::Width);
            info.Height = ReadLe32(data, HeaderOffset::Height);
            if (info.Width == 0 || info.Width > MaxDimension || info.Height == 0 || info.Height > MaxDimension)
            {
                return CookedVideoParseStatus::InvalidDimensions;
            }
            info.FpsNumerator = ReadLe32(data, HeaderOffset::FpsNumerator);
            info.FpsDenominator = ReadLe32(data, HeaderOffset::FpsDenominator);
            if (info.FpsNumerator == 0 || info.FpsDenominator == 0 ||
                std::gcd(info.FpsNumerator, info.FpsDenominator) != 1)
            {
                return CookedVideoParseStatus::InvalidFrameRate;
            }
            if (!ReadAudioReference(data, info))
            {
                return CookedVideoParseStatus::InvalidAudioReference;
            }
            return CookedVideoParseStatus::Success;
        }

        bool ReadFrames(const uint8_t* data, CookedVideoInfo& info)
        {
            using namespace CookedVideoFormatV0;
            const uint32_t frameCount = ReadLe32(data, HeaderOffset::FrameCount);
            info.Frames.reserve(frameCount);
            uint64_t expectedOffset = info.PayloadOffset;
            const uint8_t* record = data + HeaderSize;
            for (uint32_t i = 0; i < frameCount; ++i, record += FrameRecordSize)
            {
                CookedVideoFrame frame;
                frame.Pts = ReadLe64(record, FrameRecordOffset::Pts);
                frame.Offset = ReadLe64(record, FrameRecordOffset::Offset);
                frame.Size = ReadLe32(record, FrameRecordOffset::Size);
                const uint32_t flags = ReadLe32(record, FrameRecordOffset::Flags);
                frame.bKeyframe = (flags & FrameFlagKeyframe) != 0;
                if ((flags & ~FrameFlagKeyframe) != 0 ||
                    (i == 0 && (frame.Pts != 0 || !frame.bKeyframe)) ||
                    (i != 0 && frame.Pts <= info.Frames.back().Pts))
                {
                    return false;
                }
                // 直前までの検査で expectedOffset は FileSize 以下と分かっている。
                if (frame.Offset != expectedOffset || frame.Size == 0 || frame.Size > info.FileSize - expectedOffset)
                {
                    return false;
                }
                expectedOffset += frame.Size;
                info.Frames.push_back(frame);
            }
            return expectedOffset == info.FileSize;
        }
    } // namespace

    bool CookedVideoInfo::TryGetFrameRange(size_t firstFrame, size_t frameCount,
                                           uint64_t& outOffset, uint64_t& outSize) const noexcept
    {
        if (frameCount == 0 || firstFrame >= Frames.size() || frameCount > Frames.size() - firstFrame)
        {
            return false;
        }

        const uint64_t start = Frames[firstFrame].Offset;
        const CookedVideoFrame& last = Frames[firstFrame + frameCount - 1];
        if (start < PayloadOffset || last.Offset < start || last.Offset > FileSize ||
            last.Size == 0 || last.Size > FileSize - last.Offset)
        {
            return false;
        }
        outOffset = start;
        outSize = (last.Offset - start) + last.Size;
        return true;
    }

    Container::Span<const uint8_t> CookedVideoData::GetFrameBytes(size_t frame) const noexcept
    {
        uint64_t offset = 0;
        uint64_t size = 0;
        if (!SourceBlob.IsValid() || !Info.TryGetFrameRange(frame, 1, offset, size))
        {
            return {};
        }
        const auto bytes = SourceBlob.GetSpan();
        if (offset > bytes.size() || size > bytes.size() - offset)
        {
            return {};
        }
        return bytes.subspan(static_cast<size_t>(offset), static_cast<size_t>(size));
    }

    uint64_t ComputeCookedVideoIndexHash(Container::Span<const uint8_t> headerAndIndex) noexcept
    {
        using namespace CookedVideoFormatV0;
        uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
        for (size_t i = 0; i < headerAndIndex.size(); ++i)
        {
            if (i < HeaderOffset::IndexHash || i >= HeaderOffset::IndexHash + sizeof(uint64_t))
            {
                hash ^= headerAndIndex[i];
            }
            hash *= AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    CookedVideoParseStatus TryGetCookedVideoIndexSize(Container::Span<const uint8_t> headerBytes, uint64_t& outSize)
    {
        CookedVideoInfo info;
        const CookedVideoParseStatus status = ReadHeader(headerBytes, info);
        if (status == CookedVideoParseStatus::Success)
        {
            outSize = info.PayloadOffset;
        }
        return status;
    }

    CookedVideoIndexParseResult ParseCookedVideoIndex(Container::Span<const uint8_t> headerAndIndex)
    {
        CookedVideoInfo info;
        const CookedVideoParseStatus status = ReadHeader(headerAndIndex, info);
        if (status != CookedVideoParseStatus::Success)
        {
            return Fail<CookedVideoIndexParseResult>(status);
        }
        if (info.PayloadOffset > headerAndIndex.size())
        {
            return Fail<CookedVideoIndexParseResult>(CookedVideoParseStatus::SectionOutOfRange);
        }
        const auto indexBytes = headerAndIndex.first(static_cast<size_t>(info.PayloadOffset));
        if (ComputeCookedVideoIndexHash(indexBytes) != ReadLe64(indexBytes.data(), CookedVideoFormatV0::HeaderOffset::IndexHash))
        {
            return Fail<CookedVideoIndexParseResult>(CookedVideoParseStatus::IndexHashMismatch);
        }
        if (!ReadFrames(indexBytes.data(), info))
        {
            return Fail<CookedVideoIndexParseResult>(CookedVideoParseStatus::InvalidFrameIndex);
        }

        CookedVideoIndexParseResult result;
        result.Status = CookedVideoParseStatus::Success;
        result.Info = std::move(info);
        return result;
    }

    CookedVideoParseResult ParseCookedVideo(AssetBlob sourceBlob)
    {
        if (!sourceBlob.IsValid())
        {
            return Fail<CookedVideoParseResult>(CookedVideoParseStatus::InvalidBlob);
        }
        const auto bytes = sourceBlob.GetSpan();
        auto index = ParseCookedVideoIndex(bytes);
        if (!index.Succeeded())
        {
            return Fail<CookedVideoParseResult>(index.Status);
        }
        if (index.Info.FileSize != bytes.size())
        {
            return Fail<CookedVideoParseResult>(CookedVideoParseStatus::FileSizeMismatch);
        }
        const auto payload = bytes.subspan(static_cast<size_t>(index.Info.PayloadOffset));
        if (ComputeCookedVideoPayloadHash(payload) != index.Info.PayloadHash)
        {
            return Fail<CookedVideoParseResult>(CookedVideoParseStatus::PayloadHashMismatch);
        }

        CookedVideoParseResult result;
        result.Status = CookedVideoParseStatus::Success;
        result.Video.SourceBlob = std::move(sourceBlob);
        result.Video.Info = std::move(index.Info);
        return result;
    }
} // namespace NorvesLib::Core::Asset
