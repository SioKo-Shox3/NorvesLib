// 地形の高度帯と球の掃引を使い、物理やワールドに依存せず飛行の一歩を計算する。
#include "AI/Flight/FlightController.h"
#include "Math/QuaternionUtils.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace NorvesLib::Modules::AI::Flight
{
    namespace
    {
        constexpr uint32_t kDefaultWanderSeed = 0x9e3779b9u;

        float FiniteOrZero(float value)
        {
            return std::isfinite(value) ? value : 0.0f;
        }

        Math::Vector3 CleanComponents(const Math::Vector3& v)
        {
            return {FiniteOrZero(v.x), FiniteOrZero(v.y), FiniteOrZero(v.z)};
        }

        float ValidLimit(float value, float fallback)
        {
            return std::isfinite(value) && value >= 0.0f ? value : fallback;
        }

        // 有限な座標どうしでも差や積は float を超え得る。拡張して計算してから座標へ戻す。
        float FiniteFloat(double value)
        {
            constexpr double bound = std::numeric_limits<float>::max();
            return FiniteOrZero(static_cast<float>(std::clamp(value, -bound, bound)));
        }

        Math::Vector3 Offset(const Math::Vector3& origin, const Math::Vector3& direction, double distance)
        {
            return {FiniteFloat(origin.x + direction.x * distance), FiniteFloat(origin.y + direction.y * distance),
                    FiniteFloat(origin.z + direction.z * distance)};
        }

        double Dot(const Math::Vector3& a, const Math::Vector3& b)
        {
            return static_cast<double>(a.x) * b.x + static_cast<double>(a.y) * b.y + static_cast<double>(a.z) * b.z;
        }

        Math::Vector3 Forward(float heading)
        {
            return {std::sin(heading), 0.0f, std::cos(heading)};
        }

        Math::Quaternion FlightRotation(float heading, float bank)
        {
            const auto yaw = Math::QuaternionUtils::LookRotation(Forward(heading), Math::Vector3::Up);
            // 積は右側から作用し、LookRotation はローカル +Z を進行方向へ向ける。
            // +Z 軸の負回転は +Y を +X（右）へ倒すので、右旋回で正のバンクには負号を付ける。
            return yaw * Math::QuaternionUtils::FromAxisAngle(Math::Vector3::Forward, -bank);
        }

        FlightAltitudeBand SampleBand(float x, float z, const INavTerrainSource& terrain, const FlightParams& clean)
        {
            const float ground = FiniteOrZero(terrain.SampleHeight(FiniteOrZero(x), FiniteOrZero(z)));
            return {ground, FiniteFloat(static_cast<double>(ground) + clean.MinAltitude),
                    FiniteFloat(static_cast<double>(ground) + clean.MaxAltitude)};
        }

        Math::Vector3 TargetInBand(const Math::Vector3& target, const INavTerrainSource& terrain,
                                   const FlightParams& params)
        {
            Math::Vector3 result = CleanComponents(target);
            const auto band = EvaluateAltitudeBand(result.x, result.z, terrain, params);
            result.y = std::clamp(result.y, band.Min, band.Max);
            return result;
        }

        void AdvanceWanderAltitude(FlightState& state, const FlightParams& params, float dt)
        {
            uint32_t x = state.WanderRng == 0 ? kDefaultWanderSeed : state.WanderRng;
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            state.WanderRng = x;
            const double noise = static_cast<double>(x >> 8) * (2.0 / 16777216.0) - 1.0;
            const double width = static_cast<double>(params.MaxAltitude) - params.MinAltitude;
            const double change = noise * params.WanderAltitudeRate * width * dt;
            state.WanderAltitude = static_cast<float>(std::clamp<double>(state.WanderAltitude + change,
                                                                         params.MinAltitude, params.MaxAltitude));
        }

        Math::Vector3 CruiseRequest(FlightState& state, const FlightParams& params, const Math::Vector3& desiredVelocity,
                                    const FlightCommand& command, const INavTerrainSource& terrain, float dt)
        {
            const auto& p = state.Position;
            const auto band = SampleBand(p.x, p.z, terrain, params);
            const double altitude = static_cast<double>(p.y) - band.Ground;
            Math::Vector3 desired = CleanComponents(desiredVelocity);
            if (command.Kind == EFlightCommand::Fly)
            {
                if (command.bVerticalWander)
                {
                    AdvanceWanderAltitude(state, params, dt);
                    desired.y = static_cast<float>(std::clamp<double>((state.WanderAltitude - altitude) * 0.5,
                                                                      -params.MaxDescentRate, params.MaxClimbRate));
                }
            }
            else
            {
                // 離陸と止まり木への命令も、専用の遷移が入るまでは空中待機として扱う。
                desired = Forward(state.Heading) * params.MinAirSpeed;
                desired.y = static_cast<float>(std::clamp<double>(params.CruiseAltitude - altitude,
                                                                  -params.MaxDescentRate, params.MaxClimbRate));
            }

            const Math::Vector3 ahead = Offset(p, {state.Velocity.x, 0.0f, state.Velocity.z}, params.AltitudeLookAhead);
            const auto aheadBand = SampleBand(ahead.x, ahead.z, terrain, params);
            const double floor = static_cast<double>(std::max(band.Min, aheadBand.Min)) + 0.5;
            const double ceiling = static_cast<double>(band.Max) - 0.5;
            if (p.y < floor)
            {
                desired.y = FiniteFloat(std::min<double>(params.MaxClimbRate, desired.y + (floor - p.y)));
            }
            else if (p.y > ceiling)
            {
                desired.y = FiniteFloat(std::max<double>(-params.MaxDescentRate, desired.y - (p.y - ceiling)));
            }
            return desired;
        }

        Math::Vector3 CruiseEndpoint(const Math::Vector3& origin, const Math::Vector3& velocity, float dt,
                                     const INavTerrainSource& terrain, const FlightParams& params)
        {
            Math::Vector3 end = Offset(origin, velocity, dt);
            const auto band = SampleBand(end.x, end.z, terrain, params);
            const float floor = std::max(band.Min, FiniteFloat(static_cast<double>(band.Ground) + params.BodyRadius));
            end.y = std::clamp(end.y, floor, band.Max);
            return end;
        }

        // 両端の差を float に丸めず、掃引の向きと長さを同じ変位から求める。
        double SweepDirection(const Math::Vector3& origin, const Math::Vector3& end, Math::Vector3& direction)
        {
            const double x = static_cast<double>(end.x) - origin.x;
            const double y = static_cast<double>(end.y) - origin.y;
            const double z = static_cast<double>(end.z) - origin.z;
            const double length = std::sqrt(x * x + y * y + z * z);
            if (length > 0.0)
            {
                direction = {static_cast<float>(x / length), static_cast<float>(y / length), static_cast<float>(z / length)};
            }
            return length;
        }

        bool AvoidObstacles(const Math::Vector3& origin, const Math::Vector3& velocity, const FlightParams& params,
                            const INavTerrainSource& terrain, const IFlightObstacleProbe& probe, float dt,
                            Math::Vector3& end)
        {
            Math::Vector3 direction;
            double distance = SweepDirection(origin, end, direction);
            if (distance <= 1e-6)
            {
                return false;
            }
            const double speed = std::sqrt(Dot(velocity, velocity));
            const float lookAhead = FiniteFloat(distance + speed * params.AvoidLookAheadTime);
            FlightProbeHit hit;
            const bool predictedHit = probe.SweepSphere(origin, params.BodyRadius, direction, lookAhead, hit);
            if (predictedHit)
            {
                const auto normal = Steering::SafeNormalize(hit.Normal, {});
                const double fraction = 1.0 - std::clamp<double>(FiniteOrZero(hit.Distance) / static_cast<double>(lookAhead), 0.0, 1.0);
                const double push = static_cast<double>(params.MaxAcceleration) * dt * fraction;
                const double inward = std::min(0.0, Dot(velocity, normal));
                const auto avoided = Steering::ClampLength(Offset(velocity, normal, push - inward), params.MaxSpeed);
                end = CruiseEndpoint(origin, avoided, dt, terrain, params);
                distance = SweepDirection(origin, end, direction);
            }

            FlightProbeHit contact;
            if (distance > 0.0 && probe.SweepSphere(origin, params.BodyRadius, direction,
                                                    FiniteFloat(distance + params.AvoidSkin), contact))
            {
                const double clearance = static_cast<double>(FiniteOrZero(contact.Distance)) - params.AvoidSkin;
                if (contact.bStartPenetrating || clearance <= 0.0)
                {
                    const auto normal = Steering::SafeNormalize(contact.Normal, {});
                    end = Offset(origin, normal, distance * std::max(0.0, Dot(direction, normal)));
                }
                else if (clearance < distance)
                {
                    end = Offset(origin, direction, clearance);
                }
                // 短縮した位置を高度帯に押し戻すと障害物へ入り得るため、最後の掃引を優先する。
                return true;
            }
            return predictedHit;
        }

        void UpdateAttitude(FlightState& state, const FlightParams& params, float dt)
        {
            const double speed = std::hypot(static_cast<double>(state.Velocity.x), static_cast<double>(state.Velocity.z));
            double yawRate = 0.0;
            if (speed > 0.5)
            {
                const float heading = std::atan2(state.Velocity.x, state.Velocity.z);
                yawRate = std::remainder(static_cast<double>(heading) - state.Heading, 2.0 * std::numbers::pi) / dt;
                state.Heading = heading;
            }
            const double target = std::clamp<double>(std::atan(speed * yawRate / 9.81), -params.MaxBankAngle, params.MaxBankAngle);
            const double step = static_cast<double>(params.BankRate) * dt;
            const double bank = state.Bank + std::clamp(target - state.Bank, -step, step);
            state.Bank = static_cast<float>(std::clamp<double>(bank, -params.MaxBankAngle, params.MaxBankAngle));
        }
    }

    FlightParams SanitizeFlightParams(const FlightParams& params)
    {
        const FlightParams defaults;
        FlightParams clean;
        clean.MinAltitude = ValidLimit(params.MinAltitude, defaults.MinAltitude);
        clean.MaxAltitude = ValidLimit(params.MaxAltitude, defaults.MaxAltitude);
        clean.CruiseAltitude = ValidLimit(params.CruiseAltitude, defaults.CruiseAltitude);
        clean.MaxSpeed = ValidLimit(params.MaxSpeed, defaults.MaxSpeed);
        clean.MinAirSpeed = ValidLimit(params.MinAirSpeed, defaults.MinAirSpeed);
        clean.MaxAcceleration = ValidLimit(params.MaxAcceleration, defaults.MaxAcceleration);
        for (int i = 0; i < 4; ++i)
        {
            clean.TurnRateBySpeed[i] = ValidLimit(params.TurnRateBySpeed[i], defaults.TurnRateBySpeed[i]);
        }
        clean.MaxClimbRate = ValidLimit(params.MaxClimbRate, defaults.MaxClimbRate);
        clean.MaxDescentRate = ValidLimit(params.MaxDescentRate, defaults.MaxDescentRate);
        clean.MaxBankAngle = ValidLimit(params.MaxBankAngle, defaults.MaxBankAngle);
        clean.BankRate = ValidLimit(params.BankRate, defaults.BankRate);
        clean.BodyRadius = ValidLimit(params.BodyRadius, defaults.BodyRadius);
        clean.AvoidLookAheadTime = ValidLimit(params.AvoidLookAheadTime, defaults.AvoidLookAheadTime);
        clean.AvoidSkin = ValidLimit(params.AvoidSkin, defaults.AvoidSkin);
        clean.AltitudeLookAhead = ValidLimit(params.AltitudeLookAhead, defaults.AltitudeLookAhead);
        clean.TakeoffClimbSpeed = ValidLimit(params.TakeoffClimbSpeed, defaults.TakeoffClimbSpeed);
        clean.LandingApproachHeight = ValidLimit(params.LandingApproachHeight, defaults.LandingApproachHeight);
        clean.LandingStartRadius = ValidLimit(params.LandingStartRadius, defaults.LandingStartRadius);
        clean.LandingDescentSpeed = ValidLimit(params.LandingDescentSpeed, defaults.LandingDescentSpeed);
        clean.PerchArriveRadius = ValidLimit(params.PerchArriveRadius, defaults.PerchArriveRadius);
        clean.WanderAltitudeRate = ValidLimit(params.WanderAltitudeRate, defaults.WanderAltitudeRate);
        if (clean.MinAltitude >= clean.MaxAltitude)
        {
            clean.MinAltitude = defaults.MinAltitude;
            clean.MaxAltitude = defaults.MaxAltitude;
        }
        clean.CruiseAltitude = std::clamp(clean.CruiseAltitude, clean.MinAltitude, clean.MaxAltitude);
        clean.BodyRadius = std::min(clean.BodyRadius, clean.MaxAltitude);
        clean.MinAirSpeed = std::min(clean.MinAirSpeed, clean.MaxSpeed);
        clean.MaxBankAngle = std::clamp(clean.MaxBankAngle, std::numeric_limits<float>::epsilon(),
                                        std::nextafter(std::numbers::pi_v<float> * 0.5f, 0.0f));
        return clean;
    }

    Steering::SteeringLimits ToSteeringLimits(const FlightParams& params)
    {
        const FlightParams defaults;
        Steering::SteeringLimits limits;
        limits.MaxSpeed = ValidLimit(params.MaxSpeed, defaults.MaxSpeed);
        limits.MaxAcceleration = ValidLimit(params.MaxAcceleration, defaults.MaxAcceleration);
        for (int i = 0; i < 4; ++i)
        {
            limits.TurnRateBySpeed[i] = ValidLimit(params.TurnRateBySpeed[i], defaults.TurnRateBySpeed[i]);
        }
        return limits;
    }

    FlightAltitudeBand EvaluateAltitudeBand(float x, float z, const INavTerrainSource& terrain, const FlightParams& params)
    {
        return SampleBand(x, z, terrain, SanitizeFlightParams(params));
    }

    void InitializeFlightState(FlightState& state, const Math::Vector3& position, const Math::Vector3& velocity,
                               float heading, uint32_t wanderSeed, const INavTerrainSource& terrain,
                               const FlightParams& params)
    {
        const auto clean = SanitizeFlightParams(params);
        FlightState initial;
        initial.Position = CleanComponents(position);
        initial.Velocity = CleanComponents(velocity);
        initial.Heading = FiniteOrZero(heading);
        initial.WanderRng = wanderSeed == 0 ? kDefaultWanderSeed : wanderSeed;
        initial.WanderAltitude = clean.CruiseAltitude;
        const auto band = SampleBand(initial.Position.x, initial.Position.z, terrain, clean);
        if (static_cast<double>(initial.Position.y) - band.Ground < clean.MinAltitude * 0.5)
        {
            initial.Mode = EFlightMode::Perched;
            initial.Velocity = {};
        }
        initial.bInitialized = true;
        state = initial;
    }

    Math::Vector3 FlightSeek(const Steering::SteeringKinematics& self, const Math::Vector3& target,
                             const FlightParams& params, const INavTerrainSource& terrain)
    {
        return Steering::Seek({CleanComponents(self.Position), CleanComponents(self.Velocity)}, TargetInBand(target, terrain, params),
                              ToSteeringLimits(params), Steering::SteeringPlane::Flight);
    }

    Math::Vector3 FlightArrive(const Steering::SteeringKinematics& self, const Math::Vector3& target, float stopRadius,
                               const FlightParams& params, const INavTerrainSource& terrain)
    {
        Steering::ArriveParams arrive;
        arrive.StopRadius = stopRadius;
        return Steering::Arrive({CleanComponents(self.Position), CleanComponents(self.Velocity)}, TargetInBand(target, terrain, params),
                                ToSteeringLimits(params), arrive, Steering::SteeringPlane::Flight);
    }

    FlightStepResult StepFlight(FlightState& state, const FlightParams& params, const Math::Vector3& desiredVelocity,
                                const FlightCommand& command, const INavTerrainSource& terrain,
                                const IFlightObstacleProbe* probe, float dt)
    {
        const auto clean = SanitizeFlightParams(params);
        const auto origin = CleanComponents(state.Position);
        const float heading = FiniteOrZero(state.Heading);
        const float bank = FiniteOrZero(state.Bank);
        if (!state.bInitialized || !std::isfinite(dt) || dt <= 0.0f)
        {
            return {origin, {}, FlightRotation(heading, bank), bank, state.Mode, false};
        }

        state.Heading = heading;
        state.Bank = bank;
        state.Position = origin;
        state.Velocity = CleanComponents(state.Velocity);
        state.WanderAltitude = std::clamp(FiniteOrZero(state.WanderAltitude), clean.MinAltitude, clean.MaxAltitude);
        bool obstacleHit = false;
        // 止まり中は静止し、離陸中・着陸中は専用の遷移が入るまで巡航の一歩を使う。
        if (state.Mode == EFlightMode::Perched)
        {
            state.Velocity = {};
        }
        else
        {
            const auto desired = CruiseRequest(state, clean, desiredVelocity, command, terrain, dt);
            auto velocity = Steering::ApplySteeringLimits(state.Velocity, desired, ToSteeringLimits(clean), dt,
                                                         Steering::SteeringPlane::Flight);
            velocity.y = std::clamp(velocity.y, -clean.MaxDescentRate, clean.MaxClimbRate);
            auto end = CruiseEndpoint(origin, velocity, dt, terrain, clean);
            if (probe)
            {
                obstacleHit = AvoidObstacles(origin, velocity, clean, terrain, *probe, dt, end);
            }
            state.Position = end;
            state.Velocity = {FiniteFloat((static_cast<double>(end.x) - origin.x) / dt),
                              FiniteFloat((static_cast<double>(end.y) - origin.y) / dt),
                              FiniteFloat((static_cast<double>(end.z) - origin.z) / dt)};
        }
        UpdateAttitude(state, clean, dt);
        return {state.Position, state.Velocity, FlightRotation(state.Heading, state.Bank), state.Bank, state.Mode, obstacleHit};
    }
}
