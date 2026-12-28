#include "Video/VideoTypes.h"

namespace NorvesLib::Modules::Video
{
    const char* ToString(VideoPlaybackState state) noexcept
    {
        switch (state)
        {
        case VideoPlaybackState::Idle:
            return "idle";
        case VideoPlaybackState::Preparing:
            return "preparing";
        case VideoPlaybackState::Prepared:
            return "prepared";
        case VideoPlaybackState::Playing:
            return "playing";
        case VideoPlaybackState::Paused:
            return "paused";
        case VideoPlaybackState::Finished:
            return "finished";
        case VideoPlaybackState::Skipped:
            return "skipped";
        case VideoPlaybackState::Failed:
            return "failed";
        default:
            return "unknown";
        }
    }

    const char* ToString(VideoPlaybackError error) noexcept
    {
        switch (error)
        {
        case VideoPlaybackError::None:
            return "none";
        case VideoPlaybackError::AssetNotFound:
            return "asset_not_found";
        case VideoPlaybackError::PackageReadFailed:
            return "package_read_failed";
        case VideoPlaybackError::InvalidVideoFormat:
            return "invalid_video_format";
        case VideoPlaybackError::DecoderUnavailable:
            return "decoder_unavailable";
        case VideoPlaybackError::DecodeFailed:
            return "decode_failed";
        case VideoPlaybackError::OutOfMemory:
            return "out_of_memory";
        default:
            return "unknown";
        }
    }

    VideoStreamFormat MakeVideoStreamFormat(const Core::Asset::CookedVideoInfo& info) noexcept
    {
        return {info.Width, info.Height, info.FpsNumerator, info.FpsDenominator,
                static_cast<uint32_t>(info.Frames.size()), info.CodecFourCC, info.BitDepth};
    }

    bool TryMakeVideoFrameLayout(uint32_t width, uint32_t height, VideoFrameLayout& out) noexcept
    {
        constexpr uint32_t maxDimension = Core::Asset::CookedVideoFormatV0::MaxDimension;
        if (width == 0 || height == 0 || width > maxDimension || height > maxDimension)
        {
            return false;
        }

        const uint32_t chromaWidth = (width + 1) / 2;
        const uint32_t chromaHeight = (height + 1) / 2;
        const uint64_t lumaSamples = static_cast<uint64_t>(width) * height;
        const uint64_t chromaSamples = static_cast<uint64_t>(chromaWidth) * chromaHeight;
        constexpr uint64_t maxSamples = SIZE_MAX / sizeof(uint16_t);
        if (lumaSamples > maxSamples || chromaSamples > (maxSamples - lumaSamples) / 2)
        {
            return false;
        }

        const VideoPlaneLayout chroma{chromaWidth, chromaHeight, chromaWidth};
        out = {{width, height, width}, chroma, chroma, static_cast<size_t>(lumaSamples + 2 * chromaSamples)};
        return true;
    }

    bool TryGetFrameTime(const VideoStreamFormat& format, uint64_t pts, int64_t& outNanoseconds) noexcept
    {
        const uint64_t numerator = format.FpsNumerator;
        const uint64_t denominator = format.FpsDenominator;
        if (numerator == 0 || denominator == 0)
        {
            return false;
        }

        // 分子と同じ枚数でちょうど分母の秒数になる。残りの枚数と分母はともに 32 ビットに収まる。
        constexpr uint64_t nsPerSecond = 1'000'000'000;
        const uint64_t groups = pts / numerator;
        const uint64_t groupNs = denominator * nsPerSecond;
        const uint64_t remainder = (pts % numerator) * denominator;

        // 残りを整数秒と端数に分けてからナノ秒に直す。合計は必ず groupNs 未満になる。
        const uint64_t remainderNs = (remainder / numerator) * nsPerSecond
                                   + (remainder % numerator) * nsPerSecond / numerator;
        if (groups > (INT64_MAX - remainderNs) / groupNs)
        {
            return false;
        }

        outNanoseconds = static_cast<int64_t>(groups * groupNs + remainderNs);
        return true;
    }
} // namespace NorvesLib::Modules::Video
