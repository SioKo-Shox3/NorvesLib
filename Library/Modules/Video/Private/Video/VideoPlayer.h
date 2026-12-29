#pragma once

#include "Video/IVideoDecoder.h"
#include "Video/IVideoPlayer.h"
#include "Video/MasterClock.h"
#include "Video/VideoAudioTrack.h"
#include "Video/VideoDecodeWorker.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::Module
{
    class ModuleRegistry;
} // namespace NorvesLib::Core::Module

namespace NorvesLib::Modules::Video::Private
{
    class VideoPlayer final : public IVideoPlayer
    {
    public:
        VideoPlayer(Core::Module::ModuleRegistry& registry, VideoDecoderFactory createDecoder,
                    VideoDecoderOptions decoderOptions);
        ~VideoPlayer() override;

        void SetEngine(Core::Engine::Engine* engine) { m_Engine = engine; }
        void Shutdown();
        void Tick(float deltaSeconds);
        void SetSuspended(bool bSuspended);

        bool Open(const VideoPlaybackDesc& desc) override;
        bool Play() override;
        bool Pause() override;
        bool Resume() override;
        bool Skip() override;
        bool Close() override;

        void SetPresentation(const VideoPresentation& presentation) override;
        [[nodiscard]] VideoPresentation GetPresentation() const override { return m_Presentation; }
        [[nodiscard]] VideoPlaybackStatus GetStatus() const override { return m_Status; }
        [[nodiscard]] Core::Container::TSharedPtr<const VideoFrame> GetDisplayedFrame() const override
        {
            return m_DisplayedFrame;
        }

    private:
        void Prepare();
        bool TryCreateAudio(const Core::Asset::CookedAudioData& audio);
        void StartAudioIfDue();
        void FallBackToFrameClock();
        void UpdatePauseState();
        void AdvancePlayback(float deltaSeconds, bool bAudioStarted);
        void Stop(VideoPlaybackState state, VideoPlaybackError error = VideoPlaybackError::None);
        void JoinWorker();

        Core::Module::ModuleRegistry& m_Registry;
        VideoDecoderFactory m_CreateDecoder;
        VideoDecoderOptions m_DecoderOptions;
        Core::Engine::Engine* m_Engine = nullptr;
        VideoPlaybackStatus m_Status;
        VideoPresentation m_Presentation;
        Core::Container::TUniquePtr<VideoDecodeWorker> m_Worker;
        Core::Container::TSharedPtr<const VideoFrame> m_DisplayedFrame;
        VideoAudioTrack m_Audio;
        Core::Container::TUniquePtr<IMasterClock> m_Clock;
        int64_t m_OutputLatencyNs = 0;
        float m_Volume = 1.0f;
        Audio::AudioBusId m_OutputBus = Audio::AudioBusId::Music;
        bool m_bPlayRequested = false;
        bool m_bSuspended = false;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t m_RepeatedFrames = 0;
#endif
    };
} // namespace NorvesLib::Modules::Video::Private
