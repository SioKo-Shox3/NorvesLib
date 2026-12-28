#pragma once

#include "Asset/CookedVideoFormat.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Modules::Video
{
    enum class MasterClockKind : uint8_t
    {
        Frame,
        Audio,
    };

    enum class VideoPlaybackState : uint8_t
    {
        Idle,      // 再生する動画が指定されていない。
        Preparing, // 動画を読み込み、再生の準備をしている。
        Prepared,  // 準備が整い、再生の開始を待っている。
        Playing,   // 再生中。
        Paused,    // 再生位置を保って一時停止している。
        Finished,  // 最後まで再生した。
        Skipped,   // 指示を受けて再生を打ち切った。
        Failed,    // 準備または再生に失敗した。
    };

    enum class VideoPlaybackError : uint8_t
    {
        None,               // エラーなし。
        AssetNotFound,      // 資産が見つからない。
        PackageReadFailed,  // パッケージを読み込めない。
        InvalidVideoFormat, // 動画の形式が不正。
        DecoderUnavailable, // 利用できるデコーダがない。
        DecodeFailed,       // 復号に失敗した。
        OutOfMemory,        // メモリが足りない。
    };

    [[nodiscard]] const char* ToString(VideoPlaybackState state) noexcept;
    [[nodiscard]] const char* ToString(VideoPlaybackError error) noexcept;

    struct VideoStreamFormat
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t FpsNumerator = 0;
        uint32_t FpsDenominator = 0;
        uint32_t FrameCount = 0;
        Core::Asset::AssetPackageFourCC CodecFourCC = Core::Asset::CookedVideoFormatV0::CodecFourCC;
        uint16_t BitDepth = Core::Asset::CookedVideoFormatV0::BitDepth;
    };

    /// 検査済みの NVVID のヘッダと索引から映像の形式を取り出す。
    [[nodiscard]] VideoStreamFormat MakeVideoStreamFormat(const Core::Asset::CookedVideoInfo& info) noexcept;

    /// 各行の長さと行の先頭どうしの間隔は標本数で表す。
    struct VideoPlaneLayout
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t StrideSamples = 0;

        bool operator==(const VideoPlaneLayout&) const = default;
    };

    struct VideoFrameLayout
    {
        VideoPlaneLayout Y;
        VideoPlaneLayout U;
        VideoPlaneLayout V;
        size_t TotalSamples = 0;

        bool operator==(const VideoFrameLayout&) const = default;
    };

    /// 行末に余白のない YUV420 の配置を求める。色差面の幅と高さはそれぞれ切り上げる。
    [[nodiscard]] bool TryMakeVideoFrameLayout(uint32_t width, uint32_t height, VideoFrameLayout& out) noexcept;

    /// コマ番号から先頭を基準とした表示時刻を求め、1 ナノ秒未満を切り捨てる。
    /// フレームレートが無効な場合や時刻が範囲を超える場合は出力を変えない。
    [[nodiscard]] bool TryGetFrameTime(const VideoStreamFormat& format, uint64_t pts, int64_t& outNanoseconds) noexcept;
} // namespace NorvesLib::Modules::Video
