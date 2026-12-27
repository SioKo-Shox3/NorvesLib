// 固定ステップの前後またはフレーム全体の移動から加速度を求め、ばねで平滑にして毛の力に反映する。
#include "Component/FurCoatComponent.h"

#include "Component/SkinnedMeshComponent.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"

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

    void FurCoatComponent::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }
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

    void FurCoatComponent::TickFurCoat(float dt)
    {
        Entity* owner = GetOwner();
        auto* skin = FindSkin(owner);
        if (!skin)
        {
            return;
        }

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
        }
    }

    void FurCoatComponent::OnEcsRowDetaching()
    {
        ResetFurCoat();
        Component::OnEcsRowDetaching();
    }

    void FurCoatComponent::OnRemovingFromOwnerOutsideWorld()
    {
        ResetFurCoat();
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
        Component::EndPlay();
    }
}
