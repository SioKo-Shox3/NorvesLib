// 持ち主の移動と重力から毛先の変位の比を求め、同じ Entity のスキンに渡す。
#pragma once

#include "Component.h"
#include "Rendering/FurCoatDynamics.h"

namespace NorvesLib::Core::Component
{
    class FurCoatComponent : public Component
    {
        REFLECTION_CLASS(FurCoatComponent, Component)

    public:
        static constexpr int16_t kTickPriority = 60;

        FurCoatComponent();
        explicit FurCoatComponent(const FieldInitializer* initializer);
        explicit FurCoatComponent(const IUnknown* sourceObject);
        ~FurCoatComponent() override;

        void BeginPlay() override;
        void EndPlay() override;
        void OnDisabled() override;
        void OnOwnerDeactivated() override;

        PROPERTY(float, Stiffness)
        PROPERTY(float, GravityScale)
        PROPERTY(float, InertiaScale)
        PROPERTY(float, FrequencyHz)
        PROPERTY(float, DampingRatio)
        PROPERTY(float, MaxForce)
        PROPERTY(Math::Vector3, Gravity)
        PROPERTY(float, TeleportDistance)

    private:
        void SetDefaults();
        void TickFurCoat(float dt);
        bool UpdateAcceleration(const Entity& owner, float dt);
        void ResetFurCoat();

        Rendering::FurCoatMotionState m_Motion;
        Rendering::FurCoatDynamicsState m_Dynamics;
        Math::Vector3 m_Acceleration;
        bool m_bFixedStep = false;
        bool m_bWarnedInvalidInput = false;
    };
}
