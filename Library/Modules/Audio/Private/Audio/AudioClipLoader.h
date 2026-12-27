#pragma once

#include "Audio/SoundClip.h"
#include "Container/StringView.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Modules::Audio::Private
{
    enum class AudioClipLoadResult : uint8_t
    {
        Success,
        NotCooked,
        ParseFailed,
        UnsupportedFormat,
        InvalidPayload,
        UnsupportedCodec,
    };

    // cook 済みを優先し、無ければばらの PCM16 WAV を読む。
    // 失敗時は outClip を空にする。成功時は PCM または圧縮した音声をクリップが保持する。
    [[nodiscard]] AudioClipLoadResult LoadAudioClip(const Core::Asset::AssetSystem& assets,
                                                    Core::Container::AnsiStringView logicalPath,
                                                    SoundClip& outClip);
} // namespace NorvesLib::Modules::Audio::Private
