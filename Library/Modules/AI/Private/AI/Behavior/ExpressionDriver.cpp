// 視線の保持とそらしを交互に繰り返し、平滑化した表情と姿勢を Animator に渡す。
#include "AI/Behavior/ExpressionDriver.h"

#include "AI/Behavior/StanceToClipTable.h"
#include "Animation/AnimGraphResource.h"
#include "Component/AnimatorComponent.h"
#include "Math/MathTypes.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        constexpr uint64_t GazeStreamId = 0x47415A45u;
        constexpr float ExpressionHalfLife = 0.2f;

        void ApplyStance(Core::Component::AnimatorComponent& animator, AnimalExpressionState& state,
                         EAnimalStance requested, const StanceToClipTable& stances, Core::Identity& inOutRequestedClip)
        {
            const auto& graph = animator.GetGraph();
            if (!stances.Machine.IsValid() || !graph || !graph->GetData())
            {
                return;
            }

            for (const auto& node : graph->GetData()->Nodes)
            {
                if (node.Kind != Core::Animation::AnimNodeKind::StateMachine || node.Name != stances.Machine)
                {
                    continue;
                }
                Core::Identity clip;
                const auto resolved = stances.Resolve(requested, clip, [&](Core::Identity name)
                {
                    return std::any_of(node.States.begin(), node.States.end(),
                                       [name](const auto& candidate) { return candidate.Name == name; });
                });
                if (!clip.IsValid())
                {
                    return;
                }
                state.StanceId = resolved;
                if (clip != inOutRequestedClip && animator.RequestState(stances.Machine, clip, stances.BlendSeconds))
                {
                    inOutRequestedClip = clip;
                }
                return;
            }
        }

        Math::Vector3 AvertedPosition(const Math::Vector3& self, const Math::Vector3& target, float angle)
        {
            const auto direction = target - self;
            // 対象が真上・真下または同じ位置にある場合は +Z を基準にする。
            const float yaw = (direction.x == 0.0f && direction.z == 0.0f)
                                ? 0.0f : std::atan2(direction.x, direction.z);
            return self + Math::Vector3(std::sin(yaw + angle), 0.0f, std::cos(yaw + angle)) * 5.0f;
        }
    } // namespace

    void ExpressionDriver::Reset(uint64_t seed)
    {
        m_Rng = Random::RandomStream(seed, GazeStreamId);
        m_State = {};
        m_RemainingSeconds = 0.0;
        m_AvertAngle = 0.0f;
        m_bHolding = true;
    }

    void ExpressionDriver::BeginInterval(bool holding, const AffinityMapOutput& mapped)
    {
        m_bHolding = holding;
        float minimum = holding ? mapped.GazeHoldMin : mapped.GazeAvertMin;
        float maximum = holding ? mapped.GazeHoldMax : mapped.GazeAvertMax;
        if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum <= 0.0f ||
            minimum > maximum || maximum > 30.0f)
        {
            constexpr AffinityMapOutput defaults{};
            minimum = holding ? defaults.GazeHoldMin : defaults.GazeAvertMin;
            maximum = holding ? defaults.GazeHoldMax : defaults.GazeAvertMax;
        }
        m_RemainingSeconds = m_Rng.NextFloatRange(minimum, maximum);
        if (!holding)
        {
            const float sign = m_Rng.NextUIntBelow(2) == 0 ? -1.0f : 1.0f;
            m_AvertAngle = sign * m_Rng.NextFloatRange(35.0f, 70.0f) * (Math::Constants::PI / 180.0f);
        }
    }

    void ExpressionDriver::AdvanceGaze(float dt, const AffinityMapOutput& mapped)
    {
        if (m_RemainingSeconds == 0.0)
        {
            BeginInterval(true, mapped);
        }

        // 境界を越えた分は次の区間に繰り越す。極端に短い区間でも固定ステップの処理量を制限する。
        // 上限を奇数にして、毎回上限に達する場合も保持とそらしが交互に現れるようにする。
        constexpr unsigned MaxTransitions = 255;
        double elapsed = dt;
        for (unsigned i = 0; i < MaxTransitions && elapsed >= m_RemainingSeconds; ++i)
        {
            elapsed -= m_RemainingSeconds;
            BeginInterval(!m_bHolding, mapped);
        }
        if (elapsed < m_RemainingSeconds)
        {
            m_RemainingSeconds -= elapsed;
        }
    }

    void ExpressionDriver::Step(float dt, const Math::Vector3& selfPosition, const BehaviorOutput& output,
                                const AffinityMapOutput& mapped, const AffinityValues& affinity,
                                EAnimalStance resolvedStance, AnimalExpressionState& out)
    {
        if (!std::isfinite(dt) || dt <= 0.0f)
        {
            out = m_State;
            return;
        }

        float gazeWeight = 0.0f;
        const auto& target = output.LookTarget;
        if (target.bValid)
        {
            AdvanceGaze(dt, mapped);
            m_State.GazeTarget = target;
            gazeWeight = mapped.GazeWeight;
            if (!m_bHolding)
            {
                m_State.GazeTarget.Position = AvertedPosition(selfPosition, target.Position, m_AvertAngle);
                m_State.GazeTarget.EntityObjectId = 0;
                gazeWeight *= 0.5f;
            }
        }
        else
        {
            m_State.GazeTarget = {};
            m_bHolding = false;
            m_RemainingSeconds = 0.0;
        }
        m_State.bGazeHolding = m_bHolding;
        m_State.StanceId = resolvedStance;

        const float alpha = 1.0f - std::exp2(-dt / ExpressionHalfLife);
        const float lean = std::clamp((affinity.Curiosity - affinity.Fear) * 0.5f, -1.0f, 1.0f);
        m_State.GazeWeight = std::lerp(m_State.GazeWeight, gazeWeight, alpha);
        m_State.HeadLowering = std::lerp(m_State.HeadLowering, mapped.HeadLowering, alpha);
        m_State.EarPose = std::lerp(m_State.EarPose, mapped.EarPose, alpha);
        m_State.TailPose = std::lerp(m_State.TailPose, mapped.TailPose, alpha);
        m_State.BodyLean = std::lerp(m_State.BodyLean, lean, alpha);
        m_State.BodyFacingAngle = std::lerp(m_State.BodyFacingAngle, mapped.BodyAngle, alpha);
        out = m_State;
    }

    void ApplyExpressionToAnimator(Core::Component::AnimatorComponent& animator, AnimalExpressionState& state,
                                   EAnimalStance requestedStance, int32_t lookPriority, float strideScale,
                                   const StanceToClipTable& stances, Core::Identity& inOutRequestedClip,
                                   int32_t& inOutAppliedLookPriority)
    {
        using namespace Core::literals;
        using Core::Component::AnimatorLookTarget;
        if (inOutAppliedLookPriority >= 0 && inOutAppliedLookPriority != lookPriority)
        {
            animator.ClearLookTarget(inOutAppliedLookPriority);
        }
        const auto& target = state.GazeTarget;
        if (target.bValid && state.GazeWeight > 0.01f)
        {
            animator.SetLookTarget(lookPriority, target.EntityObjectId != 0
                ? AnimatorLookTarget::AtEntity(target.EntityObjectId)
                : AnimatorLookTarget::AtWorldPosition(target.Position));
        }
        else
        {
            animator.ClearLookTarget(lookPriority);
        }
        inOutAppliedLookPriority = lookPriority;

        const auto setFloat = [&](Core::Identity name, float value)
        {
            const auto handle = animator.FindParam(name);
            if (handle != Core::Animation::InvalidAnimParam)
            {
                (void)animator.SetFloat(handle, value);
            }
        };
        setFloat("GazeWeight"_id, state.GazeWeight);
        setFloat("HeadLowering"_id, state.HeadLowering);
        setFloat("EarPose"_id, state.EarPose);
        setFloat("TailPose"_id, state.TailPose);
        setFloat("BodyLean"_id, state.BodyLean);
        setFloat("BodyFacing"_id, state.BodyFacingAngle);
        setFloat("StrideScale"_id, strideScale);

        ApplyStance(animator, state, requestedStance, stances, inOutRequestedClip);
        const auto stanceId = animator.FindParam("StanceId"_id);
        if (stanceId != Core::Animation::InvalidAnimParam)
        {
            (void)animator.SetInt(stanceId, static_cast<int32_t>(state.StanceId));
        }
    }
} // namespace NorvesLib::Modules::AI
