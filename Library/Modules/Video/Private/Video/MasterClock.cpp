#include "Video/MasterClock.h"

#include "Video/VideoAudioTrack.h"

namespace NorvesLib::Modules::Video
{
    FrameClock::FrameClock(int64_t startTime)
        : m_Position(startTime)
    {
    }

    bool FrameClock::Advance(int64_t deltaNanoseconds, int64_t& outPosition)
    {
        if (!m_bPaused)
        {
            // 開始・再開直後の経過時間には、動画を再生していなかった時間も含まれる。
            if (!m_bSkipNextDelta && deltaNanoseconds > 0)
            {
                if (m_Position > INT64_MAX - deltaNanoseconds)
                {
                    return false;
                }
                m_Position += deltaNanoseconds;
            }
            m_bSkipNextDelta = false;
        }
        outPosition = m_Position;
        return true;
    }

    bool FrameClock::SetPaused(bool bPaused)
    {
        if (m_bPaused && !bPaused)
        {
            m_bSkipNextDelta = true;
        }
        m_bPaused = bPaused;
        return true;
    }

    AudioClock::AudioClock(VideoAudioTrack& track)
        : m_Track(track), m_Position(track.GetStartTime())
    {
    }

    bool AudioClock::Advance(int64_t, int64_t& outPosition)
    {
        int64_t position = 0;
        uint64_t samples = 0;
        if (!m_Track.TryGetPosition(position, samples))
        {
            return false;
        }

#if NORVES_BUILD_DEVELOPMENT
        m_LastPlayedSamples = samples;
#endif
        // 音声の更新間隔によって映像の時刻が戻るのを防ぐ。
        if (!m_bPaused && position > m_Position)
        {
            m_Position = position;
        }
        outPosition = m_Position;
        return true;
    }

    bool AudioClock::SetPaused(bool bPaused)
    {
        if (!m_Track.SetPaused(bPaused))
        {
            return false;
        }
        m_bPaused = bPaused;
        return true;
    }
} // namespace NorvesLib::Modules::Video
