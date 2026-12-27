// ショットとゲームカメラの間で描画用カメラを補間する。
#pragma once

#include "Rendering/SceneProxy.h"

namespace NorvesLib::Modules::Cinematic
{
    /// 2 つのカメラを補間する。w が 0 以下または NaN なら a、1 以上なら b をそのまま返す。
    [[nodiscard]] Core::Rendering::CameraProxy BlendCameraProxy(const Core::Rendering::CameraProxy& a,
                                                                const Core::Rendering::CameraProxy& b, float w);

    /// 物理レンズまたは撮像面の高さと垂直画角から実効焦点距離（mm）を返す。換算できない場合は 0。
    [[nodiscard]] float ResolveEffectiveFocalLengthMm(const Core::Rendering::CameraProxy& camera);
}
