#pragma once

#include "AudioMeasure.h"
#include "Asset/CookedAudioFormat.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::AssetImport
{
    struct AudioImportSettings;
}

namespace NorvesLib::Tools::AssetCook
{
    struct AudioCookResult
    {
        Core::Container::VariableArray<uint8_t> NvaudBytes;
        uint64_t SourceHash = 0;
        uint32_t SampleRate = 0;
        uint16_t ChannelCount = 0;
        uint16_t BlockAlignment = 0;
        uint64_t FrameCount = 0;
        uint32_t EntryType = 0;
        Core::Container::AnsiString EntryTypeText;
        uint32_t CookedVersion = 0;
        Core::Asset::CookedAudioCodec Codec = Core::Asset::CookedAudioCodec::Pcm16;
        bool bHasLoop = false;
        uint64_t LoopStartFrame = 0;
        uint64_t LoopEndFrame = 0; // 終端はループに含めない。
        AudioMeasurement Measurement;
        uint64_t ClippedSamples = 0;
        uint64_t TrimmedFrames = 0;
        bool bNormalized = false;
        double NormalizeGainDb = 0;
        float GainDb = 0;
        Core::Asset::CookedAudioCategory Category = Core::Asset::CookedAudioCategory::Unspecified;
        Core::Container::VariableArray<Core::Container::AnsiString> Warnings;
    };

    [[nodiscard]] bool IsSupportedAudioCookFormat(Core::Container::AnsiStringView format);

    [[nodiscard]] bool CookWaveToNvaud(const uint8_t* sourceData,
                                       size_t sourceSize,
                                       Core::Container::AnsiStringView format,
                                       const Core::AssetImport::AudioImportSettings& settings,
                                       AudioCookResult& outResult,
                                       Core::Container::AnsiString& outError);

    /// Ogg Vorbis を圧縮したまま NVAUD v1 に収める。全フレームを復号できた入力だけを受け付ける。
    [[nodiscard]] bool CookOggToNvaudV1(const uint8_t* sourceData, size_t sourceSize,
                                       const Core::AssetImport::AudioImportSettings& settings,
                                       AudioCookResult& outResult, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
