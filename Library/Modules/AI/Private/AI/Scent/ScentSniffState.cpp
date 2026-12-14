#include "AI/Scent/ScentSniffState.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    bool ScentSniffSettings::IsValid() const
    {
        const auto valid = [](float seconds) { return std::isfinite(seconds) && seconds >= 0.0f; };
        return valid(FadeInSeconds) && valid(HoldSeconds) && valid(FadeOutSeconds) && valid(CooldownSeconds);
    }

    bool ScentSniffState::SetSettings(const ScentSniffSettings& settings)
    {
        if (!settings.IsValid())
            return false;

        m_Settings = settings;
        return true;
    }

    bool ScentSniffState::RequestStart()
    {
        if (m_Phase != EScentSniffPhase::Idle)
            return false;

        m_Phase = EScentSniffPhase::FadeIn;
        OnSniffStarted.Broadcast();
        return true;
    }

    void ScentSniffState::Cancel()
    {
        if (m_Phase != EScentSniffPhase::FadeIn && m_Phase != EScentSniffPhase::Hold)
            return;

        m_FadeOutStartIntensity = m_Intensity;
        m_PhaseElapsed = 0.0;
        m_Phase = EScentSniffPhase::FadeOut;
    }

    void ScentSniffState::AdvanceFixed(float fixedDeltaSeconds)
    {
        if (!std::isfinite(fixedDeltaSeconds) || fixedDeltaSeconds <= 0.0f)
            return;

        m_PreviousIntensity = m_Intensity;
        double remaining = fixedDeltaSeconds;
        // 段階が終われば余った秒数を次へ渡す。長さ 0 の段階は残り時間を消費しない。
        const auto finishPhase = [&](double duration)
        {
            const double timeToEnd = std::max(0.0, duration - m_PhaseElapsed);
            if (remaining < timeToEnd)
            {
                m_PhaseElapsed += remaining;
                return false;
            }
            remaining -= timeToEnd;
            m_PhaseElapsed = 0.0;
            return true;
        };

        for (;;)
        {
            switch (m_Phase)
            {
            case EScentSniffPhase::FadeIn:
                if (!finishPhase(m_Settings.FadeInSeconds))
                {
                    m_Intensity = static_cast<float>(m_PhaseElapsed / m_Settings.FadeInSeconds);
                    return;
                }
                m_Intensity = 1.0f;
                m_Phase = EScentSniffPhase::Hold;
                break;

            case EScentSniffPhase::Hold:
                if (!finishPhase(m_Settings.HoldSeconds))
                    return;
                Cancel();
                break;

            case EScentSniffPhase::FadeOut:
                if (!finishPhase(m_Settings.FadeOutSeconds))
                {
                    m_Intensity = static_cast<float>(m_FadeOutStartIntensity * (1.0 - m_PhaseElapsed / m_Settings.FadeOutSeconds));
                    return;
                }
                m_Intensity = 0.0f;
                m_Phase = EScentSniffPhase::Cooldown;
                OnSniffEnded.Broadcast();
                // 通知先でリセットして再開した場合、新しい操作には今回の余りを渡さない。
                if (m_Phase != EScentSniffPhase::Cooldown)
                    return;
                break;

            case EScentSniffPhase::Cooldown:
                if (!finishPhase(m_Settings.CooldownSeconds))
                    return;
                m_Phase = EScentSniffPhase::Idle;
                return;

            case EScentSniffPhase::Idle:
                return;
            }
        }
    }

    float ScentSniffState::GetDisplayIntensity(float alpha) const
    {
        const float fraction = std::isnan(alpha) ? 0.0f : std::clamp(alpha, 0.0f, 1.0f);
        return std::lerp(m_PreviousIntensity, m_Intensity, fraction);
    }

    bool ScentSniffState::IsSniffing() const
    {
        return m_Phase == EScentSniffPhase::FadeIn || m_Phase == EScentSniffPhase::Hold || m_Phase == EScentSniffPhase::FadeOut;
    }

    void ScentSniffState::Reset()
    {
        m_Phase = EScentSniffPhase::Idle;
        m_PhaseElapsed = 0.0;
        m_PreviousIntensity = 0.0f;
        m_Intensity = 0.0f;
        m_FadeOutStartIntensity = 0.0f;
    }
} // namespace NorvesLib::Modules::AI
