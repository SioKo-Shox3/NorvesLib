#include "AIScentSmokeMode.h"

#include "AI/IAIModule.h"
#include "AI/Scent/ScentTrailBuilder.h"
#include "Component/CameraComponent.h"
#include "Component/DirectionalLightComponent.h"
#include "Component/MeshComponent.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeContext.h"
#include "GameMode/GameModeScope.h"
#include "Gameplay/Scent/ScentSniffComponent.h"
#include "Logging/LogMacros.h"
#include "Math/QuaternionUtils.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/ScentTrailRenderData.h"
#include "Resource/MeshResource.h"

#include <algorithm>
#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::Rendering;
    using Gameplay::Scent::ScentSniffComponent;
    namespace AI = NorvesLib::Modules::AI;
    namespace M = NorvesLib::Math;

    namespace
    {
        using namespace NorvesLib::Core::literals;
        constexpr MeshDataHandle BoxMesh{"AIScentSmoke.Box"_id.GetHash()};
        const AI::ScentControlPoint ControlPoints[] = {
            {{-17, 0, -2}, 1}, {{-9, 0, 1}, 1}, {{0, 0, 3}, 1}, {{9, 0, 0}, 1}, {{17, 0, -2}, 1}
        };
        constexpr float StartDistance = 9.0f;
        constexpr float WalkSpeed = 1.5f;
        constexpr float DogHeight = .7f;
        constexpr double SniffAt = 1.0;
        constexpr double Timeout = 20.0;
        constexpr uint32_t ClearGraceFrames = 3;

        Entity* SpawnBox(GameModeContext& ctx, const M::Vector3& size, const M::Vector3& color)
        {
            MaterialCreateData info;
            info.DebugName = "AIScentSmoke";
            info.BaseColor[0] = color.x;
            info.BaseColor[1] = color.y;
            info.BaseColor[2] = color.z;
            info.Metallic = 0;
            info.Roughness = .8f;
            info.bTwoSided = true;
            const auto material = ctx.RenderResourcesRef.Materials().Create(info);
            if (!material)
                return nullptr;
            ctx.ScopeRef.TrackMaterial(material);
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* mesh = entity ? ctx.WorldRef.CreateComponent<Component::MeshComponent>(entity) : nullptr;
            if (!mesh)
                return nullptr;
            mesh->SetMeshHandle(BoxMesh);
            mesh->SetMaterial(0, material);
            entity->SetScale(size);
            return entity;
        }

        void PlaceDog(Entity& dog, const M::PolylinePath& path, float distance)
        {
            dog.SetPosition(path.Evaluate(distance) + M::Vector3(0, DogHeight * .5f, 0));
            dog.SetRotation(M::QuaternionUtils::LookRotation(path.GetTangent(distance), M::Vector3::UnitY));
        }

        bool CreateCourse(GameModeContext& ctx, const M::PolylinePath& path, AIScentSmokeData& data)
        {
            auto box = MeshResource::CreateBox();
            if (!box || !ctx.RenderResourcesRef.Meshes().Register(BoxMesh, box->GetVertexData().data(),
                    box->GetVertexData().size(), box->GetIndexData().data(), box->GetIndexCount()))
                return false;
            ctx.ScopeRef.TrackMesh(BoxMesh);
            auto* ground = SpawnBox(ctx, {58, 1, 44}, {.32f, .36f, .30f});
            auto* dog = SpawnBox(ctx, {.55f, DogHeight, 1.15f}, {.86f, .42f, .12f});
            if (!ground || !dog || !ctx.WorldRef.CreateComponent<ScentSniffComponent>(dog))
                return false;
            ground->SetPosition({0, -.5f, 0});
            PlaceDog(*dog, path, StartDistance);
            data.DogId = dog->GetObjectId();
            return true;
        }

        bool CreateView(GameModeContext& ctx)
        {
            auto* eye = ctx.ScopeRef.SpawnObject<Entity>();
            auto* sun = ctx.ScopeRef.SpawnObject<Entity>();
            if (!eye || !sun)
                return false;
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(eye);
            auto* light = ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(sun);
            if (!camera || !light)
                return false;
            const M::Vector3 position{0, 25, -19};
            const M::Vector3 target{0, 0, 0};
            eye->SetPosition(position);
            eye->SetRotation(M::QuaternionUtils::LookRotation(target - position, M::Vector3::UnitY));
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

        void Fail(GameModeContext& ctx, AIScentSmokeData& data, const char* reason)
        {
            data.Finished = true;
            NORVES_LOG_ERROR("AIScentSmoke", "AI_SMOKE mode=scent result=fail reason=%s", reason);
            ctx.EngineRef.RequestExit(1);
        }
    }

    GameModeEnterResult AIScentSmokeRoutine::Enter(GameModeContext& ctx, AIScentSmokeData& data)
    {
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        AI::ScentTrail trail;
        if (!ai || !AI::BuildScentTrailFromControlPoints(ControlPoints, nullptr, {}, trail) ||
            !CreateCourse(ctx, trail.Path, data) || !CreateView(ctx))
        {
            Fail(ctx, data, "setup");
            return GameModeEnterResult::Failed;
        }
        // 全点を平地の表面に置いた手置きの痕跡で、移動する作成元は持たない。
        trail.bSnapped = true;
        trail.SourceObjectId = 0;
        trail.StrengthFalloff.StartFactor = 1.0f;
        const auto pointCount = trail.Path.GetPointCount();
        data.TrailId = ai->GetScentTrails().AddTrail(std::move(trail));
        if (data.TrailId == AI::kInvalidScentTrailId)
        {
            Fail(ctx, data, "trail");
            return GameModeEnterResult::Failed;
        }
        NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=ready trail_points=%u fog=default", pointCount);
        return GameModeEnterResult::Succeeded;
    }

    void AIScentSmokeRoutine::Tick(GameModeContext& ctx, AIScentSmokeData& data, float dt)
    {
        if (data.Finished)
            return;
        data.Elapsed += dt;
        if (data.Elapsed >= Timeout)
        {
            Fail(ctx, data, "timeout");
            return;
        }
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        const auto* trail = ai ? ai->GetScentTrails().FindTrail(data.TrailId) : nullptr;
        auto* dog = ctx.WorldRef.FindEntityByObjectId(data.DogId);
        auto* sniff = dog ? dog->GetComponent<ScentSniffComponent>() : nullptr;
        if (!trail || !sniff)
        {
            Fail(ctx, data, "setup");
            return;
        }
        PlaceDog(*dog, trail->Path, StartDistance + WalkSpeed * static_cast<float>(data.Elapsed));
        if (data.SniffStartTime < 0)
        {
            if (data.Elapsed < SniffAt)
                return;
            if (!sniff->RequestSniff())
            {
                Fail(ctx, data, "sniff_start");
                return;
            }
            data.SniffStartTime = data.Elapsed;
            NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=sniff_start time=%.3f", data.SniffStartTime);
        }

        ScentTrailRenderData display;
        const bool visible = ai->GetActiveScentDisplay(display);
        const auto& state = sniff->GetSniffState();
        if (state.IsSniffing() && visible && display.SegmentCount > 0)
        {
            data.MaxSegments = (std::max)(data.MaxSegments, display.SegmentCount);
            const auto& p = display.Segments[0].P0;
            const M::Vector2 head{p[0], p[2]};
            if (!data.SawDisplay)
            {
                data.FirstWindowHead = head;
                data.SawDisplay = true;
            }
            data.MaxWindowShift = (std::max)(data.MaxWindowShift, (head - data.FirstWindowHead).Length());
        }
        if (!state.IsCoolingDown() && data.CooldownFrames == 0)
            return;

        // 表示は直近の LateTick の結果なので、再入力待ちへの遷移後も数フレーム観測する。
        ++data.CooldownFrames;
        if (visible)
        {
            if (data.CooldownFrames >= ClearGraceFrames)
                Fail(ctx, data, "not_cleared");
            return;
        }
        if (data.MaxSegments < 2)
        {
            Fail(ctx, data, "segments");
            return;
        }
        if (data.MaxWindowShift < 1.0f)
        {
            Fail(ctx, data, "window_shift");
            return;
        }
        data.Finished = true;
        NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent result=pass time=%.3f segments_max=%u window_shift=%.3f cleared=1",
                        data.Elapsed, data.MaxSegments, data.MaxWindowShift);
        ctx.EngineRef.RequestExit(0);
    }

    void AIScentSmokeRoutine::Leave(GameModeContext&, AIScentSmokeData& data, GameModeExitReason)
    {
        if (data.TrailId != AI::kInvalidScentTrailId)
            if (auto* ai = AI::FindAIModule(Module::GetModuleRegistry()))
                ai->GetScentTrails().RemoveTrail(data.TrailId);
        data = {};
    }
}
