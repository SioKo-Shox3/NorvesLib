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

        double HorizontalDistance(const Math::Vector3& a, const Math::Vector3& b)
        {
            return std::hypot(static_cast<double>(a.x) - b.x, static_cast<double>(a.z) - b.z);
        }

        double Distance(const Math::Vector3& a, const Math::Vector3& b)
        {
            return std::hypot(HorizontalDistance(a, b), static_cast<double>(a.y) - b.y);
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

        Math::Vector3 ApproachRequest(const FlightState& state, const Math::Vector3& perch,
                                      const FlightParams& params, const INavTerrainSource& terrain)
        {
            const auto approach = Offset(perch, Math::Vector3::Up, params.LandingApproachHeight);
            return FlightArrive({state.Position, state.Velocity}, approach, params.LandingStartRadius * 0.5f, params, terrain);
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
            else if (command.Kind == EFlightCommand::Perch)
            {
                desired = ApproachRequest(state, command.PerchPosition, params, terrain);
            }
            else
            {
                desired = Forward(state.Heading) * params.MinAirSpeed;
                desired.y = static_cast<float>(std::clamp<double>(params.CruiseAltitude - altitude,
                                                                  -params.MaxDescentRate, params.MaxClimbRate));
            }

            if (command.Kind != EFlightCommand::Perch)
            {
                desired = Steering::ClampLength(Offset(desired, command.FlockVelocity, 1.0), params.MaxSpeed);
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

        Math::Vector3 FlightRequest(FlightState& state, const FlightParams& params, const Math::Vector3& flyVelocity,
                                    const FlightCommand& command, const INavTerrainSource& terrain, float dt)
        {
            if (state.Mode == EFlightMode::Landing)
            {
                auto desired = Steering::Arrive({state.Position, state.Velocity}, command.PerchPosition, ToSteeringLimits(params),
                                                {.StopRadius = params.PerchArriveRadius * 0.5f}, Steering::SteeringPlane::Flight);
                desired.y = std::clamp(desired.y, -params.LandingDescentSpeed, params.MaxClimbRate);
                return desired;
            }
            if (state.Mode == EFlightMode::TakingOff)
            {
                Math::Vector3 desired;
                if (command.Kind == EFlightCommand::Perch)
                {
                    desired = ApproachRequest(state, command.PerchPosition, params, terrain);
                }
                else
                {
                    if (command.Kind == EFlightCommand::Fly)
                    {
                        desired = {flyVelocity.x, 0.0f, flyVelocity.z};
                    }
                    const Math::Vector3 flock{command.FlockVelocity.x, 0.0f, command.FlockVelocity.z};
                    desired = Steering::ClampLength(Offset(desired, flock, 1.0), params.MaxSpeed);
                }
                desired.y = std::min(params.TakeoffClimbSpeed, params.MaxClimbRate);
                return desired;
            }
            return CruiseRequest(state, params, flyVelocity, command, terrain, dt);
        }

        Math::Vector3 ConstrainHeight(Math::Vector3 end, const INavTerrainSource& terrain, const FlightParams& params,
                                      float approachFloor = std::numeric_limits<float>::lowest())
        {
            const auto band = SampleBand(end.x, end.z, terrain, params);
            const float floor = std::max({band.Min, FiniteFloat(static_cast<double>(band.Ground) + params.BodyRadius), approachFloor});
            end.y = std::clamp(end.y, std::min(floor, band.Max), band.Max);
            return end;
        }

        Math::Vector3 CruiseEndpoint(const Math::Vector3& origin, const Math::Vector3& velocity, float dt,
                                     const INavTerrainSource& terrain, const FlightParams& params)
        {
            return ConstrainHeight(Offset(origin, velocity, dt), terrain, params);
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

        EFlightProbeResult AvoidObstacles(const Math::Vector3& origin, const Math::Vector3& velocity, const FlightParams& params,
                                          const INavTerrainSource& terrain, const IFlightObstacleProbe& probe, float dt,
                                          Math::Vector3& end)
        {
            Math::Vector3 direction;
            double distance = SweepDirection(origin, end, direction);
            if (distance <= 1e-6)
            {
                return EFlightProbeResult::NoHit;
            }
            const double speed = std::sqrt(Dot(velocity, velocity));
            const float lookAhead = FiniteFloat(distance + speed * params.AvoidLookAheadTime);
            FlightProbeHit hit;
            const auto prediction = probe.SweepSphere(origin, params.BodyRadius, direction, lookAhead, hit);
            if (prediction == EFlightProbeResult::Failed)
            {
                return prediction;
            }
            if (prediction == EFlightProbeResult::Hit)
            {
                const auto normal = Steering::SafeNormalize(hit.Normal, {});
                const double fraction = 1.0 - std::clamp<double>(FiniteOrZero(hit.Distance) / static_cast<double>(lookAhead), 0.0, 1.0);
                const double push = static_cast<double>(params.MaxAcceleration) * dt * fraction;
                const double inward = std::min(0.0, Dot(velocity, normal));
                const auto avoided = Steering::ClampLength(Offset(velocity, normal, push - inward), params.MaxSpeed);
                end = CruiseEndpoint(origin, avoided, dt, terrain, params);
                distance = SweepDirection(origin, end, direction);
            }

            if (distance == 0.0)
            {
                return prediction;
            }
            FlightProbeHit contact;
            const auto result = probe.SweepSphere(origin, params.BodyRadius, direction,
                                                  FiniteFloat(distance + params.AvoidSkin), contact);
            if (result == EFlightProbeResult::Hit)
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
            }
            return result == EFlightProbeResult::NoHit ? prediction : result;
        }

        // 高度補正や止まり木への位置合わせも、この歩の始点から球が実際に通れる変位だけを採る。
        EFlightProbeResult SweepPath(const Math::Vector3& origin, const Math::Vector3& end, const FlightParams& params,
                                     const IFlightObstacleProbe& probe, float skin)
        {
            Math::Vector3 direction;
            const double distance = SweepDirection(origin, end, direction);
            const float reach = FiniteFloat(distance + skin);
            if (distance == 0.0 || reach <= 0.0f)
            {
                return EFlightProbeResult::NoHit;
            }
            FlightProbeHit hit;
            const auto result = probe.SweepSphere(origin, params.BodyRadius, direction, reach, hit);
            if (result == EFlightProbeResult::Hit && !hit.bStartPenetrating && FiniteOrZero(hit.Distance) >= reach)
            {
                return EFlightProbeResult::NoHit;
            }
            return result;
        }

        EFlightProbeResult SweepToPerch(const Math::Vector3& origin, const Math::Vector3& perch, const FlightParams& params,
                                        const IFlightObstacleProbe& probe, Math::Vector3& outLanding)
        {
            constexpr double kPerchContactTolerance = 1e-3;
            Math::Vector3 direction;
            const double distance = SweepDirection(origin, perch, direction);
            if (distance == 0.0)
            {
                outLanding = perch;
                return EFlightProbeResult::NoHit;
            }
            FlightProbeHit hit;
            const auto result = probe.SweepSphere(origin, params.BodyRadius, direction, FiniteFloat(distance), hit);
            outLanding = result == EFlightProbeResult::NoHit ? perch : origin;
            const double tolerance = std::min<double>({kPerchContactTolerance, params.BodyRadius, params.PerchArriveRadius});
            if (result == EFlightProbeResult::Hit && !hit.bStartPenetrating && hit.Distance >= distance - tolerance)
            {
                outLanding = Offset(origin, direction, std::clamp<double>(hit.Distance, 0.0, distance));
                return EFlightProbeResult::NoHit;
            }
            return result;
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
        const FlightState initialState = state;
        auto groundParams = clean;
        groundParams.MinAltitude = 0.0f;
        const bool perching = command.Kind == EFlightCommand::Perch;
        FlightCommand request = command;
        request.FlockVelocity = CleanComponents(command.FlockVelocity);
        if (perching)
        {
            request.PerchPosition = ConstrainHeight(CleanComponents(command.PerchPosition), terrain, groundParams);
        }
        const auto& perch = request.PerchPosition;
        const auto flyVelocity = CleanComponents(desiredVelocity);
        const auto initialMode = initialState.Mode;
        if (initialMode == EFlightMode::Perched)
        {
            state.Velocity = {};
            if (command.Kind == EFlightCommand::TakeOff ||
                (command.Kind == EFlightCommand::Fly && Distance(flyVelocity, {}) > 1e-3f) ||
                (perching && Distance(ConstrainHeight(origin, terrain, groundParams), perch) > clean.PerchArriveRadius))
            {
                state.Mode = EFlightMode::TakingOff;
            }
        }
        else if (initialMode == EFlightMode::Landing &&
                 (!perching || (perch != state.LandingPerchPosition && HorizontalDistance(origin, perch) > clean.LandingStartRadius)))
        {
            const auto band = SampleBand(origin.x, origin.z, terrain, clean);
            state.Mode = origin.y >= band.Min ? EFlightMode::Cruising : EFlightMode::TakingOff;
        }

        const auto& heightParams = state.Mode == EFlightMode::Cruising ? clean : groundParams;
        const auto constrainEnd = [&](const Math::Vector3& point)
        {
            float floor = std::numeric_limits<float>::lowest();
            if (state.Mode == EFlightMode::Landing &&
                (HorizontalDistance(origin, perch) > clean.PerchArriveRadius || HorizontalDistance(point, perch) > clean.PerchArriveRadius))
            {
                // 進入高度を下回って着陸へ移った場合は、上昇速度の範囲でその高さへ戻す。
                const double approachY = static_cast<double>(perch.y) + clean.LandingApproachHeight;
                const double climbY = origin.y + static_cast<double>(clean.MaxClimbRate) * dt;
                floor = FiniteFloat(std::min(approachY, climbY));
            }
            return ConstrainHeight(point, terrain, heightParams, floor);
        };

        bool obstacleHit = false;
        auto probeResult = EFlightProbeResult::NoHit;
        Math::Vector3 end;
        if (state.Mode == EFlightMode::Perched)
        {
            end = constrainEnd(origin);
            if (probe && end != origin)
            {
                probeResult = SweepPath(origin, end, clean, *probe, clean.AvoidSkin);
                if (probeResult == EFlightProbeResult::Hit)
                {
                    obstacleHit = true;
                    end = origin;
                }
            }
        }
        else
        {
            const auto desired = FlightRequest(state, clean, flyVelocity, request, terrain, dt);
            const float descentRate = state.Mode == EFlightMode::Landing ? clean.LandingDescentSpeed : clean.MaxDescentRate;
            auto velocity = Steering::ApplySteeringLimits(state.Velocity, desired, ToSteeringLimits(clean), dt,
                                                         Steering::SteeringPlane::Flight);
            velocity.y = std::clamp(velocity.y, -descentRate, clean.MaxClimbRate);
            end = constrainEnd(Offset(origin, velocity, dt));
            if (probe)
            {
                probeResult = AvoidObstacles(origin, velocity, heightParams, terrain, *probe, dt, end);
                obstacleHit = probeResult == EFlightProbeResult::Hit;
                if (obstacleHit)
                {
                    const auto corrected = constrainEnd(end);
                    if (end != corrected)
                    {
                        // 障害物を高度帯より優先し、補正先が塞がれていれば掃引で届いた終点を保つ。
                        probeResult = SweepPath(origin, corrected, clean, *probe, clean.AvoidSkin);
                        if (probeResult == EFlightProbeResult::NoHit)
                        {
                            end = corrected;
                        }
                    }
                }
            }
        }

        if (probeResult != EFlightProbeResult::Failed && state.Mode == initialMode)
        {
            if (initialMode == EFlightMode::Landing && Distance(end, perch) <= clean.PerchArriveRadius)
            {
                // 位置合わせは始点から止まり木までの全距離を掃引する。止まり木の手前で許容距離
                // （1 mm、球の半径、到着半径の最小値）以内に触れたら、接触位置で止まる。
                auto landing = perch;
                probeResult = probe ? SweepToPerch(origin, perch, clean, *probe, landing) : EFlightProbeResult::NoHit;
                if (probeResult == EFlightProbeResult::NoHit)
                {
                    end = landing;
                    state.Mode = EFlightMode::Perched;
                }
                else
                {
                    obstacleHit = true;
                }
            }
            else if (initialMode == EFlightMode::TakingOff || (initialMode == EFlightMode::Cruising && perching))
            {
                const auto band = SampleBand(end.x, end.z, terrain, clean);
                bool startLanding = false;
                if (perching)
                {
                    const double horizontal = HorizontalDistance(end, perch);
                    const double approachY = std::min<double>(band.Max, static_cast<double>(perch.y) + clean.LandingApproachHeight);
                    // 近い止まり木へ飛び移るときも、真上か進入高度へ達するまでは離陸の上昇を続ける。
                    startLanding = horizontal <= clean.LandingStartRadius &&
                                   (initialMode == EFlightMode::Cruising || end.y >= approachY ||
                                    (horizontal <= clean.PerchArriveRadius && end.y >= perch.y));
                }
                if (startLanding)
                {
                    state.Mode = EFlightMode::Landing;
                }
                else if (initialMode == EFlightMode::TakingOff && end.y >= band.Min)
                {
                    state.Mode = EFlightMode::Cruising;
                }
            }
        }
        if (probeResult == EFlightProbeResult::Failed)
        {
            state = initialState;
            return {origin, {}, FlightRotation(state.Heading, state.Bank), state.Bank, state.Mode, false, true};
        }
        if (state.Mode == EFlightMode::Landing)
        {
            state.LandingPerchPosition = perch;
        }
        state.Position = end;
        const Math::Vector3 movedVelocity{FiniteFloat((static_cast<double>(end.x) - origin.x) / dt),
                                          FiniteFloat((static_cast<double>(end.y) - origin.y) / dt),
                                          FiniteFloat((static_cast<double>(end.z) - origin.z) / dt)};
        state.Velocity = state.Mode == EFlightMode::Perched ? Math::Vector3{} : movedVelocity;
        UpdateAttitude(state, clean, dt);
        return {end, movedVelocity, FlightRotation(state.Heading, state.Bank), state.Bank, state.Mode, obstacleHit};
    }
}
