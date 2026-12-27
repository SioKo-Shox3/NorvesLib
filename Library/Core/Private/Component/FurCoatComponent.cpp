// 物理更新後の世界位置から加速度を求め、ばねで平滑にして毛の力に反映する。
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

        bool UsesFixedStep(const Entity& owner)
        {
            for (const Entity* cursor = &owner; cursor; cursor = cursor->GetParentEntity())
            {
                if (cursor->IsRenderInterpolationEnabled())
                {
                    return true;
                }
                if (!cursor->InheritsParentRenderInterpolation())
                {
                    break;
                }
            }
            return false;
        }

        float FixedStepSeconds()
        {
            if (!Engine::GEngine)
            {
                return 0.0f;
            }
            const auto& timing = Engine::GEngine->GetFixedStepFrameTiming();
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
        SetTickGroup(ETickGroup::PostPhysics);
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
            tick.Run = [](Component& component, float dt)
            {
                static_cast<FurCoatComponent&>(component).TickFurCoat(dt);
            };
            world->RegisterComponentTick(StaticClass(), tick);
        }
    }

    bool FurCoatComponent::UpdateAcceleration(const Entity& owner, float dt)
    {
        const bool fixedStep = UsesFixedStep(owner);
        if (fixedStep != m_bFixedStep)
        {
            m_bFixedStep = fixedStep;
            m_Motion = {};
            m_Acceleration = Math::Vector3::Zero;
        }

        // 固定ステップの間に描画が複数回入ると、フレームごとの位置の差から求めた加速度が激しく振れる。
        // 物理が進んだ時間で加速度を求め、次に進むまではその値でばねを動かす。
        const float sampleSeconds = fixedStep ? FixedStepSeconds() : dt;
        if (fixedStep && sampleSeconds == 0.0f)
        {
            return std::isfinite(TeleportDistance.Get()) && TeleportDistance.Get() >= 0.0f;
        }
        return Rendering::SampleFurCoatAcceleration(owner.EvaluateWorldTransform().position, sampleSeconds,
                                                    TeleportDistance.Get(), m_Motion, m_Acceleration);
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
        Math::Vector3 force;
        if (!UpdateAcceleration(*owner, dt) ||
            !Rendering::StepFurCoatDynamics(params, m_Acceleration, dt, m_Dynamics) ||
            !Rendering::ComputeFurCoatForce(params, Gravity.Get(), m_Dynamics, force))
        {
            if (!m_bWarnedInvalidInput)
            {
                LOG_WARNING("FUR_COAT_INVALID_INPUT 毛の設定または運動の値が無効なため、毛の力を 0 にします");
                m_bWarnedInvalidInput = true;
            }
            skin->SetFurForce(Math::Vector3::Zero);
            return;
        }
        m_bWarnedInvalidInput = false;
        skin->SetFurForce(force);
    }

    void FurCoatComponent::ResetFurCoat()
    {
        m_Motion = {};
        m_Dynamics = {};
        m_Acceleration = Math::Vector3::Zero;
        m_bFixedStep = false;
        m_bWarnedInvalidInput = false;
        if (auto* skin = FindSkin(GetOwner()))
        {
            skin->SetFurForce(Math::Vector3::Zero);
        }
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
