#pragma once

#include "Container/Span.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    /// 44.1 kHz または 48 kHz のモノラル・ステレオ波形をチャンネルごとに参照する。
    struct AudioSampleView
    {
        const float* Channels[2] = {};
        uint32_t ChannelCount = 0;
        uint64_t FrameCount = 0;
        uint32_t SampleRate = 0;
    };

    struct AudioLoudness
    {
        bool bMeasured = false;
        double Lufs = 0;
    };

    struct AudioMeasurement
    {
        double DurationSeconds = 0;
        bool bHasPeak = false; // 全サンプルがゼロなら値なし。
        double PeakDbfs = 0;
        bool bHasLoudness = false;
        double IntegratedLufs = 0;
        bool bHasSeam = false; // 有効なループがなければ値なし。
        double SeamDifferenceRms = 0;
    };

    [[nodiscard]] AudioLoudness MeasureIntegratedLoudness(const AudioSampleView& samples);

    /// 元のサンプルと補間したサンプルの最大振幅を返す。1.0 が 0 dBTP に相当する。
    [[nodiscard]] double MeasureTruePeak(const AudioSampleView& samples);

    /// フレームごとに並んだリトルエンディアンの PCM16 を測る。ループの終端は含めない。
    [[nodiscard]] AudioMeasurement MeasurePcm16(Core::Container::Span<const uint8_t> pcm, uint16_t channelCount,
                                                uint32_t sampleRate, bool bHasLoop, uint64_t loopStart, uint64_t loopEnd);
} // namespace NorvesLib::Tools::AssetCook
