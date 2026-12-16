// 動物の行動からアニメーションに渡す視線・表情・姿勢を定義する。
#pragma once

#include "AI/Behavior/BehaviorTypes.h"

namespace NorvesLib::Modules::AI
{
    struct AnimalExpressionState
    {
        BehaviorLookTarget GazeTarget; ///< 視線を実際に向ける対象または位置。
        float GazeWeight = 0.0f; ///< 視線の重み（0〜1）。
        float HeadLowering = 0.0f; ///< 頭を下げる度合い（0〜1）。
        float EarPose = 0.0f; ///< 耳の姿勢（−1〜1）。
        float TailPose = 0.0f; ///< 尾の姿勢（−1〜1）。
        float BodyLean = 0.0f; ///< 体の傾き（−1〜1）。
        float BodyFacingAngle = 0.0f; ///< 対象に対する体の向き（0〜π rad）。0 は正対、π/2 は横向き。
        EAnimalStance StanceId = EAnimalStance::Stand; ///< アニメーションに適用する姿勢。
        bool bGazeHolding = false; ///< 対象を見つめている間は true。
    };
}
