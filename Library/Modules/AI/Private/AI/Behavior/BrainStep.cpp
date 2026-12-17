// 個体の判断を時刻順に間引き、操舵の要求と固定ステップごとの表情を更新する。
#include "AI/Behavior/BrainSystem.h"

#include "AI/Perception/IPerceptionService.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Component/AnimatorComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using namespace Core::literals;
        using Core::Component::AnimatorComponent;
        using Math::Vector3;

        constexpr double kDecisionPeriod = 1.0 / 10.0;
        constexpr float kUnknownSinceSeconds = 1.0e6f;
        constexpr float kStillSpeed = 0.2f;

        double DecisionPhase(uint64_t id)
        {
            // SplitMix64 の混合関数で連番を分散し、上位 32 ビットを 1 周期未満の秒数に移す。
            id = (id ^ (id >> 30)) * 0xbf58476d1ce4e5b9ULL;
            id = (id ^ (id >> 27)) * 0x94d049bb133111ebULL;
            id ^= id >> 31;
            return static_cast<double>(id >> 32) * 0x1p-32 * kDecisionPeriod;
        }

        bool IsFinite(const Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        float FiniteOr(float value, float fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }

        Vector3 HorizontalForward(const Vector3& forward)
        {
            const float length = std::hypot(forward.x, forward.z);
            if (!std::isfinite(length) || length < 1.0e-4f)
            {
                return Vector3::UnitZ;
            }
            return {forward.x / length, 0.0f, forward.z / length};
        }

        void ReadTargetMemory(BrainTargetView& view, const PerceptionMemory& memory)
        {
            // コライダーが変わると同じ ObjectId に古い記憶も残るため、
            // 該当する記憶をすべて調べ、SinceSeconds が最も小さいものから位置を読む。
            const PerceivedTarget* latest = nullptr;
            for (const auto& entry : memory.Targets)
            {
                if (entry.Target.ObjectId > view.ObjectId)
                {
                    break;
                }
                if (entry.Target.ObjectId != view.ObjectId)
                {
                    continue;
                }

                const float awareness = FiniteOr(entry.Awareness, 0.0f);
                view.Awareness = latest ? std::max(view.Awareness, awareness) : awareness;

                const float sinceSeconds = FiniteOr(entry.SinceSeconds, kUnknownSinceSeconds);
                const bool hasPosition = entry.bHasLastKnownPos && IsFinite(entry.LastKnownPos);
                if (!latest || sinceSeconds < view.SinceSeconds ||
                    (sinceSeconds == view.SinceSeconds && hasPosition && !view.bHasLastKnownPos))
                {
                    latest = &entry;
                    view.SinceSeconds = sinceSeconds;
                    view.bHasLastKnownPos = hasPosition;
                }
            }
            if (latest && view.bHasLastKnownPos)
            {
                view.LastKnownPos = latest->LastKnownPos;
            }
            for (const auto& stimulus : memory.Stimuli)
            {
                if (stimulus.Target.ObjectId != view.ObjectId || !std::isfinite(stimulus.Strength))
                {
                    continue;
                }
                view.Strength = std::max(view.Strength, stimulus.Strength);
                if (stimulus.Sense == EPerceptionSense::Vision && stimulus.Strength > 0.0f && stimulus.SinceSeconds == 0.0f)
                {
                    view.bVisible = true;
                }
            }
        }

        float HorizontalTargetDistance(const BrainTargetView& view, const Vector3& observer)
        {
            if (!view.bHasLastKnownPos || !IsFinite(observer))
            {
                return -1.0f;
            }
            return FiniteOr(std::hypot(view.LastKnownPos.x - observer.x, view.LastKnownPos.z - observer.z), -1.0f);
        }

        void UpdateTarget(BrainTargetSlot& slot, const Core::World& world, const PerceptionMemory* memory,
                          const Vector3& self, float dt, double now, Blackboard& board)
        {
            BrainTargetView view;
            view.Slot = slot.Slot;
            view.Entity = slot.Entity;
            view.SinceSeconds = kUnknownSinceSeconds;
            if (const auto* entity = world.ResolveEntityHandle(slot.Entity))
            {
                view.ObjectId = entity->GetObjectId();
            }
            if (view.ObjectId != 0 && memory)
            {
                ReadTargetMemory(view, *memory);
            }
            view.Distance = HorizontalTargetDistance(view, self);

            const bool sameTarget = view.ObjectId != 0 && view.ObjectId == slot.View.ObjectId;
            const bool newObservation = memory &&
                (!slot.bHasPreviousPosition || memory->UpdateCount != slot.PreviousUpdateCount);
            if (sameTarget && memory && !newObservation)
            {
                // 同じ観測を使う判断では、速度も次の観測の基準も変えない。
                view.Velocity = slot.View.Velocity;
                view.Speed = slot.View.Speed;
                view.ApproachSpeed = slot.View.ApproachSpeed;
            }
            else
            {
                // 知覚の処理時間は更新ごとに異なるため、位置を取得した時刻の差で速度を求める。
                const float observedDistance = memory && memory->bHasObserverPosition
                    ? HorizontalTargetDistance(view, memory->ObserverPosition) : -1.0f;
                const float age = memory ? std::max(0.0f, FiniteOr(memory->SinceObservationSeconds, 0.0f)) : 0.0f;
                const double observationTime = now - age;
                const double elapsed = slot.bHasPreviousPosition ? observationTime - slot.PreviousObservationTime : 0.0;
                if (sameTarget && newObservation && slot.bPreviouslyVisible && view.bVisible && view.bHasLastKnownPos &&
                    std::isfinite(elapsed) && elapsed > 1.0e-3)
                {
                    const float seconds = static_cast<float>(elapsed);
                    const Vector3 velocity((view.LastKnownPos.x - slot.PreviousPosition.x) / seconds, 0.0f,
                                           (view.LastKnownPos.z - slot.PreviousPosition.z) / seconds);
                    const float speed = std::hypot(velocity.x, velocity.z);
                    if (std::isfinite(speed))
                    {
                        view.Velocity = velocity;
                        view.Speed = speed;
                    }
                    if (observedDistance >= 0.0f && slot.PreviousDistance >= 0.0f)
                    {
                        view.ApproachSpeed = FiniteOr((slot.PreviousDistance - observedDistance) / seconds, 0.0f);
                    }
                }
                slot.PreviousPosition = view.LastKnownPos;
                slot.bHasPreviousPosition = view.bHasLastKnownPos;
                slot.bPreviouslyVisible = view.bVisible;
                slot.PreviousDistance = observedDistance;
                slot.PreviousUpdateCount = memory ? memory->UpdateCount : 0;
                slot.PreviousObservationTime = observationTime;
            }
            if (view.ObjectId != 0 && view.Speed < kStillSpeed)
            {
                view.StillSeconds = (sameTarget ? slot.View.StillSeconds : 0.0f) + dt;
            }
            slot.View = view;

            board.SetBool(slot.KeyVisible, view.bVisible);
            board.SetFloat(slot.KeyStrength, view.Strength);
            board.SetFloat(slot.KeyAwareness, view.Awareness);
            if (view.bHasLastKnownPos)
            {
                board.SetVector3(slot.KeyLastKnownPos, view.LastKnownPos);
            }
            else
            {
                board.Remove(slot.KeyLastKnownPos);
            }
            board.SetBool(slot.KeyHasLastKnownPos, view.bHasLastKnownPos);
            board.SetFloat(slot.KeySinceSeconds, view.SinceSeconds);
            board.SetFloat(slot.KeyDistance, view.Distance);
            board.SetFloat(slot.KeySpeed, view.Speed);
            board.SetFloat(slot.KeyApproachSpeed, view.ApproachSpeed);
            board.SetFloat(slot.KeyStillSeconds, view.StillSeconds);
            board.SetEntity(slot.KeyEntity, slot.Entity);
        }

        float Bearing(const Vector3& self, const Vector3& forward, const Vector3& source)
        {
            const double x = static_cast<double>(source.x) - self.x;
            const double z = static_cast<double>(source.z) - self.z;
            if (x == 0.0 && z == 0.0)
            {
                return 0.0f;
            }
            const double right = x * forward.z - z * forward.x;
            const double ahead = x * forward.x + z * forward.z;
            const float angle = static_cast<float>(std::atan2(right, ahead));
            return angle <= -std::numbers::pi_v<float> ? std::numbers::pi_v<float> : angle;
        }

        BrainNoiseView ReadNoise(const PerceptionMemory* memory, const Vector3& self, const Vector3& forward,
                                 float dt, Blackboard& board)
        {
            const PerceivedStimulus* strongest = nullptr;
            if (memory)
            {
                for (const auto& stimulus : memory->Stimuli)
                {
                    // 前回までに聞こえなくなった刺激も強さ 0 で記憶に残る。
                    if (stimulus.Sense == EPerceptionSense::Hearing && stimulus.SinceSeconds >= 0.0f && stimulus.SinceSeconds <= dt &&
                        std::isfinite(stimulus.Strength) && stimulus.Strength > 0.0f &&
                        (!strongest || stimulus.Strength > strongest->Strength))
                    {
                        strongest = &stimulus;
                    }
                }
            }

            BrainNoiseView noise;
            if (strongest)
            {
                noise.bHeard = true;
                noise.Strength = strongest->Strength;
            }
            if (strongest && strongest->bHasLastKnownPos && IsFinite(strongest->LastKnownPos))
            {
                noise.Position = strongest->LastKnownPos;
                noise.BearingRad = IsFinite(self) ? Bearing(self, forward, noise.Position) : 0.0f;
                board.SetVector3("Noise.Position"_id, noise.Position);
            }
            else
            {
                board.Remove("Noise.Position"_id);
                // 位置の有無を持たない行動用の値では、音源不明のときに原点へ向かわせない。
                if (strongest && IsFinite(self))
                {
                    noise.Position = self;
                }
            }
            board.SetBool("Noise.Heard"_id, noise.bHeard);
            board.SetFloat("Noise.Strength"_id, noise.Strength);
            board.SetFloat("Noise.Bearing"_id, noise.BearingRad);
            return noise;
        }

        void UpdateAffinity(AnimalBrainState& state, const BrainContext& context)
        {
            const auto& archetype = *state.Archetype;
            AffinityObservation observation;
            observation.NoiseStrength = context.Noise.Strength;
            if (const auto* subject = context.FindTarget(archetype.AffinitySubject))
            {
                observation.bSubjectVisible = subject->bVisible;
                observation.Distance = subject->Distance;
                observation.ApproachSpeed = subject->ApproachSpeed;
                if (subject->Distance >= 0.0f)
                {
                    observation.bTooClose = subject->Distance < state.Mapped.DistanceMin;
                    observation.bInsideBand = !observation.bTooClose && subject->Distance <= state.Mapped.DistanceMax;
                }
            }
            const auto& baseline = state.bHasBaselineOverride ? state.BaselineOverride : archetype.Affinity.Baseline;
            state.Affinity.Update(archetype.Affinity, baseline, observation, context.DeltaSeconds);
            const auto& values = state.Affinity.Get();
            state.Mapped = archetype.AffinityMap.Evaluate(values);
            state.Board.SetFloat("Affinity.Trust"_id, values.Trust);
            state.Board.SetFloat("Affinity.Fear"_id, values.Fear);
            state.Board.SetFloat("Affinity.Curiosity"_id, values.Curiosity);
            state.Board.SetFloat("Affinity.Familiarity"_id, values.Familiarity);
            state.Board.SetFloat("Affinity.DistanceMin"_id, state.Mapped.DistanceMin);
            state.Board.SetFloat("Affinity.DistanceMax"_id, state.Mapped.DistanceMax);
        }

        bool RequestChanged(const AnimalBrainState& state, const BehaviorOutput& output)
        {
            if (!state.bHasAppliedRequest || state.AppliedKind != output.GoalKind)
            {
                return true;
            }
            switch (output.GoalKind)
            {
            case EBehaviorGoalKind::MoveTo:
                return (output.Goal - state.AppliedGoal).LengthSquared() >= 0.5f * 0.5f ||
                       output.StopRadius != state.AppliedStopRadius;
            case EBehaviorGoalKind::KeepDistance:
                return output.GoalEntity != state.AppliedEntity ||
                       std::abs(output.MinDistance - state.AppliedMin) >= 0.1f ||
                       std::abs(output.MaxDistance - state.AppliedMax) >= 0.1f;
            case EBehaviorGoalKind::Flee:
                return output.GoalEntity != state.AppliedEntity;
            default:
                return false;
            }
        }

        bool SubmitRequest(SteeringAgentComponent& agent, const BehaviorOutput& output)
        {
            switch (output.GoalKind)
            {
            case EBehaviorGoalKind::Idle:
                return agent.RequestIdle();
            case EBehaviorGoalKind::MoveTo:
                return agent.RequestMoveTo(output.Goal, output.StopRadius);
            case EBehaviorGoalKind::KeepDistance:
                return agent.RequestKeepDistance(output.GoalEntity, output.MinDistance, output.MaxDistance);
            case EBehaviorGoalKind::Flee:
                return agent.RequestFlee(output.GoalEntity);
            case EBehaviorGoalKind::Wander:
                return agent.RequestWander();
            }
            return false;
        }

        void ApplySteering(AnimalBrainState& state, SteeringAgentComponent& agent)
        {
            auto request = state.LastOutput;
            if (state.BaseMaxSpeed > 0.0f && std::isfinite(state.BaseMaxSpeed))
            {
                const float scale = std::clamp(request.SpeedScale, 0.1f, 2.0f);
                agent.getMaxSpeed() = FiniteOr(state.BaseMaxSpeed * scale, state.BaseMaxSpeed);
            }

            // 操舵が別の要求を受理していたら、前回と同じ内容でも送り直す。
            if (state.AppliedAgentId == agent.GetComponentId() && agent.GetRequest().Revision == state.AppliedRevision &&
                !RequestChanged(state, request))
            {
                return;
            }
            if (!SubmitRequest(agent, request))
            {
                if (!state.bWarnedSteeringRejected)
                {
                    NORVES_LOG_WARNING("AI", "個体 %llu の操舵要求が拒否されたため、待機を要求します。",
                                       static_cast<unsigned long long>(state.OwnerObjectId));
                    state.bWarnedSteeringRejected = true;
                }
                request = {};
                if (!agent.RequestIdle())
                {
                    state.bHasAppliedRequest = false;
                    return;
                }
            }
            state.bHasAppliedRequest = true;
            state.AppliedAgentId = agent.GetComponentId();
            state.AppliedRevision = agent.GetRequest().Revision;
            state.AppliedKind = request.GoalKind;
            state.AppliedEntity = request.GoalEntity;
            state.AppliedGoal = request.Goal;
            state.AppliedStopRadius = request.StopRadius;
            state.AppliedMin = request.MinDistance;
            state.AppliedMax = request.MaxDistance;
        }

        void SanitizeOutput(BehaviorOutput& output)
        {
            if (!IsFinite(output.LookTarget.Position))
            {
                output.LookTarget = {};
            }
            output.SpeedScale = FiniteOr(output.SpeedScale, 1.0f);
            output.Urgency = FiniteOr(output.Urgency, 0.0f);
            if (!IsFinite(output.Goal) || !std::isfinite(output.StopRadius))
            {
                if (output.GoalKind == EBehaviorGoalKind::MoveTo)
                {
                    output.GoalKind = EBehaviorGoalKind::Idle;
                }
                output.Goal = {};
                output.StopRadius = 0.0f;
            }
            if (!std::isfinite(output.MinDistance) || !std::isfinite(output.MaxDistance))
            {
                if (output.GoalKind == EBehaviorGoalKind::KeepDistance)
                {
                    output.GoalKind = EBehaviorGoalKind::Idle;
                }
                output.MinDistance = output.MaxDistance = 0.0f;
            }
        }
    } // namespace

    Core::Component::AnimatorComponent* BrainSystem::FindAnimator(Core::Entity& owner, uint64_t& childId)
    {
        auto* animator = owner.GetComponent<AnimatorComponent>();
        if (animator && !animator->IsPendingDestroy())
        {
            return animator;
        }
        if (childId != 0 && owner.GetWorld())
        {
            auto* child = owner.GetWorld()->FindEntityByObjectId(childId);
            if (child && !child->IsPendingDestroy() && child->GetParentEntity() == &owner)
            {
                animator = child->GetComponent<AnimatorComponent>();
                if (animator && !animator->IsPendingDestroy())
                {
                    return animator;
                }
            }
        }
        childId = 0;
        for (auto* child : owner.GetChildEntities())
        {
            if (!child->IsPendingDestroy())
            {
                animator = child->GetComponent<AnimatorComponent>();
                if (animator && !animator->IsPendingDestroy())
                {
                    childId = child->GetObjectId();
                    return animator;
                }
            }
        }
        return nullptr;
    }

    void BrainSystem::UpdateExpression(AnimalBrainState& state, float dt)
    {
        const auto& archetype = *state.Archetype;
        Core::Identity clip;
        const auto stance = archetype.Stances.Resolve(state.LastOutput.StanceRequest, clip);
        const auto position = state.Owner->GetWorldTransform().position;
        state.Expression.Step(dt, IsFinite(position) ? position : Vector3::Zero, state.LastOutput,
                              state.Mapped, state.Affinity.Get(), stance, state.ExpressionOut);

        if (auto* animator = FindAnimator(*state.Owner, state.AnimatorChildId))
        {
            if (state.AnimatorId != animator->GetComponentId())
            {
                state.AnimatorId = animator->GetComponentId();
                state.RequestedStanceClip = {};
                state.AppliedLookPriority = -1;
            }
            ApplyExpressionToAnimator(*animator, state.ExpressionOut, state.LastOutput.StanceRequest,
                                      archetype.LookPriority, archetype.Motion.StrideScale, archetype.Stances,
                                      state.RequestedStanceClip, state.AppliedLookPriority);
        }
    }

    void BrainSystem::Decide(AnimalBrainState& state, float dt, const Core::World& world,
                             const IPerceptionService& perception)
    {
        using namespace Core::literals;
        const auto transform = state.Owner->GetWorldTransform();
        const auto& position = transform.position;
        const auto* memory = perception.FindMemory(state.OwnerObjectId);
        auto* agent = state.Owner->GetComponent<SteeringAgentComponent>();
        if (agent && agent->IsPendingDestroy())
        {
            agent = nullptr;
        }

        m_TargetViews.clear();
        for (auto& slot : state.Targets)
        {
            UpdateTarget(slot, world, memory, position, dt, m_Time, state.Board);
            m_TargetViews.push_back(slot.View);
        }

        BrainContext context;
        context.Board = &state.Board;
        context.Targets = m_TargetViews;
        context.Self = world.GetEntityHandle(*state.Owner);
        context.SelfPosition = IsFinite(position) ? position : Math::Vector3::Zero;
        context.SelfForward = HorizontalForward(transform.rotation * Math::Vector3::UnitZ);
        context.Noise = ReadNoise(memory, position, context.SelfForward, dt, state.Board);
        context.DeltaSeconds = dt;
        context.Rng = &state.Rng;
        UpdateAffinity(state, context);
        context.Affinity = state.Affinity.Get();
        context.Mapped = state.Mapped;

        const auto velocity = agent ? agent->GetSteeringVelocity() : Math::Vector3::Zero;
        state.Board.SetFloat("Self.Speed"_id, FiniteOr(std::hypot(velocity.x, velocity.z), 0.0f));
        state.Board.SetFloat("Self.TimeInState"_id, FiniteOr(state.Machine.GetTimeInState(), 0.0f));
        const auto output = state.Machine.Step(context, dt);
        if (!state.bRegistered || !state.bLoaded)
        {
            return;
        }
        state.LastOutput = output;
        SanitizeOutput(state.LastOutput);
        // 行動の中で操舵の部品が外れたり、別の部品に置き換わったりすることがある。
        agent = state.Owner->GetComponent<SteeringAgentComponent>();
        if (agent && !agent->IsPendingDestroy())
        {
            ApplySteering(state, *agent);
        }
    }

    void BrainSystem::Step(float dt, const Core::World& world, const IPerceptionService& perception)
    {
        if (!std::isfinite(dt) || dt < 0.0f)
        {
            return;
        }
        ApplyPendingReloads();
        m_Time += dt;
        m_Due.clear();
        for (m_NextState = 0; m_NextState < m_States.size();)
        {
            auto* state = m_States[m_NextState++];
            RefreshOwnerId(*state);
            if (state->OwnerObjectId == 0)
            {
                continue;
            }
            if (!state->bLoaded && !state->bLoadFailed && !state->bReloadPending)
            {
                Load(*state);
            }
            if (!state->bLoaded)
            {
                continue;
            }
            // Step の外で読み直した個体も、登録順に依存しない位相から始める。
            if (!state->bDecisionScheduled)
            {
                state->NextDecisionTime = m_Time + DecisionPhase(state->OwnerObjectId);
                state->bDecisionScheduled = true;
            }
            if (state->NextDecisionTime <= m_Time)
            {
                m_Due.push_back(state);
            }
        }

        m_Due.erase(std::remove(m_Due.begin(), m_Due.end(), nullptr), m_Due.end());
        std::sort(m_Due.begin(), m_Due.end(), [](const AnimalBrainState* a, const AnimalBrainState* b)
        {
            return a->NextDecisionTime == b->NextDecisionTime ? a->OwnerObjectId < b->OwnerObjectId
                                                              : a->NextDecisionTime < b->NextDecisionTime;
        });
        const size_t count = std::min<size_t>(m_Due.size(), m_MaxDecisionsPerStep);
        m_DeferredDecisionCount += m_Due.size() - count;
        {
            BehaviorScope scope(m_BehaviorDepth);
            for (size_t i = 0; i < count; ++i)
            {
                if (!m_Due[i] || !m_Due[i]->bRegistered || !m_Due[i]->bLoaded)
                {
                    continue;
                }
                auto& state = *m_Due[i];
                const double elapsed = state.LastDecisionTime < 0.0 ? kDecisionPeriod : m_Time - state.LastDecisionTime;
                state.LastDecisionTime = m_Time;
                state.NextDecisionTime += kDecisionPeriod;
                if (state.NextDecisionTime <= m_Time)
                {
                    state.NextDecisionTime = m_Time + kDecisionPeriod;
                }
                Decide(state, static_cast<float>(std::clamp(elapsed, 0.0, 1.0)), world, perception);
            }
        }
        m_Due.clear();
        ApplyPendingReloads();

        m_bReloadAllNextStep = false;
        for (auto* state : m_States)
        {
            state->bReloadNextStep = false;
            if (state->bLoaded && state->Owner && !state->Owner->IsPendingDestroy() && state->OwnerObjectId != 0)
            {
                UpdateExpression(*state, dt);
            }
        }
    }
} // namespace NorvesLib::Modules::AI
