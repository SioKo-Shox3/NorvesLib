#pragma once

#include <cstdint>

namespace NorvesLib::Modules::Video
{
    class VideoAudioTrack;

    enum class MasterClockKind : uint8_t
    {
        Frame,
        Audio,
    };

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
        AudioClock(VideoAudioTrack& track, int64_t minimumPosition);

        [[nodiscard]] bool Advance(int64_t deltaNanoseconds, int64_t& outPosition) override;
        bool SetPaused(bool bPaused) override;

        [[nodiscard]] MasterClockKind GetKind() const noexcept override
        {
            return MasterClockKind::Audio;
        }

    private:
        VideoAudioTrack& m_Track;
        int64_t m_Position;
        bool m_bPaused = false;
    };
} // namespace NorvesLib::Modules::Video
