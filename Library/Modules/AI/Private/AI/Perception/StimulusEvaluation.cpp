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
        if (!std::isfinite(tuning.MaxDistanceMeters) || !std::isfinite(tuning.GrassStepMeters) ||
            tuning.GrassStepMeters <= 0.0f || !std::isfinite(tuning.FieldOfViewDegrees) ||
            !std::isfinite(tuning.FieldOfViewEdgeDegrees) || !std::isfinite(tuning.FadeStartMeters) ||
            !std::isfinite(tuning.GrassOpacityScale) || !std::isfinite(tuning.TerrainClearanceMeters))
        {
            return 0u;
        }

        const double dx = static_cast<double>(point.x) - eye.x;
        const double dy = static_cast<double>(point.y) - eye.y;
        const double dz = static_cast<double>(point.z) - eye.z;
        const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(distance) || distance == 0.0 || distance >= tuning.MaxDistanceMeters)
        {
            return 0u;
        }
        const double count = std::ceil(distance / tuning.GrassStepMeters);
        return static_cast<uint32_t>(std::min(count, static_cast<double>(kMaxGrassSamples)));
    }

    PerceptionWorkCost EstimateVisionPairCost(const Math::Vector3& eye, Core::Container::Span<const Math::Vector3> points,
                                              const VisionTuning& tuning)
    {
        PerceptionWorkCost cost{1u, 0u};
        for (const auto& point : points)
        {
            const uint32_t samples = EstimateGrassSamples(eye, point, tuning);
            if (samples >= kMaxGrassSamples - cost.GrassSamples)
            {
                return {1u, kMaxGrassSamples};
            }
            cost.GrassSamples += samples;
        }
        return cost;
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
        if (std::isfinite(sensitivity) && sensitivity > 0.0f && std::isfinite(threshold) && threshold > 0.0f)
        {
            result.Strength = ClampStrength(static_cast<double>(result.Concentration) * sensitivity / threshold);
        }
        return result;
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
        return (static_cast<uint64_t>(target.Collider.Index) << 32) | target.Collider.Generation;
    }

    uint32_t MakeStimulusSeed(uint64_t receiverKey, uint64_t sourceKey, EPerceptionSense sense)
    {
        const uint64_t pair = SplitMix64(SplitMix64(receiverKey) ^ sourceKey);
        const uint64_t mixed = SplitMix64(pair ^ static_cast<uint64_t>(sense));
        return static_cast<uint32_t>(mixed ^ (mixed >> 32));
    }
}
