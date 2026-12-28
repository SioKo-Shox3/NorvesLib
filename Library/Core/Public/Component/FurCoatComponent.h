// 移動と重力から求めた毛の力と、雨で変わる濡れ度を同じ Entity のスキンに渡す。
#pragma once

#include "Component.h"
#include "Rendering/CoatWetness.h"
#include "Rendering/FurCoatDynamics.h"

#include <cstdint>

namespace NorvesLib::Core::Component
{
    /// 1 つの Entity に付ける FurCoatComponent は 1 つだけとする。複数付けた場合の動作は定めていない。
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

        // 雨と濡れ度の読み書きは GameThread で行う。有限の値は 0〜1 に収め、非有限の値は無視する。
        /// 雨量を手動で指定する。0 も含め、指定した値を環境の雨量より優先する。
        void SetRainRate(float rainRate);

        /// 手動の指定を解除し、環境の雨量に戻す。
        void ClearRainRateOverride();

        /// 呼び出し時点で使う雨量を返す。手動の指定があればその値、なければ有効な環境の RainIntensity、どちらもなければ 0。
        float GetRainRate() const;

        /// 雨の当たり方。0 で当たらず、既定の 1 ですべて当たる。
        /// 濡れ度の計算には、この値と真上の遮蔽物から求めた値の小さい方を使う。
        void SetRainExposure(float rainExposure);
        float GetRainExposure() const;

        /// 直近の PostPhysics で真上に雨を遮る物があれば 0、なければ 1。既定は 1。
        float GetOverheadRainExposure() const;

        /// 現在の濡れ度。既定は乾いた状態の 0。
        void SetWetness(float wetness);
        float GetWetness() const;

        /// 固定中も毎 Tick 現在の濡れ度をスキンに渡す。解除するとその値から更新を再開する。
        void SetWetnessFrozen(bool frozen);
        bool IsWetnessFrozen() const;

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
        float EvaluateOverheadRainExposure() const;
        bool SampleAcceleration(const Entity& owner, float dt, MotionHistory& next, Math::Vector3& outAcceleration) const;
        void ResetFurCoat();

        Rendering::CoatWetnessState m_WetnessState;
        Rendering::CoatWetnessEnvironment m_WetnessEnvironment;
        float m_OverheadRainExposure = 1.0f;
        float m_ManualRainRate = 0.0f;
        bool m_bRainRateOverridden = false;
        bool m_bWetnessFrozen = false;

        MotionHistory m_Motion;
        Rendering::FurCoatDynamicsState m_Dynamics;
        Math::Vector3 m_PreStepPosition;
        uint64_t m_PreStepTickSerial = 0;
        bool m_bWarnedInvalidInput = false;
    };
}
