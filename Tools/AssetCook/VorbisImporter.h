#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct DecodedVorbis
    {
        Core::Container::VariableArray<int16_t> Samples; // フレームごとに各チャンネルを並べる。
        uint64_t FrameCount = 0;
        uint32_t SampleRate = 0;
        uint16_t ChannelCount = 0;

        // MeasurePcm16 に渡せるリトルエンディアンの PCM16 のバイト列。
        [[nodiscard]] Core::Container::Span<const uint8_t> GetPcmBytes() const;
    };

    [[nodiscard]] bool DecodeVorbisPcm16(Core::Container::Span<const uint8_t> oggBytes, DecodedVorbis& outAudio,
                                         Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
