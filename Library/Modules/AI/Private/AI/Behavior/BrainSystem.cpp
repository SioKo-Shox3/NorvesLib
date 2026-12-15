// 個体の脳の登録とアーキタイプの読み直しを行い、同じ個体の操舵と知覚に設定を反映する。
#include "AI/Behavior/BrainSystem.h"

#include "AI/Perception/PerceiverComponent.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include <algorithm>

namespace NorvesLib::Modules::AI
{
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

        void Unload(AnimalBrainState& state)
        {
            if (state.Machine.IsBuilt())
            {
                ExitContext exit(state);
                state.Machine.Shutdown(exit.Context);
                state.Board.Clear();
                for (auto& target : state.Targets)
                {
                    target.bHasPreviousPosition = false;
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
            state.bHasAppliedRequest = false;
            state.NextDecisionTime = 0.0;
            state.LastDecisionTime = -1.0;
            state.bDecisionScheduled = false;
            // 行動の速さの倍率と群れの設定の上書きを外す。
            if (state.Owner)
            {
                if (auto* agent = state.Owner->GetComponent<SteeringAgentComponent>())
                {
                    if (state.BaseMaxSpeed > 0.0f)
                    {
                        agent->getMaxSpeed() = state.BaseMaxSpeed;
                    }
                    BrainSteeringAccess::ClearFlockOverride(*agent);
                }
            }
            state.BaseMaxSpeed = 0.0f;
        }
    } // namespace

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
        m_States.erase(it.base() - 1);
        Unload(state);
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
    }

    bool BrainSystem::Load(AnimalBrainState& state)
    {
        if (!state.bRegistered || state.ArchetypeName.empty())
        {
            return false;
        }

        Unload(state);
        const auto archetype = m_Archetypes.Find(state.ArchetypeName);
        Core::Container::String error;
        if (!archetype || !state.Machine.Build(archetype->Behavior, m_Behaviors, error))
        {
            state.bLoadFailed = true;
            NORVES_LOG_WARNING("AI", "個体の行動設定「%s」を読み込めません。%s", state.ArchetypeName.c_str(),
                               archetype ? error.c_str() : m_Archetypes.GetLastError().c_str());
            return false;
        }

        state.Affinity.Reset(state.bHasBaselineOverride ? state.BaselineOverride : archetype->Affinity.Baseline);
        state.Rng.Seed(state.OwnerObjectId, BrainStreamId);
        ApplyArchetype(state, archetype);
        state.bLoaded = true;
        return true;
    }

    void BrainSystem::ApplyArchetype(AnimalBrainState& state,
                                     const Core::Container::TSharedPtr<const AnimalArchetype>& archetype)
    {
        state.Archetype = archetype;
        state.ArchetypeGeneration = m_Archetypes.GetGeneration(state.ArchetypeName);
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
                agent->SetFlockOverride(steering.Flock);
            }
            else
            {
                agent->ClearFlockOverride();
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
        if (state.bRegistered && state.ArchetypeName.empty())
        {
            Unload(state);
            return false;
        }
        state.bLoadFailed = false;
        return Load(state);
    }

    uint32_t BrainSystem::ReloadAll()
    {
        const uint32_t fileFailures = m_Archetypes.ReloadAll();
        Core::Container::VariableArray<Core::Container::String> failedBehaviors;
        for (auto* state : m_States)
        {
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
                    ApplyArchetype(*state, archetype);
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
} // namespace NorvesLib::Modules::AI
