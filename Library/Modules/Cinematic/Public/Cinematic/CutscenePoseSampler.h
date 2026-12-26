// カットシーンのアニメーショントラックからアクターの骨の姿勢を求める。
#pragma once

#include "Animation/RootMotion.h"
#include "Animation/SkeletalPoseBuilder.h"
#include "Cinematic/TimelineEvaluator.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/UnorderedMap.h"

namespace NorvesLib::Core
{
    class SkeletalAssetResource;
}

namespace NorvesLib::Modules::Cinematic
{
    /// GameThread 専用。姿勢は資源、メッシュの変換、評価済みのクリップ列を入力とする純関数で決まる。
    /// 同じ時刻にシーク、スキップ、通し再生のどの方法で到達しても、同じ入力なら姿勢はビット単位で一致する。
    class CutscenePoseSampler
    {
    public:
        /// 各クリップの時刻 0 を基準に、メタデータが指定したルートの移動と回転（X・Z・Yaw）を除く。
        /// アクターの配置は transform トラックが決める。分離済みの移動は二重に引かない。
        /// 正の重みを持つ有効な姿勢を入力順に合成する。最初の姿勢をコピーし、以降は
        /// 今回の重み /（これまでの重みの合計 + 今回の重み）の割合で混ぜる。
        /// 使えるクリップがない場合や合成に失敗した場合は false を返し、outPose は変更しない。
        [[nodiscard]] bool Sample(const Core::SkeletalAssetResource& asset, const Math::Matrix4x4& meshTransform,
                                  Container::Span<const EvaluatedAnimationClip> clips, Core::Animation::LocalPose& outPose);

        /// 準備済みの資源への参照と、警告済みのクリップ名を破棄する。
        void Reset();

    private:
        struct PreparedClip
        {
            // Context が参照する資源は、キャッシュを使っている間は解放させない。
            Container::TSharedPtr<Core::SkeletonResource> Skeleton;
            Container::TSharedPtr<Core::SkinnedMeshResource> Mesh;
            Container::TSharedPtr<Core::AnimationClipResource> Clip;
            Core::Animation::SkeletalPoseContext Context;
            uint64_t MetadataRevision = 0;
            uint32_t RootJoint = UINT32_MAX;
            Core::Animation::RootMotionDelta ReferenceModel;

            bool PrepareRoot(Core::Animation::LocalPose& scratch);
            bool RemoveRootMotion(Core::Animation::LocalPose& pose) const;
        };

        Container::UnorderedMap<const Core::AnimationClipResource*, PreparedClip> m_Prepared;
        Container::VariableArray<Container::String> m_WarnedNames;
        Core::Animation::LocalPose m_Sampled;
        Core::Animation::LocalPose m_Blended;
    };
} // namespace NorvesLib::Modules::Cinematic
