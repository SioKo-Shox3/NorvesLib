#include "Vegetation/WorldSimulationClock.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Vegetation
{
    bool WorldSimulationClock::SetConfig(const WorldSimulationClockConfig& config) noexcept
    {
        if (m_bAdvancing || m_TotalMicroseconds != 0 || !std::isfinite(config.StepDays) ||
            config.StepDays < 0.001 || config.StepDays > 3650.0)
        {
            return false;
        }

        m_StepMicroseconds = std::llround(config.StepDays * MicrosecondsPerDay);
        return true;
    }

    bool WorldSimulationClock::RegisterStage(WorldSimulationPhase phase, IWorldSimulationStage* pStage) noexcept
    {
        if (m_bAdvancing || !pStage || phase > WorldSimulationPhase::VegetationApproach)
        {
            return false;
        }

        // 同じ種類の最後に挿入し、各刻みでは一覧を先頭からたどるだけにする。
        auto position = m_Stages.begin();
        while (position != m_Stages.end() && position->Phase <= phase)
        {
            if (position->Phase == phase && position->pStage == pStage)
            {
                return false;
            }
            ++position;
        }
        m_Stages.insert(position, Registration{phase, pStage});
        return true;
    }

    bool WorldSimulationClock::UnregisterStage(WorldSimulationPhase phase, IWorldSimulationStage* pStage) noexcept
    {
        if (!pStage)
        {
            return false;
        }

        for (auto it = m_Stages.begin(); it != m_Stages.end(); ++it)
        {
            if (it->Phase != phase || it->pStage != pStage)
            {
                continue;
            }

            if (m_bAdvancing)
            {
                // 実行中の走査を壊さず、まだ呼んでいない段も直ちに無効にする。
                it->pStage = nullptr;
                m_bNeedsCompaction = true;
            }
            else
            {
                m_Stages.erase(it);
            }
            return true;
        }
        return false;
    }

    bool WorldSimulationClock::Advance(double days, uint64_t* pOutStepCount) noexcept
    {
        if (m_bAdvancing || !std::isfinite(days) || days < 0.0)
        {
            return false;
        }

        // double の端数を足し続けると、日数の分け方で刻みの数が変わり得る。
        // 呼び出しごとに 1 マイクロ秒より細かい端を四捨五入し、整数で加算する。
        const double microseconds = days * MicrosecondsPerDay;
        // 2 の 63 乗未満の最大の double は四捨五入しても int64_t に収まる。
        if (microseconds >= 0x1p63)
        {
            return false;
        }
        const int64_t delta = std::llround(microseconds);
        if (delta > INT64_MAX - m_TotalMicroseconds)
        {
            return false;
        }

        const int64_t total = m_TotalMicroseconds + delta;
        const uint64_t lastStep = static_cast<uint64_t>(total / m_StepMicroseconds);
        const uint64_t previousStep = GetStepIndex();
        const double stepDays = GetStepDays();

        m_bAdvancing = true;
        for (uint64_t index = previousStep + 1; index <= lastStep && !m_Stages.empty(); ++index)
        {
            const WorldSimulationStep step{index, stepDays};
            for (const Registration& entry : m_Stages)
            {
                if (entry.pStage)
                {
                    entry.pStage->OnWorldSimulationStep(entry.Phase, step);
                }
            }

            // すべての段が終わってから、その刻みの終了時刻を公開する。
            m_TotalMicroseconds = static_cast<int64_t>(index) * m_StepMicroseconds;
            if (m_bNeedsCompaction)
            {
                const auto removed = std::remove_if(m_Stages.begin(), m_Stages.end(), [](const Registration& entry)
                {
                    return entry.pStage == nullptr;
                });
                m_Stages.erase(removed, m_Stages.end());
                m_bNeedsCompaction = false;
            }
        }

        // 登録がなくなった場合も、残りの刻みと端数をまとめて反映する。
        m_TotalMicroseconds = total;
        m_bAdvancing = false;
        if (pOutStepCount)
        {
            *pOutStepCount = lastStep - previousStep;
        }
        return true;
    }

    uint64_t WorldSimulationClock::GetStepIndex() const noexcept
    {
        return static_cast<uint64_t>(m_TotalMicroseconds / m_StepMicroseconds);
    }

    double WorldSimulationClock::GetStepDays() const noexcept
    {
        return static_cast<double>(m_StepMicroseconds) / MicrosecondsPerDay;
    }

    double WorldSimulationClock::GetRemainderDays() const noexcept
    {
        return static_cast<double>(m_TotalMicroseconds % m_StepMicroseconds) / MicrosecondsPerDay;
    }

    double WorldSimulationClock::GetTotalDays() const noexcept
    {
        return static_cast<double>(m_TotalMicroseconds) / MicrosecondsPerDay;
    }

    bool WorldSimulationClock::Reset() noexcept
    {
        if (m_bAdvancing)
        {
            return false;
        }

        m_TotalMicroseconds = 0;
        return true;
    }

    WorldSimulationClockState WorldSimulationClock::CaptureState() const noexcept
    {
        return {m_StepMicroseconds, GetStepIndex(), m_TotalMicroseconds % m_StepMicroseconds};
    }

    bool WorldSimulationClock::RestoreState(const WorldSimulationClockState& state, bool* pOutStepChanged) noexcept
    {
        if (m_bAdvancing || state.StepMicroseconds <= 0 || state.RemainderMicroseconds < 0 ||
            state.RemainderMicroseconds >= state.StepMicroseconds)
        {
            return false;
        }

        // 乗算と加算の前に、端数を含めた通算が収まる最大の番号を求める。
        const int64_t maxIndex = (INT64_MAX - state.RemainderMicroseconds) / state.StepMicroseconds;
        if (state.StepIndex > static_cast<uint64_t>(maxIndex))
        {
            return false;
        }

        // 通算だけを戻せば、番号と端数は現在の刻みでの商と余りになる。
        m_TotalMicroseconds = static_cast<int64_t>(state.StepIndex) * state.StepMicroseconds
                            + state.RemainderMicroseconds;
        if (pOutStepChanged)
        {
            *pOutStepChanged = state.StepMicroseconds != m_StepMicroseconds;
        }
        return true;
    }
} // namespace NorvesLib::Core::Vegetation
