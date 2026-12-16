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

            NorvesLib::Core::Animation::LocalPose SavedPose;
            float TimeSeconds = 0.0f;
            float PlaybackRate = 1.0f;
            bool bExternalAnimationDriven = false;
            bool bPlaying = false;
            bool bLooping = false;
            bool bInGap = false; ///< 直前にどのホストが姿勢を渡したかにかかわらず、空の区間に入ったときだけ戻す。

            [[nodiscard]] bool Capture(NorvesLib::Core::Entity& entity, NorvesLib::Core::Component::SkinnedMeshComponent& mesh);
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

        /// アニメーションのあるアクターを借りた時点で通常再生を止める。
        /// 最初のクリップより前は借りたときの姿勢を保ち、それ以降は評価した姿勢を渡す。
        void Apply(uint64_t actorKey, NorvesLib::Core::Entity& entity, const NorvesLib::Modules::Cinematic::EvaluatedActor& frame);

        /// 最後の借り手が返すときだけ設定を戻し、時刻と姿勢を戻すかはその借り手の bRestoreTime に従う。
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

        void RestoreTimeAndPose(uint64_t actorKey, NorvesLib::Core::Component::SkinnedMeshComponent& mesh,
                                const CutsceneAnimationBorrows::State& state);
        void SubmitPose(uint64_t actorKey, NorvesLib::Core::Component::SkinnedMeshComponent& mesh,
                        const NorvesLib::Core::Animation::LocalPose& pose);

        CutsceneAnimationBorrows& m_Borrows;
        NorvesLib::Core::Container::UnorderedMap<uint64_t, ActorState> m_Actors;
        NorvesLib::Core::Animation::LocalPose m_Pose;
#if NORVES_ENABLE_LOGGING
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedUnavailable;
        NorvesLib::Core::Container::UnorderedSet<uint64_t> m_WarnedSubmit;
#endif
    };
} // namespace Game::Cutscene
