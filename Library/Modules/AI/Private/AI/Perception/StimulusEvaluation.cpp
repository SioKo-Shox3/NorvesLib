// 知覚モデルの結果を共通の強さに換算し、評価の予算と刺激の識別値を求める。
#include "AI/Perception/StimulusEvaluation.h"
#include "Scene/AcousticDistance.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        constexpr uint32_t kMaxGrassPathSamples = 1u << 20;
        constexpr uint32_t kMaxGrassSamples = std::numeric_limits<uint32_t>::max();

        bool IsPositiveFinite(double value)
        {
            return std::isfinite(value) && value > 0.0;
        }

        bool IsFinitePoint(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        // GrassField.cpp の QueryOpticalDepth と同じ式。変えたら両方直す。
        uint32_t CountGrassPathSamples(const Math::Vector3& a, const Math::Vector3& b, float stepMeters)
        {
            if (!IsFinitePoint(a) || !IsFinitePoint(b))
            {
                return 0u;
            }
            const Math::Vector3 delta = b - a;
            const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
            if (!std::isfinite(length) || length == 0.0f)
            {
                return 0u;
            }
            if (!std::isfinite(stepMeters) || stepMeters <= 0.0f)
            {
                stepMeters = 0.5f;
            }
            const double stepCount = std::ceil(static_cast<double>(length) / static_cast<double>(stepMeters));
            const uint32_t limitedCount = static_cast<uint32_t>(std::min(stepCount, static_cast<double>(kMaxGrassPathSamples)));
            return std::max(1u, limitedCount);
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
            if (distance == 0.0 || !std::isfinite(tuning.GrassStepMeters) || !std::isfinite(tuning.FieldOfViewDegrees) ||
                !std::isfinite(tuning.FieldOfViewEdgeDegrees) || !std::isfinite(tuning.FadeStartMeters) ||
                !std::isfinite(tuning.TerrainClearanceMeters) || tuning.FieldOfViewEdgeDegrees <= 0.0f ||
                tuning.FadeStartMeters >= tuning.MaxDistanceMeters)
            {
                return {2u, 0u};
            }
            return {2u, CountGrassPathSamples(eye, point, tuning.GrassStepMeters)};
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
        if (IsPositiveFinite(vision.MaxDistanceMeters) && std::isfinite(vision.GrassStepMeters))
        {
            const double maxDistance = vision.MaxDistanceMeters;
            const double stepMeters = vision.GrassStepMeters > 0.0f ? vision.GrassStepMeters : 0.5f;
            // 3 成分の二乗が非正規化数に丸まる絶対誤差を、二乗和に最小刻みの 3 倍を足して覆う。
            // 差・二乗和・平方根の相対誤差を 2^-20 の余裕で覆い、草場と同じ刻みで切り上げて上限を適用する。
            const double maxLength = std::sqrt(maxDistance * maxDistance + 3.0 * std::numeric_limits<float>::denorm_min()) * (1.0 + 0x1p-20);
            const double perPoint = std::ceil(maxLength / stepMeters);
            grassSamples = pointCount * static_cast<uint32_t>(std::min(perPoint, static_cast<double>(kMaxGrassPathSamples)));
        }
        return {std::max(2u * pointCount, kMaxHearingPairCost.Rays), std::max(grassSamples, kMaxHearingPairCost.GrassSamples)};
    }

    HearingStimulus EvaluateHearingStimulus(const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                                           const HearingQuery& query, float sensitivity, const HearingTuning& tuning,
                                           const StimulusTuning& stimulus)
    {
        const HearingResult result = EvaluateHearing(evaluator, query, tuning);
        float strength = IsPositiveFinite(sensitivity)
            ? ClampStrength(static_cast<double>(result.Intensity) * sensitivity) : 0.0f;
        if (IsPositiveFinite(stimulus.MinHearingStrength) && strength < stimulus.MinHearingStrength)
        {
            strength = 0.0f;
        }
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

    double ComputeHearingSearchRadius(const HearingTuning& hearing, const StimulusTuning& stimulus, double loudnessMeters,
                                      double referenceDistanceMeters, double sensitivity)
    {
        if (!IsPositiveFinite(loudnessMeters) || !IsPositiveFinite(sensitivity))
        {
            return 0.0;
        }
        if (!IsPositiveFinite(hearing.WindFactorMax) || !IsPositiveFinite(stimulus.MinHearingStrength))
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // 強さを単精度に丸めるときの相対誤差と、非正規化数の領域での絶対誤差を覆う。
        const double minStrength = stimulus.MinHearingStrength * (1.0 - 0x1p-23) - 0x1p-149;
        if (minStrength <= 0.0)
        {
            return kMaxStimulusSearchRadiusMeters;
        }
        // 距離 0 でも下限に届かないが、正の有限値を受けたときは候補を空にせず、全件を走査して個別に採否を決める。
        if (sensitivity < minStrength)
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // Intensity = 1 − exp(−A) を逆算する。単精度の expm1 と丸めに 2^-20、
        // 聴覚量 A、利得の dB 値、風の係数の丸めに 2^-12 の余裕を取る。
        const double p = minStrength / sensitivity;
        const double q = p * (1.0 - 0x1p-20);
        const double minAmount = -std::log1p(-q) * (1.0 - 0x1p-12);
        if (!IsPositiveFinite(minAmount))
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // InverseClamped の利得 g(x) は最大距離 Max 以上で 0、それより近く基準距離 m 以下なら 1。
        // m < x < Max では f = m/Max として g(x) = (m/x − f)/(1 − f)。
        constexpr double maxDistance = Core::Scene::kAcousticDistanceMaxM;
        constexpr double gainFloor = 1.0e-6; // 音響側の −120 dB に相当する線形利得。
        const double m = std::max(IsPositiveFinite(referenceDistanceMeters) ? referenceDistanceMeters : 1.0,
                                  static_cast<double>(Core::Scene::kAcousticMinDistanceFloor));
        const double rc = std::max(loudnessMeters, m);
        if (rc >= maxDistance)
        {
            return kMaxStimulusSearchRadiusMeters;
        }
        const double f = m / maxDistance;
        const double thresholdGain = rc <= m ? 1.0 : (m / rc - f) / (1.0 - f);
        // 閾値の利得 g(Rc) が床に達すると、距離による減衰だけでは候補を絞れない。
        if (thresholdGain <= gainFloor)
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // 三次元距離は水平距離 d 以上で、利得は距離とともに増えない。AddLoss が加える遮蔽損失も非負。
        // 風の係数は WindFactorMax 以下、マスキングは 1 以下なので A ≤ (max(g(d), 床) / g(Rc))² × WindFactorMax。
        // よって採用には max(g(d), 床) ≥ g(Rc) × sqrt(Amin / WindFactorMax) が必要。
        // 単精度の利得、log10 で求める dB 値、風の係数の丸めに 2^-12 の余裕を取る。
        const double requiredGain = thresholdGain * std::sqrt(minAmount / hearing.WindFactorMax);
        const double minGain = requiredGain * (1.0 - 0x1p-12);
        if (minGain <= gainFloor)
        {
            // 利得が床に達した先でも採用下限に届きうる。
            return kMaxStimulusSearchRadiusMeters;
        }

        // 必要な利得が 1 以上なら d ≤ m に限られる。それ以外は (m, Max) で g が狭義に減少するため、
        // g(d) ≥ minGain を解くと、d と Rc の大小によらず d ≤ m / (minGain × (1 − f) + f)。
        const double distance = minGain >= 1.0 ? m : m / (minGain * (1.0 - f) + f);
        // d ≤ m の範囲も含め、距離の丸めに 2^-12 の余裕を取る。
        const double radius = std::max(distance, m) * (1.0 + 0x1p-12);
        if (!std::isfinite(radius) || radius >= kMaxStimulusSearchRadiusMeters)
        {
            return kMaxStimulusSearchRadiusMeters;
        }
        return radius;
    }

    double ComputeSmellSearchRadius(const SmellTuning& smell, const StimulusTuning& stimulus, double sourceStrength, double sensitivity)
    {
        if (!IsPositiveFinite(sourceStrength) || !IsPositiveFinite(sensitivity))
        {
            return 0.0;
        }
        if (!IsValidSmellTuning(smell) || !IsPositiveFinite(stimulus.SmellDetectionConcentration) ||
            !IsPositiveFinite(stimulus.MinSmellStrength))
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // 強さと濃さを単精度に丸めるときの相対誤差と、非正規化数の領域での絶対誤差を覆う。
        constexpr double floatLowerFactor = 1.0 - 0x1p-23;
        constexpr double floatAbsoluteMargin = 0x1p-149;
        const double minStrength = stimulus.MinSmellStrength * floatLowerFactor - floatAbsoluteMargin;
        // 感度と検出濃度による換算には倍精度の乗除の余裕を、濃さには exp・hypot・lerp の余裕を含める。
        const double minConcentrationFloat = minStrength * stimulus.SmellDetectionConcentration / sensitivity * (1.0 - 0x1p-50);
        const double minConcentration = (minConcentrationFloat * floatLowerFactor - floatAbsoluteMargin) * (1.0 - 0x1p-40);
        if (minStrength <= 0.0 || minConcentration <= 0.0)
        {
            return kMaxStimulusSearchRadiusMeters;
        }

        // 無風と風ありの補間は両者の最大値以下。水平距離 d で無風・風上の減衰は exp(−d/L) で、
        // 風上の項だけに UpwindFactor が掛かる。各項が採用下限に達する距離を求める。
        const double k = sourceStrength / minConcentration;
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
            return kMaxStimulusSearchRadiusMeters;
        }
        const double crossRadius = smell.CrossSigmaBaseMeters * q / (1.0 - spread);
        // log の誤差と、格子の二乗距離と嗅覚モデルの hypot の丸めの差を覆う。
        const double radius = std::max({smell.CalmLengthMeters * logK, upwindRadius, smell.DownwindLengthMeters * logK, crossRadius})
            * (1.0 + 0x1p-40);
        // 距離 0 でも採用下限に届かず、上界が 0 になることがある。源の強さと感度が正の有限値なら、
        // この場合も候補を空にせず、全件を走査して個別に採否を決める。
        if (!(radius > 0.0) || !std::isfinite(radius) || radius >= kMaxStimulusSearchRadiusMeters)
        {
            return kMaxStimulusSearchRadiusMeters;
        }
        return radius;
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
