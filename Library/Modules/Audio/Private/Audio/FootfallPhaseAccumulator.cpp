// 移動距離を歩幅単位の位相に積み、接地した足の番号を順に出力する。
#include "Audio/FootstepSystem.h"

#include <cmath>

namespace NorvesLib::Modules::Audio
{
    FootfallPhaseAccumulator::FootfallPhaseAccumulator(const FootfallPhaseSettings& settings)
        : m_Settings(settings)
    {
        if (m_Settings.FootCount == 0)
        {
            m_Settings.FootCount = 1;
        }
    }

    uint32_t FootfallPhaseAccumulator::Advance(const Math::Vector3& velocity, float deltaSeconds,
                                              Core::Container::Span<uint8_t> outFootIndices)
    {
        const double stride = m_Settings.StrideLength;
        if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f || !std::isfinite(stride) || stride <= 0.0)
        {
            return 0;
        }

        double speed = velocity.Length();
        // 長さの二乗が float の正規化範囲を外れたときは、スケールを調整して長さを求め直す。
        if (std::isinf(speed))
        {
            speed = (velocity * 0x1p-96f).Length() * 0x1p96;
        }
        else if (speed < 0x1p-63 && velocity != Math::Vector3::Zero)
        {
            speed = (velocity * 0x1p96f).Length() * 0x1p-96;
        }
        if (!std::isfinite(speed) || speed < m_Settings.MinSpeed || speed == 0.0)
        {
            return 0;
        }

        // 足順が一巡する距離で先に分けると、大きな移動でも元の位相と足順を保てる。
        const uint8_t footCount = m_Settings.FootCount;
        const double distance = speed * deltaSeconds;
        const double cycleLength = stride * footCount;
        const double cycles = std::floor(distance / cycleLength);
        const double phaseInCycle = m_Phase + std::fmod(distance, cycleLength) / stride;
        const auto stepsInCycle = static_cast<uint32_t>(phaseInCycle);
        const double totalSteps = cycles * footCount + stepsInCycle;
        const double capacity = std::fmin(static_cast<double>(outFootIndices.size()), static_cast<double>(UINT32_MAX));
        const auto written = static_cast<uint32_t>(std::fmin(totalSteps, capacity));

        uint8_t foot = m_NextFoot;
        for (uint32_t i = 0; i < written; ++i)
        {
            outFootIndices[i] = foot;
            foot = static_cast<uint8_t>((foot + 1) % footCount);
        }

        m_NextFoot = static_cast<uint8_t>((m_NextFoot + stepsInCycle) % footCount);
        // float への丸めで、まだ越えていない接地境界に達するのを防ぐ。
        m_Phase = std::fmin(static_cast<float>(phaseInCycle - stepsInCycle), std::nextafter(1.0f, 0.0f));
        return written;
    }

    void FootfallPhaseAccumulator::Reset()
    {
        m_Phase = 0.0f;
        m_NextFoot = 0;
    }

    float FootfallPhaseAccumulator::GetPhase() const
    {
        return m_Phase;
    }

    uint8_t FootfallPhaseAccumulator::GetNextFoot() const
    {
        return m_NextFoot;
    }

    const FootfallPhaseSettings& FootfallPhaseAccumulator::GetSettings() const
    {
        return m_Settings;
    }
} // namespace NorvesLib::Modules::Audio
