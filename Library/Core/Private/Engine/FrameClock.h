#pragma once

#include "Engine/DeterministicCapture.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    /// このフレームの経過時間（raw delta）を決めた時間源。
    enum class EFrameClockSource : uint8_t
    {
        Live,
        Fixed,
        Replay
    };

    /**
     * @brief GameThread でフレームごとの経過時間を再生、固定刻み、実測の優先順で選ぶ。
     *
     * 時間源を切り替えても FixedStepScheduler の累積の余りと FixedFrameClock の端数は保つ。
     * 再生中は固定時計を進めず、切り替え時にどちらもリセットしない。
     */
    class FrameClock
    {
    public:
        /// 列をコピーし、次の Next から先頭の値を使う。空の列や負の値があれば状態を変えずに false を返す。
        bool BeginReplay(const Container::VariableArray<int64_t>& rawDeltaNanoseconds)
        {
            if (rawDeltaNanoseconds.empty())
            {
                return false;
            }
            for (const int64_t delta : rawDeltaNanoseconds)
            {
                if (delta < 0)
                {
                    return false;
                }
            }

            m_ReplayDeltas = rawDeltaNanoseconds;
            m_ReplayCursor = 0;
            return true;
        }

        void EndReplay()
        {
            m_ReplayDeltas = Container::VariableArray<int64_t>{};
            m_ReplayCursor = 0;
        }

        [[nodiscard]] bool IsReplaying() const
        {
            return !m_ReplayDeltas.empty();
        }

        [[nodiscard]] size_t GetReplayCursor() const
        {
            return m_ReplayCursor;
        }

        [[nodiscard]] size_t GetReplayLength() const
        {
            return m_ReplayDeltas.size();
        }

        /**
         * @brief このフレームで使う経過時間をナノ秒で返す。
         * @param measuredDeltaNanoseconds 時間源にかかわらず、呼び出し側が毎フレーム計測した値。
         * 壁時計の基準時刻を更新し続けることで、実測に戻ったフレームに再生中の時間が加わるのを防ぐ。
         */
        int64_t Next(int64_t measuredDeltaNanoseconds, FixedFrameClock& fixedClock)
        {
            if (IsReplaying())
            {
                if (m_ReplayCursor < m_ReplayDeltas.size())
                {
                    m_LastSource = EFrameClockSource::Replay;
                    m_LastDeltaNanoseconds = m_ReplayDeltas[m_ReplayCursor++];
                    return m_LastDeltaNanoseconds;
                }
                EndReplay();
            }

            if (fixedClock.IsEnabled())
            {
                m_LastSource = EFrameClockSource::Fixed;
                m_LastDeltaNanoseconds = fixedClock.NextDeltaNanoseconds();
            }
            else
            {
                m_LastSource = EFrameClockSource::Live;
                m_LastDeltaNanoseconds = measuredDeltaNanoseconds;
            }
            return m_LastDeltaNanoseconds;
        }

        [[nodiscard]] EFrameClockSource GetLastSource() const
        {
            return m_LastSource;
        }

        [[nodiscard]] int64_t GetLastDeltaNanoseconds() const
        {
            return m_LastDeltaNanoseconds;
        }

    private:
        Container::VariableArray<int64_t> m_ReplayDeltas;
        size_t m_ReplayCursor = 0;
        EFrameClockSource m_LastSource = EFrameClockSource::Live;
        int64_t m_LastDeltaNanoseconds = 0;
    };
} // namespace NorvesLib::Core::Engine
