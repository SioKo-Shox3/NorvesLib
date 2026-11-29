// 知覚モデルの結果を共通の強さに換算し、評価の予算と刺激の識別値を求める。
#include "AI/Perception/StimulusEvaluation.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        constexpr uint32_t kMaxGrassSamples = std::numeric_limits<uint32_t>::max();

        bool IsPositiveFinite(float value)
        {
            return std::isfinite(value) && value > 0.0f;
        }

        bool IsFinitePoint(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        // SmellModel.cpp の IsValidTuning と同じ範囲で探索半径を求める。
        bool IsValidSmellTuning(const SmellTuning& smell)
        {
            return IsPositiveFinite(smell.DownwindLengthMeters) && IsPositiveFinite(smell.UpwindLengthMeters) &&
                   std::isfinite(smell.UpwindFactor) && smell.UpwindFactor >= 0.0f &&
                   IsPositiveFinite(smell.CrossSigmaBaseMeters) &&
                   std::isfinite(smell.CrossSigmaSpreadPerMeter) && smell.CrossSigmaSpreadPerMeter >= 0.0f &&
                   std::isfinite(smell.CalmWindSpeed) && smell.CalmWindSpeed >= 0.0f &&
                   std::isfinite(smell.FullWindSpeed) && smell.FullWindSpeed > smell.CalmWindSpeed &&
                   IsPositiveFinite(smell.CalmLengthMeters) && std::isfinite(smell.WindFilterSeconds);
        }

        PerceptionWorkCost EstimateVisionPointCost(const Math::Vector3& eye, const Math::Vector3& point, const VisionTuning& tuning)
        {
            const double dx = static_cast<double>(point.x) - eye.x;
            const double dy = static_cast<double>(point.y) - eye.y;
            const double dz = static_cast<double>(point.z) - eye.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!std::isfinite(tuning.MaxDistanceMeters) || !(distance < tuning.MaxDistanceMeters))
            {
                return {};
            }
            if (distance == 0.0 || !IsPositiveFinite(tuning.GrassStepMeters) || !std::isfinite(tuning.FieldOfViewDegrees) ||
                !std::isfinite(tuning.FieldOfViewEdgeDegrees) || !std::isfinite(tuning.FadeStartMeters) ||
                !std::isfinite(tuning.GrassOpacityScale) || !std::isfinite(tuning.TerrainClearanceMeters))
            {
                return {2u, 0u};
            }
            const double count = std::ceil(distance / tuning.GrassStepMeters);
            return {2u, static_cast<uint32_t>(std::min(count, static_cast<double>(kMaxGrassSamples)))};
        }

        float ClampStrength(double value)
        {
            return static_cast<float>(std::isnan(value) ? 0.0 : std::clamp(value, 0.0, 1.0));
        }

        uint64_t SplitMix64(uint64_t value)
        {
            value += 0x9e3779b97f4a7c15ULL;
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
            return value ^ (value >> 31);
        }
    }

    float ComputeVisionStrength(float visibility, float solidTransmittance, float sensitivity)
    {
        if (!std::isfinite(visibility) || !std::isfinite(solidTransmittance) || !std::isfinite(sensitivity))
        {
            return 0.0f;
        }
        return ClampStrength(static_cast<double>(visibility) * solidTransmittance * sensitivity);
    }

    VisionTuning MakePerceiverVisionTuning(const VisionTuning& base, float fieldOfViewDegrees)
    {
        VisionTuning result = base;
        if (std::isfinite(fieldOfViewDegrees) && fieldOfViewDegrees > 0.0f && fieldOfViewDegrees <= 360.0f)
        {
            result.FieldOfViewDegrees = fieldOfViewDegrees;
        }
        return result;
    }

    uint32_t EstimateGrassSamples(const Math::Vector3& eye, const Math::Vector3& point, const VisionTuning& tuning)
    {
        return EstimateVisionPointCost(eye, point, tuning).GrassSamples;
    }

    PerceptionWorkCost EstimateVisionPairCost(const Math::Vector3& eye, Core::Container::Span<const Math::Vector3> points,
                                              const VisionTuning& tuning)
    {
        PerceptionWorkCost cost{};
        for (const auto& point : points)
        {
            const auto pointCost = EstimateVisionPointCost(eye, point, tuning);
            cost.Rays += std::min(pointCost.Rays, std::numeric_limits<uint32_t>::max() - cost.Rays);
            cost.GrassSamples += std::min(pointCost.GrassSamples, kMaxGrassSamples - cost.GrassSamples);
        }
        return cost;
    }

    PerceptionWorkCost EstimateHearingPairCost(const Math::Vector3& source, const Math::Vector3& listener)
    {
        if (!IsFinitePoint(source) || !IsFinitePoint(listener))
        {
            return kMaxHearingPairCost;
        }
        // AcousticTransmission.cpp の PathSampleCount と同じ式。変えたら両方直す。
        const double dx = static_cast<double>(listener.x) - source.x;
        const double dz = static_cast<double>(listener.z) - source.z;
        const double length = std::sqrt(dx * dx + dz * dz);
        double step = 1.5;
        while (length > kMaxHearingPairCost.GrassSamples * step)
        {
            step *= 2;
        }
        const auto samples = std::max(1u, static_cast<uint32_t>(std::ceil(length / step)));
        return {1u + 2u * samples, samples};
    }

    PerceptionWorkCost GetMaxPerceptionPairCost(const VisionTuning& vision)
    {
        constexpr uint32_t pointCount = 3u;
        uint32_t grassSamples = 0u;
        if (IsPositiveFinite(vision.MaxDistanceMeters) && IsPositiveFinite(vision.GrassStepMeters))
        {
            const double perPoint = std::ceil(static_cast<double>(vision.MaxDistanceMeters) / vision.GrassStepMeters);
            grassSamples = static_cast<uint32_t>(std::min(pointCount * perPoint, static_cast<double>(kMaxGrassSamples)));
        }
        return {std::max(2u * pointCount, kMaxHearingPairCost.Rays), std::max(grassSamples, kMaxHearingPairCost.GrassSamples)};
    }

    HearingStimulus EvaluateHearingStimulus(const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                                           const HearingQuery& query, float sensitivity, const HearingTuning& tuning)
    {
        const HearingResult result = EvaluateHearing(evaluator, query, tuning);
        const float strength = std::isfinite(sensitivity) && sensitivity > 0.0f
            ? ClampStrength(static_cast<double>(result.Intensity) * sensitivity) : 0.0f;
        return {strength, result.PerceivedDirection, result.DirectionUncertaintyRadians, result.QueryResult};
    }

    SmellStimulus EvaluateSmellStimulus(const SmellQuery& query, float sensitivity, const SmellTuning& smell,
                                        const StimulusTuning& stimulus)
    {
        SmellStimulus result;
        result.Concentration = EvaluateSmell(query, smell).Concentration;
        const float threshold = stimulus.SmellDetectionConcentration;
        if (IsPositiveFinite(sensitivity) && IsPositiveFinite(threshold) && IsPositiveFinite(stimulus.MinSmellStrength))
        {
            const float strength = ClampStrength(static_cast<double>(result.Concentration) * sensitivity / threshold);
            if (strength >= stimulus.MinSmellStrength)
            {
                result.Strength = strength;
            }
        }
        return result;
    }

    float ComputeSmellSearchRadius(const SmellTuning& smell, const StimulusTuning& stimulus, float sourceStrengthTimesSensitivity)
    {
        if (!IsPositiveFinite(sourceStrengthTimesSensitivity) || !IsValidSmellTuning(smell) ||
            !IsPositiveFinite(stimulus.SmellDetectionConcentration) || !IsPositiveFinite(stimulus.MinSmellStrength))
        {
            return 0.0f;
        }

        // 無風と風ありの補間は両者の最大値以下。水平距離 d で無風・風上の減衰は exp(−d/L) で、
        // 風上の項だけに UpwindFactor が掛かる。各項が採用下限に達する距離を求める。
        const double k = sourceStrengthTimesSensitivity /
            (static_cast<double>(stimulus.SmellDetectionConcentration) * stimulus.MinSmellStrength);
        const double logK = k > 1.0 ? std::log(k) : 0.0;
        const double upwindK = smell.UpwindFactor * k;
        const double upwindRadius = upwindK > 1.0 ? smell.UpwindLengthMeters * std::log(upwindK) : 0.0;

        // 風下距離 a ∈ [0,d] で横風距離の二乗は d²−a²、幅は b+s·a ≤ b+s·d。
        // K=2(b+s·d)² と置くと指数の上界 −a/L−(d²−a²)/K は下に凸で、最大は端点の −d/L または −d²/K。
        // 各端点の項は d とともに減る。横風の項が下限に届くには d ≤ q(b+s·d) が必要になる。
        const double q = std::sqrt(2.0 * logK);
        const double spread = smell.CrossSigmaSpreadPerMeter * q;
        if (spread >= 1.0)
        {
            return kMaxSmellSearchRadiusMeters;
        }
        const double crossRadius = smell.CrossSigmaBaseMeters * q / (1.0 - spread);
        const double radius = std::max({smell.CalmLengthMeters * logK, upwindRadius, smell.DownwindLengthMeters * logK, crossRadius});
        if (!std::isfinite(radius) || radius >= kMaxSmellSearchRadiusMeters)
        {
            return kMaxSmellSearchRadiusMeters;
        }
        return static_cast<float>(radius);
    }

    float ComputeMovementLoudness(float speed, float surfaceNoiseLevelDb, float noiseCoefficient, const NoiseTuning& tuning)
    {
        if (!std::isfinite(speed) || speed <= 0.0f || !std::isfinite(tuning.MinSpeed) || speed < tuning.MinSpeed ||
            !std::isfinite(noiseCoefficient) || noiseCoefficient <= 0.0f ||
            !std::isfinite(tuning.MetersPerSpeed) || tuning.MetersPerSpeed <= 0.0f ||
            !std::isfinite(tuning.MaxLoudnessMeters) || tuning.MaxLoudnessMeters <= 0.0f)
        {
            return 0.0f;
        }
        const double db = std::isfinite(surfaceNoiseLevelDb) ? surfaceNoiseLevelDb : 0.0;
        const double radius = static_cast<double>(tuning.MetersPerSpeed) * speed * noiseCoefficient * std::pow(10.0, db / 20.0);
        return static_cast<float>(std::min(radius, static_cast<double>(tuning.MaxLoudnessMeters)));
    }

    uint64_t MakePerceptionSourceKey(const PerceptionTargetId& target)
    {
        if (target.ObjectId != 0)
        {
            return target.ObjectId;
        }
        // ObjectId は World が 1 から振るので最上位ビットに届かない。コライダーの Index は 2^31 未満を前提にする。
        return (1ull << 63) | (static_cast<uint64_t>(target.Collider.Index & 0x7fffffffu) << 32) | target.Collider.Generation;
    }

    uint32_t MakeStimulusSeed(uint64_t receiverKey, uint64_t sourceKey, EPerceptionSense sense)
    {
        const uint64_t pair = SplitMix64(SplitMix64(receiverKey) ^ sourceKey);
        const uint64_t mixed = SplitMix64(pair ^ static_cast<uint64_t>(sense));
        return static_cast<uint32_t>(mixed ^ (mixed >> 32));
    }
}
