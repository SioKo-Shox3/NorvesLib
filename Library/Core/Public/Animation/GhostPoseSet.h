// 攻撃を予告する残像の一段を、クリップ・時刻・ワールド変換・不透明度で指定する。
// この指定は実行時にだけ保持し、シーンには保存しない。
#pragma once

#include "Container/PointerTypes.h"
#include "Math/Transform.h"

namespace NorvesLib::Core
{
    class AnimationClipResource;
}

namespace NorvesLib::Core::Animation
{
    /// 予告する残像の一段。実行時だけ保持する。
    struct GhostPoseSet
    {
        /// 標本化するクリップ。未指定なら本体のクリップを使う。
        Container::TSharedPtr<AnimationClipResource> Clip;
        /// クリップ内で姿勢を標本化する時刻（秒）。
        float TimeSeconds = 0.0f;
        /// 残像の子 Entity に適用するワールド変換。
        Math::Transform WorldTransform;
        /// 残像の不透明度。表示時に 0（透明）から 1（不透明）に収める。
        float Opacity = 0.5f;
    };
} // namespace NorvesLib::Core::Animation
