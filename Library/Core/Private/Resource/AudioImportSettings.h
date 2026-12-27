#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Resource/ImportSettings.h"
#include <cstdint>

namespace NorvesLib::Core::AssetImport
{
    // audio 節で明示したキーを、値が既定値と同じ場合も記録する。
    enum AudioImportKey : uint32_t
    {
        AudioKeyCategory = 1u << 0,
        AudioKeyGainDb = 1u << 1,
        AudioKeyMonoDownmix = 1u << 2,
        AudioKeyTrim = 1u << 3,
        AudioKeyNormalize = 1u << 4,
        AudioKeyLoop = 1u << 5,
        AudioKeyMetaSource = 1u << 6,
        AudioKeyMetaConversion = 1u << 7,
    };

    // 各値は CookedAudioCategory と同じ。
    enum class AudioImportCategory : uint8_t { Unspecified, Sfx, Ambience, Footstep, Music, Ui };
    enum class AudioLoopMode : uint8_t { None, Smpl, Manual, Auto };

    struct AudioTrimSettings
    {
        double ThresholdDb = 0;
        double MinKeepMs = 0;
        double FadeMs = 0;
    };

    struct AudioNormalizeSettings
    {
        double TargetLufs = 0;
        double TruePeakDb = 0;
    };

    struct AudioLoopSettings
    {
        AudioLoopMode Mode = AudioLoopMode::None;
        // 入力のフレーム番号で指定し、終端は含めない。
        uint64_t StartFrame = 0;
        uint64_t EndFrame = 0;
        double CrossfadeMs = 0;
    };

    struct AudioImportSettings
    {
        uint32_t Keys = 0;
        AudioImportCategory Category = AudioImportCategory::Unspecified;
        double GainDb = 0;
        bool bMonoDownmix = false;
        AudioTrimSettings Trim;
        AudioNormalizeSettings Normalize;
        AudioLoopSettings Loop;
        Container::AnsiString MetaSource;
        Container::AnsiString MetaConversion;

        [[nodiscard]] bool IsPresent() const noexcept { return Keys != 0; }
        [[nodiscard]] bool Has(AudioImportKey key) const noexcept { return (Keys & key) != 0; }
    };

    // 音声用の設定文書全体を検証し、成功したときだけ出力を置き換える。
    [[nodiscard]] SettingsResult ParseAudioImportDocument(const JsonValue& root, AudioImportSettings& out);

    inline constexpr uint32_t AudioImportSettingsCanonicalVersion = 1;

    // 版と Keys に続けて、指定された値をビット順に並べる。指定がなければ空の配列を返す。
    [[nodiscard]] Container::VariableArray<uint8_t> EncodeCanonicalAudioSettings(const AudioImportSettings& settings);
    // 指定があるときだけ、正規化したデータの長さと本体を FNV-1a で連結する。
    [[nodiscard]] uint64_t AppendAudioImportSettingsHash(uint64_t hash, const AudioImportSettings& settings);
} // namespace NorvesLib::Core::AssetImport
