#include "Audio/AudioClipResource.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Audio
{
    IMPLEMENT_CLASS(AudioClipResource, Core::Resource)

    AudioClipResource::AudioClipResource() = default;

    AudioClipResource::AudioClipResource(const Core::FieldInitializer* initializer)
        : Core::Resource(initializer)
    {
    }

    AudioClipResource::AudioClipResource(const Core::IUnknown* sourceObject)
        : Core::Resource(sourceObject)
    {
    }

    AudioClipResource::AudioClipResource(Core::Asset::AssetBlob pcmBlob,
                                         AudioPcmFormat format,
                                         uint64_t frameCount)
        : m_PcmBlob(std::move(pcmBlob)),
          m_Format(format),
          m_FrameCount(frameCount)
    {
        Load();
    }

    AudioClipResource::AudioClipResource(Core::Asset::CookedAudioData audio)
    {
        if (audio.Codec == Core::Asset::CookedAudioCodec::Pcm16)
        {
            m_PcmBlob = audio.SourceBlob.TryCreateSubBlob(audio.PayloadOffset, audio.PayloadSize);
            m_Format = {audio.SampleRate, audio.ChannelCount, audio.BitsPerSample, audio.BlockAlignment};
            m_FrameCount = audio.FrameCount;
            m_bHasLoop = audio.HasLoop;
            m_LoopStartFrame = audio.LoopStartFrame;
            m_LoopEndFrame = audio.LoopEndFrame;
            m_GainDb = audio.GainDb;
            m_CookedCategory = audio.Category;
        }
        Load();
    }

    AudioClipResource::~AudioClipResource()
    {
        Finalize();
    }

    void AudioClipResource::Initialize()
    {
        Core::Resource::Initialize();
    }

    void AudioClipResource::Finalize()
    {
        Unload();
        Core::Resource::Finalize();
    }

    bool AudioClipResource::Load()
    {
        const bool bValidPayload = HasValidPayload();
        SetResourceState(bValidPayload ? Core::ResourceState::Loaded : Core::ResourceState::Failed);
        return bValidPayload;
    }

    void AudioClipResource::Unload()
    {
        m_PcmBlob = Core::Asset::AssetBlob::Invalid();
        m_Format = {};
        m_FrameCount = 0;
        m_bHasLoop = false;
        m_LoopStartFrame = 0;
        m_LoopEndFrame = 0;
        m_GainDb = 0.0f;
        m_CookedCategory = Core::Asset::CookedAudioCategory::Unspecified;
        SetResourceState(Core::ResourceState::Unloaded);
    }

    bool AudioClipResource::IsValid() const
    {
        return Core::Resource::IsValid() && HasValidPayload();
    }

    bool AudioClipResource::HasValidPayload() const noexcept
    {
        if (!m_PcmBlob.IsValid() || m_PcmBlob.IsEmpty() || !m_Format.IsSupported() ||
            m_FrameCount == 0 || !std::isfinite(m_GainDb))
        {
            return false;
        }
        if (m_bHasLoop && (m_LoopStartFrame >= m_LoopEndFrame || m_LoopEndFrame > m_FrameCount))
        {
            return false;
        }
        const size_t size = m_PcmBlob.GetSize();
        return size % m_Format.BlockAlignment == 0 && size / m_Format.BlockAlignment == m_FrameCount;
    }

    size_t AudioClipResource::GetMemorySize() const
    {
        return sizeof(AudioClipResource) + m_PcmBlob.GetSize();
    }

    const AudioPcmFormat& AudioClipResource::GetFormat() const noexcept
    {
        return m_Format;
    }

    uint64_t AudioClipResource::GetFrameCount() const noexcept
    {
        return m_FrameCount;
    }

    bool AudioClipResource::HasLoop() const noexcept
    {
        return m_bHasLoop;
    }

    uint64_t AudioClipResource::GetLoopStartFrame() const noexcept
    {
        return m_LoopStartFrame;
    }

    uint64_t AudioClipResource::GetLoopEndFrame() const noexcept
    {
        return m_LoopEndFrame;
    }

    float AudioClipResource::GetGainDb() const noexcept
    {
        return m_GainDb;
    }

    Core::Asset::CookedAudioCategory AudioClipResource::GetCookedCategory() const noexcept
    {
        return m_CookedCategory;
    }

    Core::Asset::AssetBlob AudioClipResource::GetPcmBlob() const
    {
        return m_PcmBlob;
    }

    Core::Container::Span<const uint8_t> AudioClipResource::GetPcmBytes() const noexcept
    {
        return m_PcmBlob.GetSpan();
    }
} // namespace NorvesLib::Modules::Audio
