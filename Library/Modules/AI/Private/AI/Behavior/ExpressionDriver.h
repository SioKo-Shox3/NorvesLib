// 行動と好感から固定ステップごとの表情を決め、Animator に渡す。
#pragma once

#include "AI/Behavior/AnimalExpressionState.h"
#include "Random/RandomStream.h"

namespace NorvesLib::Core::Component
{
    class AnimatorComponent;
}

namespace NorvesLib::Modules::AI
{
    class StanceToClipTable;

    /// 個体ごとに視線の切り替えと表情の平滑化を行う。
    class ExpressionDriver
    {
    public:
        /// 表情と乱数を初期化し、対象を見つめる区間から始める。
        void Reset(uint64_t seed);

        /// 固定ステップの終了時点の表情を返す。dt が正の有限値でなければ前回の表情を返す。
        void Step(float dt, const Math::Vector3& selfPosition, const BehaviorOutput& output,
                  const AffinityMapOutput& mapped, const AffinityValues& affinity,
                  EAnimalStance resolvedStance, AnimalExpressionState& out);

        bool IsHolding() const { return m_bHolding; }

    private:
        void BeginInterval(bool holding, const AffinityMapOutput& mapped);
        void AdvanceGaze(float dt, const AffinityMapOutput& mapped);

        Random::RandomStream m_Rng;
        AnimalExpressionState m_State;
        double m_RemainingSeconds = 0.0;
        float m_AvertAngle = 0.0f;
        bool m_bHolding = true;
    };

    /// ゲームスレッドで表情を Animator に渡し、選んだ姿勢と受理されたクリップ名、視線の優先度を記録する。
    void ApplyExpressionToAnimator(Core::Component::AnimatorComponent& animator, AnimalExpressionState& state,
                                   EAnimalStance requestedStance, int32_t lookPriority, float strideScale,
                                   const StanceToClipTable& stances, Core::Identity& inOutRequestedClip,
                                   int32_t& inOutAppliedLookPriority);
} // namespace NorvesLib::Modules::AI
