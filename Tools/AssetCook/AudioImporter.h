#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::AssetImport
{
    struct AudioImportSettings;
}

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
        uint64_t ClippedSamples = 0; // 量子化の直前に振幅の絶対値が 1.0 を超えたサンプル数。
    };

    [[nodiscard]] bool ImportWave(const uint8_t* sourceData, size_t sourceSize,
                                  ImportedAudio& outAudio, Core::Container::AnsiString& outError);

    /// WAV の読み取り後、レート変換の前に入力のフレーム位置でループを設定する。
    [[nodiscard]] bool ApplyAudioLoopSettings(ImportedAudio& audio, const Core::AssetImport::AudioImportSettings& settings,
                                              Core::Container::AnsiString& outError);

    struct VorbisLoop
    {
        bool bHasLoop = false;
        uint64_t StartFrame = 0;
        uint64_t EndFrame = 0; // この位置はループに含めない。
    };

    /// audio.loop の指定と Vorbis のコメントの LOOPSTART・LOOPLENGTH から、ループの範囲を決める。
    /// oggBytes には CreateVorbisDecoder が受け入れたバイト列を渡す。
    [[nodiscard]] bool ResolveVorbisLoop(Core::Container::Span<const uint8_t> oggBytes, uint64_t totalFrames,
                                         const Core::AssetImport::AudioImportSettings& settings,
                                         VorbisLoop& outLoop, Core::Container::AnsiString& outError);

    /// 44.1 kHz と 48 kHz はそのまま保持し、それ以外はループ位置とともに 48 kHz に変換する。
    [[nodiscard]] bool ResampleImportedAudio(ImportedAudio& audio, Core::Container::AnsiString& outError);

    /// ラウドネスの正規化後、指定に応じてループの範囲を自動で決め、末尾にクロスフェードを掛ける。
    [[nodiscard]] bool FinalizeAudioLoop(ImportedAudio& audio, const Core::AssetImport::AudioImportSettings& settings,
                                         Core::Container::AnsiString& outError);

    /// フレームごとに各チャンネルの PCM16 をリトルエンディアンで並べる。
    [[nodiscard]] bool QuantizeImportedAudioToPcm16(ImportedAudio& audio,
                                                    Core::Container::VariableArray<uint8_t>& outPcmBytes,
                                                    Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
