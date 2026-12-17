// カットシーン中の通常再生を止め、アクターの姿勢と再生設定を管理する。
#pragma once

#include "Cinematic/CutscenePoseSampler.h"
#include "Core/Public/Container/Map.h"
#include "Core/Public/Container/UnorderedMap.h"
#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Debug/DebugConfig.h"

#include <compare>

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
    /// 同じ Bridge を使うホスト間で、最初に借りる前の状態をメッシュごとに共有する。
    class CutsceneAnimationBorrows final
    {
    public:
        CutsceneAnimationBorrows() = default;
        CutsceneAnimationBorrows(const CutsceneAnimationBorrows&) = delete;
        CutsceneAnimationBorrows& operator=(const CutsceneAnimationBorrows&) = delete;

    private:
        friend class CutsceneAnimation;

        struct Key
        {
            uint64_t ObjectId = 0;
            uint64_t MeshId = 0;

            auto operator<=>(const Key&) const = default;
        };

        struct State
        {
            uint32_t BorrowerCount = 0;
            uint64_t AnimatorId = 0;
            bool bFrozen = false;
            bool bEvaluationEnabled = false;
            bool bTickEnabled = false;

            // 最初の借用時に外部駆動のメッシュから写したローカル姿勢。保存した姿勢がなければ空。
            NorvesLib::Core::Animation::LocalPose SavedPose;
            float TimeSeconds = 0.0f;
            float PlaybackRate = 1.0f;
            bool bExternalAnimationDriven = false;
            bool bPlaying = false;
            bool bLooping = false;
            bool bRestoreTimeRequested = false;
            bool bInGap = false; ///< 直前にどのホストが姿勢を渡したかにかかわらず、空の区間に入ったときだけ戻す。

            void Capture(NorvesLib::Core::Entity& entity, NorvesLib::Core::Component::SkinnedMeshComponent& mesh);
        };

        using Entries = NorvesLib::Core::Container::Map<Key, State>;
        Entries m_Entries;
    };

    /// GameThread 専用。ホスト内のアクター番号ごとに借用先とクリップの評価に使うデータを持つ。
    class CutsceneAnimation final
    {
    public:
        explicit CutsceneAnimation(CutsceneAnimationBorrows& borrows) : m_Borrows(borrows) {}
        CutsceneAnimation(const CutsceneAnimation&) = delete;
        CutsceneAnimation& operator=(const CutsceneAnimation&) = delete;

        /// アニメーションのあるアクターを最初に借りるときに再生設定を保存し、通常再生を止める。
        /// クリップのない区間（最初のクリップの前、クリップの間、最後のクリップの後）では借りる前の姿勢に戻す。
        /// アニメーションのないフレームは記録だけ残し、借用は ReleaseActorsWithoutAnimation で返す。
        void Apply(uint64_t actorKey, NorvesLib::Core::Entity& entity, const NorvesLib::Modules::Cinematic::EvaluatedActor& frame);

        /// 1 回の書き込みの最後に、アニメーションのないフレームだけが届いたアクターの借用を返し、今回の記録を消す。
        /// findEntity はキーから生存中のアクターを探し、見つからなければ nullptr を返す。
        template <typename FindEntity>
        void ReleaseActorsWithoutAnimation(FindEntity&& findEntity)
        {
            for (uint64_t key : m_FramesWithoutAnimation)
            {
                if (!m_FramesWithAnimation.contains(key) && m_Actors.contains(key))
                {
                    Release(key, findEntity(key), true, false);
                }
            }
            m_FramesWithAnimation.clear();
            m_FramesWithoutAnimation.clear();
        }

        /// 最後の借り手が返すときに設定を戻す。外部駆動のメッシュの姿勢は返し方にかかわらず元に戻す。
        /// 借り手のうち一つでも bRestoreTime が true なら、最初に借りる前の時刻に戻す。
        /// entity が nullptr なら記録だけを消す。返却済みなら何もしない。
        void Restore(uint64_t actorKey, NorvesLib::Core::Entity* entity, bool bRestoreTime);

        /// コンポーネントには触れず、このホストの借用記録と警告の履歴を消す。
        void Reset();

    private:
        struct ActorState
        {
            NorvesLib::Modules::Cinematic::CutscenePoseSampler Sampler;
            // Map の要素は他のメッシュの追加や返却では移動せず、このホストが返すまで残る。
            CutsceneAnimationBorrows::Entries::iterator Borrow;
        };

        /// 借用を返す。トラックがなくなったときは、他の借り手に時刻の復元要求を残さない。
        void Release(uint64_t actorKey, NorvesLib::Core::Entity* entity, bool bRestoreTime, bool bRecordRestoreTime);
        void RestoreTimeAndPose(uint64_t actorKey, NorvesLib::Core::Component::SkinnedMeshComponent& mesh,
                                const CutsceneAnimationBorrows::State& state, bool bRestoreTime);
        void SubmitPose(uint64_t actorKey, NorvesLib::Core::Component::SkinnedMeshComponent& mesh,
                        const NorvesLib::Core::Animation::LocalPose& pose);

        CutsceneAnimationBorrows& m_Borrows;
        NorvesLib::Core::Container::UnorderedMap<uint64_t, ActorState> m_Actors;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_FramesWithAnimation;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_FramesWithoutAnimation;
        NorvesLib::Core::Animation::LocalPose m_Pose;
#if NORVES_ENABLE_LOGGING
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedUnavailable;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedSubmit;
#endif
    };
} // namespace Game::Cutscene
