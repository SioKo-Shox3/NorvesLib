// フレーム間隔の端数を持ち越して次の開始時刻を計算し、窓の状態から描画と待機の方針を選ぶ。
#include "Engine/FramePacer.h"

namespace NorvesLib::Core::Engine
{
    namespace Detail
    {
        int64_t ComputeSleepNanoseconds(int64_t frameStart, int64_t now, int64_t interval, int64_t spinTail)
        {
            if (interval <= 0)
            {
                return 0;
            }

            const int64_t target = frameStart > INT64_MAX - interval ? INT64_MAX : frameStart + interval;
            if (target <= now)
            {
                return 0;
            }

            // 正の差が int64_t に収まらない場合は、スピン時間を引く前に上限に収める。
            const int64_t remaining = now < 0 && target > INT64_MAX + now ? INT64_MAX : target - now;
            const int64_t spin = spinTail < 0 ? 0 : spinTail;
            if (remaining <= spin)
            {
                return 0;
            }
            const int64_t sleep = remaining - spin;
            return sleep < interval ? sleep : interval;
        }

        BackgroundFramePolicy SelectBackgroundFramePolicy(bool bForeground, bool bMinimized,
            uint32_t frameRateLimit, uint32_t backgroundFrameRateLimit, uint32_t minimizedWaitMilliseconds)
        {
            if (bMinimized)
            {
                return {0, true, minimizedWaitMilliseconds};
            }
            if (!bForeground && backgroundFrameRateLimit != 0 &&
                (frameRateLimit == 0 || backgroundFrameRateLimit < frameRateLimit))
            {
                return {backgroundFrameRateLimit, false, 0};
            }
            return {frameRateLimit, false, 0};
        }
    } // namespace Detail

    void FramePacer::SetFrameRateLimit(uint32_t framesPerSecond)
    {
        if (m_FrameRateLimit != framesPerSecond)
        {
            m_FrameRateLimit = framesPerSecond;
            m_bScheduled = false;
        }
    }

    uint32_t FramePacer::GetFrameRateLimit() const
    {
        return m_FrameRateLimit;
    }

    void FramePacer::Reset()
    {
        m_bScheduled = false;
    }

    int64_t FramePacer::AdvanceTarget(int64_t frameStart, int64_t now)
    {
        if (m_FrameRateLimit == 0)
        {
            m_bScheduled = false;
            return now;
        }
        if (!m_bScheduled)
        {
            // 予定が無いときは、このフレームの開始の実測時刻を起点にする(時計が戻ったときは now)。
            m_NextFrameStart = frameStart <= now ? frameStart : now;
            m_RemainderUnits = 0;
            m_bScheduled = true;
        }

        constexpr uint32_t NanosecondsPerSecond = 1'000'000'000;
        int64_t interval = NanosecondsPerSecond / m_FrameRateLimit;
        m_RemainderUnits += NanosecondsPerSecond % m_FrameRateLimit;
        if (m_RemainderUnits >= m_FrameRateLimit)
        {
            ++interval;
            m_RemainderUnits -= m_FrameRateLimit;
        }

        const int64_t sleep = Detail::ComputeSleepNanoseconds(m_NextFrameStart, now, interval, 0);
        if (sleep == 0)
        {
            m_NextFrameStart = now;
            m_RemainderUnits = 0;
            return now;
        }

        m_NextFrameStart = now + sleep;
        return m_NextFrameStart;
    }
} // namespace NorvesLib::Core::Engine
