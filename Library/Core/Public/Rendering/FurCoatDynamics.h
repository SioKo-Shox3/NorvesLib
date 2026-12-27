// 世界位置[m]の変化から加速度[m/s²]を求め、重力と慣性による毛先の変位を毛の長さに対する比[0, 0.6]で表す。
// 入力加速度が一定なら、ばねの状態は時間[s]の分け方によらず丸め誤差の範囲で一致する。
// 非有限の入力・状態、負の経過時間、範囲外の設定は拒否し、失敗時は状態も出力も変更しない。
#pragma once

#include "Math/Vector3.h"

namespace NorvesLib::Core::Rendering
{
    /// 毛の力の大きさに許される上限。
    inline constexpr float FurCoatMaxForce = 0.6f;

    /** @brief 重力と慣性に対する毛先の応答を決める設定。 */
    struct FurCoatDynamicsParams
    {
        /// 毛先の変位の比が 1 になる加速度[m/s²]。範囲 [1, 10000]。
        float Stiffness = 40.0f;
        /// 重力の倍率 [0, 4]。
        float GravityScale = 1.0f;
        /// 慣性の倍率 [0, 4]。
        float InertiaScale = 1.0f;
        /// 加速度を平滑にするばねの周波数[Hz]。範囲 [0.01, 60]。
        float FrequencyHz = 3.0f;
        /// ばねの減衰比 [0.05, 1]。
        float DampingRatio = 0.7f;
        /// 毛の力の大きさの上限 [0, 0.6]。
        float MaxForce = FurCoatMaxForce;
    };

    /** @brief 世界位置の差分から加速度を求めるための記録。 */
    struct FurCoatMotionState
    {
        Math::Vector3 PreviousPosition; ///< 前回の位置[m]。
        Math::Vector3 PreviousVelocity; ///< 前回の速度[m/s]。
        bool bHasPreviousPosition = false;
        bool bHasPreviousVelocity = false;
    };

    /** @brief 加速度を平滑にするばねの状態。 */
    struct FurCoatDynamicsState
    {
        Math::Vector3 SmoothedAcceleration;     ///< 平滑後の加速度[m/s²]。
        Math::Vector3 SmoothedAccelerationRate; ///< 平滑後の加速度の変化率[m/s³]。
    };

    /// 設定がすべて有限で、各項目の範囲内（両端を含む）なら true を返す。
    bool IsValidFurCoatDynamicsParams(const FurCoatDynamicsParams& params);

    /**
     * @brief 世界位置[m]と経過時間[s]から速度[m/s]と加速度[m/s²]を順に求める。
     * 初回と次の回は加速度を 0 とする。移動距離がしきい値[m]を超えた回も初回として扱う。
     * 0 秒なら記録を進めず 0 を返し、移動は次の正の時間でまとめて扱う。
     * 入力や記録が非有限、時間やしきい値が負、速度や加速度が float に収まらない場合は
     * 記録と出力を変えずに false を返す。
     */
    bool SampleFurCoatAcceleration(const Math::Vector3& position, float deltaSeconds, float teleportDistanceMeters,
                                   FurCoatMotionState& inOutState, Math::Vector3& outAcceleration);

    /**
     * @brief 一定の入力加速度[m/s²]に対するばねの厳密解で、経過時間[s]だけ状態を進める。
     * 減衰比が 1 から 1e-4 以内なら臨界減衰として扱う。時間を分割しても丸め誤差の範囲で一致する。
     * 0 秒なら状態を保つ。設定の不正、非有限の入力や状態、負の時間、float に収まらない結果は
     * 状態を変えずに false を返す。
     */
    bool StepFurCoatDynamics(const FurCoatDynamicsParams& params, const Math::Vector3& acceleration,
                             float deltaSeconds, FurCoatDynamicsState& inOutState);

    /**
     * @brief 重力と平滑後の加速度[m/s²]から世界空間の毛の力を求め、向きを保って大きさを [0, MaxForce] に収める。
     * 設定が不正な場合や、重力や状態に非有限値がある場合は出力を変えずに false を返す。
     */
    bool ComputeFurCoatForce(const FurCoatDynamicsParams& params, const Math::Vector3& gravity,
                             const FurCoatDynamicsState& state, Math::Vector3& outForce);
} // namespace NorvesLib::Core::Rendering
