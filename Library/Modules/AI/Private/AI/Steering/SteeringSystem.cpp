// 固定ステップごとに個体の移動要求と周囲の状況から操舵速度を決める。
#include "AI/Steering/SteeringSystem.h"

#include "AI/Archetype/SteeringArchetype.h"
#include "AI/Flight/FlightPerchComponent.h"
#include "AI/Flight/SceneQueryFlightProbe.h"
#include "AI/Motor/AnimalMotor.h"
#include "AI/Navigation/INavigationService.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Physics/CharacterBodyComponent.h"
#include "Physics/RigidBodyComponent.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    using namespace Steering;

    namespace
    {
        const NavAgentProfile& FindSteeringProfile(const INavigationService& nav, const SteeringAgentComponent& agent,
                                                   const NavAgentProfile& fallback)
        {
            const auto* profile = nav.FindProfile(agent.getNavProfileName()->c_str());
            if (!profile)
            {
                profile = nav.FindProfile("Medium");
            }
            return profile ? *profile : fallback;
        }

        Flight::FlightParams ResolveFlightParams(const SteeringAgentComponent& agent, const SteeringArchetype* archetype)
        {
            if (archetype && archetype->bHasFlight)
            {
                return archetype->Flight;
            }
            const auto& rates = *agent.getTurnRateBySpeed();
            return {.MaxSpeed = *agent.getMaxSpeed(), .MaxAcceleration = *agent.getMaxAcceleration(),
                    .TurnRateBySpeed = {rates.x, rates.y, rates.z, rates.w}};
        }

        bool ReadColliderSphere(const Physics::RigidBodyComponent* body, const Math::Transform& transform,
                                Math::Vector3& center, float& radius)
        {
            return body && !body->IsPendingDestroy() && body->GetBodyHandle().IsValid() &&
                   body->GetColliderWorldSphere(transform, center, radius);
        }

        // 戻り値は球の取得元を示す。物理の球を取得できない個体も、原点と飛行設定から掃引球を決める。
        bool ResolveFlightSphere(const Physics::RigidBodyComponent* body, const Math::Transform& transform, float bodyRadius,
                                 Math::Vector3& center, float& radius)
        {
            if (ReadColliderSphere(body, transform, center, radius))
            {
                return true;
            }

            center = transform.position;
            radius = bodyRadius;
            const auto& scale = transform.scale;
            if (std::isfinite(scale.x) && std::isfinite(scale.y) && std::isfinite(scale.z))
            {
                radius *= std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)});
            }
            return false;
        }

        bool ReadTarget(const Core::Entity& owner, const SteeringRequest& request, SteeringKinematics& target)
        {
            const auto handle = request.TargetEntity;
            if (!handle.IsValid() || !owner.GetWorld())
            {
                return false;
            }
            const auto* entity = owner.GetWorld()->ResolveEntityHandle(handle);
            if (!entity || entity->IsPendingDestroy())
            {
                return false;
            }
            target.Position = entity->GetWorldTransform().position;
            if (request.Kind == ESteeringRequest::Perch)
            {
                if (const auto* perch = entity->GetComponent<FlightPerchComponent>(); perch && !perch->IsPendingDestroy())
                {
                    target.Position = perch->GetPerchWorldPosition();
                }
                return true;
            }
            if (const auto* agent = entity->GetComponent<SteeringAgentComponent>())
            {
                target.Velocity = SteeringSystem::CanSteer(*agent) ? agent->GetSteeringVelocity() : Math::Vector3{};
            }
            else if (const auto* body = entity->GetComponent<Physics::CharacterBodyComponent>();
                     body && !body->IsPendingDestroy())
            {
                target.Velocity = body->GetState().Velocity;
            }
            return true;
        }

        void AddNavigationDanger(ContextMaps& maps, const SteeringKinematics& self,
                                 const INavigationService& nav, const NavAgentProfile& profile)
        {
            if (!nav.IsWalkable(self.Position, profile))
            {
                return;
            }
            const float lookDistance = std::clamp(PlanarLength(self.Velocity) + 1.5f, 2.0f, 6.0f);
            float clearance[kContextDirectionCount];
            for (uint32_t i = 0; i < kContextDirectionCount; ++i)
            {
                const auto end = self.Position + ContextDirection(i) * lookDistance;
                const auto hit = nav.NavRaycast(self.Position, end, profile);
                clearance[i] = hit.bHit ? hit.Fraction * lookDistance : lookDistance;
            }
            AddDangerFromClearance(maps, clearance, lookDistance);
        }
    }

    bool SteeringSystem::CanSteer(const SteeringAgentComponent& agent)
    {
        const auto* owner = agent.GetOwner();
        return owner && owner->IsActiveInHierarchy() && owner->IsTickEnabled() &&
               agent.IsActive() && agent.IsTickEnabled() && !agent.IsPendingDestroy();
    }

    void SteeringSystem::RegisterAgent(SteeringAgentComponent& agent)
    {
        if (!agent.GetOwner())
        {
            return;
        }
        for (const auto& record : m_Records)
        {
            if (record.Agent == &agent)
            {
                return;
            }
        }
        auto& record = m_Records.emplace_back();
        record.Agent = &agent;
        agent.m_bRegistered = true;
    }

    void SteeringSystem::UnregisterAgent(SteeringAgentComponent& agent, INavigationService& nav)
    {
        const auto it = std::find_if(m_Records.begin(), m_Records.end(), [&agent](const AgentRecord& record)
        {
            return record.Agent == &agent;
        });
        if (it != m_Records.end())
        {
            if (it->Path.IsValid())
            {
                nav.ReleasePath(it->Path);
            }
            m_Records.erase(it);
        }
        agent.m_bRegistered = false;
    }

    SteeringAgentComponent* SteeringSystem::ResolveAgent(size_t index, const Core::World& world)
    {
        auto* agent = m_Records[index].Agent;
        const auto* owner = agent ? agent->GetOwner() : nullptr;
        // 運動の層や ReadTarget と同じく、各 Entity の操舵は先頭の SteeringAgentComponent が受け持つ。
        return owner && owner->GetWorld() == &world && owner->GetComponent<SteeringAgentComponent>() == agent ? agent : nullptr;
    }

    void SteeringSystem::Reset(INavigationService& nav, const Core::World* world)
    {
        for (const auto& record : m_Records)
        {
            if (record.Path.IsValid())
            {
                nav.ReleasePath(record.Path);
            }
            if (auto* agent = record.Agent)
            {
                if (agent->m_Motor)
                {
                    agent->m_Motor->Detach(agent->GetOwner(), world);
                }
                agent->m_bRegistered = false;
            }
        }
        m_Records.clear();
        m_NeighborEntities.clear();
        m_NeighborObjectIds.clear();
        m_Inputs.clear();
        m_Positions.Clear();
        m_Velocities.Clear();
        m_Dimensions.clear();
        m_Flocks.clear();
        m_Results.clear();
        m_NeighborHash.Clear();
    }

    SteeringSystem::StepAgents SteeringSystem::BeginStep(INavigationService& nav, const Core::World& world)
    {
        const NavAgentProfile fallback{};
        StepAgents stepAgents;
        stepAgents.reserve(m_Records.size());
        for (size_t i = 0; i < m_Records.size(); ++i)
        {
            auto* agent = ResolveAgent(i, world);
            stepAgents.push_back(agent);
            if (!agent || !CanSteer(*agent))
            {
                continue;
            }
            const bool flying = agent->Dimension.Get() == ESteeringDimension::Flight;
            if (!flying)
            {
                agent->EnsureMotorBinding();
            }
            else if (agent->m_Motor && agent->m_Motor->IsBound())
            {
                agent->m_Motor->Detach(agent->GetOwner(), &world);
            }
            auto& record = m_Records[i];
            const auto& request = agent->GetRequest();
            if (record.Revision == request.Revision && record.bFlying == flying && !record.bRepath)
            {
                continue;
            }
            if (record.Path.IsValid())
            {
                nav.CancelPath(record.Path);
                nav.ReleasePath(record.Path);
            }
            // 要求固有の経路と目標を破棄しても、飛行中の姿勢・速度・徘徊の乱数は次の要求へ引き継ぐ。
            const auto flight = flying ? record.Flight : Flight::FlightState{};
            record = AgentRecord{.Agent = agent, .Revision = request.Revision, .bFlying = flying, .Flight = flight,
                                 .FlightCenterVelocity = flying ? record.FlightCenterVelocity : Math::Vector3{},
                                 .KinematicBody = flying ? record.KinematicBody : Core::Scene::BodyHandle{},
#if NORVES_ENABLE_LOGGING
                                 .ConsecutiveFlightWaitSteps = record.ConsecutiveFlightWaitSteps,
                                 .bWarnedFlightWait = record.bWarnedFlightWait,
                                 .bWarnedCharacterBody = record.bWarnedCharacterBody,
#endif
            };
            if (request.Kind == ESteeringRequest::Wander)
            {
                InitializeWander(record.Wander, agent->WanderSeed.Get());
            }
            if (flying && request.Kind == ESteeringRequest::Perch && !request.TargetEntity.IsValid())
            {
                ResolveRequestedPerch(record, *agent);
            }
            if (!flying && request.Kind == ESteeringRequest::MoveTo)
            {
                const auto start = agent->GetOwner()->GetWorldTransform().position;
                record.Path = nav.RequestPath(start, request.TargetPosition, FindSteeringProfile(nav, *agent, fallback));
            }
        }
        return stepAgents;
    }

    void SteeringSystem::VectorColumns::Clear()
    {
        X.clear();
        Y.clear();
        Z.clear();
    }

    void SteeringSystem::VectorColumns::Append(const Math::Vector3& value)
    {
        X.push_back(value.x);
        Y.push_back(value.y);
        Z.push_back(value.z);
    }

    void SteeringSystem::ResolveRequestedPerch(AgentRecord& record, const SteeringAgentComponent& agent) const
    {
        const auto& request = agent.GetRequest();
        if (!request.bPerchNearest)
        {
            record.PerchPosition = request.TargetPosition;
            record.bHasPerch = true;
            return;
        }
        const auto* archetype = m_Archetypes.Find(agent.ArchetypePath.Get());
        if (!archetype)
        {
            return;
        }
        const auto& owner = *agent.GetOwner();
        const auto& transform = owner.GetWorldTransform();
        Math::Vector3 center;
        float radius;
        const auto start = ReadColliderSphere(owner.GetComponent<Physics::RigidBodyComponent>(), transform, center, radius)
                               ? center : transform.position;
        double bestDistanceSquared = 0.0;
        for (const auto& perch : archetype->Perches)
        {
            const double dx = static_cast<double>(perch.x) - start.x;
            const double dy = static_cast<double>(perch.y) - start.y;
            const double dz = static_cast<double>(perch.z) - start.z;
            const double distanceSquared = dx * dx + dy * dy + dz * dz;
            if (!record.bHasPerch || distanceSquared < bestDistanceSquared)
            {
                bestDistanceSquared = distanceSquared;
                record.PerchPosition = perch;
                record.bHasPerch = true;
            }
        }
    }

    void SteeringSystem::Gather(const StepAgents& stepAgents)
    {
        m_Inputs.clear();
        m_Positions.Clear();
        m_Velocities.Clear();
        m_Dimensions.clear();
        m_Flocks.clear();
        m_NeighborEntities.clear();
        m_NeighborObjectIds.clear();
        for (size_t i = 0; i < stepAgents.size(); ++i)
        {
            auto* agent = stepAgents[i];
            if (!agent)
            {
                m_Records[i].FlightCenterVelocity = {};
                continue;
            }
            if (!CanSteer(*agent))
            {
                m_Records[i].FlightCenterVelocity = {};
                agent->SetSteeringVelocity(Math::Vector3{});
                continue;
            }
            auto& input = m_Inputs.emplace_back();
            input.RecordIndex = i;
            if (agent->Dimension.Get() == ESteeringDimension::Flight)
            {
                for (auto* parent = agent->GetOwner()->GetParentEntity(); parent; parent = parent->GetParentEntity())
                {
                    ++input.FlightDepth;
                }
            }
        }
        // 親子がともに飛ぶ場合も、歩の開始姿勢から解いて親の新しい姿勢を先に反映する。
        const auto parentFirst = [](const StepInput& a, const StepInput& b)
        {
            return a.FlightDepth == b.FlightDepth ? a.RecordIndex < b.RecordIndex : a.FlightDepth < b.FlightDepth;
        };
        if (!std::is_sorted(m_Inputs.begin(), m_Inputs.end(), parentFirst))
        {
            std::sort(m_Inputs.begin(), m_Inputs.end(), parentFirst);
        }
        for (auto& input : m_Inputs)
        {
            const auto* agent = stepAgents[input.RecordIndex];
            const auto& owner = *agent->GetOwner();
            input.StartTransform = owner.GetWorldTransform();
            m_NeighborEntities.push_back(owner.GetEntityHandle());
            m_NeighborObjectIds.push_back(owner.GetObjectId());
            const auto dimension = agent->Dimension.Get();
            const auto& record = m_Records[input.RecordIndex];
            m_Velocities.Append(dimension == ESteeringDimension::Flight && record.Flight.bInitialized
                                    ? record.FlightCenterVelocity : agent->GetSteeringVelocity());
            m_Dimensions.push_back(dimension);
            const auto* archetype = m_Archetypes.Find(agent->ArchetypePath.Get());
            const auto* flock = agent->GetFlockOverride();
            if (!flock && archetype && archetype->bHasFlock)
            {
                flock = &archetype->Flock;
            }
            m_Flocks.push_back(SanitizeFlockSettings(flock ? *flock : FlockSettings{}));
            if (dimension == ESteeringDimension::Flight)
            {
                input.FlightParams = ResolveFlightParams(*agent, archetype);
                input.bFlightSphereFromCollider = ResolveFlightSphere(owner.GetComponent<Physics::RigidBodyComponent>(),
                    input.StartTransform, input.FlightParams.BodyRadius, input.FlightCenter, input.FlightRadius);
                m_Positions.Append(input.FlightCenter);
            }
            else
            {
                m_Positions.Append(input.StartTransform.position);
            }
            input.bHasTarget = ReadTarget(owner, agent->GetRequest(), input.Target);
        }
    }

    void SteeringSystem::GatherNeighbors(uint32_t index, float radius, NeighborScratch& scratch) const
    {
        m_NeighborHash.QueryRadius(m_Positions.X[index], m_Positions.Z[index], radius, scratch.Indices, index);
        scratch.Positions.clear();
        scratch.Velocities.clear();
        scratch.Ids.clear();
        const auto dimension = m_Dimensions[index];
        if (dimension == ESteeringDimension::Flight)
        {
            // 群れの加算順を、変わり得る登録順から切り離す。
            std::sort(scratch.Indices.begin(), scratch.Indices.end(), [this](uint32_t a, uint32_t b)
            {
                return m_NeighborObjectIds[a] < m_NeighborObjectIds[b];
            });
        }
        for (uint32_t neighbor : scratch.Indices)
        {
            if (m_Dimensions[neighbor] != dimension)
            {
                continue;
            }
            if (dimension == ESteeringDimension::Flight)
            {
                const double dy = static_cast<double>(m_Positions.Y[neighbor]) - m_Positions.Y[index];
                if (!(std::abs(dy) <= m_Flocks[index].HeightBand))
                {
                    continue;
                }
            }
            scratch.Positions.push_back(m_Positions.Get(neighbor));
            scratch.Velocities.push_back(m_Velocities.Get(neighbor));
            scratch.Ids.push_back(m_NeighborObjectIds[neighbor]);
        }
    }

    Math::Vector3 SteeringSystem::FollowPath(AgentRecord& record, const SteeringRequest& request,
                                             const SteeringKinematics& self, const SteeringLimits& limits,
                                             SteeringPlane plane, const INavigationService& nav, const NavAgentProfile& profile)
    {
        const auto status = nav.GetPathStatus(record.Path);
        if (status != ENavPathStatus::Succeeded && status != ENavPathStatus::Partial)
        {
            return {};
        }
        if (nav.IsPathStale(record.Path))
        {
            record.bRepath = true;
            return {};
        }
        if (!record.bPolylinePrepared)
        {
            nav.BuildPathPolyline(record.Path, record.Polyline);
            record.bPolylinePrepared = true;
        }
        if (record.Polyline.IsEmpty())
        {
            return {};
        }
        PathFollowParams params;
        params.Arrive.StopRadius = request.StopRadius;
        if (!record.bPathFinished)
        {
            const auto velocity = PathFollow(self, record.Polyline, limits, params, record.PathFollow, plane);
            record.bPathFinished = IsPathFollowFinished(self, record.Polyline, record.PathFollow, params.Arrive);
            if (!record.bPathFinished)
            {
                return velocity;
            }

            const auto& end = record.Polyline.GetPoints().back();
            record.PathEndTarget = end;
            if (status == ENavPathStatus::Succeeded &&
                (std::hypot(end.x - request.TargetPosition.x, end.z - request.TargetPosition.z) <= 1e-3f ||
                 !nav.NavRaycast(end, request.TargetPosition, profile).bHit))
            {
                record.PathEndTarget = request.TargetPosition;
            }
        }
        record.LastTarget = record.PathEndTarget;
        return Arrive(self, record.PathEndTarget, limits, params.Arrive, plane);
    }

    Math::Vector3 SteeringSystem::SolveRequest(AgentRecord& record, const SteeringRequest& request, const StepInput& input,
                                               const SteeringKinematics& self, const SteeringLimits& limits,
                                               SteeringPlane plane, float dt, const INavigationService& nav,
                                               const NavAgentProfile& profile, const INavTerrainSource& terrain)
    {
        if (request.Kind == ESteeringRequest::Perch && request.TargetEntity.IsValid())
        {
            record.bHasPerch = input.bHasTarget;
            record.PerchPosition = input.Target.Position;
        }
        const bool hasDestination = request.Kind == ESteeringRequest::Arrive || request.Kind == ESteeringRequest::MoveTo;
        record.bHasLastTarget = hasDestination || input.bHasTarget;
        record.LastTarget = hasDestination ? request.TargetPosition : input.Target.Position;
        if (request.TargetEntity.IsValid() && !input.bHasTarget)
        {
            return {};
        }

        if (plane == SteeringPlane::Flight && hasDestination)
        {
            return Flight::FlightArrive(self, request.TargetPosition, request.StopRadius, input.FlightParams, terrain);
        }

        switch (request.Kind)
        {
        case ESteeringRequest::Idle:
            return {};
        case ESteeringRequest::Arrive:
            return Arrive(self, request.TargetPosition, limits, {.StopRadius = request.StopRadius}, plane);
        case ESteeringRequest::MoveTo:
            return FollowPath(record, request, self, limits, plane, nav, profile);
        case ESteeringRequest::Pursue:
            return Pursue(self, input.Target, limits, {}, {}, plane);
        case ESteeringRequest::Flee:
            return Flee(self, input.Target.Position, limits, plane);
        case ESteeringRequest::KeepDistance:
            return KeepDistance(self, input.Target, limits, {request.MinDistance, request.MaxDistance},
                                record.KeepDistance, plane);
        case ESteeringRequest::Wander:
            return Wander(self, limits, {}, record.Wander, dt, plane);
        case ESteeringRequest::FollowTrail:
            RecordTrail(record.Trail, input.Target.Position, dt);
            return FollowTrail(self, record.Trail, limits, {.FollowDistance = request.FollowDistance}, plane);
        case ESteeringRequest::Perch:
        case ESteeringRequest::TakeOff:
            // 離着陸の速度は StepFlight が決める。
            return {};
        }
        return {};
    }

    void SteeringSystem::Solve(uint32_t index, float dt, const INavigationService& nav,
                               const SteeringAgentComponent& agent, NeighborScratch& scratch, const INavTerrainSource& terrain)
    {
        const auto& input = m_Inputs[index];
        auto& record = m_Records[input.RecordIndex];
        const auto plane = m_Dimensions[index] == ESteeringDimension::Flight ? SteeringPlane::Flight : SteeringPlane::Ground;
        const auto& rates = agent.TurnRateBySpeed.Get();
        const auto limits = plane == SteeringPlane::Flight ? Flight::ToSteeringLimits(input.FlightParams) :
            SanitizeLimits({agent.MaxSpeed.Get(), agent.MaxAcceleration.Get(), {rates.x, rates.y, rates.z, rates.w}});
        const SteeringKinematics self{m_Positions.Get(index), m_Velocities.Get(index)};
        const NavAgentProfile fallback{};
        const auto& profile = FindSteeringProfile(nav, agent, fallback);
        const auto primary = SolveRequest(record, agent.GetRequest(), input, self, limits, plane, dt, nav, profile, terrain);
        const auto& flock = m_Flocks[index];
        const float defaultRadius = plane == SteeringPlane::Ground ? (std::max)(1.0f, 2.0f * profile.Radius) : kDefaultFlightFlockRadius;
        const float radius = flock.Radius > 0.0f ? flock.Radius : defaultRadius;
        GatherNeighbors(index, radius, scratch);
        const auto separation = Separation(self, scratch.Positions, radius, limits, plane, scratch.Ids, m_NeighborObjectIds[index]);
        WeightedVelocity items[4] = {{primary, 1.0f}, {separation, flock.SeparationWeight}};
        size_t itemCount = 2;
        if (flock.AlignmentWeight > 0.0f)
        {
            items[itemCount++] = {Alignment(self, scratch.Velocities, limits, plane), flock.AlignmentWeight};
        }
        if (flock.CohesionWeight > 0.0f)
        {
            items[itemCount++] = {Cohesion(self, scratch.Positions, limits, ArriveParams{}, plane), flock.CohesionWeight};
        }
        const Core::Container::Span<const WeightedVelocity> velocities{items, itemCount};
        if (plane == SteeringPlane::Flight)
        {
            record.DesiredVelocity = primary;
            record.FlockVelocity = CombineWeighted(velocities.subspan(1), limits, plane);
            return;
        }

        record.FlockVelocity = {};
        auto desired = CombineWeighted(velocities, limits, plane);
        ContextMaps maps;
        AddInterest(maps, desired, limits.MaxSpeed);
        AddNavigationDanger(maps, self, nav, profile);
        constexpr float neighborRadius = 1.5f;
        GatherNeighbors(index, neighborRadius, scratch);
        AddDangerFromNeighbors(maps, self.Position, scratch.Positions, neighborRadius);
        desired = ResolveContext(maps, desired, limits.MaxSpeed, {}).Velocity;
        m_Results[index] = ApplySteeringLimits(self.Velocity, desired, limits, dt, plane);
        record.DesiredVelocity = desired;
    }

    void SteeringSystem::AdvanceFlight(AgentRecord& record, SteeringAgentComponent& agent, const StepInput& input,
                                       const INavTerrainSource& terrain, Flight::SceneQueryFlightProbe& probe, float dt)
    {
        auto& owner = *agent.GetOwner();
        auto* body = owner.GetComponent<Physics::RigidBodyComponent>();
        const bool hasBody = body && !body->IsPendingDestroy() && body->GetBodyHandle().IsValid();
        if (hasBody)
        {
            const auto bodyHandle = body->GetBodyHandle();
            if (bodyHandle != record.KinematicBody &&
                (body->GetBodyType() == Physics::EPhysicsBodyType::Kinematic ||
                 body->SetBodyType(Physics::EPhysicsBodyType::Kinematic) == Physics::EPhysicsResult::Success))
            {
                record.KinematicBody = bodyHandle;
            }
        }
#if NORVES_ENABLE_LOGGING
        if (!record.bWarnedCharacterBody && owner.GetComponent<Physics::CharacterBodyComponent>())
        {
            NORVES_LOG_WARNING("AI", "飛行個体に CharacterBodyComponent があり、飛行と物理の両方が位置を更新する可能性があります。");
            record.bWarnedCharacterBody = true;
        }
#endif
        const auto& transform = input.StartTransform;
        auto params = input.FlightParams;
        params.BodyRadius = input.FlightRadius;
        auto& state = record.Flight;
        if (!state.bInitialized)
        {
            const auto forward = transform.rotation * Math::Vector3::Forward;
            const float heading = std::atan2(forward.x, forward.z);
            Flight::InitializeFlightState(state, input.FlightCenter, agent.GetSteeringVelocity(), heading,
                                          agent.WanderSeed.Get(), terrain, params);
        }
        else
        {
            state.Position = input.FlightCenter;
        }

        const auto keepStartTransform = [&]()
        {
            owner.SetWorldTransform(transform);
            record.FlightCenterVelocity = {};
            agent.SetSteeringVelocity({});
            agent.SetFlightStatus(static_cast<ESteeringFlightMode>(state.Mode), state.Bank);
        };

        // 登録済みの剛体は、物理がこの歩の開始位置を控えたときだけ動かす。
        if (body && body->GetBodyHandle().IsValid() && !body->HasStepStartPosition())
        {
#if NORVES_ENABLE_LOGGING
            ++record.ConsecutiveFlightWaitSteps;
            if (record.ConsecutiveFlightWaitSteps == 3 && !record.bWarnedFlightWait)
            {
                NORVES_LOG_WARNING("AI", "物理が飛行個体の剛体の開始位置を3歩続けて記録できず、飛行を止めて待っています。"
                                         "コライダーの有無と有効状態、形状が未設定または高さ場かどうか、剛体の有効状態を確認してください。");
                record.bWarnedFlightWait = true;
            }
#endif
            keepStartTransform();
            return;
        }

#if NORVES_ENABLE_LOGGING
        record.ConsecutiveFlightWaitSteps = 0;
#endif
        Flight::FlightCommand command;
        command.FlockVelocity = record.FlockVelocity;
        switch (agent.GetRequest().Kind)
        {
        case ESteeringRequest::Perch:
            command.Kind = record.bHasPerch ? Flight::EFlightCommand::Perch : Flight::EFlightCommand::Hold;
            command.PerchPosition = record.PerchPosition;
            break;
        case ESteeringRequest::TakeOff:
            command.Kind = Flight::EFlightCommand::TakeOff;
            break;
        case ESteeringRequest::Idle:
            command.Kind = Flight::EFlightCommand::Hold;
            break;
        case ESteeringRequest::Wander:
            command.bVerticalWander = true;
            break;
        default:
            break;
        }
        probe.SetIgnoreEntity(owner.GetEntityHandle());
        // 飛行は掃引球の中心を動かし、新しい姿勢での中心のずれを引いて所有者の原点に戻す。
        const auto before = state;
        const auto result = Flight::StepFlight(state, params, record.DesiredVelocity, command, terrain, &probe, dt);
        if (result.bProbeFailed)
        {
            keepStartTransform();
            return;
        }

        Math::Vector3 offset{};
        if (input.bFlightSphereFromCollider)
        {
            float radius;
            if (!ReadColliderSphere(owner.GetComponent<Physics::RigidBodyComponent>(), {{}, result.Rotation, transform.scale}, offset, radius))
            {
                state = before;
                keepStartTransform();
                return;
            }
        }
        const auto origin = result.Position - offset;
        owner.SetWorldTransform({origin, result.Rotation, transform.scale});
        const auto velocityComponent = [dt](float end, float start)
        {
            const float velocity = static_cast<float>((static_cast<double>(end) - start) / dt);
            return std::isfinite(velocity) ? velocity : 0.0f;
        };
        record.FlightCenterVelocity = result.Velocity;
        agent.SetSteeringVelocity({velocityComponent(origin.x, transform.position.x), velocityComponent(origin.y, transform.position.y),
                                   velocityComponent(origin.z, transform.position.z)});
        agent.SetFlightStatus(static_cast<ESteeringFlightMode>(result.Mode), result.Bank);
    }

    void SteeringSystem::Compute(float dt, const INavigationService& nav, const StepAgents& stepAgents,
                                 const INavTerrainSource& terrain, Flight::SceneQueryFlightProbe& probe)
    {
        if (!std::isfinite(dt) || dt <= 0.0f)
        {
            return;
        }
        Gather(stepAgents);
        m_NeighborHash.Build(m_Positions.X, m_Positions.Z);
        m_Results.resize(m_Inputs.size());
        NeighborScratch scratch;
        for (uint32_t i = 0; i < m_Inputs.size(); ++i)
        {
            Solve(i, dt, nav, *stepAgents[m_Inputs[i].RecordIndex], scratch, terrain);
        }
        for (size_t i = 0; i < m_Inputs.size(); ++i)
        {
            const auto& input = m_Inputs[i];
            auto& agent = *stepAgents[input.RecordIndex];
            if (m_Dimensions[i] == ESteeringDimension::Flight)
            {
                AdvanceFlight(m_Records[input.RecordIndex], agent, input, terrain, probe, dt);
            }
            else
            {
                agent.SetSteeringVelocity(m_Results[i]);
            }
        }
    }
}
