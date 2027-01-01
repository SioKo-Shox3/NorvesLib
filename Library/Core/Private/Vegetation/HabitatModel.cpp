#include "Vegetation/HabitatModel.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        uint64_t SplitMix64(uint64_t value) noexcept
        {
            value += 0x9E3779B97F4A7C15ULL;
            value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ULL;
            value = (value ^ (value >> 27)) * 0x94D049BB133111EBULL;
            return value ^ (value >> 31);
        }

        double GridNoise(int64_t x, int64_t z, uint64_t seed) noexcept
        {
            const uint64_t row = SplitMix64(seed ^ static_cast<uint64_t>(z));
            const uint64_t bits = SplitMix64(row ^ static_cast<uint64_t>(x));
            // 上位 53 ビットを double で正確に表せる整数として使う。
            return static_cast<double>(bits >> 11) * 0x1p-52 - 1.0;
        }

        double SmoothStep(double t) noexcept
        {
            return t * t * (3.0 - 2.0 * t);
        }
    }

    void HabitatSample::Set(HabitatCondition condition, float value) noexcept
    {
        const uint32_t index = static_cast<uint32_t>(condition);
        if (index < HabitatConditionCount)
        {
            Values[index] = value;
            ValueMask |= 1u << index;
        }
    }

    void HabitatRule::SetRange(HabitatCondition condition, const HabitatRange& range) noexcept
    {
        const uint32_t index = static_cast<uint32_t>(condition);
        if (index < HabitatConditionCount)
        {
            Ranges[index] = range;
            RangeMask |= 1u << index;
        }
    }

    bool IsValidHabitatRange(const HabitatRange& range) noexcept
    {
        return std::isfinite(range.Min) && std::isfinite(range.IdealMin) &&
               std::isfinite(range.IdealMax) && std::isfinite(range.Max) &&
               range.Min <= range.IdealMin && range.IdealMin <= range.IdealMax && range.IdealMax <= range.Max;
    }

    float EvaluateHabitatRange(const HabitatRange& range, float value) noexcept
    {
        // 段の上では端を含めて適性 1 になる。
        if (value >= range.IdealMin && value <= range.IdealMax)
        {
            return 1.0f;
        }
        if (!(value > range.Min && value < range.Max))
        {
            return 0.0f;
        }

        // 両端の差が float の最大値を超える場合もある。
        if (value < range.IdealMin)
        {
            const double lower = range.Min;
            return static_cast<float>((value - lower) / (range.IdealMin - lower));
        }
        const double upper = range.Max;
        return static_cast<float>((upper - value) / (upper - range.IdealMax));
    }

    float EvaluateHabitat(const HabitatRule& rule, const HabitatSample& sample) noexcept
    {
        const uint32_t mask = rule.RangeMask & sample.ValueMask;
        float suitability = 1.0f;
        for (uint32_t index = 0; index < HabitatConditionCount; ++index)
        {
            if ((mask & (1u << index)) != 0)
            {
                suitability = std::min(suitability, EvaluateHabitatRange(rule.Ranges[index], sample.Values[index]));
            }
        }
        return suitability;
    }

    float SampleHabitatNoise(double worldX, double worldZ, float scaleMeters, uint64_t seed) noexcept
    {
        if (!std::isfinite(scaleMeters) || scaleMeters <= 0.0f)
        {
            return 0.0f;
        }

        const double x = worldX / scaleMeters;
        const double z = worldZ / scaleMeters;
        // 2 の 63 乗未満の最大の double なら、隣の格子番号も int64_t に収まる。
        constexpr double limit = 0x1p63;
        if (!std::isfinite(x) || !std::isfinite(z) ||
            x < -limit || x >= limit || z < -limit || z >= limit)
        {
            return 0.0f;
        }

        const double floorX = std::floor(x);
        const double floorZ = std::floor(z);
        const int64_t ix = static_cast<int64_t>(floorX);
        const int64_t iz = static_cast<int64_t>(floorZ);
        const double tx = SmoothStep(x - floorX);
        const double tz = SmoothStep(z - floorZ);
        const double lower = std::lerp(GridNoise(ix, iz, seed), GridNoise(ix + 1, iz, seed), tx);
        const double upper = std::lerp(GridNoise(ix, iz + 1, seed), GridNoise(ix + 1, iz + 1, seed), tx);
        return static_cast<float>(std::lerp(lower, upper, tz));
    }

    float EvaluateHabitatAt(const HabitatRule& rule, const HabitatSample& sample,
                            double worldX, double worldZ, uint64_t seed) noexcept
    {
        const float suitability = EvaluateHabitat(rule, sample);
        if (suitability <= 0.0f || !(rule.NoiseAmplitude > 0.0f))
        {
            return suitability;
        }

        // 振幅を適性以下に抑え、範囲外では生えず、範囲の端でも適性が飛ばないようにする。
        const float amplitude = std::min(rule.NoiseAmplitude, suitability);
        const float noise = SampleHabitatNoise(worldX, worldZ, rule.NoiseScaleMeters, seed);
        return std::clamp(suitability + amplitude * noise, 0.0f, 1.0f);
    }
} // namespace NorvesLib::Core::Vegetation
