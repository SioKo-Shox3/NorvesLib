#pragma once

#include "Audio/AudioTypes.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    struct CookedAudioData;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Modules::Audio
{
    class IAudioService;
} // namespace NorvesLib::Modules::Audio

namespace NorvesLib::Modules::Video
{
    /// 動画に付く音声のボイスを GameThread で所有する。
    /// 破棄待ちの間も音声サービスを使う。ハンドルを手放すまでサービスを有効に保つこと。
    /// 動画モジュールの終了時は再生を閉じた後、音声サービスの終了前に DetachService を呼ぶ。
    class VideoAudioTrack final
    {
    public:
        VideoAudioTrack() = default;
        ~VideoAudioTrack();
        VideoAudioTrack(const VideoAudioTrack&) = delete;
        VideoAudioTrack& operator=(const VideoAudioTrack&) = delete;
        VideoAudioTrack(VideoAudioTrack&&) = delete;
        VideoAudioTrack& operator=(VideoAudioTrack&&) = delete;

        /// 以前のボイスを手放し、再生開始を待つ。ずれは NVVID の AudioOffsetMicroseconds を渡す。
        [[nodiscard]] bool Create(Audio::IAudioService& service, const Core::Asset::CookedAudioData& audio,
                                  int64_t offsetMicroseconds, Audio::AudioBusId outputBus, float volume);

        /// 動画の時刻が GetStartTime() に達したときに呼ぶ。
        [[nodiscard]] bool Start();
        bool SetPaused(bool bPaused);
        void Release();
        void RetryPendingRelease();

        /// 終了時に残ったボイスの破棄を音声モジュールに任せる。
        void DetachService() noexcept;

        /// 開始待ちと一時停止中を含み、破棄待ちは除く。
        [[nodiscard]] bool IsActive() const noexcept
        {
            return m_Service != nullptr && !m_bReleasePending;
        }

        /// 動画の先頭から音声を鳴らし始めるまでの時間をナノ秒で返す。
        [[nodiscard]] int64_t GetStartTime() const noexcept
        {
            return m_StartTime;
        }

        /// 動画先頭からのナノ秒と、飛ばした分を除く再生標本フレーム数を返す。失敗時は両方とも変えない。
        [[nodiscard]] bool TryGetPosition(int64_t& outPosition, uint64_t& outSamples) const;

    private:
        Audio::IAudioService* m_Service = nullptr;
        Audio::VoiceHandle m_Voice;
        bool m_bReleasePending = false;
        uint32_t m_SampleRate = 0;
        int64_t m_StartTime = 0;
    };
} // namespace NorvesLib::Modules::Video
