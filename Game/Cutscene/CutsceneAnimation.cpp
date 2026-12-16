// アクターを借りたときの姿勢を保存し、シークや返却に合わせて復元する。
#include "CutsceneAnimation.h"

#include "Core/Public/Component/AnimatorComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Object/Entity.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;

    namespace
    {
        // 借りるときだけ最初の有効なコンポーネントを選び、以後は同じ ID のものに限る。
        template <typename T>
        T* FindLiveComponent(const Entity& entity, uint64_t componentId = 0)
        {
            for (auto* inner : entity.GetInners())
            {
                auto* component = CastTo<T>(inner);
                if (component && !component->IsPendingDestroy() &&
                    (componentId == 0 || component->GetComponentId() == componentId))
                {
                    return component;
                }
            }
            return nullptr;
        }
    } // namespace

    void CutsceneAnimation::Apply(uint64_t actorKey, Entity& entity, const EvaluatedActor& frame)
    {
        if (!frame.bHasAnimation)
        {
            return;
        }

        auto& state = m_Actors[actorKey];
        auto* mesh = FindLiveComponent<Component::SkinnedMeshComponent>(entity, state.MeshId);
        const auto* asset = mesh ? mesh->GetSkeletalAsset().get() : nullptr;
        if (!asset || !asset->IsLoaded())
        {
#if NORVES_ENABLE_LOGGING
            if (m_WarnedUnavailable.emplace(actorKey).second)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ANIM stage=mesh_unavailable actor=%llu "
                                   "メッシュが見つからないか、骨格アセットが読み込まれていません。",
                                   static_cast<unsigned long long>(actorKey));
            }
#endif
            return;
        }

        if (state.MeshId == 0)
        {
            auto* animator = FindLiveComponent<Component::AnimatorComponent>(entity);
            if (animator)
            {
                Component::AnimatorDebugSnapshot snapshot;
                animator->BuildDebugSnapshot(snapshot);
                state.AnimatorId = animator->GetComponentId();
                state.bFrozen = snapshot.bFrozen;
                state.bEvaluationEnabled = animator->IsEvaluationEnabled();
                animator->SetFrozen(true);
                animator->SetEvaluationEnabled(false);
            }

            state.MeshId = mesh->GetComponentId();
            state.bExternalAnimationDriven = mesh->IsExternalAnimationDriven();
            state.TimeSeconds = mesh->GetAnimationTimeSeconds();
            state.bPlaying = mesh->IsPlaying();
            state.PlaybackRate = mesh->GetPlaybackRate();
            state.bLooping = mesh->IsLooping();
            mesh->SetPlaying(false);
            if (state.bExternalAnimationDriven && animator && animator->GetPoseTargetMesh() == mesh)
            {
                state.SavedPose = animator->GetFinalPose();
            }
        }

        if (frame.Clips.empty())
        {
            if (state.bCutscenePoseActive)
            {
                mesh->SetExternalAnimationDriven(state.bExternalAnimationDriven);
                mesh->SetAnimationTimeSeconds(state.TimeSeconds);
                if (state.bExternalAnimationDriven && !state.SavedPose.empty())
                {
                    SubmitPose(actorKey, *mesh, state.SavedPose);
                }
                state.bCutscenePoseActive = false;
            }
            return;
        }

        // 外部駆動に切り替えると元の姿勢が消えるため、姿勢を作ってから切り替える。
        if (!state.Sampler.Sample(*asset, mesh->GetMeshNodeGlobalTransform(), frame.Clips, m_Pose))
        {
            return;
        }
        if (!state.bCutscenePoseActive)
        {
            mesh->SetExternalAnimationDriven(true);
            state.bCutscenePoseActive = true;
        }
        SubmitPose(actorKey, *mesh, m_Pose);
    }

    void CutsceneAnimation::SubmitPose(uint64_t actorKey, Component::SkinnedMeshComponent& mesh, const Animation::LocalPose& pose)
    {
        if (!mesh.SubmitLocalPose(pose))
        {
#if NORVES_ENABLE_LOGGING
            if (m_WarnedSubmit.emplace(actorKey).second)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ANIM stage=submit_failed actor=%llu メッシュに姿勢を渡せませんでした。",
                                   static_cast<unsigned long long>(actorKey));
            }
#endif
        }
    }

    void CutsceneAnimation::Restore(uint64_t actorKey, Entity* entity, bool bRestoreTime)
    {
        const auto it = m_Actors.find(actorKey);
        if (it == m_Actors.end())
        {
            return;
        }

        const auto& state = it->second;
        if (entity && state.MeshId != 0)
        {
            if (state.AnimatorId != 0)
            {
                if (auto* animator = FindLiveComponent<Component::AnimatorComponent>(*entity, state.AnimatorId))
                {
                    animator->SetFrozen(state.bFrozen);
                    animator->SetEvaluationEnabled(state.bEvaluationEnabled);
                }
            }
            if (auto* mesh = FindLiveComponent<Component::SkinnedMeshComponent>(*entity, state.MeshId))
            {
                mesh->SetExternalAnimationDriven(state.bExternalAnimationDriven);
                mesh->SetPlaybackRate(state.PlaybackRate);
                mesh->SetLooping(state.bLooping);
                if (bRestoreTime)
                {
                    mesh->SetAnimationTimeSeconds(state.TimeSeconds);
                }
                mesh->SetPlaying(state.bPlaying);
                // 時刻の設定で無効になった姿勢を、外部駆動のメッシュは自分で作り直せない。
                if (bRestoreTime && state.bExternalAnimationDriven && !state.SavedPose.empty())
                {
                    SubmitPose(actorKey, *mesh, state.SavedPose);
                }
            }
        }
        m_Actors.erase(it);
    }

    void CutsceneAnimation::Reset()
    {
        m_Actors.clear();
        m_Pose.clear();
#if NORVES_ENABLE_LOGGING
        m_WarnedUnavailable.clear();
        m_WarnedSubmit.clear();
#endif
    }
} // namespace Game::Cutscene
