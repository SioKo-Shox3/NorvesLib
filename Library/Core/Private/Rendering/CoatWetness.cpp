// 雨で濡れる速さと乾く速さから、毛の濡れ度が平衡値に近づく過程の厳密解を求める。
#include "Rendering/CoatWetness.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    bool AdvanceCoatWetness(CoatWetnessState& inOutState, double deltaSeconds, const CoatWetnessEnvironment& environment)
    {
        const double wetness = inOutState.Wetness;
        if (!std::isfinite(wetness) || wetness < 0.0 || wetness > 1.0 ||
            !std::isfinite(deltaSeconds) || deltaSeconds < 0.0 ||
            !std::isfinite(environment.RainRate) || !std::isfinite(environment.RainExposure))
        {
            return false;
        }
        if (deltaSeconds == 0.0)
        {
            return true;
        }

        const double rain = std::clamp(environment.RainRate, 0.0f, 1.0f);
        const double exposure = std::clamp(environment.RainExposure, 0.0f, 1.0f);
        const double wettingRate = CoatWettingRatePerSecond * rain * exposure;
        const double totalRate = wettingRate + CoatDryingRatePerSecond;
        const double equilibrium = wettingRate / totalRate;
        const double elapsed = totalRate * deltaSeconds;

        // 桁落ちを避けるため、短い区間では現在値からの変化量を、長い区間では平衡値との差を求める。
        const double difference = wetness - equilibrium;
        const double nextWetness = elapsed < 1.0
            ? wetness + difference * std::expm1(-elapsed)
            : equilibrium + difference * std::exp(-elapsed);
        inOutState.Wetness = std::clamp(nextWetness, 0.0, 1.0);
        return true;
    }
}
