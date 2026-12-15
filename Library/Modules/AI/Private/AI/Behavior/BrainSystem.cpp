// 個体の脳の登録とアーキタイプの読み直しを行い、同じ個体の操舵と知覚に設定を反映する。
#include "AI/Behavior/BrainSystem.h"

#include "AI/Motor/AnimalMotor.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Component/AnimatorComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include <algorithm>

namespace NorvesLib::Modules::AI
{
    /// 脳が出した操舵の要求を終了し、群れの設定と運動の値を部品に渡す。
    struct BrainSteeringAccess
    {
        // Exit や別の処理が後から出した要求は残す。
        static void EndRequest(Core::Entity* owner, bool hadRequest, uint64_t agentId, uint32_t revision)
        {
            if (!owner || !hadRequest)
            {
                return;
            }
            auto* agent = owner->GetComponent<SteeringAgentComponent>();
            if (agent && !agent->IsPendingDestroy() && agent->GetComponentId() == agentId &&
                agent->GetRequest().Revision == revision)
            {
                agent->RequestIdle();
            }
        }

        static void SetFlockOverride(SteeringAgentComponent& agent, const Steering::FlockSettings& settings)
        {
            agent.SetFlockOverride(settings);
        }

        static void ClearFlockOverride(SteeringAgentComponent& agent)
        {
            agent.ClearFlockOverride();
        }

        static void SetMotorParams(SteeringAgentComponent& agent, const Core::Locomotion::QuadrupedLocomotionParams& params)
        {
            agent.GetOrCreateMotor().SetParams(params);
        }
    };

    namespace
    {
        constexpr uint64_t BrainStreamId = 0x425241494eULL;
        constexpr uint64_t ExpressionSeedMask = 0x9e3779b97f4a7c15ULL;

        // Exit が終わるまで、各スロットの見え方を連続した領域に保持する。
        struct ExitContext
        {
            BrainTargetView Views[kMaxBrainTargets];
            BrainContext Context;

            explicit ExitContext(AnimalBrainState& state)
            {
                const auto count = std::min<size_t>(state.Targets.size(), kMaxBrainTargets);
                for (size_t i = 0; i < count; ++i)
                {
                    Views[i] = state.Targets[i].View;
                }
                Context.Targets = {Views, count};
                Context.Board = &state.Board;
                Context.Affinity = state.Affinity.Get();
                Context.Mapped = state.Mapped;
                Context.Rng = &state.Rng;
                const auto transform = state.Owner->GetWorldTransform();
                Context.Self = state.Owner->GetEntityHandle();
                Context.SelfPosition = transform.position;
                Context.SelfForward = transform.rotation * Math::Vector3::UnitZ;
            }
        };
    } // namespace

    void BrainSystem::Unload(AnimalBrainState& state, bool ending)
    {
        if (state.Machine.IsBuilt())
        {
            ExitContext exit(state);
            state.Machine.Shutdown(exit.Context);
            state.Board.Clear();
            for (auto& target : state.Targets)
            {
                target.bHasPreviousPosition = false;
                target.bPreviouslyVisible = false;
                target.PreviousDistance = -1.0f;
                target.View = {};
                target.View.Slot = target.Slot;
                target.View.Entity = target.Entity;
            }
        }
        state.Archetype.reset();
        state.ArchetypeGeneration = 0;
        state.bLoaded = false;
        state.bLoadFailed = false;
        state.LastOutput = {};
        state.ExpressionOut = {};
        state.RequestedStanceClip = {};
        state.NextDecisionTime = 0.0;
        state.LastDecisionTime = -1.0;
        state.bDecisionScheduled = false;
        if (ending)
        {
            BrainSteeringAccess::EndRequest(state.Owner, state.bHasAppliedRequest, state.AppliedAgentId, state.AppliedRevision);
        }
        if (state.Owner)
        {
            if (auto* agent = state.Owner->GetComponent<SteeringAgentComponent>(); agent && !agent->IsPendingDestroy())
            {
                if (state.BaseMaxSpeed > 0.0f)
                {
                    agent->getMaxSpeed() = state.BaseMaxSpeed;
                }
                BrainSteeringAccess::ClearFlockOverride(*agent);
            }
        }
        state.bHasAppliedRequest = false;
        state.BaseMaxSpeed = 0.0f;
        if (state.Owner && state.AppliedLookPriority >= 0)
        {
            if (auto* animator = FindAnimator(*state.Owner, state.AnimatorChildId))
            {
                animator->ClearLookTarget(state.AppliedLookPriority);
            }
        }
        state.AppliedLookPriority = -1;
    }

    BrainTargetSlot MakeBrainTargetSlot(Core::Identity slot, Core::EntityHandle entity)
    {
        BrainTargetSlot result;
        result.Slot = result.View.Slot = slot;
        result.Entity = result.View.Entity = entity;

        const auto name = slot.ToString();
        const auto perception = "Perception." + name + ".";
        const auto target = "Target." + name + ".";
        result.KeyVisible = Core::Identity(perception + "Visible");
        result.KeyStrength = Core::Identity(perception + "Strength");
        result.KeyAwareness = Core::Identity(perception + "Awareness");
        result.KeyLastKnownPos = Core::Identity(perception + "LastKnownPos");
        result.KeyHasLastKnownPos = Core::Identity(perception + "HasLastKnownPos");
        result.KeySinceSeconds = Core::Identity(perception + "SinceSeconds");
        result.KeyDistance = Core::Identity(target + "Distance");
        result.KeySpeed = Core::Identity(target + "Speed");
        result.KeyApproachSpeed = Core::Identity(target + "ApproachSpeed");
        result.KeyStillSeconds = Core::Identity(target + "StillSeconds");
        result.KeyEntity = Core::Identity(target + "Entity");
        return result;
    }

    BrainSystem::BrainSystem(AnimalArchetypeCache& archetypes, const BehaviorFactoryRegistry& behaviors)
        : m_Archetypes(archetypes), m_Behaviors(behaviors)
    {
    }

    void BrainSystem::Register(AnimalBrainState& state, Core::Entity& owner)
    {
        if (state.bRegistered)
        {
            return;
        }
        m_States.push_back(&state);
        state.Owner = &owner;
        state.OwnerObjectId = owner.GetObjectId();
        state.bRegistered = true;
    }

    void BrainSystem::Unregister(AnimalBrainState& state)
    {
        if (!state.bRegistered)
        {
            return;
        }
        const auto it = std::find(m_States.rbegin(), m_States.rend(), &state);
        if (it == m_States.rend())
        {
            return;
        }
        BehaviorScope scope(m_BehaviorDepth);
        const auto position = it.base() - 1;
        if (static_cast<size_t>(position - m_States.begin()) < m_NextState)
        {
            --m_NextState;
        }
        m_States.erase(position);
        // 部品の破棄後に、判断待ちの一覧から状態を参照しない。
        std::replace(m_Due.begin(), m_Due.end(), &state, static_cast<AnimalBrainState*>(nullptr));
        Unload(state, true);
        state.bReloadPending = false;
        state.bReloadNextStep = false;
        state.Owner = nullptr;
        state.OwnerObjectId = 0;
        state.bRegistered = false;
    }

    void BrainSystem::Reset()
    {
        while (!m_States.empty())
        {
            Unregister(*m_States.back());
        }
        m_bReloadAllPending = false;
        m_bReloadAllNextStep = false;
    }

    void BrainSystem::RefreshOwnerId(AnimalBrainState& state)
    {
        const auto id = state.Owner->GetObjectId();
        if (id == state.OwnerObjectId)
        {
            return;
        }
        state.OwnerObjectId = id;
        state.bDecisionScheduled = false;
        state.LastDecisionTime = -1.0;
        if (state.bLoaded)
        {
            state.Rng.Seed(id, BrainStreamId);
            state.Expression.Reset(id ^ ExpressionSeedMask);
        }
    }

    bool BrainSystem::Load(AnimalBrainState& state)
    {
        if (!state.bRegistered || state.ArchetypeName.empty())
        {
            return false;
        }

        BehaviorScope scope(m_BehaviorDepth);
        RefreshOwnerId(state);
        if (state.OwnerObjectId == 0)
        {
            // 既に動いていた個体も、再採番を待ってから読み直す。
            if (state.bLoaded)
            {
                state.bReloadPending = true;
                state.bReloadNextStep = m_bApplyingReloads;
            }
            return false;
        }

        // Exit が名前を変更しても、その変更は予約を適用するときに使う。
        const auto name = state.ArchetypeName;
        // 読み直しに失敗したときに、前の行動が出した要求だけを終了できるようにする。
        const bool hadRequest = state.bHasAppliedRequest;
        const uint64_t agentId = state.AppliedAgentId;
        const uint32_t revision = state.AppliedRevision;
        Unload(state, false);
        if (!state.bRegistered)
        {
            return false;
        }
        const auto archetype = m_Archetypes.Find(name);
        Core::Container::String error;
        if (!archetype || !state.Machine.Build(archetype->Behavior, m_Behaviors, error))
        {
            BrainSteeringAccess::EndRequest(state.Owner, hadRequest, agentId, revision);
            state.bLoadFailed = true;
            NORVES_LOG_WARNING("AI", "個体の行動設定「%s」を読み込めません。%s", name.c_str(),
                               archetype ? error.c_str() : m_Archetypes.GetLastError().c_str());
            return false;
        }

        state.Affinity.Reset(state.bHasBaselineOverride ? state.BaselineOverride : archetype->Affinity.Baseline);
        state.Rng.Seed(state.OwnerObjectId, BrainStreamId);
        ApplyArchetype(state, archetype, m_Archetypes.GetGeneration(name));
        state.bLoaded = true;
        return true;
    }

    void BrainSystem::ApplyArchetype(AnimalBrainState& state,
                                     const Core::Container::TSharedPtr<const AnimalArchetype>& archetype, uint32_t generation)
    {
        state.Archetype = archetype;
        state.ArchetypeGeneration = generation;
        state.Mapped = archetype->AffinityMap.Evaluate(state.Affinity.Get());
        state.Expression.Reset(state.OwnerObjectId ^ ExpressionSeedMask);
        state.ExpressionOut = {};
        state.RequestedStanceClip = {};
        ApplyArchetypeToSiblings(state);
    }

    void BrainSystem::ApplyArchetypeToSiblings(AnimalBrainState& state)
    {
        if (!state.Owner || !state.Archetype)
        {
            return;
        }
        if (auto* agent = state.Owner->GetComponent<SteeringAgentComponent>())
        {
            const auto& steering = state.Archetype->Steering;
            if (steering.bHasMaxSpeed)
            {
                agent->getMaxSpeed() = steering.MaxSpeed;
            }
            else if (state.BaseMaxSpeed > 0.0f)
            {
                // 行動の速さの倍率を外し、基準の最高速度へ戻す。
                agent->getMaxSpeed() = state.BaseMaxSpeed;
            }
            state.BaseMaxSpeed = *agent->getMaxSpeed();
            if (steering.bHasMaxAcceleration)
            {
                agent->getMaxAcceleration() = steering.MaxAcceleration;
            }
            if (steering.bHasTurnRate)
            {
                agent->getTurnRateBySpeed() = steering.TurnRateBySpeed;
            }
            if (!steering.NavProfile.empty())
            {
                agent->getNavProfileName() = steering.NavProfile;
            }
            if (steering.bHasFlock)
            {
                BrainSteeringAccess::SetFlockOverride(*agent, steering.Flock);
            }
            else
            {
                BrainSteeringAccess::ClearFlockOverride(*agent);
            }

            const auto& motion = state.Archetype->Motion;
            const auto& profile = motion.LocomotionProfile;
            if (!profile.empty())
            {
                if (*agent->getMotorProfilePath() != profile)
                {
                    agent->getMotorProfilePath() = profile;
                }
                // 同じパスの内容だけが変わった場合も、読み直した値を渡す。
                if (motion.bHasLocomotionParams)
                {
                    BrainSteeringAccess::SetMotorParams(*agent, motion.LocomotionParams);
                }
            }
        }
        if (auto* perceiver = state.Owner->GetComponent<PerceiverComponent>())
        {
            const auto& senses = state.Archetype->Senses;
            if (senses.bHasEyeHeight)
            {
                perceiver->getEyeHeight() = senses.EyeHeight;
            }
            if (senses.bHasFieldOfView)
            {
                perceiver->getFieldOfViewDegrees() = senses.FieldOfViewDegrees;
            }
            if (senses.bHasVision)
            {
                perceiver->getVisionSensitivity() = senses.Vision;
            }
            if (senses.bHasHearing)
            {
                perceiver->getHearingSensitivity() = senses.Hearing;
            }
            if (senses.bHasSmell)
            {
                perceiver->getSmellSensitivity() = senses.Smell;
            }
            if (senses.bHasUpdateHz)
            {
                perceiver->getUpdateHz() = senses.UpdateHz;
            }
        }
    }

    bool BrainSystem::Reload(AnimalBrainState& state)
    {
        if (m_BehaviorDepth > 0)
        {
            state.bReloadPending = true;
            if (m_bApplyingReloads)
            {
                state.bReloadNextStep = true;
            }
            return true;
        }
        BehaviorScope scope(m_BehaviorDepth);
        if (state.bRegistered && state.ArchetypeName.empty())
        {
            Unload(state, true);
            return false;
        }
        state.bLoadFailed = false;
        return Load(state);
    }

    uint32_t BrainSystem::ReloadAll()
    {
        if (m_BehaviorDepth > 0)
        {
            m_bReloadAllPending = true;
            if (m_bApplyingReloads)
            {
                m_bReloadAllNextStep = true;
            }
            return 0;
        }
        BehaviorScope scope(m_BehaviorDepth);
        const uint32_t fileFailures = m_Archetypes.ReloadAll();
        Core::Container::VariableArray<Core::Container::String> failedBehaviors;
        for (m_NextState = 0; m_NextState < m_States.size();)
        {
            auto* state = m_States[m_NextState++];
            RefreshOwnerId(*state);
            // 先に処理した個体の Exit が名前を変えた場合は、個別の予約でその名前を読む。
            if (state->OwnerObjectId == 0 || state->ArchetypeName.empty() || state->bReloadPending)
            {
                continue;
            }
            const auto generation = m_Archetypes.GetGeneration(state->ArchetypeName);
            if (state->bLoadFailed)
            {
                // 読み込めないファイルはキャッシュがすでに数えている。
                if (Load(*state) || generation == 0)
                {
                    continue;
                }
            }
            else if (!state->bLoaded || generation == state->ArchetypeGeneration)
            {
                continue;
            }

            const auto archetype = m_Archetypes.Find(state->ArchetypeName);
            if (!archetype)
            {
                continue;
            }
            if (state->bLoaded)
            {
                ExitContext exit(*state);
                Core::Container::String error;
                if (state->Machine.Rebuild(archetype->Behavior, m_Behaviors, exit.Context, error))
                {
                    if (state->bRegistered && state->bLoaded)
                    {
                        ApplyArchetype(*state, archetype, generation);
                    }
                    else
                    {
                        // Exit が登録を外した場合は、Rebuild が用意した次の状態も止める。
                        state->Machine.Shutdown(exit.Context);
                    }
                    continue;
                }
                NORVES_LOG_WARNING("AI", "「%s」の行動を作り直せないため、前の設定を使います。%s",
                                   state->ArchetypeName.c_str(), error.c_str());
            }

            // 同じ定義を使う個体が複数いても、行動を作れなかったファイルは一度だけ数える。
            const auto& path = archetype->BehaviorPath;
            if (std::find(failedBehaviors.begin(), failedBehaviors.end(), path) == failedBehaviors.end())
            {
                failedBehaviors.push_back(path);
            }
        }
        return fileFailures + static_cast<uint32_t>(failedBehaviors.size());
    }

    void BrainSystem::ApplyPendingReloads()
    {
        // ここで呼ぶ行動からの予約は、次の固定ステップまで適用を見送る。
        m_bApplyingReloads = true;
        if (m_bReloadAllPending && !m_bReloadAllNextStep)
        {
            m_bReloadAllPending = false;
            ReloadAll();
        }
        for (m_NextState = 0; m_NextState < m_States.size();)
        {
            auto* state = m_States[m_NextState++];
            // 適用中に同じ個体の名前が再び変わった場合も、最新の名前を次の Step で読む。
            if (state->bReloadPending && !state->bReloadNextStep)
            {
                state->bReloadPending = false;
                Reload(*state);
            }
        }
        m_bApplyingReloads = false;
    }
} // namespace NorvesLib::Modules::AI
