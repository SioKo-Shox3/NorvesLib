// 持ち主の加速度に応じた毛の力と、雨・風・環境の乾きやすさ・身震いに応じた濡れ度を更新する。
#include "Component/FurCoatComponent.h"

#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Container/VariableArray.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Rendering/OverheadHeightMapMath.h"
#include "Rendering/Wind.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Component
{
    namespace
    {
        SkinnedMeshComponent* FindSkin(Entity* owner)
        {
            if (!owner || owner->IsPendingDestroy())
            {
                return nullptr;
            }
            auto* skin = owner->GetComponent<SkinnedMeshComponent>();
            return skin && !skin->IsPendingDestroy() ? skin : nullptr;
        }

        double SanitizeWetness(double wetness)
        {
            return std::isfinite(wetness) ? std::clamp(wetness, 0.0, 1.0) : 0.0;
        }

        float SampleWindSpeed(const Entity* owner, const Rendering::RenderingCoordinator& coordinator,
                              const Rendering::WindParameters& wind)
        {
            if (!wind.bEnabled || !owner || owner->IsPendingDestroy())
            {
                return 0.0f;
            }

            const Math::Vector3 position = owner->EvaluateWorldTransform().position;
            // 風の計算で水平位置から求める格子の番号が整数の範囲を超えないようにする。
            constexpr float maxCoordinate = 1.0e7f;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
                std::abs(position.x) > maxCoordinate || std::abs(position.z) > maxCoordinate)
            {
                return 0.0f;
            }

            const float time = Rendering::WindClockSeconds(coordinator.GetGameTimeSeconds());
            if (!std::isfinite(time))
            {
                return 0.0f;
            }
            const Math::Vector3 velocity = Rendering::EvaluateWind(wind, position, time);
            const float speed = std::hypot(velocity.x, velocity.z);
            return std::isfinite(speed) ? speed : 0.0f;
        }

        constexpr auto kFurCoatTickGroups = TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize) |
                                            TickGroupBit(ETickGroup::PostPhysics);

        float FixedStepSeconds(const Engine::FixedStepFrameTiming& timing)
        {
            if (!timing.bScheduled || timing.Rate == 0)
            {
                return 0.0f;
            }
            return static_cast<float>(timing.Advance.ExecutedSteps) / static_cast<float>(timing.Rate);
        }
    }

    IMPLEMENT_CLASS(FurCoatComponent, Component)

    struct FurCoatComponent::ShakeSubscription
    {
        struct Event
        {
            uint64_t WindowToken;
            double UpdateFraction;
            bool bBegin;
        };

        FurCoatComponent& Coat;
        const uint64_t AnimatorId;
        Delegate<void, const Animation::AnimEventInfo&> Handler;
        Container::VariableArray<uint64_t> OpenWindows;
        Container::VariableArray<Event> Pending;
        uint64_t TickSerial = 0;
        uint64_t AnimationTickSerial = 0;
        double AnimationUpdateSeconds = 0.0;

        ShakeSubscription(FurCoatComponent& coat, uint64_t animatorId)
            : Coat(coat), AnimatorId(animatorId)
        {
        }

        void Apply(const Event& event)
        {
            if (event.bBegin)
            {
                OpenWindows.push_back(event.WindowToken);
                return;
            }

            // 中断も通常の終了と同じ。購読前に始まった窓の終了は無視する。
            const auto it = std::find(OpenWindows.begin(), OpenWindows.end(), event.WindowToken);
            if (it != OpenWindows.end())
            {
                OpenWindows.erase(it);
            }
        }

        void ApplyPreviousTick(const Entity* owner)
        {
            const auto* world = owner ? owner->GetWorld() : nullptr;
            const uint64_t current = world ? world->GetTickSerial() : 0;
            if (TickSerial != current)
            {
                // 更新を休んだ間や Tick の外で届いた印は、時間を進めずに反映する。
                for (const auto& event : Pending)
                {
                    Apply(event);
                }
                Pending.clear();
                TickSerial = current;
            }
        }

        void Receive(const Animation::AnimEventInfo& event)
        {
            if (event.Name != "Shake"_id || event.Kind == Animation::AnimEventKind::Point ||
                !Coat.IsActive() || Coat.IsPendingDestroy())
            {
                return;
            }
            ApplyPreviousTick(Coat.GetOwner());
            // 今回の更新前に届く中断の時刻は前回のものなので、今回の区間の始めに反映する。
            double fraction = 0.0;
            if (TickSerial != 0 && AnimationTickSerial == TickSerial && event.OffsetSeconds > 0.0)
            {
                fraction = AnimationUpdateSeconds > 0.0 ? std::min(event.OffsetSeconds / AnimationUpdateSeconds, 1.0) : 1.0;
            }
            Pending.push_back({event.WindowToken, fraction, event.Kind == Animation::AnimEventKind::Begin});
        }
    };

    FurCoatComponent::FurCoatComponent()
        : Component()
    {
        SetDefaults();
    }

    FurCoatComponent::FurCoatComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    FurCoatComponent::FurCoatComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    FurCoatComponent::~FurCoatComponent()
    {
        UnbindEvents();
    }

    void FurCoatComponent::SetDefaults()
    {
        const Rendering::CoatWetnessParams wetnessDefaults;
        getWetness() = 0.0;
        getDryTimeConstantSeconds() = wetnessDefaults.DryTimeConstantSeconds;
        getWindDryingScale() = wetnessDefaults.WindDryingScale;
        getShakeTimeConstantSeconds() = wetnessDefaults.ShakeTimeConstantSeconds;

        const Rendering::FurCoatDynamicsParams defaults;
        getStiffness() = defaults.Stiffness;
        getGravityScale() = defaults.GravityScale;
        getInertiaScale() = defaults.InertiaScale;
        getFrequencyHz() = defaults.FrequencyHz;
        getDampingRatio() = defaults.DampingRatio;
        getMaxForce() = defaults.MaxForce;
        getGravity() = Math::Vector3(0.0f, -9.81f, 0.0f);
        getTeleportDistance() = 3.0f;
        bMovesPerFrameInPostPhysics = false;
        SetTickGroup(ETickGroup::PostPhysics);
        SetTickGroupMask(kFurCoatTickGroups);
        SetTickPriority(kTickPriority);
        SetTickEnabled(true);
    }

    void FurCoatComponent::SetRainRate(float rainRate)
    {
        if (std::isfinite(rainRate))
        {
            m_ManualRainRate = std::clamp(rainRate, 0.0f, 1.0f);
            m_bRainRateOverridden = true;
        }
    }

    void FurCoatComponent::ClearRainRateOverride()
    {
        m_bRainRateOverridden = false;
    }

    float FurCoatComponent::GetRainRate() const
    {
        if (m_bRainRateOverridden)
        {
            return m_ManualRainRate;
        }
        if (!Engine::GEngine)
        {
            return 0.0f;
        }
        const auto& environment = Engine::GEngine->GetEnvironment();
        return environment.IsEnabled() ? environment.GetState().RainIntensity : 0.0f;
    }

    void FurCoatComponent::SetRainExposure(float rainExposure)
    {
        if (std::isfinite(rainExposure))
        {
            m_WetnessEnvironment.RainExposure = std::clamp(rainExposure, 0.0f, 1.0f);
        }
    }

    float FurCoatComponent::GetRainExposure() const
    {
        return m_WetnessEnvironment.RainExposure;
    }

    float FurCoatComponent::GetOverheadRainExposure() const
    {
        return m_OverheadRainExposure;
    }

    void FurCoatComponent::SetWetness(float wetness)
    {
        if (std::isfinite(wetness))
        {
            Wetness = SanitizeWetness(wetness);
        }
    }

    float FurCoatComponent::GetWetness() const
    {
        return static_cast<float>(SanitizeWetness(Wetness.Get()));
    }

    void FurCoatComponent::SetWetnessFrozen(bool frozen)
    {
        m_bWetnessFrozen = frozen;
    }

    bool FurCoatComponent::IsWetnessFrozen() const
    {
        return m_bWetnessFrozen;
    }

    void FurCoatComponent::Shake(float durationSeconds, double delaySeconds)
    {
        if (!std::isfinite(durationSeconds) || durationSeconds <= 0.0f || !std::isfinite(delaySeconds) || delaySeconds < 0.0)
        {
            return;
        }
        if (delaySeconds > 0.0)
        {
            m_ShakeDelaySeconds = delaySeconds;
            m_ScheduledShakeDurationSeconds = durationSeconds;
            return;
        }
        m_ShakeAtIntervalEndSeconds = std::max(m_ShakeAtIntervalEndSeconds, static_cast<double>(durationSeconds));
    }

    double FurCoatComponent::GetShakeRemainingSeconds() const
    {
        if (m_ShakeSubscription && !m_ShakeSubscription->OpenWindows.empty())
        {
            return std::numeric_limits<double>::infinity();
        }
        return std::max(m_ShakeRemainingSeconds, m_ShakeAtIntervalEndSeconds);
    }

    void FurCoatComponent::BeginPlay()
    {
        // World に入る前に AddComponent で初期化済みでも、参加先の World に Tick を登録する。
        Component::BeginPlay();
        Entity* owner = GetOwner();
        World* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        if (world && !world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "FurCoat.Update";
            tick.bPrimaryGroupOnly = false;
            tick.Groups = kFurCoatTickGroups;
            tick.GroupRuns[static_cast<size_t>(ETickGroup::Animation)] = [](Component& component, float)
            {
                auto& coat = static_cast<FurCoatComponent&>(component);
                if (const auto* animator = coat.BindEvents())
                {
                    // 配送中に別の購読者が Animator を止めると更新秒数が消えるため、先に記録する。
                    auto& subscription = *coat.m_ShakeSubscription;
                    subscription.AnimationUpdateSeconds = animator->GetRootMotionFrame().UpdateSeconds;
                    subscription.AnimationTickSerial = coat.GetOwner()->GetWorld()->GetTickSerial();
                }
            };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PoseFinalize)] = [](Component& component, float)
            {
                static_cast<FurCoatComponent&>(component).CapturePreStepPosition();
            };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PostPhysics)] = [](Component& component, float dt)
            {
                static_cast<FurCoatComponent&>(component).TickFurCoat(dt);
            };
            world->RegisterComponentTick(StaticClass(), tick);
        }
        BindEvents();
    }

    const AnimatorComponent* FurCoatComponent::BindEvents()
    {
        auto* owner = GetOwner();
        auto* animator = owner && owner->IsActiveInHierarchy() ? owner->GetComponent<AnimatorComponent>() : nullptr;
        if (!bBegunPlay || !IsActive() || IsPendingDestroy() ||
            !animator || !animator->IsActive() || animator->IsPendingDestroy())
        {
            UnbindEvents();
            return nullptr;
        }
        if (m_ShakeSubscription && m_ShakeSubscription->AnimatorId == animator->GetComponentId())
        {
            return animator;
        }

        UnbindEvents();
        m_ShakeSubscription = Container::MakeShared<ShakeSubscription>(*this, animator->GetComponentId());
        // Animator が配送前に複製した関数も、購読を外した後は部品に触れない。
        Container::TWeakPtr<ShakeSubscription> weak = m_ShakeSubscription;
        m_ShakeSubscription->Handler.Bind([weak](const Animation::AnimEventInfo& event)
        {
            if (auto subscription = weak.lock())
            {
                subscription->Receive(event);
            }
        });
        animator->OnEvent.Add(m_ShakeSubscription->Handler);
        return animator;
    }

    void FurCoatComponent::UnbindEvents()
    {
        if (!m_ShakeSubscription)
        {
            return;
        }
        // Animator が先に破棄されることがあるため、持ち主に残っている部品から番号で探す。
        if (auto* owner = GetOwner())
        {
            for (auto* inner : owner->GetInners())
            {
                auto* animator = CastTo<AnimatorComponent>(inner);
                if (animator && animator->GetComponentId() == m_ShakeSubscription->AnimatorId)
                {
                    animator->OnEvent.Remove(m_ShakeSubscription->Handler);
                    break;
                }
            }
        }
        m_ShakeSubscription.reset();
    }

    void FurCoatComponent::CapturePreStepPosition()
    {
        const Entity* owner = GetOwner();
        const World* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        if (world)
        {
            m_PreStepPosition = owner->EvaluateWorldTransform().position;
            m_PreStepTickSerial = world->GetTickSerial();
        }
    }

    bool FurCoatComponent::SampleAcceleration(const Entity& owner, float dt, MotionHistory& next,
                                              Math::Vector3& outAcceleration) const
    {
        const World* world = owner.GetWorld();
        const uint64_t tickSerial = world ? world->GetTickSerial() : 0;
        const Math::Vector3 position = owner.EvaluateWorldTransform().position;
        const float limit = TeleportDistance.Get();
        const bool bPerFrame = bMovesPerFrameInPostPhysics.Get();
        // 記録が途切れたときや測り方が変わったときは、今回の位置から測り直す。
        if (m_Motion.PreviousTickSerial == 0 || m_Motion.PreviousTickSerial + 1 != tickSerial ||
            m_Motion.bMovesPerFrameInPostPhysics != bPerFrame ||
            (!bPerFrame && m_PreStepTickSerial != tickSerial))
        {
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
                !std::isfinite(limit) || limit < 0.0f)
            {
                return false;
            }
            next = {};
            next.bMovesPerFrameInPostPhysics = bPerFrame;
            next.PreviousPosition = position;
            next.PreviousTickSerial = tickSerial;
            outAcceleration = Math::Vector3::Zero;
            return true;
        }

        next = m_Motion;
        next.PreviousPosition = position;
        next.PreviousTickSerial = tickSerial;
        if (bPerFrame)
        {
            next.FixedAcceleration = Math::Vector3::Zero;
            return Rendering::SampleFurCoatAcceleration(position - m_Motion.PreviousPosition, dt, limit,
                                                         next.FrameMotion, outAcceleration);
        }

        // 固定ステップの回数はフレームごとに変わる。等速の移動を加速と誤認しないよう、
        // 毎フレームの移動と固定ステップの移動を分け、それぞれが進んだ時間で速度を求める。
        const auto timing = Engine::GEngine ? Engine::GEngine->GetFixedStepFrameTiming()
                                            : Engine::FixedStepFrameTiming{};
        const float fixedSeconds = FixedStepSeconds(timing);
        Math::Vector3 frameDisplacement = m_PreStepPosition - m_Motion.PreviousPosition;
        Math::Vector3 fixedDisplacement = position - m_PreStepPosition;
        if (fixedSeconds == 0.0f)
        {
            frameDisplacement += fixedDisplacement;
            fixedDisplacement = Math::Vector3::Zero;
        }

        Math::Vector3 frameAcceleration;
        Math::Vector3 fixedAcceleration;
        if (!Rendering::SampleFurCoatAcceleration(frameDisplacement, dt, limit, next.FrameMotion, frameAcceleration) ||
            !Rendering::SampleFurCoatAcceleration(fixedDisplacement, fixedSeconds, limit, next.FixedMotion, fixedAcceleration))
        {
            return false;
        }
        if (timing.InputNanoseconds == 0)
        {
            next.FixedAcceleration = Math::Vector3::Zero;
        }
        else if (fixedSeconds > 0.0f)
        {
            next.FixedAcceleration = fixedAcceleration;
        }
        outAcceleration = frameAcceleration + next.FixedAcceleration;
        return true;
    }

    float FurCoatComponent::EvaluateOverheadRainExposure() const
    {
        const Entity* owner = GetOwner();
        if (!owner || owner->IsPendingDestroy() || !owner->GetWorld() || !Engine::GEngine)
        {
            return 1.0f;
        }

        const Math::Vector3 position = owner->EvaluateWorldTransform().position;
        Container::VariableArray<Rendering::SkyOccluderProxy> occluders;
        Engine::GEngine->GetRenderWorld().CollectRainOccluders(position.x, position.z, occluders);
        return Rendering::ComputeOverheadRainExposure(occluders, position.x, position.y, position.z);
    }

    void FurCoatComponent::UpdateWetness(const Entity* owner, float dt)
    {
        if (m_ShakeSubscription)
        {
            m_ShakeSubscription->ApplyPreviousTick(owner);
        }
        // シーンの読み込みなどで直接書かれた値も、固定や計算の前に整える。
        double wetness = SanitizeWetness(Wetness.Get());
        auto environment = m_WetnessEnvironment;
        environment.RainRate = GetRainRate();
        environment.RainExposure = std::min(environment.RainExposure, m_OverheadRainExposure);
        if (!m_bWetnessFrozen && Engine::GEngine)
        {
            const auto& coordinator = Engine::GEngine->GetRenderWorld().GetRenderingCoordinator();
            const auto& weather = Engine::GEngine->GetEnvironment();
            const auto wind = weather.IsEnabled() ? Rendering::SanitizeWindParameters(weather.Resolve().Wind)
                                                  : coordinator.GetWindParameters();
            environment.WindSpeed = SampleWindSpeed(owner, coordinator, wind);
            if (weather.IsEnabled())
            {
                // 気温や湿度の値がないため、地表が乾く時間の既定値と現在値の比を乾きやすさとする。
                environment.DryFactor = Environment::EnvironmentState{}.DryTimeConstantSeconds /
                                        weather.GetState().DryTimeConstantSeconds;
            }
        }

        const Rendering::CoatWetnessParams params
        {
            .DryTimeConstantSeconds = DryTimeConstantSeconds.Get(),
            .WindDryingScale = WindDryingScale.Get(),
            .ShakeTimeConstantSeconds = ShakeTimeConstantSeconds.Get()
        };
        bool bValid = true;
        const auto advance = [&](double seconds)
        {
            if (!m_bWetnessFrozen)
            {
                const bool bWindowOpen = m_ShakeSubscription && !m_ShakeSubscription->OpenWindows.empty();
                const double remaining = bWindowOpen ? std::numeric_limits<double>::infinity() : m_ShakeRemainingSeconds;
                Rendering::CoatWetnessState state{wetness, remaining};
                if (!Rendering::AdvanceCoatWetness(state, seconds, environment, params))
                {
                    bValid = false;
                }
                wetness = state.Wetness;
            }
            // 窓が開いている間も、Shake() で指定した時間は経過する。
            if (std::isfinite(seconds) && seconds > 0.0)
            {
                m_ShakeRemainingSeconds = std::max(0.0, m_ShakeRemainingSeconds - seconds);
            }
        };

        const double end = std::isfinite(dt) && dt > 0.0f ? dt : 0.0;
        // dt の丸めで、区間の終わりに指定した予約が次の Tick にずれるのを防ぐ。
        if (end > 0.0 && m_ShakeDelaySeconds > end && m_ShakeDelaySeconds <= std::numeric_limits<float>::max() &&
            static_cast<float>(m_ShakeDelaySeconds) == dt)
        {
            m_ShakeDelaySeconds = end;
        }

        double elapsed = 0.0;
        const auto advanceTo = [&](double offset)
        {
            if (m_ShakeDelaySeconds > 0.0 && m_ShakeDelaySeconds <= offset && std::isfinite(offset))
            {
                advance(m_ShakeDelaySeconds - elapsed);
                elapsed = m_ShakeDelaySeconds;
                m_ShakeRemainingSeconds = std::max(m_ShakeRemainingSeconds, m_ScheduledShakeDurationSeconds);
                m_ShakeDelaySeconds = 0.0;
                m_ScheduledShakeDurationSeconds = 0.0;
            }
            advance(offset - elapsed);
            elapsed = offset;
        };

        if (m_ShakeSubscription)
        {
            auto& subscription = *m_ShakeSubscription;
            for (const auto& event : subscription.Pending)
            {
                advanceTo(std::clamp(event.UpdateFraction * end, elapsed, end));
                subscription.Apply(event);
            }
            subscription.Pending.clear();
        }
        advanceTo(dt);
        m_ShakeRemainingSeconds = std::max(m_ShakeRemainingSeconds, m_ShakeAtIntervalEndSeconds);
        m_ShakeAtIntervalEndSeconds = 0.0;
        if (m_ShakeDelaySeconds > 0.0)
        {
            m_ShakeDelaySeconds -= end;
        }
        Wetness = wetness;
        if (!bValid)
        {
            if (!m_bWarnedInvalidWetnessInput)
            {
                LOG_WARNING("COAT_WETNESS_INVALID_INPUT 毛の濡れ度の計算に無効な値があるため、現在の濡れ度を保ちます");
                m_bWarnedInvalidWetnessInput = true;
            }
            return;
        }
        m_bWarnedInvalidWetnessInput = false;
    }

    void FurCoatComponent::TickFurCoat(float dt)
    {
        m_OverheadRainExposure = EvaluateOverheadRainExposure();

        // スキンの有無や毛の力の計算に関係なく濡れ度と身震いの時間を更新する。
        Entity* owner = GetOwner();
        UpdateWetness(owner, dt);
        // 配送中に Animator が外れても、受け取った窓を反映してから購読を外す。
        BindEvents();
        auto* skin = FindSkin(owner);
        if (!skin)
        {
            return;
        }

        skin->SetFurWetness(GetWetness());

        const Rendering::FurCoatDynamicsParams params
        {
            .Stiffness = Stiffness.Get(),
            .GravityScale = GravityScale.Get(),
            .InertiaScale = InertiaScale.Get(),
            .FrequencyHz = FrequencyHz.Get(),
            .DampingRatio = DampingRatio.Get(),
            .MaxForce = MaxForce.Get()
        };
        MotionHistory nextMotion;
        auto nextDynamics = m_Dynamics;
        Math::Vector3 acceleration;
        Math::Vector3 force;
        if (!SampleAcceleration(*owner, dt, nextMotion, acceleration) ||
            !Rendering::StepFurCoatDynamics(params, acceleration, dt, nextDynamics) ||
            !Rendering::ComputeFurCoatForce(params, Gravity.Get(), nextDynamics, force))
        {
            if (!m_bWarnedInvalidInput)
            {
                LOG_WARNING("FUR_COAT_INVALID_INPUT 毛の設定または運動の値が無効なため、毛の力を 0 にします");
                m_bWarnedInvalidInput = true;
            }
            skin->SetFurForce(Math::Vector3::Zero);
            return;
        }
        m_Motion = nextMotion;
        m_Dynamics = nextDynamics;
        m_bWarnedInvalidInput = false;
        skin->SetFurForce(force);
    }

    void FurCoatComponent::ResetFurCoat()
    {
        UnbindEvents();
        m_ShakeRemainingSeconds = 0.0;
        m_ShakeAtIntervalEndSeconds = 0.0;
        m_ShakeDelaySeconds = 0.0;
        m_ScheduledShakeDurationSeconds = 0.0;
        m_bWarnedInvalidWetnessInput = false;
        m_Motion = {};
        m_Dynamics = {};
        m_PreStepPosition = Math::Vector3::Zero;
        m_PreStepTickSerial = 0;
        m_bWarnedInvalidInput = false;
        if (auto* skin = FindSkin(GetOwner()))
        {
            skin->SetFurForce(Math::Vector3::Zero);
            skin->SetFurWetness(-1.0f);
        }
    }

    void FurCoatComponent::OnEcsRowDetaching()
    {
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::OnEcsRowDetaching();
    }

    void FurCoatComponent::OnRemovingFromOwnerOutsideWorld()
    {
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::OnRemovingFromOwnerOutsideWorld();
    }

    void FurCoatComponent::OnDisabled()
    {
        Component::OnDisabled();
        ResetFurCoat();
    }

    void FurCoatComponent::OnOwnerDeactivated()
    {
        Component::OnOwnerDeactivated();
        ResetFurCoat();
    }

    void FurCoatComponent::EndPlay()
    {
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::EndPlay();
    }
}
