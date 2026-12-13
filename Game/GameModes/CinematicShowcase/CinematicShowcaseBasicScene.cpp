// 二つの箱と地面、太陽、固定のゲームカメラを配置する。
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
#include "Core/Public/Rendering/ProceduralMeshGenerator.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/SkyAtmosphere.h"
#include "Core/Public/Rendering/VolumetricFog.h"
#include "Cutscene/GameCutsceneBridge.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseMode.h"
#include "GameModes/Rendering3DTest/SkySunControl.h"

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::Rendering;
    namespace Math = NorvesLib::Math;

    namespace
    {
        constexpr MeshDataHandle kGroundMesh{1400};
        constexpr MeshDataHandle kBoxMesh{1401};

        bool RegisterMesh(GameModeContext& ctx, MeshDataHandle mesh,
                          const Container::VariableArray<Mesh3DVertex>& vertices,
                          const Container::VariableArray<uint32_t>& indices)
        {
            if (!ctx.RenderResourcesRef.Meshes().Register(mesh, vertices.data(), vertices.size() * sizeof(Mesh3DVertex),
                                                          indices.data(), static_cast<uint32_t>(indices.size())))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(mesh);
            return true;
        }

        MaterialHandle CreateMaterial(GameModeContext& ctx, const char* name, const uint8_t (&color)[4])
        {
            // ラスタのアルベドを単色のテクスチャで渡す。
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

        Entity* SpawnMesh(GameModeContext& ctx, MeshDataHandle mesh, MaterialHandle material,
                          const Math::Vector3& position, bool bCastShadow)
        {
            if (!material.IsValid())
            {
                return nullptr;
            }
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            if (entity == nullptr)
            {
                return nullptr;
            }
            auto* component = ctx.WorldRef.CreateComponent<Component::MeshComponent>(entity);
            if (component == nullptr)
            {
                return nullptr;
            }
            entity->SetPosition(position);
            component->SetMeshHandle(mesh);
            component->SetMaterial(0, material);
            component->SetCastShadow(bCastShadow);
            return entity;
        }

        void GenerateBox(Container::VariableArray<Mesh3DVertex>& vertices, Container::VariableArray<uint32_t>& indices)
        {
            Container::VariableArray<Mesh3DVertex> plane;
            Container::VariableArray<uint32_t> triangles;
            ProceduralMeshGenerator::GeneratePlane(1.0f, 1.0f, 1, 1, plane, triangles);
            vertices.clear();
            indices.clear();

            // 平面を外向きに六枚並べ、底面を y=0 に置く。
            constexpr float halfPi = 1.57079632679f;
            const Math::Quaternion rotations[] = {
                Math::Quaternion(),
                Math::Quaternion(Math::Vector3::UnitX, 2.0f * halfPi),
                Math::Quaternion(Math::Vector3::UnitX, halfPi),
                Math::Quaternion(Math::Vector3::UnitX, -halfPi),
                Math::Quaternion(Math::Vector3::UnitZ, halfPi),
                Math::Quaternion(Math::Vector3::UnitZ, -halfPi)
            };
            const Math::Vector3 center(0.0f, 0.5f, 0.0f);
            for (const auto& rotation : rotations)
            {
                const auto normal = rotation * Math::Vector3::Up;
                const auto faceCenter = center + normal * 0.5f;
                const auto base = static_cast<uint32_t>(vertices.size());
                for (auto vertex : plane)
                {
                    const Math::Vector3 position = faceCenter +
                        rotation * Math::Vector3(vertex.Position[0], 0.0f, vertex.Position[2]);
                    vertex.Position[0] = position.x;
                    vertex.Position[1] = position.y;
                    vertex.Position[2] = position.z;
                    vertex.Normal[0] = normal.x;
                    vertex.Normal[1] = normal.y;
                    vertex.Normal[2] = normal.z;
                    vertices.push_back(vertex);
                }
                for (const auto index : triangles)
                {
                    indices.push_back(base + index);
                }
            }
        }

        bool SpawnActor(CinematicShowcaseSceneContext& ctx, const char* name, const char* materialName,
                        const uint8_t (&color)[4], const Math::Vector3& position)
        {
            const auto material = CreateMaterial(ctx.Mode, materialName, color);
            auto* actor = SpawnMesh(ctx.Mode, kBoxMesh, material, position, true);
            if (actor == nullptr || !ctx.Bridge.RegisterActor(name, actor->GetObjectId()))
            {
                return false;
            }
            ctx.Data.m_ActorIds.push_back(actor->GetObjectId());
            return true;
        }

        bool BuildCamera(GameModeContext& ctx, CameraProxy& proxy)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            if (entity == nullptr)
            {
                return false;
            }
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(entity);
            if (camera == nullptr)
            {
                return false;
            }

            const Math::Vector3 eye(0.0f, 2.5f, -8.0f);
            const Math::Vector3 target(0.0f, 0.5f, 0.5f);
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

        SkyAtmosphereParameters MakeBasicSkyParameters()
        {
            auto sky = MakeDefaultSkyAtmosphereParameters();
            sky.bEnabled = true;
            sky.SunAltitudeDegrees = 40.0f;
            sky.SunAzimuthDegrees = 30.0f;
            return sky;
        }

        bool BuildSun(GameModeContext& ctx)
        {
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            if (entity == nullptr)
            {
                return false;
            }
            auto* light = ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(entity);
            if (light == nullptr)
            {
                return false;
            }

            const auto sky = MakeBasicSkyParameters();
            const auto direction = MakeSunDirectionFromAltitudeAzimuth(sky.SunAltitudeDegrees, sky.SunAzimuthDegrees);
            light->SetLightDirection(-direction.x, -direction.y, -direction.z);
            // 空の太陽が落とす影を使い、同じ方向から光を少し足す。
            light->SetIntensity(5000.0f);
            light->SetCastShadows(false);

            auto& renderWorld = ctx.EngineRef.GetRenderWorld();
            const auto& coordinator = renderWorld.GetRenderingCoordinator();
            ctx.ScopeRef.AddCleanup(GameModeCleanupPhase::AfterEntities,
                [&renderWorld, previousSky = coordinator.GetSkyAtmosphere(),
                 previousFog = coordinator.GetVolumetricFogParameters()]
                {
                    renderWorld.SetSkyAtmosphere(previousSky);
                    renderWorld.SetVolumetricFogParameters(previousFog);
                });
            return true;
        }
    } // namespace

    void ApplyCinematicShowcaseBasicEnvironment(CinematicShowcaseSceneContext& ctx)
    {
        auto& renderWorld = ctx.Mode.EngineRef.GetRenderWorld();
        renderWorld.SetSkyAtmosphere(MakeBasicSkyParameters());
        renderWorld.SetVolumetricFogParameters(MakeDefaultVolumetricFogParameters());
    }

    bool BuildCinematicShowcaseBasicScene(CinematicShowcaseSceneContext& ctx)
    {
        auto& mode = ctx.Mode;
        Container::VariableArray<Mesh3DVertex> vertices;
        Container::VariableArray<uint32_t> indices;
        ProceduralMeshGenerator::GeneratePlane(400.0f, 400.0f, 1, 1, vertices, indices);
        if (!RegisterMesh(mode, kGroundMesh, vertices, indices))
        {
            return false;
        }
        GenerateBox(vertices, indices);
        if (!RegisterMesh(mode, kBoxMesh, vertices, indices))
        {
            return false;
        }

        constexpr uint8_t kGray[] = {128, 128, 128, 255};
        constexpr uint8_t kOrange[] = {220, 70, 20, 255};
        constexpr uint8_t kBlue[] = {20, 90, 220, 255};
        const auto ground = CreateMaterial(mode, "CinematicShowcaseGround", kGray);
        if (SpawnMesh(mode, kGroundMesh, ground, Math::Vector3::Zero, false) == nullptr ||
            !SpawnActor(ctx, "hero", "CinematicShowcaseHero", kOrange, {-1.0f, 0.0f, 0.0f}) ||
            !SpawnActor(ctx, "crate", "CinematicShowcaseCrate", kBlue, {2.0f, 0.0f, 2.0f}) ||
            !BuildCamera(mode, ctx.Data.m_GameCamera) ||
            !BuildSun(mode))
        {
            return false;
        }
        ApplyCinematicShowcaseBasicEnvironment(ctx);
        return true;
    }
} // namespace Game::GameModes
