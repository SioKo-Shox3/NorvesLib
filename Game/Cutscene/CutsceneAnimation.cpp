// アクターを借りたときの姿勢を保存し、シークや返却に合わせて復元する。
#include "CutsceneAnimation.h"

#include "Core/Public/Animation/SkeletalPoseBuilder.h"
#include "Core/Public/Component/AnimatorComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Math/MatrixUtils.h"
#include "Core/Public/Object/Entity.h"

#include <cmath>

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;
    namespace Math = NorvesLib::Math;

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

        Animation::LocalPose ReadLocalPose(const Component::SkinnedMeshComponent& mesh)
        {
            const auto& asset = *mesh.GetSkeletalAsset();
            const auto& skeleton = *asset.GetSkeleton();
            const auto& parents = skeleton.GetPoseRuntime().Parents;
            const auto& models = mesh.GetPoseSnapshot().JointModelMatrices;
            Animation::SkeletalPoseContext context;
            if (models.size() != parents.size() ||
                !Animation::SkeletalPoseBuilder::Prepare(skeleton, *mesh.GetAnimationClip(), *asset.GetMesh(),
                                                          mesh.GetMeshNodeGlobalTransform(), context))
            {
                return {};
            }

            Animation::LocalPose pose(models.size());
            for (size_t i = 0; i < models.size(); ++i)
            {
                const auto parent = parents[i];
                if (parent < 0)
                {
                    // ルートだけはメッシュの変換と骨格の基準座標系も取り除く。
                    if (!Animation::SkeletalPoseBuilder::RootModelToLocal(context, models[i], pose[i]))
                    {
                        return {};
                    }
                    continue;
                }

                // 行ベクトルでは子のモデル行列の右から親の逆行列を掛けると、共通の変換も打ち消せる。
                if (static_cast<size_t>(parent) >= models.size())
                {
                    return {};
                }
                const auto local = models[i] * Math::MatrixUtils::InverseScaleInvariant(models[parent]);
                pose[i] = Animation::FromRowMatrix(local);

                // 逆行列が求まらないと単位行列が返る。ルートと同じ許容誤差で元の姿勢に戻せるか確かめる。
                const auto restored = Animation::ToRowMatrix(pose[i]) * models[parent];
                for (size_t j = 0; j < 16; ++j)
                {
                    const float value = models[i].values[j];
                    if (!std::isfinite(restored.values[j]) ||
                        std::abs(restored.values[j] - value) > 1e-4f * std::fmax(1.0f, std::abs(value)))
                    {
                        return {};
                    }
                }
            }
            return pose;
        }
    } // namespace

    bool CutsceneAnimationBorrows::State::Capture(Entity& entity, Component::SkinnedMeshComponent& mesh)
    {
        bExternalAnimationDriven = mesh.IsExternalAnimationDriven();
        // 無効な姿勢の配列には古い行列が残ることがある。
        if (bExternalAnimationDriven && mesh.IsPoseCurrent())
        {
            SavedPose = ReadLocalPose(mesh);
            if (SavedPose.empty())
            {
                // 表示中の姿勢を復元できない場合は、上書きせずに借用を見送る。
                return false;
            }
        }
        TimeSeconds = mesh.GetAnimationTimeSeconds();
        bPlaying = mesh.IsPlaying();
        PlaybackRate = mesh.GetPlaybackRate();
        bLooping = mesh.IsLooping();

        if (auto* animator = FindLiveComponent<Component::AnimatorComponent>(entity))
        {
            Component::AnimatorDebugSnapshot snapshot;
            animator->BuildDebugSnapshot(snapshot);
            AnimatorId = animator->GetComponentId();
            bFrozen = snapshot.bFrozen;
            bEvaluationEnabled = animator->IsEvaluationEnabled();
            bTickEnabled = animator->IsTickEnabled();
            // 時間を止めてもグラフの即時遷移とトリガーの消費は起こるため、更新自体も止める。
            animator->SetTickEnabled(false);
            animator->SetFrozen(true);
            animator->SetEvaluationEnabled(false);
        }
        mesh.SetPlaying(false);
        return true;
    }

    void CutsceneAnimation::Apply(uint64_t actorKey, Entity& entity, const EvaluatedActor& frame)
    {
        if (!frame.bHasAnimation)
        {
            return;
        }

        auto actor = m_Actors.find(actorKey);
        const uint64_t meshId = actor == m_Actors.end() ? 0 : actor->second.Borrow->first.MeshId;
        auto* mesh = FindLiveComponent<Component::SkinnedMeshComponent>(entity, meshId);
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

        if (actor == m_Actors.end())
        {
            const CutsceneAnimationBorrows::Key key{entity.GetObjectId(), mesh->GetComponentId()};
            auto [entry, bFirst] = m_Borrows.m_Entries.try_emplace(key);
            if (bFirst && !entry->second.Capture(entity, *mesh))
            {
                m_Borrows.m_Entries.erase(entry);
#if NORVES_ENABLE_LOGGING
                if (m_WarnedUnavailable.emplace(actorKey).second)
                {
                    NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ANIM stage=pose_unavailable actor=%llu "
                                       "元の姿勢を保存できないため、メッシュの借用を見送りました。",
                                       static_cast<unsigned long long>(actorKey));
                }
#endif
                return;
            }
            ++entry->second.BorrowerCount;
            actor = m_Actors.try_emplace(actorKey).first;
            actor->second.Borrow = entry;
        }

        auto& state = actor->second.Borrow->second;
        if (frame.Clips.empty())
        {
            if (!state.bInGap)
            {
                mesh->SetExternalAnimationDriven(state.bExternalAnimationDriven);
                RestoreTimeAndPose(actorKey, *mesh, state, true);
                state.bInGap = true;
            }
            return;
        }

        // 外部駆動に切り替えると元の姿勢が消えるため、姿勢を作ってから切り替える。
        if (!actor->second.Sampler.Sample(*asset, mesh->GetMeshNodeGlobalTransform(), frame.Clips, m_Pose))
        {
            return;
        }
        mesh->SetExternalAnimationDriven(true);
        state.bInGap = false;
        SubmitPose(actorKey, *mesh, m_Pose);
    }

    void CutsceneAnimation::RestoreTimeAndPose(uint64_t actorKey, Component::SkinnedMeshComponent& mesh,
                                               const CutsceneAnimationBorrows::State& state, bool bRestoreTime)
    {
        if (bRestoreTime)
        {
            mesh.SetAnimationTimeSeconds(state.TimeSeconds);
        }

        // 時刻の設定で姿勢が無効になるため、外部駆動のメッシュにはその後で保存した姿勢を渡す。
        if (!state.SavedPose.empty())
        {
            SubmitPose(actorKey, mesh, state.SavedPose);
        }
        else if (state.bExternalAnimationDriven && !bRestoreTime)
        {
            // 時刻を書き換えないときは、外部駆動を切り替えてカットシーンの姿勢だけを消す。
            mesh.SetExternalAnimationDriven(false);
            mesh.SetExternalAnimationDriven(true);
        }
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

        const auto entry = it->second.Borrow;
        m_Actors.erase(it);
        auto& state = entry->second;
        state.bRestoreTimeRequested = state.bRestoreTimeRequested || bRestoreTime;
        if (--state.BorrowerCount != 0)
        {
            return;
        }

        const auto& key = entry->first;
        if (entity && entity->GetObjectId() == key.ObjectId)
        {
            if (auto* mesh = FindLiveComponent<Component::SkinnedMeshComponent>(*entity, key.MeshId))
            {
                mesh->SetExternalAnimationDriven(state.bExternalAnimationDriven);
                mesh->SetPlaybackRate(state.PlaybackRate);
                mesh->SetLooping(state.bLooping);
                RestoreTimeAndPose(actorKey, *mesh, state, state.bRestoreTimeRequested);
                mesh->SetPlaying(state.bPlaying);
            }
            if (state.AnimatorId != 0)
            {
                if (auto* animator = FindLiveComponent<Component::AnimatorComponent>(*entity, state.AnimatorId))
                {
                    animator->SetFrozen(state.bFrozen);
                    animator->SetEvaluationEnabled(state.bEvaluationEnabled);
                    animator->SetTickEnabled(state.bTickEnabled);
                }
            }
        }
        m_Borrows.m_Entries.erase(entry);
    }

    void CutsceneAnimation::Reset()
    {
        while (!m_Actors.empty())
        {
            Restore(m_Actors.begin()->first, nullptr, false);
        }
        m_Pose.clear();
#if NORVES_ENABLE_LOGGING
        m_WarnedUnavailable.clear();
        m_WarnedSubmit.clear();
#endif
    }
} // namespace Game::Cutscene
