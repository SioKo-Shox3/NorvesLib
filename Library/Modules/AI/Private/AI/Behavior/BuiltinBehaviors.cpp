// 知覚と好感に応じて移動・姿勢・視線を決める組み込みの行動を実装する。
#include "AI/Behavior/BuiltinBehaviors.h"
#include "AI/Behavior/BehaviorFactoryRegistry.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        constexpr uint64_t kNoObjectId = 0; ///< 視線を向ける対象の番号がないことを表す値（単位なし）。
        constexpr AffinityMapOutput kDefaultMap{}; ///< 距離が非有限の場合に使う既定の距離帯（m）。
        constexpr float kFollowMemorySeconds = 5.0f; ///< 見失ってから対象を追える時間（秒）。
        constexpr float kMinUrgencyDistance = 1.0f; ///< 追従の緊急度を計算するときの分母の下限（m）。
        constexpr float kMinUrgency = 0.0f; ///< 緊急度の下限（無次元）。
        constexpr float kMaxUrgency = 1.0f; ///< 逃走時の緊急度と追従時の上限（無次元）。
        constexpr float kMinBandWidth = 2.0f; ///< 警戒時に保つ距離帯の最小幅（m）。
        constexpr float kKeepDistanceUrgency = 0.3f; ///< 警戒して距離を保つときの緊急度（無次元）。
        constexpr float kNormalSpeedScale = 1.0f; ///< 逃走時の速度と警戒時の速度上限（最大速度に対する倍率）。
        constexpr float kSitAfterSeconds = 4.0f; ///< 待機を始めてから座るまでの時間（秒）。
        constexpr float kWanderSpeedScale = 0.5f; ///< うろつくときの速度（最大速度に対する倍率）。
        constexpr float kInvestigateSpeedScale = 0.7f; ///< 調べに行くときの速度（最大速度に対する倍率）。
        constexpr float kMinInvestigateRadius = 0.5f; ///< 調べに行くときの最小停止半径（m）。

        bool IsFinite(const Math::Vector3& position)
        {
            return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
        }

        bool HasKnownPosition(const BrainTargetView& target)
        {
            return target.bHasLastKnownPos && IsFinite(target.LastKnownPos);
        }

        BehaviorLookTarget LookAt(const BrainTargetView& target)
        {
            BehaviorLookTarget look;
            look.EntityObjectId = target.ObjectId;
            if (HasKnownPosition(target))
            {
                look.Position = target.LastKnownPos;
                look.bValid = true;
            }
            else
            {
                look.bValid = target.ObjectId != kNoObjectId;
            }
            return look;
        }

        float FiniteOr(float value, float fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }

        class Follow final : public IBehavior
        {
        public:
            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                const auto* focus = context.GetFocus();
                if (!focus)
                {
                    return out;
                }

                const auto& mapped = context.Mapped;
                const float minDistance = FiniteOr(mapped.DistanceMin, kDefaultMap.DistanceMin);
                if (!focus->Entity.IsValid())
                {
                    if (HasKnownPosition(*focus))
                    {
                        out.GoalKind = EBehaviorGoalKind::MoveTo;
                        out.Goal = focus->LastKnownPos;
                        out.StopRadius = minDistance;
                    }
                    return out;
                }

                const bool bRecentlySensed = std::isfinite(focus->SinceSeconds) &&
                                             focus->SinceSeconds < kFollowMemorySeconds;
                if (!focus->bVisible && !bRecentlySensed)
                {
                    return out;
                }

                out.GoalKind = EBehaviorGoalKind::KeepDistance;
                out.GoalEntity = focus->Entity;
                out.MinDistance = minDistance;
                out.MaxDistance = std::max(minDistance, FiniteOr(mapped.DistanceMax, kDefaultMap.DistanceMax));
                out.SpeedScale = FiniteOr(mapped.ApproachSpeedScale, kNormalSpeedScale);
                out.LookTarget = LookAt(*focus);
                if (std::isfinite(focus->Distance) && focus->Distance > out.MaxDistance)
                {
                    const float excess = focus->Distance - out.MaxDistance;
                    const float scale = std::max(out.MaxDistance, kMinUrgencyDistance);
                    out.Urgency = std::clamp(excess / scale, kMinUrgency, kMaxUrgency);
                }
                return out;
            }
        };

        class KeepDistance final : public IBehavior
        {
        public:
            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                const auto* focus = context.GetFocus();
                if (!focus)
                {
                    return out;
                }

                out.StanceRequest = EAnimalStance::Alert;
                if (!focus->Entity.IsValid())
                {
                    return out;
                }

                const auto& mapped = context.Mapped;
                const float minDistance = FiniteOr(mapped.DistanceMin, kDefaultMap.DistanceMin);
                const float maxDistance = FiniteOr(mapped.DistanceMax, kDefaultMap.DistanceMax);
                const float width = std::max(maxDistance - minDistance, kMinBandWidth);
                out.GoalKind = EBehaviorGoalKind::KeepDistance;
                out.GoalEntity = focus->Entity;
                out.MinDistance = maxDistance;
                out.MaxDistance = std::min(maxDistance + width, std::numeric_limits<float>::max());
                out.SpeedScale = std::min(kNormalSpeedScale, FiniteOr(mapped.ApproachSpeedScale, kNormalSpeedScale));
                out.LookTarget = LookAt(*focus);
                out.Urgency = kKeepDistanceUrgency;
                return out;
            }
        };

        class Flee final : public IBehavior
        {
        public:
            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                const auto* focus = context.GetFocus();
                if (!focus)
                {
                    return out;
                }

                out.StanceRequest = EAnimalStance::Cower;
                if (focus->Entity.IsValid())
                {
                    out.GoalKind = EBehaviorGoalKind::Flee;
                    out.GoalEntity = focus->Entity;
                    out.SpeedScale = kNormalSpeedScale;
                    out.Urgency = kMaxUrgency;
                }
                return out;
            }
        };

        class Wait final : public IBehavior
        {
        public:
            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                const auto* focus = context.GetFocus();
                if (!focus)
                {
                    return out;
                }

                if (std::isfinite(context.TimeInState) && context.TimeInState >= kSitAfterSeconds)
                {
                    out.StanceRequest = EAnimalStance::Sit;
                }
                if (focus->bVisible)
                {
                    out.LookTarget = LookAt(*focus);
                }
                return out;
            }
        };

        class Wander final : public IBehavior
        {
        public:
            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                if (context.GetFocus())
                {
                    out.GoalKind = EBehaviorGoalKind::Wander;
                    out.SpeedScale = kWanderSpeedScale;
                }
                return out;
            }
        };

        class Investigate final : public IBehavior
        {
        public:
            void Enter(BrainContext& context) override
            {
                // 判断のたびに経路を引き直さないよう、入った時点の位置を保存する。
                const auto* focus = context.GetFocus();
                m_HasDestination = false;
                if (focus && HasKnownPosition(*focus))
                {
                    m_Destination = focus->LastKnownPos;
                    m_HasDestination = true;
                }
                else if (context.Noise.bHeard && IsFinite(context.Noise.Position))
                {
                    m_Destination = context.Noise.Position;
                    m_HasDestination = true;
                }
            }

            BehaviorOutput Update(BrainContext& context) override
            {
                BehaviorOutput out;
                if (!context.GetFocus())
                {
                    return out;
                }

                out.StanceRequest = EAnimalStance::Alert;
                if (!m_HasDestination || !IsFinite(context.SelfPosition))
                {
                    return out;
                }

                const float radius = std::max(FiniteOr(context.Mapped.DistanceMin, kDefaultMap.DistanceMin),
                                              kMinInvestigateRadius);
                if ((m_Destination - context.SelfPosition).LengthSquared() <= radius * radius)
                {
                    return out;
                }

                out.GoalKind = EBehaviorGoalKind::MoveTo;
                out.Goal = m_Destination;
                out.StopRadius = radius;
                out.SpeedScale = kInvestigateSpeedScale;
                out.LookTarget.bValid = true;
                out.LookTarget.Position = m_Destination;
                return out;
            }

        private:
            Math::Vector3 m_Destination;
            bool m_HasDestination = false;
        };

        template<typename T>
        Core::Container::TUniquePtr<IBehavior> CreateBehavior()
        {
            return Core::Container::MakeUnique<T>();
        }
    }

    void RegisterBuiltinBehaviors(BehaviorFactoryRegistry& registry)
    {
        using namespace Core::literals;
        registry.Register("Follow"_id, &CreateBehavior<Follow>);
        registry.Register("KeepDistance"_id, &CreateBehavior<KeepDistance>);
        registry.Register("Flee"_id, &CreateBehavior<Flee>);
        registry.Register("Wait"_id, &CreateBehavior<Wait>);
        registry.Register("Wander"_id, &CreateBehavior<Wander>);
        registry.Register("Investigate"_id, &CreateBehavior<Investigate>);
    }
}
