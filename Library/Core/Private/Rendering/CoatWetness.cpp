// 身震いの終了前後で乾く速さを切り替え、各区間で毛の濡れ度の厳密解を求める。
#include "Rendering/CoatWetness.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        double AdvanceInterval(double wetness, double seconds, double wettingRate, double dryingRate)
        {
            const double totalRate = wettingRate + dryingRate;
            if (seconds == 0.0 || totalRate == 0.0)
            {
                return wetness;
            }

            const double equilibrium = wettingRate / totalRate;
            const double elapsed = totalRate * seconds;
            // 桁落ちを避けるため、短い区間では現在値からの変化量を、長い区間では平衡値との差を求める。
            const double difference = wetness - equilibrium;
            const double nextWetness = elapsed < 1.0
                ? wetness + difference * std::expm1(-elapsed)
                : equilibrium + difference * std::exp(-elapsed);
            return std::clamp(nextWetness, 0.0, 1.0);
        }
    }

    bool AdvanceCoatWetness(CoatWetnessState& inOutState, double deltaSeconds, const CoatWetnessEnvironment& environment,
                            const CoatWetnessParams& params)
    {
        const double wetness = inOutState.Wetness;
        const double remaining = inOutState.ShakeRemainingSeconds;
        if (!std::isfinite(wetness) || wetness < 0.0 || wetness > 1.0 ||
            std::isnan(remaining) || remaining < 0.0 ||
            !std::isfinite(deltaSeconds) || deltaSeconds < 0.0 ||
            !std::isfinite(environment.RainRate) || !std::isfinite(environment.RainExposure) ||
            !std::isfinite(environment.WindSpeed) || !std::isfinite(environment.DryFactor) ||
            !std::isfinite(params.DryTimeConstantSeconds) || params.DryTimeConstantSeconds <= 0.0f ||
            !std::isfinite(params.WindDryingScale) || params.WindDryingScale < 0.0f ||
            !std::isfinite(params.ShakeTimeConstantSeconds) || params.ShakeTimeConstantSeconds <= 0.0f)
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
        const double windSpeed = std::max(environment.WindSpeed, 0.0f);
        const double dryFactor = std::max(environment.DryFactor, 0.0f);
        const double dryingRate = (1.0 + params.WindDryingScale * windSpeed) * dryFactor / params.DryTimeConstantSeconds;

        const double shakeSeconds = std::min(remaining, deltaSeconds);
        if (shakeSeconds > 0.0)
        {
            const double shakeRate = 1.0 / params.ShakeTimeConstantSeconds;
            inOutState.Wetness = AdvanceInterval(wetness, shakeSeconds, wettingRate, dryingRate + shakeRate);
            inOutState.ShakeRemainingSeconds -= shakeSeconds;
        }
        inOutState.Wetness = AdvanceInterval(inOutState.Wetness, deltaSeconds - shakeSeconds, wettingRate, dryingRate);
        return true;
    }
}
