#pragma once
// ---------------------------------------------------------------------------
// エンジン本体が持つ機能のデバッグの可視化（Debug::VisFlag の行のうち、Core の中で描くもの）
//
// 呼ぶ側が VisFlag の有効を確かめてから呼ぶ。線は DebugDrawQueue へ積むだけで、上限を超えた分は捨てられる。
// ---------------------------------------------------------------------------

#include "Math/Vector3.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    class DebugDrawQueue;
} // namespace NorvesLib::Core::Rendering

namespace NorvesLib::Core::Vegetation
{
    class GrassField;
} // namespace NorvesLib::Core::Vegetation

namespace NorvesLib::Debug
{
    /// 草の可視化の間隔（m）と半径（m）。中心の周りの格子点ごとに 1 本の線を描く
    inline constexpr float kGrassDebugSpacingMeters = 1.0f;
    inline constexpr float kGrassDebugRadiusMeters = 16.0f;

    /// center の周りの格子点（世界の座標にそろえる）で、草のある所に地面から草の先までの縦の線を描く。
    /// 色は密度で薄い緑から黄緑へ変える。描いた線の数を返す
    uint32_t SubmitGrassDebug(const Core::Vegetation::GrassField& field, const Math::Vector3& center,
                              Core::Rendering::DebugDrawQueue& queue);
} // namespace NorvesLib::Debug
