// 持ち主の移動と重力から毛先の変位の比を求め、同じ Entity のスキンに渡す。
#pragma once

#include "Component.h"
#include "Rendering/FurCoatDynamics.h"

#include <cstdint>

namespace NorvesLib::Core::Component
{
    class FurCoatComponent : public Component
    {
        REFLECTION_CLASS(FurCoatComponent, Component)

    public:
        // PoseFinalize と PostPhysics の各群の最後に持ち主の位置を読む。
        static constexpr int16_t kTickPriority = INT16_MAX;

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
        /// PostPhysics で持ち主が毎フレーム動く場合は true にする。
        PROPERTY(bool, bMovesPerFrameInPostPhysics)

    protected:
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;

    private:
        struct MotionHistory
        {
            Rendering::FurCoatMotionState FrameMotion;
            Rendering::FurCoatMotionState FixedMotion;
            Math::Vector3 FixedAcceleration;
            Math::Vector3 PreviousPosition;
            uint64_t PreviousTickSerial = 0;
            bool bMovesPerFrameInPostPhysics = false;
        };

        void SetDefaults();
        void CapturePreStepPosition();
        void TickFurCoat(float dt);
        bool SampleAcceleration(const Entity& owner, float dt, MotionHistory& next, Math::Vector3& outAcceleration) const;
        void ResetFurCoat();

        MotionHistory m_Motion;
        Rendering::FurCoatDynamicsState m_Dynamics;
        Math::Vector3 m_PreStepPosition;
        uint64_t m_PreStepTickSerial = 0;
        bool m_bWarnedInvalidInput = false;
    };
}
