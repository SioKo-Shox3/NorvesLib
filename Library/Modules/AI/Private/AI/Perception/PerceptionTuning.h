// 知覚モデルと知覚の処理の調整値と、JSON から読み込むための窓口。
#pragma once

#include "AI/Perception/AwarenessIntegrator.h"
#include "AI/Perception/HearingModel.h"
#include "AI/Perception/SmellModel.h"
#include "AI/Perception/VisionModel.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include <cstdint>

namespace NorvesLib::Modules::AI::Perception
{
    /// 知覚の予算と更新周期の調整値。既定値はすべて仮の値。
    struct PerceptionServiceTuning
    {
        uint32_t RaysPerStep = 64; ///< 固定ステップごとのレイの予算（本）。
        uint32_t GrassSamplesPerStep = 4096; ///< 固定ステップごとの草の標本の予算。
        float MinUpdateHz = 5.0f; ///< 知覚者の更新周波数の下限（Hz）。
        float MaxUpdateHz = 10.0f; ///< 知覚者の更新周波数の上限（Hz）。
    };

    /// 動きの騒音の調整値。既定値はすべて仮の値。
    struct NoiseTuning
    {
        float MetersPerSpeed = 4.0f; ///< 速さ 1 m/s・表面 0 dB・係数 1 の動きの可聴半径（m）。
        float MinSpeed = 0.2f; ///< 騒音が発生する速さの下限（m/s）。
        float MovementLifetimeSeconds = 0.25f; ///< 動きの騒音の寿命（s）。
        float MaxLoudnessMeters = 80.0f; ///< 可聴半径の上限（m）。
    };

    /// 刺激の強さの調整値。既定値はすべて仮の値。
    struct StimulusTuning
    {
        float SmellDetectionConcentration = 0.1f; ///< 嗅覚の強さ 1 に相当する濃さ（源の強さと同じ単位）。
        float SolidRayClearanceMeters = 0.02f; ///< 固体へのレイを可視点の手前で止める余裕（m）。
        float MinSmellStrength = 0.05f; ///< 嗅覚の刺激として採る強さの下限。
        float MinHearingStrength = 0.0f; ///< 聴覚の刺激として採る強さの下限。0 なら下限をかけない。
    };

    /// プレイヤー向けのヒントの調整値。既定値はすべて仮の値。
    struct HintTuning
    {
        uint32_t BearingSectors = 16; ///< 方位の分割数（8〜16）。
        float StrengthMax = 1.0f; ///< 強さの上限（0 より大きく 1 以下）。
        uint32_t StrengthLevels = 8; ///< 強さの段数（1 以上）。上限をこの段数で等分して切り捨てる。
        float SmoothingSeconds = 0.3f; ///< 強さと方位をなじませる時定数（s、0 以上）。
        float MinStrength = 0.05f; ///< 候補をヒントにする強さの下限（0 以上 1 以下）。
    };

    struct PerceptionTuning
    {
        VisionTuning Vision;
        HearingTuning Hearing;
        SmellTuning Smell;
        AwarenessTuning Awareness;
        PerceptionServiceTuning Service;
        NoiseTuning Noise;
        StimulusTuning Stimulus;
        HintTuning Hint;
    };

    struct PerceptionTuningLoadResult
    {
        bool bSucceeded = false;
        Core::Container::String Detail; ///< 失敗の理由と対象のキー。
        bool Succeeded() const { return bSucceeded; }
    };

    /// JSON を既定値に重ねる。失敗したら outTuning を保持し、理由を返す。
    PerceptionTuningLoadResult ParsePerceptionTuningJson(const Core::Container::String& json, PerceptionTuning& outTuning);

    /// アセット相対パスから読み込む。失敗したら outTuning を保持する。
    PerceptionTuningLoadResult LoadPerceptionTuningFromAssetFile(Core::Container::AnsiStringView path, PerceptionTuning& outTuning);

    /// 知覚モデルの既定の設定ファイルを読み込む。
    inline PerceptionTuningLoadResult LoadPerceptionTuningFromAssetFile(PerceptionTuning& outTuning)
    {
        return LoadPerceptionTuningFromAssetFile("AI/PerceptionTuning.json", outTuning);
    }
}
