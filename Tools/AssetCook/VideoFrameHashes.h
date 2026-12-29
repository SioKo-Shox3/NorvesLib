#pragma once

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    /// Y・U・V の面ごとに FNV-1a64 を初期値から計算する。初期値と素数は ComputeAssetPackagePayloadHash と同じ。
    /// 左上から行ごとに有効な画素だけを左から右へ読み、行末の余白は含めない。
    /// 1 標本はリトルエンディアンの 16 ビットで、下位 10 ビットに値を入れ、上位 6 ビットは 0 とする。
    struct VideoFrameHash
    {
        uint64_t Y = 0;
        uint64_t U = 0;
        uint64_t V = 0;

        bool operator==(const VideoFrameHash&) const = default;
    };
}
