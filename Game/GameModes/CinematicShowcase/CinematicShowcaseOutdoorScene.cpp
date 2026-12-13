// 屋外の地面と箱、柱、太陽、ゲームカメラを配置し、空と霧を設定する。
#include "GameModes/CinematicShowcase/CinematicShowcaseScenes.h"

#include "Core/Public/Component/CameraComponent.h"
#include "Core/Public/Component/DirectionalLightComponent.h"
#include "Core/Public/Component/MeshComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Math/QuaternionUtils.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/MaterialTypes.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/SkyAtmosphere.h"
#include "Core/Public/Rendering/VolumetricFog.h"
#include "Core/Public/Resource/MeshResource.h"
#include "Cutscene/GameCutsceneBridge.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseMode.h"
#include "GameModes/Rendering3DTest/SkySunControl.h"

#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::Rendering;
    namespace Math = NorvesLib::Math;

    namespace
    {
        constexpr MeshDataHandle kGroundMesh{1410};
        constexpr MeshDataHandle kBoxMesh{1411};
        constexpr float kSunAltitude = 30.0f;
        constexpr float kSunAzimuth = 20.0f;

        bool RegisterMesh(GameModeContext& ctx, MeshDataHandle handle, const Container::TSharedPtr<MeshResource>& mesh)
        {
            if (!mesh)
            {
                return false;
            }

            // 箱と平面の表側を、描画側の時計回りの頂点順にそろえる。
            const auto& vertices = mesh->GetVertexData();
            auto indices = mesh->GetIndexData();
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                std::swap(indices[i + 1], indices[i + 2]);
            }
            if (!ctx.RenderResourcesRef.Meshes().Register(handle, vertices.data(), vertices.size(),
                                                          indices.data(), mesh->GetIndexCount()))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(handle);
            return true;
        }

        MaterialHandle CreateMaterial(GameModeContext& ctx, const char* name, const uint8_t (&color)[4])
        {
            TextureCreateInfo textureInfo;
            textureInfo.Width = 1;
            textureInfo.Height = 1;
            textureInfo.PixelFormat = TextureCreateInfo::Format::RGBA8_UNORM;
            textureInfo.DebugName = name;
            const auto texture = ctx.RenderResourcesRef.Textures().CreateTexture(textureInfo, color, sizeof(color));
            if (!texture.IsValid())
            {
                return {};
            }
            ctx.ScopeRef.TrackTexture(texture);

            MaterialCreateData materialInfo;
            materialInfo.DebugName = name;
            materialInfo.AlbedoTexture = texture;
            materialInfo.Metallic = 0.0f;
            materialInfo.Roughness = 0.9f;
            const auto material = ctx.RenderResourcesRef.Materials().Create(materialInfo);
            if (material.IsValid())
            {
                ctx.ScopeRef.TrackMaterial(material);
            }
            return material;
        }

        struct Placement
        {
            MeshDataHandle Mesh;
            const char* MaterialName;
            uint8_t Color[4];
            Math::Vector3 Position;
            Math::Vector3 Scale;
            const char* ActorName = nullptr;
        };

        bool SpawnMesh(CinematicShowcaseSceneContext& ctx, const Placement& placement)
        {
            auto& mode = ctx.Mode;
            const auto material = CreateMaterial(mode, placement.MaterialName, placement.Color);
            if (!material.IsValid())
            {
                return false;
            }
            auto* entity = mode.ScopeRef.SpawnObject<Entity>();
            auto* component = entity ? mode.WorldRef.CreateComponent<Component::MeshComponent>(entity) : nullptr;
            if (!component)
            {
                return false;
            }
            entity->SetPosition(placement.Position);
            entity->SetScale(placement.Scale);
            component->SetMeshHandle(placement.Mesh);
            component->SetMaterial(0, material);
            component->SetCastShadow(placement.Mesh != kGroundMesh);

            if (placement.ActorName)
            {
                const auto id = entity->GetObjectId();
                if (!ctx.Bridge.RegisterActor(placement.ActorName, id))
                {
                    return false;
                }
                ctx.Data.m_ActorIds.push_back(id);
            }
            return true;
        }

        bool BuildCamera(GameModeContext& ctx, CameraProxy& proxy)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* camera = entity ? ctx.WorldRef.CreateComponent<Component::CameraComponent>(entity) : nullptr;
            if (!camera)
            {
                return false;
            }

            const Math::Vector3 eye(0.0f, 3.0f, -11.0f);
            const Math::Vector3 target(0.0f, 1.0f, 1.0f);
            entity->SetPosition(eye);
            entity->SetRotation(Math::QuaternionUtils::LookRotation(target - eye, Math::Vector3::Up));
            camera->SetActiveCamera(true);
            camera->SetExposureMode(CameraExposureMode::Manual);
            camera->SetAperture(16.0f);
            camera->SetISO(100.0f);
            camera->SetShutterSpeed(ComputeShutterSpeedForEV100(camera->GetAperture(), camera->GetISO(), 15.0f));
            camera->SetExposureCompensation(0.0f);
            camera->SetAntiAliasingMode(CameraAntiAliasingMode::FXAA);
            camera->SetFieldOfView(50.0f);
            camera->SetNearPlane(0.02f);
            camera->SetFarPlane(800.0f);
            ctx.WorldRef.UpdateWorldTransforms();
            return camera->BuildCameraProxy(proxy);
        }

        bool BuildSun(GameModeContext& ctx)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* light = entity ? ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(entity) : nullptr;
            if (!light)
            {
                return false;
            }
            const auto direction = MakeSunDirectionFromAltitudeAzimuth(kSunAltitude, kSunAzimuth);
            light->SetLightDirection(-direction.x, -direction.y, -direction.z);
            // 影は大気の太陽に任せ、同じ方向から光を足す。
            light->SetIntensity(5000.0f);
            light->SetCastShadows(false);
            return true;
        }
    } // namespace

    void ApplyCinematicShowcaseOutdoorEnvironment(CinematicShowcaseSceneContext& ctx)
    {
        auto sky = MakeDefaultSkyAtmosphereParameters();
        sky.bEnabled = true;
        sky.SunAltitudeDegrees = kSunAltitude;
        sky.SunAzimuthDegrees = kSunAzimuth;
        auto fog = MakeDefaultVolumetricFogParameters();
        fog.bEnabled = true;
        fog.DensityAtBaseHeight = 0.005f;

        auto& renderWorld = ctx.Mode.EngineRef.GetRenderWorld();
        renderWorld.SetSkyAtmosphere(sky);
        renderWorld.SetVolumetricFogParameters(fog);
    }

    bool BuildCinematicShowcaseOutdoorScene(CinematicShowcaseSceneContext& ctx)
    {
        auto& mode = ctx.Mode;
        if (!RegisterMesh(mode, kGroundMesh, MeshResource::CreatePlane(50.0f, 50.0f)) ||
            !RegisterMesh(mode, kBoxMesh, MeshResource::CreateBox()))
        {
            return false;
        }

        // 箱の原点は中心。底が地面に接する高さに置き、手前の z=0 を移動用に空ける。
        const Placement placements[] = {
            {kGroundMesh, "OutdoorGround", {112, 118, 96, 255}, {0, 0, 0}, {1, 1, 1}},
            {kBoxMesh, "OutdoorSlate", {45, 75, 98, 255}, {-5, 1.8f, 3}, {1.4f, 3.6f, 1.4f}},
            {kBoxMesh, "OutdoorSand", {183, 141, 86, 255}, {-2, 0.6f, 2}, {2, 1.2f, 1.6f}},
            {kBoxMesh, "OutdoorTeal", {28, 112, 104, 255}, {0.5f, 1.2f, 6}, {1.8f, 2.4f, 2}},
            {kBoxMesh, "OutdoorStone", {145, 151, 168, 255}, {5.5f, 0.8f, 4}, {2, 1.6f, 1.6f}},
            {kBoxMesh, "OutdoorRunner", {232, 49, 10, 255}, {-4, 0.5f, 0}, {1, 1, 1}, "runner"},
            {kBoxMesh, "OutdoorBeacon", {14, 66, 220, 255}, {3.4f, 1.3f, 2.4f}, {0.8f, 2.6f, 0.8f}, "beacon"}
        };
        for (const auto& placement : placements)
        {
            if (!SpawnMesh(ctx, placement))
            {
                return false;
            }
        }
        if (!BuildSun(mode) || !BuildCamera(mode, ctx.Data.m_GameCamera))
        {
            return false;
        }

        auto& renderWorld = mode.EngineRef.GetRenderWorld();
        const auto& coordinator = renderWorld.GetRenderingCoordinator();
        mode.ScopeRef.AddCleanup(GameModeCleanupPhase::AfterEntities,
            [&renderWorld, previousSky = coordinator.GetSkyAtmosphere(),
             previousFog = coordinator.GetVolumetricFogParameters()]
            {
                renderWorld.SetSkyAtmosphere(previousSky);
                renderWorld.SetVolumetricFogParameters(previousFog);
            });
        ApplyCinematicShowcaseOutdoorEnvironment(ctx);
        return true;
    }
} // namespace Game::GameModes
