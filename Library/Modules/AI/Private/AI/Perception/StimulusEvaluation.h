// 知覚とプレイヤー向けヒントで共有する刺激の強さ、評価費用、識別値を定義する。
#pragma once

#include "AI/Perception/HearingModel.h"
#include "AI/Perception/PerceptionScheduler.h"
#include "AI/Perception/PerceptionTuning.h"
#include "AI/Perception/PerceptionTypes.h"
#include "AI/Perception/SmellModel.h"
#include "AI/Perception/VisionModel.h"
#include "Container/Span.h"
#include <cstdint>

namespace NorvesLib::Modules::AI::Perception
{
    /// 視覚の強さ = clamp(可視度 × 固体の透過率 × 感度, 0, 1)。どれかが非有限なら 0。
    float ComputeVisionStrength(float visibility, float solidTransmittance, float sensitivity);

    /// 視野の全角が有限で 0 度より大きく 360 度以下なら、base の FieldOfViewDegrees だけを差し替える。
    /// 範囲外または非有限なら base をそのまま返す。
    VisionTuning MakePerceiverVisionTuning(const VisionTuning& base, float fieldOfViewDegrees);

    /// 可視点の草の標本数の上限 = ceil(距離 / GrassStepMeters)。最低 1、uint32_t の上限で頭打ち。
    /// 入力が非有限、距離が 0 または MaxDistanceMeters 以上、刻みが 0 以下なら 0。
    uint32_t EstimateGrassSamples(const Math::Vector3& eye, const Math::Vector3& point, const VisionTuning& tuning);

    /// 視覚の一組の費用。Rays = 距離内の可視点ごとに地形・固体の 2 本、GrassSamples = 各可視点の見積もりの和（uint32_t の上限まで）。
    PerceptionWorkCost EstimateVisionPairCost(const Math::Vector3& eye, Core::Container::Span<const Math::Vector3> points,
                                              const VisionTuning& tuning);

    /// 聴覚は静的形状に 1 本、最大 24 区間のそれぞれに地形のレイ 2 本と草の標本 1 点を使う。
    inline constexpr PerceptionWorkCost kMaxHearingPairCost{49u, 24u};
    PerceptionWorkCost EstimateHearingPairCost(const Math::Vector3& source, const Math::Vector3& listener);

    /// 可視点 3 点の視覚と聴覚のうち、一組に必要なレイと草の標本それぞれの最大数。
    PerceptionWorkCost GetMaxPerceptionPairCost(const VisionTuning& vision);

    /// 嗅覚の一組の費用。Rays = 0、GrassSamples = 0。
    constexpr PerceptionWorkCost GetSmellPairCost()
    {
        return {};
    }

    struct HearingStimulus
    {
        float Strength = 0.0f; ///< clamp(Intensity × 感度, 0, 1)。MinHearingStrength が正ならそれ未満は 0。0 なら下限をかけない。
        Math::Vector3 PerceivedDirection; ///< 聞き手から感じた音源への水平単位ベクトル。
        float DirUncertainty = 0.0f; ///< 方向の不確かさ（rad）。
        Core::Scene::EPhysicsSceneQueryResult QueryResult = Core::Scene::EPhysicsSceneQueryResult::InvalidArgument;
    };

    /// EvaluateHearing の方向・不確かさ・照会結果を保ち、強さを感度で換算する。
    /// 感度が正の有限値でなければ強さは 0。採用下限が正の有限値のときだけ、換算した強さが下限未満なら 0 にする。
    HearingStimulus EvaluateHearingStimulus(const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                                           const HearingQuery& query, float sensitivity, const HearingTuning& tuning,
                                           const StimulusTuning& stimulus);

    struct SmellStimulus
    {
        float Strength = 0.0f; ///< clamp(濃さ × 感度 / SmellDetectionConcentration, 0, 1)。
        float Concentration = 0.0f; ///< EvaluateSmell が求めた濃さ。
    };

    /// EvaluateSmell の濃さを検知の濃さと感度で強さに換算する。
    /// 感度・検知の濃さ・採用の下限が正の有限値でない場合や、換算した強さが下限未満の場合は強さを 0 とする。
    SmellStimulus EvaluateSmellStimulus(const SmellQuery& query, float sensitivity, const SmellTuning& smell,
                                        const StimulusTuning& stimulus);

    /// 聴覚・嗅覚の上界を絞れないか、この半径（m）以上を探すときの戻り値。距離で候補を絞らず全件を走査する。
    inline constexpr float kMaxStimulusSearchRadiusMeters = 2000.0f;

    /// 聴覚の採用下限に届く水平距離の上界（m）を返す。音の大きさと感度が正の有限値なら 0 を返さない。
    /// 採用下限が無効（0）のときや、丸めの余裕を引いた下限より感度が低いときは kMaxStimulusSearchRadiusMeters を返す。
    /// 風の係数の最大値が正の有限値でないときや、上界が有限にならないとき、全件走査の基準以上になるときも同じ値を返す。
    double ComputeHearingSearchRadius(const HearingTuning& hearing, const StimulusTuning& stimulus, double loudnessMeters,
                                      double referenceDistanceMeters, double sensitivity);

    /// 嗅覚の採用下限に届く水平距離の上界（m）を返す。源の強さと感度が正の有限値なら 0 を返さない。
    /// 濃さと強さを単精度に丸めたときに採用下限に届く分も含める。丸めの余裕を引いた濃さの下限が正にならないときや、
    /// 嗅覚の調整値が使えないときは kMaxStimulusSearchRadiusMeters を返す。匂いが弱く、距離 0 でも採用下限に届かず
    /// 上界が 0 になるときや、上界が有限にならないとき、全件走査の基準以上になるときも同じ値を返す。
    double ComputeSmellSearchRadius(const SmellTuning& smell, const StimulusTuning& stimulus, double sourceStrength, double sensitivity);

    /// 動きの可聴半径（m）= min(MaxLoudnessMeters, MetersPerSpeed × 速さ × 係数 × 10^(表面の dB / 20))。
    /// 速さが非有限・MinSpeed 未満、係数が非有限・0 以下なら 0。表面の dB が非有限なら 0 dB とみなす。
    float ComputeMovementLoudness(float speed, float surfaceNoiseLevelDb, float noiseCoefficient, const NoiseTuning& tuning);

    /// 持ち主の ObjectId。Entity の無い源は最上位ビットを立て、続く 31 ビットにコライダーの Index、下位 32 ビットに Generation を格納する。
    uint64_t MakePerceptionSourceKey(const PerceptionTargetId& target);

    /// 聞き手（嗅ぎ手）の番号・源の番号・感覚を順に混ぜ、上位と下位の 32 ビットの排他的論理和を種とする。
    uint32_t MakeStimulusSeed(uint64_t receiverKey, uint64_t sourceKey, EPerceptionSense sense);
}
