// 移動と重力から求めた毛の力と、雨・風・環境の乾きやすさ・身震いで変わる濡れ度を同じ Entity のスキンに渡す。
#pragma once

#include "Component.h"
#include "Container/PointerTypes.h"
#include "Rendering/CoatWetness.h"
#include "Rendering/FurCoatDynamics.h"

#include <cstdint>

namespace NorvesLib::Core::Component
{
    class AnimatorComponent;

    /// 1 つの Entity に付ける FurCoatComponent は 1 つだけとする。複数付けた場合の動作は定めていない。
    class FurCoatComponent : public Component
    {
        REFLECTION_CLASS(FurCoatComponent, Component)

    public:
        // Animation の最後に Animator の更新時間を、PoseFinalize と PostPhysics の最後に持ち主の位置を読む。
        static constexpr int16_t kTickPriority = INT16_MAX;

        FurCoatComponent();
        explicit FurCoatComponent(const FieldInitializer* initializer);
        explicit FurCoatComponent(const IUnknown* sourceObject);
        ~FurCoatComponent() override;

        void BeginPlay() override;
        /// 身震いを止め、シーンに保存する濡れ度は保つ。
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

        /// 濡れ度を設定する。既定は乾いた状態の 0。
        void SetWetness(float wetness);
        /// 保存値を 0〜1 に収めて返す。非有限の値は 0 とみなす。
        float GetWetness() const;

        /// 固定中も身震いの残り時間は減らし、毎 Tick 現在の濡れ度をスキンに渡す。
        /// 固定を解除するとその濡れ度から更新を再開する。
        void SetWetnessFrozen(bool frozen);
        bool IsWetnessFrozen() const;

        /// 待ち時間が 0 なら、呼び出し後に最初に濡れ度を更新する区間の終わりから身震いの時間を数える。
        /// 正の待ち時間は、呼び出し後に最初に濡れ度を更新する区間の始めから数える。
        /// 長さは正、待ち時間は 0 以上で、どちらも有限の場合だけ受け付ける。
        /// 正の待ち時間を指定すると前の予約を置き換える。開始時は Shake() の残り時間と指定時間の長い方を使う。
        /// アニメの Shake の窓が開いている間も残り時間は減り、窓が閉じても時間が残っていれば身震いを続ける。
        void Shake(float durationSeconds = Rendering::CoatShakeDefaultDurationSeconds, double delaySeconds = 0.0);
        /// Shake の窓が 1 つでも開いていれば正の無限大を返す。すべて閉じていれば、進行中の残り時間と
        /// 次の濡れ度の更新の終わりから始める身震いの長い方を秒で返す。待ち時間のある予約は含めない。
        /// 窓の開閉は、濡れ度の更新時と、前の Tick までの未処理のイベントをまとめて処理するときに反映する。
        double GetShakeRemainingSeconds() const;

        /// シーンに保存する濡れ度。短い刻みで更新しても丸め誤差がたまらないように倍精度で保持する。
        PROPERTY(double, Wetness)
        /// 無風で環境の乾きやすさが標準のときに毛が乾く時定数[s]。
        PROPERTY(float, DryTimeConstantSeconds)
        /// 水平風速 1 m/s あたりの乾く速さの増加率[s/m]。
        PROPERTY(float, WindDryingScale)
        /// 身震いで水を振り落とす時定数[s]。
        PROPERTY(float, ShakeTimeConstantSeconds)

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

        struct ShakeSubscription;

        void SetDefaults();
        const AnimatorComponent* BindEvents();
        void UnbindEvents();
        void CapturePreStepPosition();
        void UpdateWetness(const Entity* owner, float dt);
        void TickFurCoat(float dt);
        float EvaluateOverheadRainExposure() const;
        bool SampleAcceleration(const Entity& owner, float dt, MotionHistory& next, Math::Vector3& outAcceleration) const;
        void ResetFurCoat();

        Container::TSharedPtr<ShakeSubscription> m_ShakeSubscription;
        double m_ShakeRemainingSeconds = 0.0;
        double m_ShakeAtIntervalEndSeconds = 0.0;
        double m_ShakeDelaySeconds = 0.0;
        double m_ScheduledShakeDurationSeconds = 0.0;
        Rendering::CoatWetnessEnvironment m_WetnessEnvironment;
        float m_OverheadRainExposure = 1.0f;
        float m_ManualRainRate = 0.0f;
        bool m_bRainRateOverridden = false;
        bool m_bWetnessFrozen = false;
        bool m_bWarnedInvalidWetnessInput = false;

        MotionHistory m_Motion;
        Rendering::FurCoatDynamicsState m_Dynamics;
        Math::Vector3 m_PreStepPosition;
        uint64_t m_PreStepTickSerial = 0;
        bool m_bWarnedInvalidInput = false;
    };
}
