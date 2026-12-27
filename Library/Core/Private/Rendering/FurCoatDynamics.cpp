// 区間ごとの移動量とばねの厳密解から、重力と慣性による毛先の変位の比を求める。
#include "Rendering/FurCoatDynamics.h"

#include <cfloat>
#include <cmath>
#include <numbers>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsFinite(const Math::Vector3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool TryFloat(double value, float& result)
        {
            if (!std::isfinite(value) || std::fabs(value) > FLT_MAX)
            {
                return false;
            }
            result = static_cast<float>(value);
            return true;
        }

        bool TryDerivative(const Math::Vector3& current, const Math::Vector3& previous, double time,
                           Math::Vector3& result)
        {
            return TryFloat((static_cast<double>(current.x) - previous.x) / time, result.x) &&
                   TryFloat((static_cast<double>(current.y) - previous.y) / time, result.y) &&
                   TryFloat((static_cast<double>(current.z) - previous.z) / time, result.z);
        }
    }

    bool IsValidFurCoatDynamicsParams(const FurCoatDynamicsParams& params)
    {
        return params.Stiffness >= 1.0f && params.Stiffness <= 10000.0f &&
               params.GravityScale >= 0.0f && params.GravityScale <= 4.0f &&
               params.InertiaScale >= 0.0f && params.InertiaScale <= 4.0f &&
               params.FrequencyHz >= 0.01f && params.FrequencyHz <= 60.0f &&
               params.DampingRatio >= 0.05f && params.DampingRatio <= 1.0f &&
               params.MaxForce >= 0.0f && params.MaxForce <= FurCoatMaxForce;
    }

    bool SampleFurCoatAcceleration(const Math::Vector3& displacement, float deltaSeconds, float teleportDistanceMeters,
                                   FurCoatMotionState& inOutState, Math::Vector3& outAcceleration)
    {
        if (!IsFinite(displacement) || !std::isfinite(deltaSeconds) || deltaSeconds < 0.0f ||
            !std::isfinite(teleportDistanceMeters) || teleportDistanceMeters < 0.0f ||
            !IsFinite(inOutState.PendingDisplacement) || !IsFinite(inOutState.PreviousVelocity) ||
            !std::isfinite(inOutState.PreviousSeconds) || inOutState.PreviousSeconds < 0.0f)
        {
            return false;
        }

        const auto& pending = inOutState.PendingDisplacement;
        const double dx = static_cast<double>(pending.x) + displacement.x;
        const double dy = static_cast<double>(pending.y) + displacement.y;
        const double dz = static_cast<double>(pending.z) + displacement.z;
        if (deltaSeconds == 0.0f)
        {
            Math::Vector3 total;
            if (!TryFloat(dx, total.x) || !TryFloat(dy, total.y) || !TryFloat(dz, total.z))
            {
                return false;
            }
            inOutState.PendingDisplacement = total;
            outAcceleration = Math::Vector3::Zero;
            return true;
        }

        const double limit = teleportDistanceMeters;
        if (dx * dx + dy * dy + dz * dz > limit * limit)
        {
            inOutState = {};
            outAcceleration = Math::Vector3::Zero;
            return true;
        }

        Math::Vector3 velocity;
        if (!TryFloat(dx / deltaSeconds, velocity.x) || !TryFloat(dy / deltaSeconds, velocity.y) ||
            !TryFloat(dz / deltaSeconds, velocity.z))
        {
            return false;
        }

        Math::Vector3 acceleration;
        const double midpointSeconds = (static_cast<double>(inOutState.PreviousSeconds) + deltaSeconds) * 0.5;
        if (inOutState.PreviousSeconds > 0.0f &&
            !TryDerivative(velocity, inOutState.PreviousVelocity, midpointSeconds, acceleration))
        {
            return false;
        }
        inOutState = {Math::Vector3::Zero, velocity, deltaSeconds};
        outAcceleration = acceleration;
        return true;
    }

    bool StepFurCoatDynamics(const FurCoatDynamicsParams& params, const Math::Vector3& acceleration,
                             float deltaSeconds, FurCoatDynamicsState& inOutState)
    {
        if (!IsValidFurCoatDynamicsParams(params) || !IsFinite(acceleration) ||
            !std::isfinite(deltaSeconds) || deltaSeconds < 0.0f ||
            !IsFinite(inOutState.SmoothedAcceleration) || !IsFinite(inOutState.SmoothedAccelerationRate))
        {
            return false;
        }
        if (deltaSeconds == 0.0f)
        {
            return true;
        }

        // 目標からのずれと変化率に掛ける係数は全軸で共通。
        const double omega = 2.0 * std::numbers::pi * params.FrequencyHz;
        const double damping = 1.0 - params.DampingRatio <= 1e-4 ? 1.0 : params.DampingRatio;
        const double alpha = damping * omega;
        const double decay = std::exp(-alpha * deltaSeconds);
        if (decay == 0.0)
        {
            inOutState = {acceleration, Math::Vector3::Zero};
            return true;
        }

        // 臨界減衰では振動数が 0 になり、sin(振動数 × 時間) / 振動数 は時間に一致する。
        double cosine = 1.0;
        double sineOverFrequency = deltaSeconds;
        if (damping < 1.0)
        {
            const double frequency = omega * std::sqrt(1.0 - damping * damping);
            const double phase = frequency * deltaSeconds;
            cosine = std::cos(phase);
            sineOverFrequency = std::sin(phase) / frequency;
        }
        const double positionFactor = decay * (cosine + alpha * sineOverFrequency);
        const double rateFactor = decay * (cosine - alpha * sineOverFrequency);
        const double coupling = decay * sineOverFrequency;

        const auto stepAxis = [&](double target, float& value, float& rate)
        {
            const double error = value - target;
            double nextValue = target + error * positionFactor + rate * coupling;
            const double t = omega * deltaSeconds;
            if (t < 0.001)
            {
                // ごく短い時間では 1 - positionFactor の桁落ちを避け、同じ応答を級数で求める。
                const double response = t * t * (0.5 - damping * t / 3.0 +
                                                 (4.0 * damping * damping - 1.0) * t * t / 24.0);
                nextValue = value - error * response + rate * coupling;
            }
            const double nextRate = rate * rateFactor - omega * omega * error * coupling;
            return TryFloat(nextValue, value) && TryFloat(nextRate, rate);
        };

        FurCoatDynamicsState next = inOutState;
        Math::Vector3& value = next.SmoothedAcceleration;
        Math::Vector3& rate = next.SmoothedAccelerationRate;
        if (!stepAxis(acceleration.x, value.x, rate.x) || !stepAxis(acceleration.y, value.y, rate.y) ||
            !stepAxis(acceleration.z, value.z, rate.z))
        {
            return false;
        }
        inOutState = next;
        return true;
    }

    bool ComputeFurCoatForce(const FurCoatDynamicsParams& params, const Math::Vector3& gravity,
                             const FurCoatDynamicsState& state, Math::Vector3& outForce)
    {
        if (!IsValidFurCoatDynamicsParams(params) || !IsFinite(gravity) ||
            !IsFinite(state.SmoothedAcceleration) || !IsFinite(state.SmoothedAccelerationRate))
        {
            return false;
        }

        // 倍率を掛けた成分とその二乗が float の範囲を超えても、長さを制限するまで double で扱う。
        const auto forceAxis = [&](double gravityAxis, double accelerationAxis)
        {
            return (gravityAxis * params.GravityScale - accelerationAxis * params.InertiaScale) / params.Stiffness;
        };
        const double x = forceAxis(gravity.x, state.SmoothedAcceleration.x);
        const double y = forceAxis(gravity.y, state.SmoothedAcceleration.y);
        const double z = forceAxis(gravity.z, state.SmoothedAcceleration.z);
        const double length = std::sqrt(x * x + y * y + z * z);
        const double scale = length > params.MaxForce ? params.MaxForce / length : 1.0;
        Math::Vector3 force(static_cast<float>(x * scale), static_cast<float>(y * scale), static_cast<float>(z * scale));

        // 各成分を float に丸めて上限を超えたときだけ、各成分を 0 に向けて 1 段階縮める。
        const double roundedLengthSquared = static_cast<double>(force.x) * force.x +
                                            static_cast<double>(force.y) * force.y +
                                            static_cast<double>(force.z) * force.z;
        if (roundedLengthSquared > static_cast<double>(params.MaxForce) * params.MaxForce)
        {
            force.x = std::nextafter(force.x, 0.0f);
            force.y = std::nextafter(force.y, 0.0f);
            force.z = std::nextafter(force.z, 0.0f);
        }
        outForce = force;
        return true;
    }
}
