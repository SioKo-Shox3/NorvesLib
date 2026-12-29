#include "Video/VideoPlayer.h"

#include "Asset/AssetSystem.h"
#include "Audio/IAudioModule.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Video::Private
{
    namespace Container = Core::Container;

    namespace
    {
        int64_t ToNanoseconds(float deltaSeconds)
        {
            if (!(deltaSeconds > 0.0f))
            {
                return 0;
            }
            const double ns = static_cast<double>(deltaSeconds) * 1'000'000'000.0;
            return ns >= static_cast<double>(INT64_MAX) ? INT64_MAX : static_cast<int64_t>(ns);
        }

        int64_t GetTargetTime(int64_t position, int64_t latency)
        {
            // 負の補正で先のフレームを選ぶ場合も、加算が表現範囲を超えないようにする。
            if (latency < 0 && position > INT64_MAX + latency)
            {
                return INT64_MAX;
            }
            return position > latency ? position - latency : 0;
        }
    } // 無名名前空間

    VideoPlayer::VideoPlayer(Core::Module::ModuleRegistry& registry, VideoDecoderFactory createDecoder,
                             VideoDecoderOptions decoderOptions)
        : m_Registry(registry), m_CreateDecoder(createDecoder), m_DecoderOptions(decoderOptions)
    {
    }

    VideoPlayer::~VideoPlayer()
    {
        Close();
    }

    void VideoPlayer::Shutdown()
    {
        Close();
        m_Audio.DetachService();
        m_Engine = nullptr;
    }

    bool VideoPlayer::Open(const VideoPlaybackDesc& desc)
    {
        Close();
        if (desc.LogicalPath.empty())
        {
            Stop(VideoPlaybackState::Failed, VideoPlaybackError::AssetNotFound);
            return false;
        }
        if (!m_CreateDecoder)
        {
            Stop(VideoPlaybackState::Failed, VideoPlaybackError::DecoderUnavailable);
            return false;
        }

        VideoDecodeRequest request;
        if (m_Engine)
        {
            request.Assets = m_Engine->GetTerrainSystem().GetAssetSystem();
        }
        if (Container::IsNull(request.Assets) ||
            !request.Assets->FindCookedVariant(desc.LogicalPath, Core::Asset::AssetKind::Video, desc.Variant).ShouldUseCooked())
        {
            Stop(VideoPlaybackState::Failed, VideoPlaybackError::AssetNotFound);
            return false;
        }
        request.LogicalPath = desc.LogicalPath;
        request.Variant = desc.Variant;
        request.QueueFrameCount = desc.QueueFrameCount;
        request.Decoder = m_CreateDecoder(m_DecoderOptions);
        m_Worker = Container::MakeUnique<VideoDecodeWorker>();
        if (!m_Worker->Start(std::move(request)))
        {
            Stop(VideoPlaybackState::Failed, m_Worker->GetStatus().Error);
            return false;
        }

        constexpr int64_t maxUs = INT64_MAX / 1'000;
        m_OutputLatencyNs = std::clamp(desc.OutputLatencyMicroseconds, -maxUs, maxUs) * 1'000;
        m_Volume = desc.Volume;
        m_OutputBus = desc.OutputBus;
        m_Status.State = VideoPlaybackState::Preparing;
        return true;
    }

    bool VideoPlayer::Play()
    {
        if (m_Status.State == VideoPlaybackState::Preparing)
        {
            m_bPlayRequested = true;
            return true;
        }
        if (m_Status.State != VideoPlaybackState::Prepared)
        {
            return false;
        }

        m_bPlayRequested = false;
        m_Status.State = VideoPlaybackState::Playing;
        m_Clock = Container::MakeUnique<FrameClock>(0);
        if (m_bSuspended)
        {
            UpdatePauseState();
        }
        else
        {
            StartAudioIfDue();
        }
        return true;
    }

    bool VideoPlayer::Pause()
    {
        if (m_Status.State != VideoPlaybackState::Playing)
        {
            return false;
        }
        m_Status.State = VideoPlaybackState::Paused;
        UpdatePauseState();
        return true;
    }

    bool VideoPlayer::Resume()
    {
        if (m_Status.State != VideoPlaybackState::Paused)
        {
            return false;
        }
        m_Status.State = VideoPlaybackState::Playing;
        UpdatePauseState();
        return true;
    }

    void VideoPlayer::SetSuspended(bool bSuspended)
    {
        if (m_bSuspended != bSuspended)
        {
            m_bSuspended = bSuspended;
            UpdatePauseState();
        }
    }

    void VideoPlayer::UpdatePauseState()
    {
        const bool bPaused = m_bSuspended || m_Status.State == VideoPlaybackState::Paused;
        if (Container::IsValid(m_Clock) && !m_Clock->SetPaused(bPaused))
        {
            FallBackToFrameClock();
            m_Clock->SetPaused(bPaused);
        }
    }

    bool VideoPlayer::Skip()
    {
        switch (m_Status.State)
        {
        case VideoPlaybackState::Preparing:
        case VideoPlaybackState::Prepared:
        case VideoPlaybackState::Playing:
        case VideoPlaybackState::Paused:
            Stop(VideoPlaybackState::Skipped);
            return true;
        default:
            return false;
        }
    }

    void VideoPlayer::Stop(VideoPlaybackState state, VideoPlaybackError error)
    {
        m_Clock.reset();
        m_Audio.Release();
        if (Container::IsValid(m_Worker))
        {
            m_Worker->RequestStop();
        }
        m_bPlayRequested = false;
        m_Status.State = state;
        m_Status.Error = error;
    }

    void VideoPlayer::JoinWorker()
    {
        if (Container::IsValid(m_Worker))
        {
            m_Worker->Join();
            m_Worker.reset();
        }
    }

    bool VideoPlayer::Close()
    {
        Stop(VideoPlaybackState::Idle);
        JoinWorker();
        m_DisplayedFrame.reset();
        m_Presentation = {};
        m_Status = {};
#if NORVES_BUILD_DEVELOPMENT
        m_RepeatedFrames = 0;
#endif
        return true;
    }

    void VideoPlayer::SetPresentation(const VideoPresentation& presentation)
    {
        m_Presentation.bVisible = presentation.bVisible;
        m_Presentation.Opacity = std::isfinite(presentation.Opacity)
            ? std::clamp(presentation.Opacity, 0.0f, 1.0f) : 0.0f;
    }

    void VideoPlayer::Prepare()
    {
        m_Status.Format = m_Worker->GetFormat();
        m_Status.DurationNs = m_Worker->GetDuration();
        if (auto audio = m_Worker->TakeAudio(); Container::IsValid(audio) && !TryCreateAudio(*audio))
        {
            NORVES_LOG_WARNING("Video", "%s", "動画の音声ボイスを作成できないため、映像だけを再生します。");
        }
        m_Status.State = VideoPlaybackState::Prepared;
        if (m_bPlayRequested)
        {
            Play();
        }
    }

    bool VideoPlayer::TryCreateAudio(const Core::Asset::CookedAudioData& audio)
    try
    {
        using Core::Module::EModulePhase;
        auto* module = Audio::FindAudioModule(m_Registry);
        if (!module || (module->GetPhase() != EModulePhase::Initialized && module->GetPhase() != EModulePhase::Running) ||
            module->GetBackendStatus().Kind == Audio::AudioBackendKind::Null)
        {
            return false;
        }
        return m_Audio.Create(module->GetAudioService(), audio, m_Worker->GetAudioOffsetMicroseconds(), m_OutputBus, m_Volume);
    }
    catch (...)
    {
        // 音声リソースを確保できなくても映像の再生は続ける。
        m_Audio.Release();
        return false;
    }

    void VideoPlayer::StartAudioIfDue()
    {
        if (!m_Audio.IsActive() || m_Status.PositionNs < m_Audio.GetStartTime())
        {
            return;
        }
        if (!m_Audio.Start())
        {
            NORVES_LOG_WARNING("Video", "%s", "動画の音声を開始できないため、映像だけを再生します。");
            m_Audio.Release();
            return;
        }

        // 最初の時刻を取得できるまで、経過時間を反映した映像の時計を残す。
        auto clock = Container::MakeUnique<AudioClock>(m_Audio);
        if (!clock->Advance(0, m_Status.PositionNs))
        {
            clock.reset();
            m_Audio.Release();
            return;
        }
        m_Clock = std::move(clock);
        m_Status.ClockKind = m_Clock->GetKind();
    }

    void VideoPlayer::FallBackToFrameClock()
    {
        // 音声を借りている時計を先に破棄し、最後に取得できた時刻を引き継ぐ。
        m_Clock = Container::MakeUnique<FrameClock>(m_Status.PositionNs);
        m_Status.ClockKind = m_Clock->GetKind();
        m_Audio.Release();
    }

    void VideoPlayer::Tick(float deltaSeconds)
    {
        m_Audio.RetryPendingRelease();
        if (Container::IsNull(m_Worker))
        {
            return;
        }
        // 停止を頼んだ後は復号の段階が変わらないので、再生の状態で終了を判断する。
        if (m_Status.State == VideoPlaybackState::Skipped || m_Status.State == VideoPlaybackState::Failed ||
            m_Status.State == VideoPlaybackState::Finished)
        {
            JoinWorker();
            return;
        }

        const auto status = m_Worker->GetStatus();
        if (status.Phase == VideoDecodePhase::Failed)
        {
            Stop(VideoPlaybackState::Failed, status.Error);
            return;
        }
        if (status.Phase != VideoDecodePhase::Ready)
        {
            return;
        }
        bool bAudioStarted = false;
        if (m_Status.State == VideoPlaybackState::Preparing)
        {
            Prepare();
            // 準備完了と同時に Play が音声を開始した場合は、その時刻で最初のフレームを選ぶ。
            bAudioStarted = m_Status.ClockKind == MasterClockKind::Audio;
        }
        if (m_Status.State != VideoPlaybackState::Playing || m_bSuspended)
        {
            // 再生位置を進めずに最初のコマを表示できるようにする。
            if (Container::IsNull(m_DisplayedFrame))
            {
                m_DisplayedFrame = m_Worker->GetQueue().Advance(GetTargetTime(m_Status.PositionNs, m_OutputLatencyNs));
            }
            return;
        }
        AdvancePlayback(deltaSeconds, bAudioStarted);
    }

    void VideoPlayer::AdvancePlayback(float deltaSeconds, bool bAudioStarted)
    {
        const int64_t deltaNs = ToNanoseconds(deltaSeconds);
        if (!bAudioStarted && !m_Clock->Advance(deltaNs, m_Status.PositionNs))
        {
            if (m_Status.ClockKind == MasterClockKind::Frame)
            {
                Stop(VideoPlaybackState::Failed, VideoPlaybackError::InvalidVideoFormat);
                return;
            }
            FallBackToFrameClock();
            // 切り替えたこの更新が新しい時計の初回。次の更新から経過時間を足す。
            (void)m_Clock->Advance(0, m_Status.PositionNs);
        }
        if (m_Status.ClockKind == MasterClockKind::Frame)
        {
            StartAudioIfDue();
        }

        const int64_t targetNs = GetTargetTime(m_Status.PositionNs, m_OutputLatencyNs);
        auto& queue = m_Worker->GetQueue();
        if (auto frame = queue.Advance(targetNs))
        {
            m_DisplayedFrame = std::move(frame);
#if NORVES_BUILD_DEVELOPMENT
            NORVES_LOG_INFO("Video", "VIDEO_PROFILE pts=%llu samples=%llu dropped=%llu repeated=%llu clock=%s target_us=%lld",
                            m_DisplayedFrame->Pts, m_Clock->GetLastPlayedSamples(), queue.GetDroppedFrameCount(), m_RepeatedFrames,
                            m_Status.ClockKind == MasterClockKind::Audio ? "audio" : "frame", targetNs / 1'000);
#endif
        }
#if NORVES_BUILD_DEVELOPMENT
        else if (Container::IsValid(m_DisplayedFrame))
        {
            ++m_RepeatedFrames;
        }
#endif
        if (targetNs >= m_Status.DurationNs && queue.IsDrained())
        {
            Stop(VideoPlaybackState::Finished);
        }
    }
} // namespace NorvesLib::Modules::Video::Private
