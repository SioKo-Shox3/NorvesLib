#pragma once

#include "Container/Containers.h"
#include "Math/GeometryTypes.h"
#include "Math/Matrix4x4.h"
#include "Math/Vector3.h"

namespace NorvesLib::Core
{
    class AnimationClipResource;
    class SkeletonResource;
    class SkinnedMeshResource;

    namespace Skeletal
    {
        struct SkeletalVertex;
    }
}

namespace NorvesLib::Core::Animation
{
    struct SkinnedVertexSample
    {
        Math::Vector3 Position;
        Math::Vector3 Normal;
    };

    struct SkeletalPoseSnapshot
    {
        Container::VariableArray<Math::Matrix4x4> BonePalette;
        // inverse bindを含まない、Entity空間の行ベクトル行列。
        Container::VariableArray<Math::Matrix4x4> JointModelMatrices;
        Math::AABB AnimatedBounds;
        // LOD 表の部位順の部位ごとの境界。AnimatedBounds と同じ空間。空なら描画全体の境界を使う。
        Container::VariableArray<Math::AABB> PartBounds;
        bool bHasAnimatedBounds = false;

        void Clear()
        {
            BonePalette.clear();
            JointModelMatrices.clear();
            AnimatedBounds = Math::AABB{};
            PartBounds.clear();
            bHasAnimatedBounds = false;
        }
    };

    class SkeletalAnimationSampler final
    {
    public:
        [[nodiscard]] static bool Sample(const SkeletonResource& skeleton,
                                         const AnimationClipResource& clip,
                                         const SkinnedMeshResource& mesh,
                                         float timeSeconds,
                                         const Math::Matrix4x4& meshNodeGlobalRow,
                                         SkeletalPoseSnapshot& outPose);

        [[nodiscard]] static SkinnedVertexSample SkinVertex(
            const Skeletal::SkeletalVertex& vertex,
            const Container::VariableArray<Math::Matrix4x4>& bonePalette);
    };
} // namespace NorvesLib::Core::Animation
