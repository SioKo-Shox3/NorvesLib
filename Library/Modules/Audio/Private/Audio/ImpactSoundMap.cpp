// 衝突音の設定を検査し、力積に対応する音量とバリエーションを求める。
#include "Audio/ImpactSoundMap.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Audio
{
    bool ImpactSoundMap::Configure(const ImpactSoundMapSettings& settings)
    {
        if (!std::isfinite(settings.ThresholdImpulse) || !std::isfinite(settings.MaxImpulse) ||
            !std::isfinite(settings.MinVolume) || !std::isfinite(settings.MaxVolume) ||
            settings.ThresholdImpulse < 0.0f || settings.MaxImpulse <= settings.ThresholdImpulse ||
            settings.MinVolume < 0.0f || settings.MaxVolume < settings.MinVolume || settings.MaxVolume > 1.0f ||
            settings.Variations.empty() || settings.Variations.size() - 1 > UINT32_MAX)
        {
            return false;
        }
        for (const SoundId& sound : settings.Variations)
        {
            if (!sound.IsValid())
            {
                return false;
            }
        }

        m_Settings = settings;
        m_bConfigured = true;
        return true;
    }

    bool ImpactSoundMap::IsConfigured() const
    {
        return m_bConfigured;
    }

    ImpactSoundResult ImpactSoundMap::Evaluate(float normalImpulse) const
    {
        if (!m_bConfigured || !std::isfinite(normalImpulse) || normalImpulse < m_Settings.ThresholdImpulse)
        {
            return {};
        }

        const double threshold = m_Settings.ThresholdImpulse;
        const double t = std::clamp((normalImpulse - threshold) / (m_Settings.MaxImpulse - threshold), 0.0, 1.0);
        const auto count = m_Settings.Variations.size();
        const auto index = std::min(static_cast<size_t>(t * static_cast<double>(count)), count - 1);

        ImpactSoundResult result;
        result.bAudible = true;
        result.Volume = static_cast<float>(std::lerp(static_cast<double>(m_Settings.MinVolume),
                                                     static_cast<double>(m_Settings.MaxVolume), t));
        result.VariationIndex = static_cast<uint32_t>(index);
        result.Sound = m_Settings.Variations[index];
        return result;
    }

    const ImpactSoundMapSettings& ImpactSoundMap::GetSettings() const
    {
        return m_Settings;
    }
} // namespace NorvesLib::Modules::Audio
