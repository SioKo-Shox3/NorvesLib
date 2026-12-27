#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct ImportedAudio
    {
        // モノラルは 1 列、ステレオは左右の順に 2 列で保持する。
        Core::Container::VariableArray<Core::Container::VariableArray<float>> Channels;
        uint64_t FrameCount = 0;
        uint32_t SampleRate = 0;
        bool bPcm16Exact = false; // PCM16 から読み取った値を変更していない場合に限る。
        bool bHasLoop = false;
        uint64_t LoopStartFrame = 0;
        uint64_t LoopEndFrame = 0; // この位置はループに含めない。
        Core::Container::VariableArray<Core::Container::AnsiString> Warnings;
    };

    [[nodiscard]] bool ImportWave(const uint8_t* sourceData, size_t sourceSize,
                                  ImportedAudio& outAudio, Core::Container::AnsiString& outError);

    /// 44.1 kHz と 48 kHz はそのまま保持し、それ以外はループ位置とともに 48 kHz に変換する。
    [[nodiscard]] bool ResampleImportedAudio(ImportedAudio& audio, Core::Container::AnsiString& outError);

    /// フレームごとに各チャンネルの PCM16 をリトルエンディアンで並べる。
    [[nodiscard]] bool QuantizeImportedAudioToPcm16(ImportedAudio& audio,
                                                    Core::Container::VariableArray<uint8_t>& outPcmBytes,
                                                    Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
