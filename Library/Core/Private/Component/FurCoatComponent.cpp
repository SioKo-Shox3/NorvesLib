// 持ち主の加速度に応じた毛の力と、雨量と雨の当たり方に応じた濡れ度を更新する。
#include "Component/FurCoatComponent.h"

#include "Component/SkinnedMeshComponent.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Rendering/OverheadHeightMapMath.h"

#include <algorithm>
#include <cmath>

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

        constexpr auto kFurCoatTickGroups = TickGroupBit(ETickGroup::PoseFinalize) | TickGroupBit(ETickGroup::PostPhysics);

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

    FurCoatComponent::~FurCoatComponent() = default;

    void FurCoatComponent::SetDefaults()
    {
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
            m_WetnessState.Wetness = std::clamp(wetness, 0.0f, 1.0f);
        }
    }

    float FurCoatComponent::GetWetness() const
    {
        return static_cast<float>(m_WetnessState.Wetness);
    }

    void FurCoatComponent::SetWetnessFrozen(bool frozen)
    {
        m_bWetnessFrozen = frozen;
    }

    bool FurCoatComponent::IsWetnessFrozen() const
    {
        return m_bWetnessFrozen;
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

    void FurCoatComponent::TickFurCoat(float dt)
    {
        m_OverheadRainExposure = EvaluateOverheadRainExposure();

        // スキンの有無や毛の力の計算に関係なく進める。更新に失敗した場合は現在値を使う。
        if (!m_bWetnessFrozen)
        {
            m_WetnessEnvironment.RainRate = GetRainRate();
            auto environment = m_WetnessEnvironment;
            environment.RainExposure = std::min(environment.RainExposure, m_OverheadRainExposure);
            Rendering::AdvanceCoatWetness(m_WetnessState, dt, environment);
        }

        Entity* owner = GetOwner();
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
        m_WetnessState = {};
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::EndPlay();
    }
}
