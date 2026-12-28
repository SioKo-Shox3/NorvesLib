#include "Video/VideoAudioTrack.h"

#include "Asset/CookedAudioFormat.h"
#include "Asset/CookedVideoFormat.h"
#include "Audio/AudioClipResource.h"
#include "Audio/AudioStreamResource.h"
#include "Audio/IAudioService.h"
#include "Container/PointerTypes.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Modules::Video
{
    namespace
    {
        bool SucceededOrUnchanged(Audio::AudioResult result)
        {
            return result == Audio::AudioResult::Success || result == Audio::AudioResult::AlreadyInState;
        }
    } // 無名名前空間

    VideoAudioTrack::~VideoAudioTrack()
    {
        Release();
    }

    bool VideoAudioTrack::Create(Audio::IAudioService& service, const Core::Asset::CookedAudioData& audio,
                                 int64_t offsetMicroseconds, Audio::AudioBusId outputBus, float volume)
    {
        Release();
        if (m_bReleasePending)
        {
            return false;
        }

        constexpr int64_t maxOffset = Core::Asset::CookedVideoFormatV0::MaxAudioOffsetMicroseconds;
        if (offsetMicroseconds < -maxOffset || offsetMicroseconds > maxOffset || audio.SampleRate == 0)
        {
            return false;
        }

        Audio::AudioVoiceDesc desc;
        desc.OutputBus = outputBus;
        desc.bLoop = false;
        if (offsetMicroseconds < 0)
        {
            // NVVID のずれは最大 1 時間。1 標本フレーム未満の端数は切り捨てる。
            desc.StartFrame = static_cast<uint64_t>(-offsetMicroseconds) * audio.SampleRate / 1'000'000;
        }
        if (desc.StartFrame >= audio.TotalFrames)
        {
            return false;
        }

        Audio::VoiceHandle voice;
        switch (audio.Codec)
        {
        case Core::Asset::CookedAudioCodec::Pcm16:
        {
            const auto clip = Core::Container::MakeShared<Audio::AudioClipResource>(audio);
            if (!clip || !clip->IsValid() || service.CreateVoice(clip, desc, voice) != Audio::AudioResult::Success)
            {
                return false;
            }
            break;
        }
        case Core::Asset::CookedAudioCodec::Vorbis:
        {
            const auto stream = Core::Container::MakeShared<Audio::AudioStreamResource>(audio);
            if (!stream || !stream->IsValid() || service.CreateStreamVoice(stream, desc, voice) != Audio::AudioResult::Success)
            {
                return false;
            }
            break;
        }
        default:
            return false;
        }

        m_Service = &service;
        m_Voice = voice;
        if (service.SetVoiceVolume(voice, volume) != Audio::AudioResult::Success)
        {
            Release();
            return false;
        }
        m_SampleRate = audio.SampleRate;
        m_StartTime = offsetMicroseconds > 0 ? offsetMicroseconds * 1'000 : 0;
        return true;
    }

    bool VideoAudioTrack::Start()
    {
        return IsActive() && SucceededOrUnchanged(m_Service->StartVoice(m_Voice));
    }

    bool VideoAudioTrack::SetPaused(bool bPaused)
    {
        if (!IsActive())
        {
            return false;
        }
        return SucceededOrUnchanged(bPaused ? m_Service->PauseVoice(m_Voice) : m_Service->ResumeVoice(m_Voice));
    }

    void VideoAudioTrack::Release()
    {
        if (!m_Service)
        {
            return;
        }

        const auto result = m_Service->AbortVoice(m_Voice);
        Audio::AudioVoiceState state;
        if (result != Audio::AudioResult::Success && result != Audio::AudioResult::StaleHandle &&
            m_Service->GetVoiceState(m_Voice, state) == Audio::AudioResult::Success &&
            state != Audio::AudioVoiceState::Destroyed && state != Audio::AudioVoiceState::Quarantined)
        {
            if (!m_bReleasePending)
            {
                m_bReleasePending = true;
                NORVES_LOG_WARNING("Video", "%s", "動画の音声ボイスを破棄できませんでした。次の更新で再試行します。");
            }
            return;
        }
        DetachService();
    }

    void VideoAudioTrack::RetryPendingRelease()
    {
        if (m_bReleasePending)
        {
            Release();
        }
    }

    void VideoAudioTrack::DetachService() noexcept
    {
        m_bReleasePending = false;
        m_Service = nullptr;
        m_Voice = {};
        m_SampleRate = 0;
        m_StartTime = 0;
    }

    bool VideoAudioTrack::TryGetPosition(int64_t& outPosition, uint64_t& outSamples) const
    {
        uint64_t samples = 0;
        if (!IsActive() || m_Service->GetVoicePlayedSamples(m_Voice, samples) != Audio::AudioResult::Success)
        {
            return false;
        }

        // 累計を整数秒と端数に分け、開始時刻と端数を含めて収まるかを乗算前に確かめる。
        constexpr uint64_t nsPerSecond = 1'000'000'000;
        const uint64_t seconds = samples / m_SampleRate;
        const uint64_t fraction = (samples % m_SampleRate) * nsPerSecond / m_SampleRate;
        const uint64_t base = static_cast<uint64_t>(m_StartTime) + fraction;
        if (seconds > (INT64_MAX - base) / nsPerSecond)
        {
            return false;
        }

        outPosition = static_cast<int64_t>(base + seconds * nsPerSecond);
        outSamples = samples;
        return true;
    }
} // namespace NorvesLib::Modules::Video
