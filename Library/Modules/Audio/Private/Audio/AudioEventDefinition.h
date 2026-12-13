// 音イベントの定義と、定義が参照する音の照会方法を定める。
#pragma once

#include "Audio/AudioEventBinding.h"
#include "Container/UnorderedMap.h"

namespace NorvesLib::Modules::Audio::Private
{
    /// 音の登録状態とステレオのクリップの有無。
    struct AudioEventSoundInfo
    {
        bool bExists = false;
        bool bHasStereoClip = false;
    };

    /// 定義の読込時にイベントが参照する音を調べる。
    class IAudioEventSoundLookup
    {
    public:
        virtual ~IAudioEventSoundLookup() = default;
        [[nodiscard]] virtual AudioEventSoundInfo FindSound(SoundId id) const = 0;
    };

    /// 名前に対応する音と、一回の再生に使う設定。
    struct AudioEventEntry
    {
        Core::Identity Name;
        SoundId Sound;
        float VolumeDb = 0.0f;
        float PitchSemitones = 0.0f;
        bool bSpatial = false;
        Core::Identity DuckTag; ///< 空なら音の定義の duck_tag を使う(SoundPlayParams::DuckTag に渡す)。
    };

    struct AudioEventDefinition
    {
        Core::Container::VariableArray<AudioEventEntry> Entries;
        Core::Container::UnorderedMap<Core::Identity, uint32_t, Core::Identity::Hasher> EntryIndexByName;

        /// 登録されたイベントを名前で引く。未登録なら nullptr を返す。
        [[nodiscard]] const AudioEventEntry* Find(Core::Identity name) const;
    };

    /// 検査に通れば定義を置き換える。誤りがあればすべて outReport に集め、以前の定義を保って false を返す。
    [[nodiscard]] bool ParseAudioEventDefinition(Core::Container::Span<const uint8_t> jsonBytes,
                                                 const IAudioEventSoundLookup& lookup, AudioEventDefinition& outDefinition,
                                                 AudioEventReloadReport& outReport);
} // namespace NorvesLib::Modules::Audio::Private
