// カットシーン中の通常再生を止め、アクターの姿勢と再生設定を管理する。
#pragma once

#include "Cinematic/CutscenePoseSampler.h"
#include "Core/Public/Container/UnorderedMap.h"
#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Debug/DebugConfig.h"

namespace NorvesLib::Core
{
    class Entity;

    namespace Component
    {
        class SkinnedMeshComponent;
    }
}

namespace Game::Cutscene
{
    /// GameThread 専用。ホストのアクター番号（CutsceneActorHandle::Value）ごとに再生状態と外部駆動時の姿勢を保存する。
    class CutsceneAnimation final
    {
    public:
        CutsceneAnimation() = default;
        CutsceneAnimation(const CutsceneAnimation&) = delete;
        CutsceneAnimation& operator=(const CutsceneAnimation&) = delete;

        /// アニメーションのあるアクターを借りた時点で通常再生を止める。
        /// 最初のクリップより前は借りたときの姿勢を保ち、それ以降は評価した姿勢を渡す。
        void Apply(uint64_t actorKey, NorvesLib::Core::Entity& entity, const NorvesLib::Modules::Cinematic::EvaluatedActor& frame);

        /// 借りたコンポーネントの設定を戻す。bRestoreTime が true なら再生時刻と保存した姿勢も戻す。
        /// entity が nullptr なら記録だけを消す。返却済みなら何もしない。
        void Restore(uint64_t actorKey, NorvesLib::Core::Entity* entity, bool bRestoreTime);

        /// コンポーネントの状態を戻さず、すべての記録と警告の履歴を消す。
        void Reset();

    private:
        struct ActorState
        {
            NorvesLib::Modules::Cinematic::CutscenePoseSampler Sampler;
            uint64_t AnimatorId = 0;
            bool bFrozen = false;
            bool bEvaluationEnabled = false;

            uint64_t MeshId = 0; ///< 借りるまでは 0。
            NorvesLib::Core::Animation::LocalPose SavedPose; ///< 借りたメッシュに Animator が渡していた姿勢。
            float TimeSeconds = 0.0f;
            float PlaybackRate = 1.0f;
            bool bExternalAnimationDriven = false;
            bool bPlaying = false;
            bool bLooping = false;
            bool bCutscenePoseActive = false;
        };

        void SubmitPose(uint64_t actorKey, NorvesLib::Core::Component::SkinnedMeshComponent& mesh,
                        const NorvesLib::Core::Animation::LocalPose& pose);

        NorvesLib::Core::Container::UnorderedMap<uint64_t, ActorState> m_Actors;
        NorvesLib::Core::Animation::LocalPose m_Pose;
#if NORVES_ENABLE_LOGGING
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedUnavailable;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedSubmit;
#endif
    };
} // namespace Game::Cutscene
