// 直線、半円、障害物のある折れ線で、信頼の異なる二体の追従と停止を判定する。
#include "AIFollowSmokeMode.h"

#include "AI/Behavior/AnimalBrainComponent.h"
#include "AI/IAIModule.h"
#include "AI/Navigation/NavGridBaker.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Component/CameraComponent.h"
#include "Component/DirectionalLightComponent.h"
#include "Component/MeshComponent.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeContext.h"
#include "GameMode/GameModeScope.h"
#include "Logging/LogMacros.h"
#include "Math/QuaternionUtils.h"
#include "Physics/CharacterBodyComponent.h"
#include "Physics/ColliderComponent.h"
#include "Physics/RigidBodyComponent.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Resource/MeshResource.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::Rendering;
    namespace AI = NorvesLib::Modules::AI;
    namespace P = NorvesLib::Modules::Physics;
    namespace M = NorvesLib::Math;

    namespace
    {
        struct Box
        {
            M::Vector3 Center;
            M::Vector3 HalfExtent;
        };

        using Stage = FollowSmokeStage;
        constexpr MeshDataHandle BoxMesh{"AIFollowSmoke.Box"_id.GetHash()};
        constexpr const char* SegmentNames[] = {"straight", "curve", "obstacles"};
        constexpr double LeaderSpeed = 2.0;
        constexpr double StraightLength = 40.0;
        constexpr double TurnRadius = 12.0;
        constexpr double StopDuration = 6.0;
        const Box Floor{{64, -.5f, 64}, {50, .5f, 50}};
        const M::Vector3 Start{44, 0, 52};
        const M::Vector3 TurnStart = Start + M::Vector3::UnitX * StraightLength;
        const M::Vector3 ReturnPath[] = {
            TurnStart + M::Vector3::UnitZ * (2 * TurnRadius),
            {76, 0, 81}, {66, 0, 71}, {56, 0, 81}, {46, 0, 71}, {36, 0, 76}
        };

        // 各折れ角の内側に置く。道と箱の最短距離は 3 / √2 m で、折れ角を直線で省くと箱に当たる。
        const Box Obstacles[] = {
            {{76, 1, 75.5f}, {1, 1, 1.5f}},
            {{66, 1, 76.5f}, {1, 1, 1.5f}},
            {{56, 1, 75.5f}, {1, 1, 1.5f}},
            {{46, 1, 76.5f}, {1, 1, 1.5f}}
        };

        // 位置は物理の固定ステップでしか変わらないため、数 Tick をまとめた窓で速さを測る。
        constexpr double SpeedWindowSeconds = 0.25;

        // 判定値は要件の案にある仮の値で、実測などの根拠はない。
        constexpr double LoadDeadline = 2.0;
        constexpr double TimeoutSeconds = 150.0;
        constexpr double WarmupSeconds = 5.0;
        constexpr float LowMinDistance = 10.0f;
        constexpr float LowMaxDistance = 16.0f;
        constexpr float HighMinDistance = 2.0f;
        constexpr float HighMaxDistance = 4.0f;
        constexpr double RequiredFraction = 0.8;
        constexpr float StopSpeed = 0.2f;
        constexpr double StopDeadline = 3.0;
        constexpr float MaxRestSpeed = 0.3f;

        MaterialHandle CreateMaterial(GameModeContext& ctx, const M::Vector3& color)
        {
            MaterialCreateData info;
            info.DebugName = "AIFollowSmoke";
            info.BaseColor[0] = color.x;
            info.BaseColor[1] = color.y;
            info.BaseColor[2] = color.z;
            info.Metallic = 0;
            info.Roughness = .8f;
            info.bTwoSided = true;
            const auto material = ctx.RenderResourcesRef.Materials().Create(info);
            if (material.IsValid())
                ctx.ScopeRef.TrackMaterial(material);
            return material;
        }

        // 表示用の子だけを拡縮し、親の物理形状にはメートル単位の寸法を渡す。
        bool AttachBoxVisual(GameModeContext& ctx, Entity* owner, MaterialHandle material,
                             const M::Vector3& halfExtent, const M::Vector3& offset = {})
        {
            auto* visual = ctx.WorldRef.SpawnEntity<Entity>(owner);
            auto* mesh = ctx.WorldRef.CreateComponent<Component::MeshComponent>(visual);
            if (!mesh)
                return false;
            visual->SetLocalPosition(offset);
            visual->SetLocalScale(halfExtent * 2);
            mesh->SetMeshHandle(BoxMesh);
            mesh->SetMaterial(0, material);
            return true;
        }

        Entity* SpawnBox(GameModeContext& ctx, const Box& box, MaterialHandle material)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* collider = ctx.WorldRef.CreateComponent<P::ColliderComponent>(entity);
            if (!collider || collider->SetBox(box.HalfExtent) != P::EPhysicsResult::Success ||
                !AttachBoxVisual(ctx, entity, material, box.HalfExtent))
                return nullptr;
            entity->SetPosition(box.Center);
            return entity;
        }

        Entity* SpawnActor(GameModeContext& ctx, const M::Vector3& position, const M::Vector3& forward,
                           MaterialHandle material, float radius, float halfHeight)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            if (!entity)
                return nullptr;
            entity->SetPosition(position);
            entity->SetRotation(M::QuaternionUtils::LookRotation(forward, M::Vector3::UnitY));
            const M::Vector3 center{0, radius + halfHeight, 0};
            auto* collider = ctx.WorldRef.CreateComponent<P::ColliderComponent>(entity);
            auto* rigid = ctx.WorldRef.CreateComponent<P::RigidBodyComponent>(entity);
            if (!collider || collider->SetCapsule(radius, halfHeight) != P::EPhysicsResult::Success ||
                collider->SetLocalPose(M::Transform(center)) != P::EPhysicsResult::Success ||
                !rigid || rigid->SetBodyType(P::EPhysicsBodyType::Kinematic) != P::EPhysicsResult::Success ||
                !AttachBoxVisual(ctx, entity, material, {radius, center.y, .46f}, center))
                return nullptr;
            return entity;
        }

        bool CreateFollower(GameModeContext& ctx, EntityHandle leader, MaterialHandle material,
                            const M::Vector3& offset, const AI::AffinityValues& baseline, uint64_t& id)
        {
            auto* entity = SpawnActor(ctx, Start + offset, offset * -1, material, .32f, .13f);
            if (!entity)
                return false;
            // 操舵が固定ステップを購読できるよう、先に体を取り付ける。
            auto* body = ctx.WorldRef.CreateComponent<P::CharacterBodyComponent>(entity);
            if (!body || body->SetDriveMode(P::CharacterDriveMode::Fixed) != P::EPhysicsResult::Success)
                return false;
            auto* agent = ctx.WorldRef.CreateComponent<AI::SteeringAgentComponent>(entity);
            auto* perceiver = ctx.WorldRef.CreateComponent<AI::PerceiverComponent>(entity);
            auto* brain = ctx.WorldRef.CreateComponent<AI::AnimalBrainComponent>(entity);
            if (!agent || !agent->IsRegisteredToModule() || !perceiver || !perceiver->IsRegisteredToModule() ||
                !brain || !brain->IsRegisteredToModule())
                return false;
            agent->getDimension() = AI::ESteeringDimension::Ground;
            brain->getArchetypeName() = "Quadruped";
            if (!brain->SetTarget("Leader"_id, leader))
                return false;
            brain->SetAffinityBaseline(baseline);
            id = entity->GetObjectId();
            return true;
        }

        bool CreateView(GameModeContext& ctx)
        {
            auto* eye = ctx.ScopeRef.SpawnObject<Entity>();
            auto* sun = ctx.ScopeRef.SpawnObject<Entity>();
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(eye);
            auto* light = ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(sun);
            if (!camera || !light)
                return false;
            const M::Vector3 position{64, 52, 65};
            eye->SetPosition(position);
            eye->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3(0, -1, 0), M::Vector3::UnitZ));
            camera->SetActiveCamera(true);
            camera->SetFieldOfView(60);
            camera->SetAperture(16);
            camera->SetShutterSpeed(.01f);
            camera->SetISO(100);
            sun->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3(-.4f, -1, -.3f), M::Vector3::UnitY));
            light->SetIntensity(60000);
            ctx.WorldRef.UpdateWorldTransforms();
            CameraProxy proxy;
            if (!camera->BuildCameraProxy(proxy))
                return false;
            ctx.EngineRef.GetRenderWorld().SetMainCamera(proxy);
            return true;
        }

        bool BakeCourse(GameModeContext& ctx, AI::INavigationService& nav, MaterialHandle material)
        {
            AI::NavObstacleFootprint footprints[std::size(Obstacles)];
            for (size_t i = 0; i < std::size(Obstacles); ++i)
            {
                const auto& box = Obstacles[i];
                if (!SpawnBox(ctx, box, material))
                    return false;
                footprints[i] = {box.Center.x, box.Center.z, box.HalfExtent.x, box.HalfExtent.z, 0};
            }

            const auto& grid = nav.GetGrid();
            const auto floorMin = Floor.Center - Floor.HalfExtent;
            const auto floorMax = Floor.Center + Floor.HalfExtent;
            const auto first = grid.CellToTile(grid.WorldToCell(floorMin.x, floorMin.z));
            const auto last = grid.CellToTile(grid.WorldToCell(floorMax.x, floorMax.z));
            AI::NavBakeInput input;
            input.Grid = grid.GetDesc();
            input.StaticObstacles = footprints;
            for (int32_t z = first.Z; z <= last.Z; ++z)
            {
                for (int32_t x = first.X; x <= last.X; ++x)
                {
                    input.Tile = {x, z};
                    AI::NavTile tile;
                    if (grid.FindTile(input.Tile) || !AI::NavGridBaker::Bake(input, tile) ||
                        nav.LoadTile(std::move(tile)) != AI::ENavTileResult::Ok)
                        return false;
                    // 途中で準備に失敗しても、この場面で読み込んだ分だけを解放する。
                    ctx.ScopeRef.AddCleanup(GameModeCleanupPhase::AfterEntities, [coord = input.Tile]
                    {
                        if (auto* ai = AI::FindAIModule(Module::GetModuleRegistry()))
                            ai->GetNavigation().UnloadTile(coord);
                    });
                }
            }
            return true;
        }

        bool CreateScene(GameModeContext& ctx, AIFollowSmokeData& data, AI::INavigationService& nav)
        {
            auto box = MeshResource::CreateBox();
            if (!nav.FindProfile("Medium") || !box || !ctx.RenderResourcesRef.Meshes().Register(BoxMesh,
                    box->GetVertexData().data(), box->GetVertexData().size(), box->GetIndexData().data(), box->GetIndexCount()))
                return false;
            ctx.ScopeRef.TrackMesh(BoxMesh);

            const auto floor = CreateMaterial(ctx, {.27f, .36f, .29f});
            const auto obstacle = CreateMaterial(ctx, {.58f, .21f, .09f});
            const auto target = CreateMaterial(ctx, {.94f, .72f, .12f});
            const auto low = CreateMaterial(ctx, {.08f, .26f, .73f});
            const auto high = CreateMaterial(ctx, {.91f, .17f, .46f});
            if (!floor || !obstacle || !target || !low || !high || !SpawnBox(ctx, Floor, floor) ||
                !BakeCourse(ctx, nav, obstacle))
                return false;

            // カプセルの全高は直径と中心線の長さの和で 0.62 m。
            auto* leader = SpawnActor(ctx, Start, M::Vector3::UnitX, target, .3f, .01f);
            auto* emitter = ctx.WorldRef.CreateComponent<AI::StimulusEmitterComponent>(leader);
            if (!emitter || !emitter->IsRegisteredToModule())
                return false;
            data.LeaderId = leader->GetObjectId();
            const auto handle = ctx.WorldRef.GetEntityHandle(*leader);
            return handle.IsValid() &&
                   CreateFollower(ctx, handle, low, {-13, 0, 1.5f}, {0, .1f, .4f, 0}, data.LowId) &&
                   CreateFollower(ctx, handle, high, {-3, 0, -1.5f}, {1, 0, .5f, .5f}, data.HighId) &&
                   CreateView(ctx);
        }

        // 移動距離を道に沿って測り、終点を越える歩幅は終点で切る。
        bool MoveLeader(Entity& leader, uint32_t segment, double distance)
        {
            M::Vector3 position;
            M::Vector3 forward;
            bool atEnd = false;
            if (segment == 0)
            {
                atEnd = distance >= StraightLength;
                forward = M::Vector3::UnitX;
                position = atEnd ? TurnStart : Start + forward * static_cast<float>(distance);
            }
            else if (segment == 1)
            {
                // +X から左の +Z を経て -X へ向く。
                atEnd = distance >= std::numbers::pi * TurnRadius;
                const double angle = std::min(distance / TurnRadius, std::numbers::pi);
                const float sine = static_cast<float>(std::sin(angle));
                const float cosine = static_cast<float>(std::cos(angle));
                forward = {cosine, 0, sine};
                position = TurnStart + M::Vector3(sine, 0, 1 - cosine) * TurnRadius;
            }
            else
            {
                for (size_t i = 1; i < std::size(ReturnPath); ++i)
                {
                    const auto leg = ReturnPath[i] - ReturnPath[i - 1];
                    const float length = leg.Length();
                    forward = leg / length;
                    if (distance < length)
                    {
                        position = ReturnPath[i - 1] + forward * static_cast<float>(distance);
                        break;
                    }
                    distance -= length;
                    if (i + 1 == std::size(ReturnPath))
                    {
                        atEnd = true;
                        position = ReturnPath[i];
                    }
                }
            }
            leader.SetPosition(position);
            leader.SetRotation(M::QuaternionUtils::LookRotation(forward, M::Vector3::UnitY));
            return atEnd;
        }

        // 参照はこの Tick の間だけ借りる。
        struct Follower
        {
            M::Vector3 Position;
            AI::AnimalBrainComponent* Brain = nullptr;
            bool Ready = false;
        };

        bool ReadFollower(World& world, uint64_t id, Follower& follower)
        {
            auto* entity = world.FindEntityByObjectId(id);
            if (!entity)
                return false;
            auto* body = entity->GetComponent<P::CharacterBodyComponent>();
            auto* agent = entity->GetComponent<AI::SteeringAgentComponent>();
            auto* perceiver = entity->GetComponent<AI::PerceiverComponent>();
            follower.Brain = entity->GetComponent<AI::AnimalBrainComponent>();
            if (!body || !agent || !agent->IsRegisteredToModule() || !perceiver || !perceiver->IsRegisteredToModule() ||
                !follower.Brain || !follower.Brain->IsRegisteredToModule())
                return false;
            follower.Position = entity->GetPosition();
            follower.Ready = body->GetState().bReady && agent->IsMotorBound();
            return true;
        }

        void RecordFailure(AIFollowSmokeData& data, const char* reason)
        {
            // 距離と停止の不合格は最初の理由を残し、後続の区間も観測する。
            if (!data.FirstFailure)
            {
                data.FirstFailure = reason;
                data.FailedSegment = data.Segment;
            }
        }

        void Fail(GameModeContext& ctx, AIFollowSmokeData& data, const char* reason)
        {
            RecordFailure(data, reason);
            data.Stage = Stage::Finished;
            NORVES_LOG_ERROR("AIFollowSmoke", "AI_SMOKE mode=follow result=fail reason=%s name=%s time=%.3f",
                             data.FirstFailure, SegmentNames[data.FailedSegment], data.Elapsed);
            ctx.EngineRef.RequestExit(1);
        }

        float HorizontalDistance(const M::Vector3& a, const M::Vector3& b)
        {
            return std::hypot(a.x - b.x, a.z - b.z);
        }

        void SampleDistance(FollowSmokeObservation& observation, float distance, float minimum, float maximum)
        {
            observation.DistanceSum += distance;
            if (distance >= minimum && distance <= maximum)
                ++observation.InBand;
        }

        void FinishSegment(AIFollowSmokeData& data, const Follower& low, const Follower& high)
        {
            const double count = std::max(data.Samples, 1u);
            const double lowFraction = data.Low.InBand / count;
            const double highFraction = data.High.InBand / count;
            NORVES_LOG_INFO("AIFollowSmoke", "AI_SMOKE mode=follow stage=segment name=%s low_in_band=%.4f high_in_band=%.4f "
                            "low_mean=%.3f high_mean=%.3f low_state=%s high_state=%s",
                            SegmentNames[data.Segment], lowFraction, highFraction,
                            data.Low.DistanceSum / count, data.High.DistanceSum / count,
                            low.Brain->GetCurrentStateName().c_str(), high.Brain->GetCurrentStateName().c_str());
            if (lowFraction < RequiredFraction)
                RecordFailure(data, "low_distance");
            if (highFraction < RequiredFraction)
                RecordFailure(data, "high_distance");

            data.Low.WindowStart = low.Position;
            data.High.WindowStart = high.Position;
            data.Low.WindowSeconds = 0;
            data.High.WindowSeconds = 0;
            data.Stage = Stage::Stopped;
            data.StageSeconds = 0;
        }

        void ObserveStop(AIFollowSmokeData& data, FollowSmokeObservation& observation,
                         const M::Vector3& position, float dt, const char* late, const char* resumed)
        {
            observation.WindowSeconds += dt;
            if (observation.WindowSeconds < SpeedWindowSeconds)
                return;

            const double speed = HorizontalDistance(position, observation.WindowStart) / observation.WindowSeconds;
            if (observation.StopSeconds < 0 && speed < StopSpeed)
                observation.StopSeconds = data.StageSeconds - observation.WindowSeconds;
            observation.WindowStart = position;
            observation.WindowSeconds = 0;

            if (data.StageSeconds >= StopDeadline)
            {
                if (observation.StopSeconds < 0 || observation.StopSeconds > StopDeadline)
                    RecordFailure(data, late);
                else if (speed > MaxRestSpeed)
                    RecordFailure(data, resumed);
            }
        }
    } // namespace

    GameModeEnterResult AIFollowSmokeRoutine::Enter(GameModeContext& ctx, AIFollowSmokeData& data)
    {
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        if (!ai || !CreateScene(ctx, data, ai->GetNavigation()))
        {
            Fail(ctx, data, "setup");
            return GameModeEnterResult::Failed;
        }
        return GameModeEnterResult::Succeeded;
    }

    void AIFollowSmokeRoutine::Tick(GameModeContext& ctx, AIFollowSmokeData& data, float dt)
    {
        if (data.Stage == Stage::Finished || dt <= 0)
            return;
        data.Elapsed += dt;
        if (data.Elapsed >= TimeoutSeconds)
            return Fail(ctx, data, "timeout");

        auto* leader = ctx.WorldRef.FindEntityByObjectId(data.LeaderId);
        auto* emitter = leader ? leader->GetComponent<AI::StimulusEmitterComponent>() : nullptr;
        Follower low, high;
        if (!emitter || !emitter->IsRegisteredToModule() || !ReadFollower(ctx.WorldRef, data.LowId, low) ||
            !ReadFollower(ctx.WorldRef, data.HighId, high))
            return Fail(ctx, data, "registration");
        if (!low.Brain->IsArchetypeLoaded() || !high.Brain->IsArchetypeLoaded())
        {
            if (data.Elapsed >= LoadDeadline)
                Fail(ctx, data, "archetype");
            return;
        }
        if (data.Stage == Stage::Preparing)
        {
            if (!low.Ready || !high.Ready)
                return;
            data.Stage = Stage::Moving;
            NORVES_LOG_INFO("AIFollowSmoke", "AI_SMOKE mode=follow stage=ready");
            return;
        }

        data.StageSeconds += dt;
        if (data.Stage == Stage::Moving)
        {
            const bool atEnd = MoveLeader(*leader, data.Segment, data.StageSeconds * LeaderSpeed);
            if (data.StageSeconds >= WarmupSeconds)
            {
                const auto target = leader->GetPosition();
                ++data.Samples;
                SampleDistance(data.Low, HorizontalDistance(low.Position, target), LowMinDistance, LowMaxDistance);
                SampleDistance(data.High, HorizontalDistance(high.Position, target), HighMinDistance, HighMaxDistance);
            }
            if (atEnd)
                FinishSegment(data, low, high);
            return;
        }

        ObserveStop(data, data.Low, low.Position, dt, "low_stop", "low_resumed");
        ObserveStop(data, data.High, high.Position, dt, "high_stop", "high_resumed");
        if (data.StageSeconds < StopDuration)
            return;

        NORVES_LOG_INFO("AIFollowSmoke", "AI_SMOKE mode=follow stage=stop name=%s low_stop_s=%.3f high_stop_s=%.3f",
                        SegmentNames[data.Segment], data.Low.StopSeconds, data.High.StopSeconds);
        if (data.Segment + 1 < std::size(SegmentNames))
        {
            ++data.Segment;
            data.Stage = Stage::Moving;
            data.StageSeconds = 0;
            data.Samples = 0;
            data.Low = {};
            data.High = {};
            return;
        }

        if (data.FirstFailure)
            return Fail(ctx, data, data.FirstFailure);
        data.Stage = Stage::Finished;
        NORVES_LOG_INFO("AIFollowSmoke", "AI_SMOKE mode=follow result=pass time=%.3f", data.Elapsed);
        ctx.EngineRef.RequestExit(0);
    }

    void AIFollowSmokeRoutine::Leave(GameModeContext&, AIFollowSmokeData& data, GameModeExitReason)
    {
        // 表示、物理、ナビのタイルはすべてこの場面のスコープが解放する。
        data = {};
    }
} // namespace Game::GameModes
