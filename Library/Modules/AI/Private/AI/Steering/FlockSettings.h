#pragma once

#include <cmath>

namespace NorvesLib::Modules::AI::Steering
{
    constexpr float kDefaultFlightFlockRadius = 3.0f;

    struct FlockSettings
    {
        float SeparationWeight = 1.0f;
        float AlignmentWeight = 0.0f;
        float CohesionWeight = 0.0f;
        float Radius = 0.0f;     // 水平半径（m）。0 なら地上は max(1, 2 × ナビの半径)、空は kDefaultFlightFlockRadius。
        float HeightBand = 2.0f; // 空で近傍に含める高さの差の上限（m）。
    };

    /// 非有限または負の欄を、それぞれの既定値に戻す。
    inline FlockSettings SanitizeFlockSettings(const FlockSettings& settings)
    {
        const auto validOrDefault = [](float value, float fallback)
        {
            return std::isfinite(value) && value >= 0.0f ? value : fallback;
        };
        constexpr FlockSettings defaults{};
        return {
            validOrDefault(settings.SeparationWeight, defaults.SeparationWeight),
            validOrDefault(settings.AlignmentWeight, defaults.AlignmentWeight),
            validOrDefault(settings.CohesionWeight, defaults.CohesionWeight),
            validOrDefault(settings.Radius, defaults.Radius),
            validOrDefault(settings.HeightBand, defaults.HeightBand)
        };
    }
}
