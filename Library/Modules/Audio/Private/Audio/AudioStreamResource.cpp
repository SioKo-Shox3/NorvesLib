#include "Audio/AudioStreamResource.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Audio
{
    IMPLEMENT_CLASS(AudioStreamResource, Core::Resource)

    AudioStreamResource::AudioStreamResource() = default;

    AudioStreamResource::AudioStreamResource(const Core::FieldInitializer* initializer)
        : Core::Resource(initializer)
    {
    }

    AudioStreamResource::AudioStreamResource(const Core::IUnknown* sourceObject)
        : Core::Resource(sourceObject)
    {
    }

    AudioStreamResource::AudioStreamResource(Core::Asset::CookedAudioData audio)
        : m_Audio(std::move(audio))
    {
        Load();
    }

    AudioStreamResource::~AudioStreamResource()
    {
        Finalize();
    }

    void AudioStreamResource::Initialize()
    {
        Core::Resource::Initialize();
    }

    void AudioStreamResource::Finalize()
    {
        Unload();
        Core::Resource::Finalize();
    }

    bool AudioStreamResource::Load()
    {
        m_Format = {
            .SampleRate = m_Audio.SampleRate,
            .ChannelCount = m_Audio.ChannelCount,
            .BitsPerSample = 16,
            .BlockAlignment = static_cast<uint16_t>(m_Audio.ChannelCount * sizeof(int16_t))
        };

        if (HasValidPayload())
        {
            if (const auto decoder = CreateVorbisDecoder(GetEncodedBytes()))
            {
                const auto info = decoder->GetInfo();
                if (info.SampleRate == m_Audio.SampleRate && info.ChannelCount == m_Audio.ChannelCount &&
                    info.TotalFrames == m_Audio.TotalFrames)
                {
                    SetResourceState(Core::ResourceState::Loaded);
                    return true;
                }
            }
        }
        SetResourceState(Core::ResourceState::Failed);
        return false;
    }

    void AudioStreamResource::Unload()
    {
        m_Audio = {};
        m_Format = {};
        SetResourceState(Core::ResourceState::Unloaded);
    }

    bool AudioStreamResource::HasValidPayload() const noexcept
    {
        return m_Audio.SourceBlob.IsValid() && m_Audio.FormatVersion == Core::Asset::CookedAudioFormatV1::VersionMajor &&
               m_Audio.Codec == Core::Asset::CookedAudioCodec::Vorbis && !GetEncodedBytes().empty() &&
               m_Format.IsSupported() && m_Audio.TotalFrames != 0 && std::isfinite(m_Audio.GainDb) &&
               (!m_Audio.HasLoop || (m_Audio.LoopStartFrame < m_Audio.LoopEndFrame && m_Audio.LoopEndFrame <= m_Audio.TotalFrames));
    }

    bool AudioStreamResource::IsValid() const
    {
        return Core::Resource::IsValid() && HasValidPayload();
    }

    size_t AudioStreamResource::GetMemorySize() const
    {
        return sizeof(AudioStreamResource) + m_Audio.PayloadSize;
    }

    const AudioPcmFormat& AudioStreamResource::GetFormat() const noexcept
    {
        return m_Format;
    }

    uint64_t AudioStreamResource::GetFrameCount() const noexcept
    {
        return m_Audio.TotalFrames;
    }

    bool AudioStreamResource::HasLoop() const noexcept
    {
        return m_Audio.HasLoop;
    }

    uint64_t AudioStreamResource::GetLoopStartFrame() const noexcept
    {
        return m_Audio.LoopStartFrame;
    }

    uint64_t AudioStreamResource::GetLoopEndFrame() const noexcept
    {
        return m_Audio.LoopEndFrame;
    }

    float AudioStreamResource::GetGainDb() const noexcept
    {
        return m_Audio.GainDb;
    }

    Core::Asset::CookedAudioCategory AudioStreamResource::GetCookedCategory() const noexcept
    {
        return m_Audio.Category;
    }

    const Core::Asset::CookedAudioData& AudioStreamResource::GetCookedAudio() const noexcept
    {
        return m_Audio;
    }

    const Core::Asset::AssetBlob& AudioStreamResource::GetSourceBlob() const noexcept
    {
        return m_Audio.SourceBlob;
    }

    Core::Container::Span<const uint8_t> AudioStreamResource::GetEncodedBytes() const noexcept
    {
        return m_Audio.GetEncodedBytes();
    }

    Core::Container::TUniquePtr<IAudioDecoder> AudioStreamResource::CreateDecoder() const
    {
        if (!IsValid())
        {
            return {};
        }
        return CreateVorbisDecoder(GetEncodedBytes());
    }
}
