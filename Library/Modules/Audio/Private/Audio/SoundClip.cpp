#include "Audio/SoundClip.h"

#include "Audio/AudioClipResource.h"
#include "Audio/AudioStreamResource.h"

#include <utility>

namespace NorvesLib::Modules::Audio
{
    SoundClip::SoundClip(Core::Container::TSharedPtr<AudioClipResource> pcmClip) noexcept
        : m_PcmClip(std::move(pcmClip))
    {
    }

    SoundClip::SoundClip(Core::Container::TSharedPtr<AudioStreamResource> stream) noexcept
        : m_Stream(std::move(stream))
    {
    }

    bool SoundClip::IsValid() const
    {
        return m_PcmClip ? m_PcmClip->IsValid() : m_Stream && m_Stream->IsValid();
    }

    bool SoundClip::IsStream() const noexcept
    {
        return Core::Container::IsValid(m_Stream);
    }

    Core::Container::TSharedPtr<AudioClipResource> SoundClip::GetPcmClip() const noexcept
    {
        return m_PcmClip;
    }

    Core::Container::TSharedPtr<AudioStreamResource> SoundClip::GetStream() const noexcept
    {
        return m_Stream;
    }

    AudioPcmFormat SoundClip::GetFormat() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetFormat();
        }
        return m_Stream ? m_Stream->GetFormat() : AudioPcmFormat{};
    }

    uint64_t SoundClip::GetFrameCount() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetFrameCount();
        }
        return m_Stream ? m_Stream->GetFrameCount() : 0;
    }

    Core::Asset::CookedAudioCategory SoundClip::GetCookedCategory() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetCookedCategory();
        }
        return m_Stream ? m_Stream->GetCookedCategory() : Core::Asset::CookedAudioCategory::Unspecified;
    }

    float SoundClip::GetGainDb() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetGainDb();
        }
        return m_Stream ? m_Stream->GetGainDb() : 0.0f;
    }

    bool SoundClip::HasLoop() const noexcept
    {
        return m_PcmClip ? m_PcmClip->HasLoop() : m_Stream && m_Stream->HasLoop();
    }

    uint64_t SoundClip::GetLoopStartFrame() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetLoopStartFrame();
        }
        return m_Stream ? m_Stream->GetLoopStartFrame() : 0;
    }

    uint64_t SoundClip::GetLoopEndFrame() const noexcept
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetLoopEndFrame();
        }
        return m_Stream ? m_Stream->GetLoopEndFrame() : 0;
    }

    Core::Asset::AssetBlob SoundClip::GetPayloadBlob() const
    {
        if (m_PcmClip)
        {
            return m_PcmClip->GetPcmBlob();
        }
        if (m_Stream)
        {
            const auto& audio = m_Stream->GetCookedAudio();
            return audio.SourceBlob.TryCreateSubBlob(audio.PayloadOffset, audio.PayloadSize);
        }
        return Core::Asset::AssetBlob::Invalid();
    }
}
