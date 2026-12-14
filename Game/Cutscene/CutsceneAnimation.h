// カットシーンの姿勢をアクターに渡し、終了時に元の再生設定を戻す。
#pragma once

#include "Cinematic/CutscenePoseSampler.h"
#include "Core/Public/Container/UnorderedMap.h"
#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Debug/DebugConfig.h"

namespace NorvesLib::Core
{
    class Entity;
}

namespace Game::Cutscene
{
    /// GameThread 専用。ホストのアクター番号（CutsceneActorHandle::Value）ごとに再生状態を保存する。
    class CutsceneAnimation final
    {
    public:
        CutsceneAnimation() = default;
        CutsceneAnimation(const CutsceneAnimation&) = delete;
        CutsceneAnimation& operator=(const CutsceneAnimation&) = delete;

        /// clips が空なら何もせず、借りているメッシュは最後に渡した姿勢を保つ。
        void Apply(uint64_t actorKey, NorvesLib::Core::Entity& entity,
                   NorvesLib::Core::Container::Span<const NorvesLib::Modules::Cinematic::EvaluatedAnimationClip> clips);

        /// 借りたコンポーネントの設定を戻す。bRestoreTime が true ならメッシュの再生時刻も戻す。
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

            uint64_t MeshId = 0; ///< 最初の姿勢を渡すまでは 0。
            float TimeSeconds = 0.0f;
            float PlaybackRate = 1.0f;
            bool bExternalAnimationDriven = false;
            bool bPlaying = false;
            bool bLooping = false;
        };

        NorvesLib::Core::Container::UnorderedMap<uint64_t, ActorState> m_Actors;
        NorvesLib::Core::Animation::LocalPose m_Pose;
#if NORVES_ENABLE_LOGGING
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedUnavailable;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedSubmit;
#endif
    };
} // namespace Game::Cutscene
