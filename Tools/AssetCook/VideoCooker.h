#pragma once

#include "VideoFrameHashes.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct VideoCookSettings
    {
        Core::Container::AnsiString AudioLogicalPath;
        int64_t AudioOffsetMicroseconds = 0;
    };

    struct VideoCookResult
    {
        Core::Container::VariableArray<uint8_t> NvvidBytes;
        Core::Container::VariableArray<VideoFrameHash> FrameHashes;
        uint64_t SourceHash = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t FpsNumerator = 0;
        uint32_t FpsDenominator = 0;
        uint32_t FrameCount = 0;
        uint32_t KeyframeCount = 0; // AV1 のヘッダで確認できたキーフレームの数。先頭も未確認なら数えない。
        bool bFirstFrameKeyConfirmed = false; // 先頭がキーフレームだと AV1 のヘッダで確認できたか。
    };

    [[nodiscard]] bool IsSupportedVideoCookFormat(Core::Container::AnsiStringView format);

    [[nodiscard]] bool ValidateVideoCookSettings(const VideoCookSettings& settings,
                                                Core::Container::AnsiString& outError);

    /// 一括処理で再変換が必要かを判定するときも、同じ入力と設定から計算する。
    [[nodiscard]] uint64_t ComputeVideoCookSourceHash(const uint8_t* sourceData,
                                                      size_t sourceSize,
                                                      Core::Container::AnsiStringView format,
                                                      const VideoCookSettings& settings);

    [[nodiscard]] bool CookIvfToNvvid(const uint8_t* sourceData,
                                      size_t sourceSize,
                                      Core::Container::AnsiStringView format,
                                      const VideoCookSettings& settings,
                                      VideoCookResult& outResult,
                                      Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
