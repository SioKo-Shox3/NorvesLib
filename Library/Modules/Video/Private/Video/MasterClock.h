#pragma once

#include "Video/VideoTypes.h"
#include "Debug/DebugConfig.h"

namespace NorvesLib::Modules::Video
{
    class VideoAudioTrack;

    /// GameThread で動画の表示時刻を決める。時刻は動画の先頭を 0 とするナノ秒で表す。
    class IMasterClock
    {
    public:
        virtual ~IMasterClock() = default;

        /// 1 フレームに 1 回呼ぶ。時刻を取得できなければ outPosition を変えずに false を返す。
        [[nodiscard]] virtual bool Advance(int64_t deltaNanoseconds, int64_t& outPosition) = 0;

        /// 音声を基準にしているときはボイスも一時停止・再開する。操作できなければ false を返す。
        virtual bool SetPaused(bool bPaused) = 0;
        [[nodiscard]] virtual MasterClockKind GetKind() const noexcept = 0;
#if NORVES_BUILD_DEVELOPMENT
        /// 直近の時刻の計算に使った再生標本数。映像の時計では 0 を返す。
        [[nodiscard]] virtual uint64_t GetLastPlayedSamples() const noexcept { return 0; }
#endif
    };

    class FrameClock final : public IMasterClock
    {
    public:
        explicit FrameClock(int64_t startTime);

        [[nodiscard]] bool Advance(int64_t deltaNanoseconds, int64_t& outPosition) override;
        bool SetPaused(bool bPaused) override;

        [[nodiscard]] MasterClockKind GetKind() const noexcept override
        {
            return MasterClockKind::Frame;
        }

    private:
        int64_t m_Position;
        bool m_bPaused = false;
        bool m_bSkipNextDelta = true;
    };

    /// 再生中の音声を借りる。時計を使い終えるまで同じトラックを保持すること。
    class AudioClock final : public IMasterClock
    {
    public:
        explicit AudioClock(VideoAudioTrack& track);

        [[nodiscard]] bool Advance(int64_t deltaNanoseconds, int64_t& outPosition) override;
        bool SetPaused(bool bPaused) override;

        [[nodiscard]] MasterClockKind GetKind() const noexcept override
        {
            return MasterClockKind::Audio;
        }
#if NORVES_BUILD_DEVELOPMENT
        [[nodiscard]] uint64_t GetLastPlayedSamples() const noexcept override { return m_LastPlayedSamples; }
#endif

    private:
        VideoAudioTrack& m_Track;
        int64_t m_Position;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t m_LastPlayedSamples = 0;
#endif
        bool m_bPaused = false;
    };
} // namespace NorvesLib::Modules::Video
