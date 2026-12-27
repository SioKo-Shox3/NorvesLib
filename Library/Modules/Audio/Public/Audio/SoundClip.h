#pragma once

#include "Asset/CookedAudioFormat.h"
#include "Audio/AudioTypes.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Modules::Audio
{
    class AudioClipResource;
    class AudioStreamResource;

    /// 音の定義に含まれる音声 1 本。コピーした値は同じ資源を共有する。
    class SoundClip
    {
    public:
        SoundClip() = default;
        explicit SoundClip(Core::Container::TSharedPtr<AudioClipResource> pcmClip) noexcept;
        explicit SoundClip(Core::Container::TSharedPtr<AudioStreamResource> stream) noexcept;

        [[nodiscard]] bool IsValid() const;
        [[nodiscard]] bool IsStream() const noexcept;
        [[nodiscard]] Core::Container::TSharedPtr<AudioClipResource> GetPcmClip() const noexcept;
        [[nodiscard]] Core::Container::TSharedPtr<AudioStreamResource> GetStream() const noexcept;

        /// ストリームの場合は復号後の PCM16 の形式を返す。
        [[nodiscard]] AudioPcmFormat GetFormat() const noexcept;
        [[nodiscard]] uint64_t GetFrameCount() const noexcept;
        [[nodiscard]] Core::Asset::CookedAudioCategory GetCookedCategory() const noexcept;
        [[nodiscard]] float GetGainDb() const noexcept;
        [[nodiscard]] bool HasLoop() const noexcept;
        [[nodiscard]] uint64_t GetLoopStartFrame() const noexcept;
        /// ループ範囲に含まれない最初のフレーム番号を返す。
        [[nodiscard]] uint64_t GetLoopEndFrame() const noexcept;

        /// ヘッダを除いた音声データの所有権を共有する。ストリームは圧縮されたまま返す。
        [[nodiscard]] Core::Asset::AssetBlob GetPayloadBlob() const;

    private:
        Core::Container::TSharedPtr<AudioClipResource> m_PcmClip;
        Core::Container::TSharedPtr<AudioStreamResource> m_Stream;
    };
}
