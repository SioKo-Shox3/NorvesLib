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
        Container::TSharedPtr<AnimationClipResource> Clip;
        float TimeSeconds = 0.0f;
        Math::Transform WorldTransform;
        float Opacity = 0.5f;
    };
} // namespace NorvesLib::Core::Animation
