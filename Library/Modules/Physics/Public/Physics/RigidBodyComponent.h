#pragma once

#include "Component/Component.h"
#include "Physics/PhysicsTypes.h"

namespace NorvesLib::Modules::Physics
{
    class PhysicsModule;

    class RigidBodyComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(RigidBodyComponent, Core::Component::Component)

    public:
        EPhysicsResult SetBodyType(EPhysicsBodyType bodyType);
        EPhysicsResult SetMass(float mass);
        EPhysicsResult SetGravityScale(float gravityScale);
        EPhysicsResult SetLinearVelocity(const Math::Vector3& velocity);
        EPhysicsResult AddImpulse(const Math::Vector3& impulse);
        Core::Scene::BodyHandle GetBodyHandle() const;
        EPhysicsBodyType GetBodyType() const;
        /// Kinematic の剛体では、固定歩の開始位置の控えがあればその歩の移動量 / dt、なければ 0 を返す。
        /// コライダーがない、またはコライダーや剛体が無効で、物理で有効でない歩も同じ規則に従う。
        Math::Vector3 GetLinearVelocity() const;
        /// 物理がこの固定歩の開始位置を控えたかを返す。StepPreFixed の後から、その歩の物理の積分までの間に読む。
        /// 控えがない歩に Kinematic の剛体を動かすと、物理はその歩の速度を 0 にする。
        bool HasStepStartPosition() const;
        /// 所有者の球コライダーについて、物理が ownerTransform から求める世界座標の中心と半径を返す。
        /// 剛体が未登録、球コライダーがない（形状未設定・破棄待ちを含む）、または変換が不正な場合は出力を変えずに偽を返す。
        /// コライダーの有効状態は問わない。
        bool GetColliderWorldSphere(const Math::Transform& ownerTransform, Math::Vector3& outCenter, float& outRadius) const;

        void Initialize() override;
        void Finalize() override;

    private:
        friend class PhysicsModule;

        Core::Scene::BodyHandle m_BodyHandle;
        EPhysicsBodyType m_BodyType = EPhysicsBodyType::Static;
        float m_Mass = 1.0f;
        float m_GravityScale = 1.0f;
        Math::Vector3 m_LinearVelocity;
        EPhysicsResult m_LastRegistrationResult = EPhysicsResult::NotRegistered;
    };
} // namespace NorvesLib::Modules::Physics
