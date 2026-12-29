#include "VideoCooker.h"
#include "VideoDecodeValidation.h"

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetPath.h"
#include "Asset/CookedVideoFormat.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "CookerRevisions.h"

#include <cstring>
#include <numeric>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        using ByteSpan = Core::Container::Span<const uint8_t>;
        namespace Video = Core::Asset::CookedVideoFormatV0;

        constexpr size_t IvfHeaderSize = 32;
        constexpr size_t IvfFrameHeaderSize = 12;

        uint16_t ReadLe16(const uint8_t* data, size_t offset)
        {
            return static_cast<uint16_t>(data[offset]) |
                   static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1]) << 8);
        }

        uint32_t ReadLe32(const uint8_t* data, size_t offset)
        {
            return static_cast<uint32_t>(data[offset]) |
                   (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) |
                   (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        uint64_t ReadLe64(const uint8_t* data, size_t offset)
        {
            return static_cast<uint64_t>(ReadLe32(data, offset)) |
                   (static_cast<uint64_t>(ReadLe32(data, offset + 4)) << 32);
        }

        void WriteLe16(uint8_t* data, size_t offset, uint16_t value)
        {
            data[offset] = static_cast<uint8_t>(value);
            data[offset + 1] = static_cast<uint8_t>(value >> 8);
        }

        void WriteLe32(uint8_t* data, size_t offset, uint32_t value)
        {
            WriteLe16(data, offset, static_cast<uint16_t>(value));
            WriteLe16(data, offset + 2, static_cast<uint16_t>(value >> 16));
        }

        void WriteLe64(uint8_t* data, size_t offset, uint64_t value)
        {
            WriteLe32(data, offset, static_cast<uint32_t>(value));
            WriteLe32(data, offset + 4, static_cast<uint32_t>(value >> 32));
        }

        void HashBytes(uint64_t& hash, const uint8_t* data, size_t size)
        {
            for (size_t i = 0; i < size; ++i)
            {
                hash ^= data[i];
                hash *= Core::Asset::AssetPackageFormatV1::Fnv1a64Prime;
            }
        }

        void HashInteger(uint64_t& hash, uint64_t value)
        {
            uint8_t bytes[8];
            WriteLe64(bytes, 0, value);
            HashBytes(hash, bytes, sizeof(bytes));
        }

        void HashString(uint64_t& hash, AnsiStringView text)
        {
            HashInteger(hash, text.size());
            HashBytes(hash, reinterpret_cast<const uint8_t*>(text.data()), text.size());
        }

        bool ReadIvf(ByteSpan source, VideoCookResult& result, AnsiString& outError)
        {
            const uint8_t* data = source.data();
            if (data == nullptr || source.size() < IvfHeaderSize)
            {
                outError = "IVF のヘッダが 32 バイトに足りません。";
                return false;
            }
            if (std::memcmp(data, "DKIF", 4) != 0 || ReadLe16(data, 4) != 0 || ReadLe16(data, 6) != IvfHeaderSize)
            {
                outError = "IVF の識別子、版、ヘッダの長さのいずれかが不正です。";
                return false;
            }
            if (ReadLe32(data, 8) != Video::CodecFourCC)
            {
                outError = "AV1（AV01）の IVF だけを変換できます。";
                return false;
            }
            result.Width = ReadLe16(data, 12);
            result.Height = ReadLe16(data, 14);
            if (result.Width == 0 || result.Width > Video::MaxDimension ||
                result.Height == 0 || result.Height > Video::MaxDimension)
            {
                outError = "動画の幅と高さはそれぞれ 1～8192 画素で指定してください。";
                return false;
            }
            const uint64_t timeBaseDenominator = ReadLe32(data, 16);
            const uint64_t timeBaseNumerator = ReadLe32(data, 20);
            if (timeBaseDenominator == 0 || timeBaseNumerator == 0)
            {
                outError = "IVF の時間単位の分母と分子には 0 を指定できません。";
                return false;
            }

            uint64_t previousPts = 0;
            uint64_t interval = 1;
            size_t cursor = IvfHeaderSize;
            while (cursor < source.size())
            {
                if (result.FrameCount == Video::MaxFrameCount)
                {
                    outError = "IVF のフレーム数が NVVID の上限を超えています。";
                    return false;
                }
                if (source.size() - cursor < IvfFrameHeaderSize)
                {
                    outError = "IVF のフレームヘッダが途中で切れています。";
                    return false;
                }
                const uint32_t size = ReadLe32(data, cursor);
                const uint64_t pts = ReadLe64(data, cursor + 4);
                cursor += IvfFrameHeaderSize;
                if (size == 0 || size > source.size() - cursor)
                {
                    outError = "IVF のフレームが空か、途中で切れています。";
                    return false;
                }
                if ((result.FrameCount == 0 && pts != 0) ||
                    (result.FrameCount > 0 && pts <= previousPts) ||
                    (result.FrameCount > 1 && pts - previousPts != interval))
                {
                    outError = "フレームレートが一定の動画だけを変換できます。表示時刻は 0 から等間隔で増える必要があります。";
                    return false;
                }
                if (result.FrameCount == 1)
                {
                    interval = pts;
                }
                previousPts = pts;
                ++result.FrameCount;
                cursor += size;
            }
            if (result.FrameCount == 0)
            {
                outError = "IVF にフレームがありません。";
                return false;
            }

            // ffmpeg は時間単位での長さ、aomenc は枚数を書く。どちらにも合わなければ末尾が欠けている。
            // 枚数と間隔の積があふれないよう、割り算と余りで照合する。
            const uint32_t length = ReadLe32(data, 24);
            if (length != 0 && length != UINT32_MAX && length != result.FrameCount &&
                (length % interval != 0 || length / interval != result.FrameCount))
            {
                outError = "IVF の長さとフレーム数が合いません。ファイルが途中で切れています。";
                return false;
            }

            // 時間単位と表示間隔を順に約分し、分母の積が収まることを掛け算の前に確かめる。
            const uint64_t divisor = std::gcd(timeBaseDenominator, timeBaseNumerator);
            const uint64_t rate = timeBaseDenominator / divisor;
            const uint64_t scale = timeBaseNumerator / divisor;
            const uint64_t common = std::gcd(rate, interval);
            if (interval / common > UINT32_MAX / scale)
            {
                outError = "約分後のフレームレートの分母が 32 ビットに収まりません。";
                return false;
            }
            result.FpsNumerator = static_cast<uint32_t>(rate / common);
            result.FpsDenominator = static_cast<uint32_t>(scale * (interval / common));
            return true;
        }

        bool ReadObuSize(ByteSpan frame, size_t& cursor, size_t& outSize)
        {
            uint64_t size = 0;
            for (unsigned i = 0; i < 8 && cursor < frame.size(); ++i)
            {
                const uint8_t byte = frame[cursor++];
                size |= static_cast<uint64_t>(byte & 0x7fu) << (7 * i);
                if ((byte & 0x80u) == 0)
                {
                    if (size > frame.size() - cursor)
                    {
                        return false;
                    }
                    outSize = static_cast<size_t>(size);
                    return true;
                }
            }
            return false;
        }

        // ここでは索引に記録するキーフレームの印を探す。NVVID を読み直してから全フレームを復号する。
        bool IsKeyframe(ByteSpan frame)
        {
            bool bHasSequenceHeader = false;
            bool bReducedStillPicture = false;
            bool bFoundKeyframe = false;
            size_t cursor = 0;
            while (cursor < frame.size())
            {
                const uint8_t header = frame[cursor++];
                if ((header & 0x81u) != 0)
                {
                    return false;
                }
                const uint8_t type = (header >> 3) & 0x0fu;
                if ((header & 0x04u) != 0)
                {
                    if (cursor == frame.size())
                    {
                        return false;
                    }
                    ++cursor;
                }
                size_t size = frame.size() - cursor;
                if ((header & 0x02u) != 0 && !ReadObuSize(frame, cursor, size))
                {
                    return false;
                }

                if (type == 1)
                {
                    if (size == 0)
                    {
                        return false;
                    }
                    bHasSequenceHeader = true;
                    bReducedStillPicture = (frame[cursor] & 0x08u) != 0;
                }
                else if (!bFoundKeyframe && (type == 3 || type == 6))
                {
                    // 同じフレーム内にシーケンスヘッダがなければ、ここから再生を始められない。
                    if (!bHasSequenceHeader || size == 0)
                    {
                        return false;
                    }
                    // 上位 4 ビットは show_existing_frame、frame_type、show_frame の順に 0、00、1。
                    if (!bReducedStillPicture && (frame[cursor] & 0xf0u) != 0x10u)
                    {
                        return false;
                    }
                    // 最初の判定を保ち、後続の OBU も末尾までたどれることを確かめる。
                    bFoundKeyframe = true;
                }
                cursor += size;
            }
            return bFoundKeyframe;
        }

        void WriteHeader(uint8_t* data, size_t fileSize, size_t payloadOffset,
                         const VideoCookSettings& settings, const VideoCookResult& result)
        {
            using namespace Video;
            std::memcpy(data + HeaderOffset::Magic, Magic, MagicSize);
            WriteLe32(data, HeaderOffset::HeaderSize, HeaderSize);
            WriteLe16(data, HeaderOffset::VersionMajor, VersionMajor);
            WriteLe16(data, HeaderOffset::VersionMinor, VersionMinor);
            WriteLe32(data, HeaderOffset::EndianMarker, EndianMarker);
            WriteLe64(data, HeaderOffset::FileSize, fileSize);
            WriteLe64(data, HeaderOffset::FrameIndexOffset, HeaderSize);
            WriteLe64(data, HeaderOffset::PayloadOffset, payloadOffset);
            WriteLe64(data, HeaderOffset::PayloadSize, fileSize - payloadOffset);
            WriteLe32(data, HeaderOffset::FrameCount, result.FrameCount);
            WriteLe32(data, HeaderOffset::FrameRecordSize, FrameRecordSize);
            WriteLe32(data, HeaderOffset::Width, result.Width);
            WriteLe32(data, HeaderOffset::Height, result.Height);
            WriteLe32(data, HeaderOffset::FpsNumerator, result.FpsNumerator);
            WriteLe32(data, HeaderOffset::FpsDenominator, result.FpsDenominator);
            WriteLe32(data, HeaderOffset::CodecFourCC, CodecFourCC);
            WriteLe16(data, HeaderOffset::BitDepth, BitDepth);
            WriteLe16(data, HeaderOffset::ChromaFormat, ChromaFormat);
            data[HeaderOffset::ColorPrimaries] = ColorPrimaries;
            data[HeaderOffset::TransferCharacteristics] = TransferCharacteristics;
            data[HeaderOffset::MatrixCoefficients] = MatrixCoefficients;
            data[HeaderOffset::ColorRange] = ColorRange;
            const auto& path = settings.AudioLogicalPath;
            WriteLe32(data, HeaderOffset::AudioPathLength, static_cast<uint32_t>(path.size()));
            WriteLe64(data, HeaderOffset::AudioOffsetMicroseconds, static_cast<uint64_t>(settings.AudioOffsetMicroseconds));
            if (!path.empty())
            {
                std::memcpy(data + HeaderOffset::AudioLogicalPath, path.data(), path.size());
            }
        }

        // ReadIvf で範囲を確認したフレームを、IVF の見出しを除いて順に詰める。
        void WriteFrames(const uint8_t* source, uint8_t* data, size_t payloadOffset, VideoCookResult& result)
        {
            using namespace Video;
            size_t cursor = IvfHeaderSize;
            uint8_t* record = data + HeaderSize;
            for (uint32_t i = 0; i < result.FrameCount; ++i, record += FrameRecordSize)
            {
                const uint32_t size = ReadLe32(source, cursor);
                cursor += IvfFrameHeaderSize;
                const bool bKeyframe = IsKeyframe(ByteSpan(source + cursor, size));
                if (i == 0)
                {
                    result.bFirstFrameKeyConfirmed = bKeyframe;
                }
                if (bKeyframe)
                {
                    ++result.KeyframeCount;
                }
                WriteLe64(record, FrameRecordOffset::Pts, i);
                WriteLe64(record, FrameRecordOffset::Offset, payloadOffset);
                WriteLe32(record, FrameRecordOffset::Size, size);
                WriteLe32(record, FrameRecordOffset::Flags, bKeyframe ? FrameFlagKeyframe : 0);
                std::memcpy(data + payloadOffset, source + cursor, size);
                cursor += size;
                payloadOffset += size;
            }
        }
    } // namespace

    bool IsSupportedVideoCookFormat(AnsiStringView format)
    {
        return format == AnsiStringView(Video::ManifestFormat);
    }

    bool ValidateVideoCookSettings(const VideoCookSettings& settings, AnsiString& outError)
    {
        outError.clear();
        const auto& path = settings.AudioLogicalPath;
        const int64_t offset = settings.AudioOffsetMicroseconds;
        if (offset < -Video::MaxAudioOffsetMicroseconds || offset > Video::MaxAudioOffsetMicroseconds)
        {
            outError = "音声のずれは前後 1 時間以内で指定してください。";
            return false;
        }
        if (path.empty())
        {
            if (offset != 0)
            {
                outError = "音声のずれを指定するには、音声の論理パスが必要です。";
                return false;
            }
            return true;
        }
        if (path.size() > Video::MaxAudioPathLength)
        {
            outError = "音声の論理パスは 128 バイト以内で指定してください。";
            return false;
        }
        for (const char c : path)
        {
            if (c < 0x20 || c >= 0x7f)
            {
                outError = "音声の論理パスには印字可能な ASCII 文字だけを使ってください。";
                return false;
            }
        }
        const auto normalized = Core::Asset::AssetPath::Normalize(AnsiStringView(path.data(), path.size()));
        if (!normalized.HasLogicalPath() || normalized.IsAbsolute() ||
            normalized.GetLogicalPath() != normalized.GetOriginalPath())
        {
            outError = "音声の論理パスには正規化済みの相対パスを指定してください。";
            return false;
        }
        return true;
    }

    uint64_t ComputeVideoCookSourceHash(const uint8_t* sourceData, size_t sourceSize,
                                        AnsiStringView format, const VideoCookSettings& settings)
    {
        uint64_t hash = Core::Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis;
        HashString(hash, "norves.video-cook");
        HashInteger(hash, CookerRevisions::Video);
        HashString(hash, format);
        HashString(hash, settings.AudioLogicalPath);
        HashInteger(hash, static_cast<uint64_t>(settings.AudioOffsetMicroseconds));
        HashInteger(hash, sourceSize);
        HashBytes(hash, sourceData, sourceSize);
        return hash;
    }

    bool CookIvfToNvvid(const uint8_t* sourceData, size_t sourceSize, AnsiStringView format,
                        const VideoCookSettings& settings, VideoCookResult& outResult, AnsiString& outError)
    {
        outResult = {};
        if (!IsSupportedVideoCookFormat(format))
        {
            outError = "指定された動画の出力形式には対応していません。";
            return false;
        }
        VideoCookResult result;
        if (!ValidateVideoCookSettings(settings, outError) || !ReadIvf(ByteSpan(sourceData, sourceSize), result, outError))
        {
            return false;
        }

        // 実際に読めた枚数だけを使う。索引のサイズは最大枚数でも size_t に収まる。
        static_assert(Video::MaxFrameCount <= (SIZE_MAX - Video::HeaderSize) / Video::FrameRecordSize);
        const size_t payloadOffset = Video::HeaderSize + static_cast<size_t>(result.FrameCount) * Video::FrameRecordSize;
        const size_t payloadSize = sourceSize - IvfHeaderSize - result.FrameCount * IvfFrameHeaderSize;
        if (payloadSize > SIZE_MAX - payloadOffset || payloadOffset + payloadSize > result.NvvidBytes.max_size())
        {
            outError = "NVVID のファイルサイズが上限を超えています。";
            return false;
        }

        auto bytes = Core::Container::MakeShared<Core::Asset::AssetBlob::ByteArray>();
        bytes->resize(payloadOffset + payloadSize, 0);
        uint8_t* data = bytes->data();
        WriteHeader(data, bytes->size(), payloadOffset, settings, result);
        WriteFrames(sourceData, data, payloadOffset, result);
        WriteLe64(data, Video::HeaderOffset::PayloadHash,
                  Core::Asset::ComputeCookedVideoPayloadHash(ByteSpan(data + payloadOffset, payloadSize)));
        WriteLe64(data, Video::HeaderOffset::IndexHash,
                  Core::Asset::ComputeCookedVideoIndexHash(ByteSpan(data, payloadOffset)));

        // 動画全体の複製を避けるため、読み直しが終わってから出力へ所有権を移す。
        {
            const auto parsed = Core::Asset::ParseCookedVideo(Core::Asset::AssetBlob::FromOwnedBytes(bytes));
            if (!parsed.Succeeded())
            {
                outError = "変換した NVVID を読み直せませんでした。";
                return false;
            }
            if (!ValidateVideoDecode(parsed.Video, result.FrameHashes, outError))
            {
                return false;
            }
        }
        result.NvvidBytes = std::move(*bytes);
        result.SourceHash = ComputeVideoCookSourceHash(sourceData, sourceSize, format, settings);
        outResult = std::move(result);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
