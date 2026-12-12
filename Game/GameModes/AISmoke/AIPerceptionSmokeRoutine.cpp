// 合成の草場と一定の風を使い、姿勢と風向による検知の違いを知覚者の記憶から判定する。
#include "AIPerceptionSmokeMode.h"

#include "AI/IAIModule.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "Component/CameraComponent.h"
#include "Component/DirectionalLightComponent.h"
#include "Component/MeshComponent.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeScope.h"
#include "Logging/LogMacros.h"
#include "Math/QuaternionUtils.h"
#include "Physics/ColliderComponent.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Resource/MeshResource.h"

#include <algorithm>
#include <cmath>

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
        class SmokeGrassField final : public AI::IGrassFieldSource
        {
        public:
            AI::GrassPathSample QueryGrassPath(const M::Vector3& eye, const M::Vector3& target,
                                               float stepMeters, float opacityScale) const override
            {
                AI::GrassPathSample sample;
                const auto delta = target - eye;
                const float length = delta.Length();
                if (!std::isfinite(length) || length <= 0.0f)
                {
                    return sample;
                }
                if (!std::isfinite(stepMeters) || stepMeters <= 0.0f)
                {
                    stepMeters = 0.5f;
                }
                if (!std::isfinite(opacityScale) || opacityScale < 0.0f)
                {
                    opacityScale = 1.0f;
                }

                // 極端に細かい刻みでも、実際の草場と同じ積分回数の上限で線分全体を覆う。
                const double steps = std::ceil(static_cast<double>(length) / stepMeters);
                const auto count = static_cast<uint32_t>(std::clamp(steps, 1.0, static_cast<double>(1u << 20)));
                const float stepLength = length / count;
                constexpr float height = 1.2f;
                float tau = 0.0f;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const auto point = eye + delta * ((static_cast<float>(i) + 0.5f) / count);
                    if (point.x >= -2.0f && point.x <= 12.0f && point.z >= -4.0f && point.z <= 4.0f)
                    {
                        tau += std::clamp((height - point.y) / height, 0.0f, 1.0f) * stepLength;
                        sample.MaxTopHeight = height;
                    }
                }
                sample.Transmittance = std::exp(-tau * opacityScale);
                return sample;
            }
        };

        class SmokeWind final : public AI::IWindSource
        {
        public:
            M::Vector3 SampleWind(const M::Vector3&, double) const override
            {
                return {3, 0, 0};
            }
        };

        const SmokeGrassField Grass;
        const SmokeWind Wind;
        constexpr MeshDataHandle BoxMesh{"AIPerceptionSmoke.Box"_id.GetHash()};

        MaterialHandle CreateMaterial(GameModeContext& ctx, const M::Vector3& color)
        {
            MaterialCreateData info;
            info.DebugName = "AIPerceptionSmoke";
            info.BaseColor[0] = color.x;
            info.BaseColor[1] = color.y;
            info.BaseColor[2] = color.z;
            info.Metallic = 0;
            info.Roughness = 0.8f;
            info.bTwoSided = true;
            const auto material = ctx.RenderResourcesRef.Materials().Create(info);
            if (material.IsValid())
            {
                ctx.ScopeRef.TrackMaterial(material);
            }
            return material;
        }

        bool AttachBoxVisual(GameModeContext& ctx, Entity* owner, MaterialHandle material,
                             const M::Vector3& halfExtent, const M::Vector3& offset = {})
        {
            auto* visual = ctx.WorldRef.SpawnEntity<Entity>(owner);
            auto* mesh = ctx.WorldRef.CreateComponent<Component::MeshComponent>(visual);
            if (!mesh)
            {
                return false;
            }
            visual->SetLocalPosition(offset);
            visual->SetLocalScale(halfExtent * 2);
            mesh->SetMeshHandle(BoxMesh);
            mesh->SetMaterial(0, material);
            return true;
        }

        bool SpawnFloor(GameModeContext& ctx, const M::Vector3& center, MaterialHandle material)
        {
            const M::Vector3 halfExtent{15, 0.5f, 15};
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* collider = ctx.WorldRef.CreateComponent<P::ColliderComponent>(entity);
            if (!collider || collider->SetBox(halfExtent) != P::EPhysicsResult::Success ||
                !AttachBoxVisual(ctx, entity, material, halfExtent))
            {
                return false;
            }
            entity->SetPosition(center);
            return true;
        }

        Entity* SpawnActor(GameModeContext& ctx, const M::Vector3& position, MaterialHandle material)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            const M::Vector3 center{0, 0.6f, 0};
            auto* collider = ctx.WorldRef.CreateComponent<P::ColliderComponent>(entity);
            if (!collider || collider->SetCapsule(0.3f, 0.3f) != P::EPhysicsResult::Success ||
                collider->SetLocalPose(M::Transform(center)) != P::EPhysicsResult::Success ||
                !AttachBoxVisual(ctx, entity, material, {0.3f, 0.6f, 0.3f}, center))
            {
                return nullptr;
            }
            entity->SetPosition(position);
            return entity;
        }

        bool SpawnPerceiver(GameModeContext& ctx, const M::Vector3& position, MaterialHandle material,
                            AI::EPerceptionSense sense, uint64_t& id)
        {
            auto* actor = SpawnActor(ctx, position, material);
            if (!actor)
            {
                NORVES_LOG_ERROR("AIPerceptionSmoke", "知覚者の生成に失敗しました");
                return false;
            }
            auto* perceiver = ctx.WorldRef.CreateComponent<AI::PerceiverComponent>(actor);
            if (!perceiver || !perceiver->IsRegisteredToModule())
            {
                return false;
            }
            const bool bViewer = sense == AI::EPerceptionSense::Vision;
            if (bViewer)
            {
                actor->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3::UnitX, M::Vector3::UnitY));
            }
            perceiver->getEyeHeight() = bViewer ? 1.1f : 0.5f;
            perceiver->getFieldOfViewDegrees() = 120.0f;
            perceiver->getVisionSensitivity() = bViewer ? 1.5f : 0.0f;
            perceiver->getHearingSensitivity() = 0.0f;
            perceiver->getSmellSensitivity() = bViewer ? 0.0f : 1.0f;
            perceiver->getUpdateHz() = 10.0f;
            id = actor->GetObjectId();
            return true;
        }

        bool SpawnSubject(GameModeContext& ctx, const M::Vector3& position, MaterialHandle material,
                          float scentStrength, bool bProne, uint64_t& id)
        {
            auto* actor = SpawnActor(ctx, position, material);
            if (!actor)
            {
                NORVES_LOG_ERROR("AIPerceptionSmoke", "知覚対象の生成に失敗しました");
                return false;
            }
            auto* emitter = ctx.WorldRef.CreateComponent<AI::StimulusEmitterComponent>(actor);
            if (!emitter || !emitter->IsRegisteredToModule())
            {
                return false;
            }
            emitter->getPronePointHeights() = M::Vector3(0.15f, 0.25f, 0.35f);
            emitter->getStandingPointHeights() = M::Vector3(0.4f, 0.7f, 0.95f);
            emitter->getScentStrength() = scentStrength;
            emitter->getMovementNoiseCoefficient() = 0.0f;
            emitter->SetProne(bProne);
            id = actor->GetObjectId();
            return true;
        }

        bool CreateView(GameModeContext& ctx)
        {
            auto* eye = ctx.ScopeRef.SpawnObject<Entity>();
            auto* sun = ctx.ScopeRef.SpawnObject<Entity>();
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(eye);
            auto* light = ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(sun);
            if (!camera || !light)
            {
                return false;
            }
            const M::Vector3 position{4, 12, -14};
            eye->SetPosition(position);
            eye->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3(4, 0, 0) - position, M::Vector3::UnitY));
            camera->SetActiveCamera(true);
            camera->SetFieldOfView(60);
            camera->SetAperture(16);
            camera->SetShutterSpeed(0.01f);
            camera->SetISO(100);
            sun->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3(-0.4f, -1, -0.3f), M::Vector3::UnitY));
            light->SetIntensity(60000);
            ctx.WorldRef.UpdateWorldTransforms();
            CameraProxy proxy;
            if (!camera->BuildCameraProxy(proxy))
            {
                return false;
            }
            ctx.EngineRef.GetRenderWorld().SetMainCamera(proxy);
            return true;
        }

        bool CreateScene(GameModeContext& ctx, AIPerceptionSmokeData& data)
        {
            auto box = MeshResource::CreateBox();
            if (!box || !ctx.RenderResourcesRef.Meshes().Register(BoxMesh, box->GetVertexData().data(),
                    box->GetVertexData().size(), box->GetIndexData().data(), box->GetIndexCount()))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(BoxMesh);
            const auto floor = CreateMaterial(ctx, {0.27f, 0.36f, 0.29f});
            const auto perceiver = CreateMaterial(ctx, {0.08f, 0.26f, 0.73f});
            const auto subject = CreateMaterial(ctx, {0.94f, 0.72f, 0.12f});
            using Sense = AI::EPerceptionSense;
            return floor && perceiver && subject &&
                   SpawnFloor(ctx, {5, -0.5f, 0}, floor) && SpawnFloor(ctx, {200, -0.5f, 0}, floor) &&
                   SpawnPerceiver(ctx, {0, 0, 0}, perceiver, Sense::Vision, data.ViewerId) &&
                   SpawnSubject(ctx, {8, 0, 0}, subject, 0.0f, true, data.VisibleSubjectId) &&
                   SpawnSubject(ctx, {200, 0, 0}, subject, 1.0f, false, data.ScentSubjectId) &&
                   SpawnPerceiver(ctx, {220, 0, 0}, perceiver, Sense::Smell, data.DownwindId) &&
                   SpawnPerceiver(ctx, {180, 0, 0}, perceiver, Sense::Smell, data.UpwindId) && CreateView(ctx);
        }

        AI::EPerceptionAwareness GetLevel(const AI::PerceptionMemory& memory, uint64_t subjectId)
        {
            auto level = AI::EPerceptionAwareness::Unaware;
            for (const auto& target : memory.Targets)
            {
                if (target.Target.ObjectId == subjectId)
                {
                    level = std::max(level, target.Level);
                }
            }
            return level;
        }

        void RecordStrength(const AI::PerceptionMemory& memory, uint64_t subjectId, AI::EPerceptionSense sense,
                            float& maximum)
        {
            for (const auto& stimulus : memory.Stimuli)
            {
                if (stimulus.Target.ObjectId == subjectId && stimulus.Sense == sense)
                {
                    maximum = std::max(maximum, stimulus.Strength);
                }
            }
        }

        void Fail(GameModeContext& ctx, AIPerceptionSmokeData& data, const char* reason)
        {
            data.Stage = PerceptionSmokeStage::Finished;
            NORVES_LOG_ERROR("AIPerceptionSmoke", "AI_SMOKE mode=perception result=fail reason=%s", reason);
            ctx.EngineRef.RequestExit(1);
        }
    }

    GameModeEnterResult AIPerceptionSmokeRoutine::Enter(GameModeContext& ctx, AIPerceptionSmokeData& data)
    {
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        if (!ai || !CreateScene(ctx, data))
        {
            Fail(ctx, data, "setup");
            return GameModeEnterResult::Failed;
        }
        ai->GetPerception().SetGrassFieldSource(&Grass);
        ai->GetPerception().SetWindSource(&Wind);
        ai->SetPerceptionDebugDrawEnabled(true);
        return GameModeEnterResult::Succeeded;
    }

    void AIPerceptionSmokeRoutine::Tick(GameModeContext& ctx, AIPerceptionSmokeData& data, float dt)
    {
        using Stage = PerceptionSmokeStage;
        using Level = AI::EPerceptionAwareness;
        using Sense = AI::EPerceptionSense;
        if (data.Stage == Stage::Finished)
        {
            return;
        }
        data.Elapsed += dt;
        if (data.Elapsed >= 20.0)
        {
            Fail(ctx, data, "timeout");
            return;
        }
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        if (!ai || (data.Stage == Stage::Preparing && data.Elapsed > 5.0))
        {
            Fail(ctx, data, "setup");
            return;
        }
        const auto& perception = ai->GetPerception();
        const auto* viewer = perception.FindMemory(data.ViewerId);
        const auto* downwind = perception.FindMemory(data.DownwindId);
        const auto* upwind = perception.FindMemory(data.UpwindId);
        if (!viewer || !downwind || !upwind)
        {
            if (data.Stage != Stage::Preparing)
            {
                Fail(ctx, data, "setup");
            }
            return;
        }
        if (data.Stage == Stage::Preparing)
        {
            data.ReadyAt = data.Elapsed;
            const auto count = ai->LogVisibleWithoutCollision();
            NORVES_LOG_INFO("AIPerceptionSmoke", "AI_SMOKE mode=perception stage=ready visible_without_collision=%u", count);
            data.Stage = Stage::Prone;
            NORVES_LOG_INFO("AIPerceptionSmoke", "AI_SMOKE mode=perception stage=prone");
        }

        const double sinceReady = data.Elapsed - data.ReadyAt;
        RecordStrength(*upwind, data.ScentSubjectId, Sense::Smell, data.UpwindMax);
        if (GetLevel(*upwind, data.ScentSubjectId) != Level::Unaware)
        {
            Fail(ctx, data, "upwind_detected");
            return;
        }
        if (data.DownwindDetectionSeconds < 0.0)
        {
            if (sinceReady <= 8.0 && GetLevel(*downwind, data.ScentSubjectId) >= Level::Suspicious)
            {
                data.DownwindDetectionSeconds = sinceReady;
            }
            else if (sinceReady >= 8.0)
            {
                Fail(ctx, data, "downwind_undetected");
                return;
            }
        }

        const auto visibleLevel = GetLevel(*viewer, data.VisibleSubjectId);
        if (data.Stage == Stage::Prone)
        {
            RecordStrength(*viewer, data.VisibleSubjectId, Sense::Vision, data.ProneMax);
            if (visibleLevel != Level::Unaware)
            {
                Fail(ctx, data, "prone_detected");
                return;
            }
            if (sinceReady >= 4.0)
            {
                auto* actor = ctx.WorldRef.FindEntityByObjectId(data.VisibleSubjectId);
                auto* emitter = actor ? actor->GetComponent<AI::StimulusEmitterComponent>() : nullptr;
                if (!emitter)
                {
                    Fail(ctx, data, "setup");
                    return;
                }
                emitter->SetProne(false);
                data.StandingAt = data.Elapsed;
                data.Stage = Stage::Standing;
                NORVES_LOG_INFO("AIPerceptionSmoke", "AI_SMOKE mode=perception stage=standing");
            }
        }
        else if (data.StandingDetectionSeconds < 0.0)
        {
            const double sinceStanding = data.Elapsed - data.StandingAt;
            if (sinceStanding <= 6.0 && visibleLevel >= Level::Suspicious)
            {
                data.StandingDetectionSeconds = sinceStanding;
            }
            else if (sinceStanding >= 6.0)
            {
                Fail(ctx, data, "standing_undetected");
                return;
            }
        }

        if (sinceReady >= 8.0 && data.DownwindDetectionSeconds >= 0.0 && data.StandingDetectionSeconds >= 0.0)
        {
            data.Stage = Stage::Finished;
            NORVES_LOG_INFO("AIPerceptionSmoke", "AI_SMOKE mode=perception result=pass prone_max=%.3f standing_detect=%.2f downwind_detect=%.2f upwind_max=%.4f",
                            data.ProneMax, data.StandingDetectionSeconds, data.DownwindDetectionSeconds, data.UpwindMax);
            ctx.EngineRef.RequestExit(0);
        }
    }

    void AIPerceptionSmokeRoutine::Leave(GameModeContext&, AIPerceptionSmokeData& data, GameModeExitReason)
    {
        if (auto* ai = AI::FindAIModule(Module::GetModuleRegistry()))
        {
            ai->SetPerceptionDebugDrawEnabled(false);
            ai->GetPerception().SetGrassFieldSource(nullptr);
            ai->GetPerception().SetWindSource(nullptr);
        }
        data = {};
    }
} // namespace Game::GameModes
