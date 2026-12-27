#pragma once

#include "Audio/AudioClipLoader.h"
#include "Audio/ISoundSystem.h"
#include "Audio/SoundBankTypes.h"
#include "Container/Span.h"
#include "Delegate/Delegate.h"

namespace NorvesLib::Modules::Audio::Private
{
    // パスは呼び出し中だけ借りる。戻り値で読み込みの成否と失敗の理由を伝える。
    using SoundBankClipResolver = Core::Delegate<AudioClipLoadResult, const Core::Container::String&, SoundClip&>;

    struct SoundBankParseResult
    {
        bool bBankAccepted = false;
        Core::Container::VariableArray<SoundDefinition> Definitions;
        SoundBankLoadReport Report;
    };

    [[nodiscard]] SoundBankParseResult ParseSoundBank(const Core::Container::String& jsonText,
                                                       const SoundBankClipResolver& resolveClip);
    // cook 済み raw のバイト列を受け取り、先頭の UTF-8 BOM は除去する。
    [[nodiscard]] SoundBankParseResult ParseSoundBank(Core::Container::Span<const uint8_t> jsonBytes,
                                                       const SoundBankClipResolver& resolveClip);
} // namespace NorvesLib::Modules::Audio::Private
