#include "GameModes/AssetPreview/AssetPreviewMode.h"

// 確認用シーンは開発ビルドだけ。
#if NORVES_BUILD_DEVELOPMENT

#include "Core/Private/Resource/SkinnedMaterialBuilder.h"
#include "Core/Public/Component/CameraComponent.h"
#include "Core/Public/Component/MegaGeometryComponent.h"
#include "Core/Public/Component/MeshComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Logging/LogMacros.h"
#if defined(NORVES_ENABLE_IMGUI)
#include "Core/Public/Logging/Logger.h"
#endif
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Core/Public/Rendering/ProceduralMeshGenerator.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/SkyAtmosphere.h"
#include "Core/Public/Rendering/VolumetricFog.h"
#include "Core/Public/Thread/Thread.h"
#include "GameModes/AssetPreview/AssetPreviewReport.h"
#include "GameModes/Rendering3DTest/SkySunControl.h"
#include "Scenes/SceneCatalog.h"
#include "Scenes/SceneReadiness.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <utility>

using namespace NorvesLib::Core;
using namespace NorvesLib::Core::Container;
using namespace NorvesLib::Core::GameMode;
using namespace NorvesLib::Core::Rendering;

namespace Game::GameModes
{
    namespace Math = NorvesLib::Math;

    namespace
    {
        constexpr float kGroundSize = 200.0f;
        constexpr float kTileMeters = 8.0f;
        constexpr uint32_t kTextureSize = 512;
        constexpr uint32_t kCellPixels = kTextureSize / 8;
        constexpr uint32_t kReadyTickCount = 3;
        constexpr float kAxisLength = 0.3f;
        constexpr float kAxisThickness = 0.02f;
        constexpr uint32_t kGroundMeshId = 1300;
        constexpr uint32_t kAxisMeshIds[3] = {1301, 1302, 1303};

        void ApplyEnvironment(GameModeContext& ctx)
        {
            SkyAtmosphereParameters sky = MakeDefaultSkyAtmosphereParameters();
            sky.bEnabled = true;
            sky.SunAltitudeDegrees = 40.0f;
            sky.SunAzimuthDegrees = 30.0f;
            ctx.EngineRef.GetRenderWorld().SetSkyAtmosphere(sky);
            ctx.EngineRef.GetRenderWorld().SetVolumetricFogParameters(MakeDefaultVolumetricFogParameters());
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentIntensityScale(1.0f);
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentMaxRadiance(0.0f);
        }

        void ResetEnvironment(GameModeContext& ctx)
        {
            ctx.EngineRef.GetRenderWorld().SetSkyAtmosphere(MakeDefaultSkyAtmosphereParameters());
            ctx.EngineRef.GetRenderWorld().SetVolumetricFogParameters(MakeDefaultVolumetricFogParameters());
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentIntensityScale(1.0f);
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentMaxRadiance(0.0f);
        }

        TextureHandle CreateGridTexture(GameModeContext& ctx)
        {
            VariableArray<uint8_t> pixels(kTextureSize * kTextureSize * 4);
            for (uint32_t y = 0; y < kTextureSize; ++y)
            {
                for (uint32_t x = 0; x < kTextureSize; ++x)
                {
                    const bool bLine = x % kCellPixels < 2 || y % kCellPixels < 2;
                    const uint8_t value = bLine ? 76 : 195;
                    const uint32_t index = (y * kTextureSize + x) * 4;
                    pixels[index] = value;
                    pixels[index + 1] = value;
                    pixels[index + 2] = value;
                    pixels[index + 3] = 255;
                }
            }
            TextureCreateInfo info;
            info.Width = kTextureSize;
            info.Height = kTextureSize;
            info.PixelFormat = TextureCreateInfo::Format::RGBA8_SRGB;
            info.DebugName = "AssetPreviewGrid";
            return ctx.RenderResourcesRef.Textures().CreateTexture(info, pixels.data(), pixels.size());
        }

        bool RegisterMesh(GameModeContext& ctx, uint32_t id, const VariableArray<Mesh3DVertex>& vertices,
                          const VariableArray<uint32_t>& indices)
        {
            const MeshDataHandle mesh{id};
            if (!ctx.RenderResourcesRef.Meshes().Register(mesh, vertices.data(),
                    static_cast<uint32_t>(vertices.size() * sizeof(Mesh3DVertex)),
                    indices.data(), static_cast<uint32_t>(indices.size())))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(mesh);
            return true;
        }

        bool SpawnMesh(GameModeContext& ctx, uint32_t id, MaterialHandle material, const Math::Vector3& position,
                       const Math::Vector3& scale = Math::Vector3(1.0f), bool bReceiveShadow = true)
        {
            Entity* entity = ctx.ScopeRef.SpawnObject<Entity>();
            if (entity == nullptr)
            {
                return false;
            }
            entity->SetPosition(position);
            entity->SetScale(scale);
            auto* component = ctx.WorldRef.CreateComponent<Component::MeshComponent>(entity);
            if (component == nullptr)
            {
                return false;
            }
            component->SetMeshHandle(MeshDataHandle{id});
            component->SetMaterial(0, material);
            component->SetCastShadow(false);
            component->SetReceiveShadow(bReceiveShadow);
            return true;
        }

        bool CreateGround(GameModeContext& ctx)
        {
            const TextureHandle grid = CreateGridTexture(ctx);
            if (!grid.IsValid())
            {
                LOG_ERROR("asset-preview: 格子のテクスチャを作れませんでした");
                return false;
            }
            ctx.ScopeRef.TrackTexture(grid);

            MaterialCreateData materialData;
            materialData.DebugName = "AssetPreviewGround";
            materialData.AlbedoTexture = grid;
            materialData.Metallic = 0.0f;
            materialData.Roughness = 0.9f;
            const MaterialHandle material = ctx.RenderResourcesRef.Materials().Create(materialData);
            if (!material.IsValid())
            {
                LOG_ERROR("asset-preview: 地面の材質を作れませんでした");
                return false;
            }
            ctx.ScopeRef.TrackMaterial(material);

            VariableArray<Mesh3DVertex> vertices;
            VariableArray<uint32_t> indices;
            ProceduralMeshGenerator::GeneratePlane(kGroundSize, kGroundSize, 1, 1, vertices, indices);
            for (Mesh3DVertex& vertex : vertices)
            {
                vertex.TexCoord[0] = vertex.Position[0] / kTileMeters;
                vertex.TexCoord[1] = vertex.Position[2] / kTileMeters;
            }
            return RegisterMesh(ctx, kGroundMeshId, vertices, indices) &&
                   SpawnMesh(ctx, kGroundMeshId, material, Math::Vector3(0.0f));
        }

        // 箱の生成 API がないため、平面生成で作った 6 面を軸に合わせて組み立てる。
        void BuildAxisMesh(uint32_t direction, VariableArray<Mesh3DVertex>& vertices, VariableArray<uint32_t>& indices)
        {
            vertices.clear();
            indices.clear();
            float size[3] = {kAxisThickness, kAxisThickness, kAxisThickness};
            size[direction] = kAxisLength;
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                const uint32_t uAxis = axis == 0 ? 2 : 0;
                const uint32_t vAxis = axis == 1 ? 2 : 1;
                for (int sign = -1; sign <= 1; sign += 2)
                {
                    VariableArray<Mesh3DVertex> face;
                    VariableArray<uint32_t> faceIndices;
                    ProceduralMeshGenerator::GeneratePlane(size[uAxis], size[vAxis], 1, 1, face, faceIndices);
                    const uint32_t base = static_cast<uint32_t>(vertices.size());
                    for (Mesh3DVertex& vertex : face)
                    {
                        const float u = vertex.Position[0];
                        const float v = vertex.Position[2] * static_cast<float>(sign) * (axis == 2 ? -1.0f : 1.0f);
                        vertex.Position[0] = vertex.Position[1] = vertex.Position[2] = 0.0f;
                        vertex.Position[direction] = kAxisLength * 0.5f;
                        vertex.Position[axis] += static_cast<float>(sign) * size[axis] * 0.5f;
                        vertex.Position[uAxis] += u;
                        vertex.Position[vAxis] += v;
                        vertex.Normal[0] = vertex.Normal[1] = vertex.Normal[2] = 0.0f;
                        vertex.Normal[axis] = static_cast<float>(sign);
                        vertices.push_back(vertex);
                    }
                    for (const uint32_t index : faceIndices)
                    {
                        indices.push_back(base + index);
                    }
                }
            }
        }

        bool CreateAxes(GameModeContext& ctx, AssetPreviewData& data)
        {
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                VariableArray<Mesh3DVertex> vertices;
                VariableArray<uint32_t> indices;
                BuildAxisMesh(axis, vertices, indices);
                if (!RegisterMesh(ctx, kAxisMeshIds[axis], vertices, indices))
                {
                    LOG_ERROR("asset-preview: 原点の印のメッシュを登録できませんでした");
                    return false;
                }
                MaterialCreateData materialData;
                materialData.DebugName = "AssetPreviewAxis";
                materialData.Metallic = 0.0f;
                materialData.Roughness = 0.7f;
                materialData.BaseColor[0] = axis == 0 ? 1.0f : 0.02f;
                materialData.BaseColor[1] = axis == 1 ? 1.0f : 0.02f;
                materialData.BaseColor[2] = axis == 2 ? 1.0f : 0.02f;
                data.m_AxisMaterials[axis] = ctx.RenderResourcesRef.Materials().Create(materialData);
                if (!data.m_AxisMaterials[axis].IsValid())
                {
                    LOG_ERROR("asset-preview: 原点の印の材質を作れませんでした");
                    return false;
                }
                ctx.ScopeRef.TrackMaterial(data.m_AxisMaterials[axis]);
            }

            // 格子の繰り返しに色を焼かず、世界原点を通る 2 本だけを着色する。
            const float stretch = kGroundSize / kAxisLength;
            return SpawnMesh(ctx, kAxisMeshIds[0], data.m_AxisMaterials[0],
                             Math::Vector3(-kGroundSize * 0.5f, -0.009f, 0.0f),
                             Math::Vector3(stretch, 1.0f, 1.0f)) &&
                   SpawnMesh(ctx, kAxisMeshIds[2], data.m_AxisMaterials[2],
                             Math::Vector3(0.0f, -0.008f, -kGroundSize * 0.5f),
                             Math::Vector3(1.0f, 1.0f, stretch));
        }

        bool SpawnOrigin(GameModeContext& ctx, const AssetPreviewData& data, const Math::Vector3& position)
        {
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                if (!SpawnMesh(ctx, kAxisMeshIds[axis], data.m_AxisMaterials[axis], position,
                               Math::Vector3(1.0f), false))
                {
                    return false;
                }
            }
            return true;
        }

        void ReportMissing(AssetPreviewData& data, const String& path, const String& reason)
        {
            data.m_MissingItems.push_back({path, reason});
            LOG_WARNING_F("ASSET_PREVIEW_MISSING path=%s reason=%s", path.c_str(), reason.c_str());
            if (data.m_SceneReportPath.empty())
            {
                return;
            }

            VariableArray<uint8_t> bytes;
            const auto read = Platform::ReadFileBytes(data.m_SceneReportPath, bytes);
            if (!read.bSuccess && read.Kind != Platform::FileErrorKind::NotFound)
            {
                LOG_ERROR_F("ASSET_PREVIEW_REPORT_WRITE_FAILED path=%s 報告を読み込めませんでした",
                            data.m_SceneReportPath.c_str());
                return;
            }
            if (!bytes.empty() && bytes.back() != '\n')
            {
                bytes.push_back('\n');
            }
            const String line = String("missing_asset=") + path + " reason=" + reason + "\n";
            for (const char character : line)
            {
                bytes.push_back(static_cast<uint8_t>(character));
            }
            if (!Platform::WriteFileAtomic(data.m_SceneReportPath, bytes, false).bSuccess)
            {
                LOG_ERROR_F("ASSET_PREVIEW_REPORT_WRITE_FAILED path=%s", data.m_SceneReportPath.c_str());
            }
        }

        void ReportLimitRejection(AssetPreviewData& data, const String& path, AssetViewerLimitKind kind)
        {
            const auto limits = GetAssetViewerDefaultLimits();
            const auto report = [&](const char* name, uint64_t limit)
            {
                data.m_LimitRejections.push_back({path, kind, limit});
                LOG_WARNING_F("ASSET_PREVIEW_LIMIT_REJECTED path=%s limit=%s max=%llu", path.c_str(), name, limit);
            };
            switch (kind)
            {
            case AssetViewerLimitKind::Joints:
                report("joints", limits.MaxJoints);
                break;
            case AssetViewerLimitKind::Influences:
                report("influences", limits.MaxInfluences);
                break;
            case AssetViewerLimitKind::Submeshes:
                report("submeshes", limits.MaxSubmeshes);
                break;
            case AssetViewerLimitKind::MaterialSlots:
                report("material_slots", limits.MaxMaterialSlots);
                break;
            }
        }

        struct Placement
        {
            bool bSkeletal = false;
            size_t Index = 0;
            Math::AABB Bounds;
            MegaGeometry::MegaMeshHandle MegaMesh;
        };

        bool AllModelsComplete(const AssetPreviewData& data)
        {
            for (const AssetPreviewModelLoad& load : data.m_ModelLoads)
            {
                if (!load.m_State->m_bCompleted.Load())
                {
                    return false;
                }
            }
            return true;
        }

        void PlaceAssets(GameModeContext& ctx, AssetPreviewData& data)
        {
            auto& mega = ctx.RenderResourcesRef.MegaGeometry();
            VariableArray<Placement> placements;
            VariableArray<Math::AABB> bounds;
            for (size_t i = 0; i < data.m_ModelLoads.size(); ++i)
            {
                AssetPreviewModelLoad& load = data.m_ModelLoads[i];
                ModelHandle& handle = load.m_State->m_Handle;
                if (!handle.IsValid())
                {
                    if (load.m_RequestId != 0)
                    {
                        ReportMissing(data, load.m_Path, "load_failed");
                    }
                    continue;
                }
                const auto mesh = mega.GetModelMegaMeshHandle(handle);
                const auto* meshData = mesh.IsValid() ? mega.GetMegaMeshGPUData(mesh) : nullptr;
                Math::AABB modelBounds = Math::AABB::CreateInvalid();
                if (meshData != nullptr && std::isfinite(meshData->TotalBounds.Radius) &&
                    meshData->TotalBounds.Radius > 0.0f)
                {
                    const BoundingSphere& sphere = meshData->TotalBounds;
                    // NVMESH は AABB を持たないので境界球から作る。床から少し浮くことがある。
                    modelBounds = Math::AABB::FromCenterExtents(
                        Math::Vector3(sphere.CenterX, sphere.CenterY, sphere.CenterZ), Math::Vector3(sphere.Radius));
                }
                if (!IsValidAssetPreviewBounds(modelBounds))
                {
                    ReportMissing(data, load.m_Path, "invalid_bounds");
                    mega.ReleaseModel(handle);
                    handle = ModelHandle::Invalid();
                    continue;
                }
                placements.push_back(Placement{false, i, modelBounds, mesh});
                bounds.push_back(modelBounds);
            }

            const auto& skeletal = data.m_SkeletalLoads.GetResults();
            for (size_t i = 0; i < skeletal.size(); ++i)
            {
                const AssetPreviewSkeletalResult& result = skeletal[i];
                if (!result.MissingReason.empty())
                {
                    ReportMissing(data, result.Path, result.MissingReason);
                }
                AssetViewerLimitKind kind;
                if (result.bParseRejected && DiagnoseAssetPreviewSkeletalLimit(result.Path, kind))
                {
                    ReportLimitRejection(data, result.Path, kind);
                }
                if (!result.Asset)
                {
                    if (result.MissingReason.empty())
                    {
                        ReportMissing(data, result.Path, "skeletal_resource_load_failed");
                    }
                    continue;
                }
                if (!IsValidAssetPreviewBounds(result.BindBounds))
                {
                    ReportMissing(data, result.Path, "invalid_bounds");
                    continue;
                }
                placements.push_back(Placement{true, i, result.BindBounds, {}});
                bounds.push_back(result.BindBounds);
            }

            VariableArray<Math::Vector3> positions;
            if (!ComputeAssetPreviewLayout(bounds.data(), bounds.size(), kAssetPreviewGapMeters, positions))
            {
                LOG_ERROR_F("ASSET_PREVIEW_LAYOUT_FAILED 資産の配置位置を計算できませんでした count=%zu", bounds.size());
                data.m_bPlaced = true;
                return;
            }

            data.m_Instances.reserve(placements.size());
            for (size_t i = 0; i < placements.size(); ++i)
            {
                const Placement& placement = placements[i];
                const Math::Vector3& position = positions[i];
                const String& path = placement.bSkeletal ? skeletal[placement.Index].Path :
                                                           data.m_ModelLoads[placement.Index].m_Path;
                Entity* parent = ctx.ScopeRef.SpawnObject<Entity>();
                if (!parent)
                {
                    ReportMissing(data, path, "placement_failed");
                    continue;
                }
                // 境界の中心を床に投影し、回転前の子のワールド位置が position になるようにする。
                const Math::Vector3 center = placement.Bounds.Min * 0.5f + placement.Bounds.Max * 0.5f;
                const Math::Vector3 pivot(position.x + center.x, 0.0f, position.z + center.z);
                parent->SetPosition(pivot);
                const Math::Vector3 localPosition = position - pivot;

                AssetPreviewInstance instance;
                instance.bSkeletal = placement.bSkeletal;
                instance.Path = path;
                instance.ParentId = parent->GetObjectId();
                if (data.m_Arguments.bTurntableSpecified)
                {
                    instance.TurntableDegreesPerSecond = data.m_Arguments.TurntableDegreesPerSecond;
                }
                if (placement.bSkeletal)
                {
                    const auto& result = skeletal[placement.Index];
                    auto* component = AttachAssetPreviewSkeletal(ctx, *data.m_MaterialBuilder, result,
                                                                data.m_FallbackMaterial, localPosition,
                                                                data.m_Arguments.TimeSeconds, parent);
                    if (component)
                    {
                        instance.ChildId = component->GetOwnerId();
                        instance.Skeletal = MakeShared<AssetPreviewSkeletalResult>(result);
                        instance.LoadMilliseconds = result.LoadMilliseconds;
                        if (const auto& skeleton = result.Asset->GetSkeleton())
                        {
                            BuildAssetViewerBonePairs(skeleton->GetPoseRuntime().Parents, instance.BonePairs);
                        }
                    }
                }
                else
                {
                    AssetPreviewModelLoad& load = data.m_ModelLoads[placement.Index];
                    Entity* entity = ctx.ScopeRef.SpawnObject<Entity>(parent);
                    if (entity != nullptr)
                    {
                        entity->SetLocalPosition(localPosition);
                        auto* component = ctx.WorldRef.CreateComponent<Component::MegaGeometryComponent>(entity);
                        if (component != nullptr)
                        {
                            component->SetMegaMeshHandle(placement.MegaMesh);
                            component->SetCastShadow(true);
                            ctx.ScopeRef.TrackModel(load.m_State->m_Handle);
                            load.m_State->m_Handle = ModelHandle::Invalid();
                            instance.ChildId = entity->GetObjectId();
                            instance.MegaMesh = placement.MegaMesh;
                            instance.RequestId = load.m_RequestId;
                            instance.LoadMilliseconds = load.m_State->m_LoadMilliseconds;
                        }
                    }
                }
                if (instance.ChildId == 0)
                {
                    ReportMissing(data, path, "placement_failed");
                    continue;
                }
                data.m_Instances.push_back(std::move(instance));
                if (!SpawnOrigin(ctx, data, position))
                {
                    ReportMissing(data, path, "origin_marker_failed");
                }
                const Math::Vector3 size = placement.Bounds.Max - placement.Bounds.Min;
                LOG_INFO_F("ASSET_PREVIEW_PLACED kind=%s path=%s x=%.3f y=%.3f z=%.3f size=%.3fx%.3fx%.3f",
                           placement.bSkeletal ? "skeletal" : "model", path.c_str(),
                           position.x, position.y, position.z, size.x, size.y, size.z);
            }
            data.m_bPlaced = true;
        }
    } // namespace

    GameModeEnterResult AssetPreviewRoutine::Enter(GameModeContext& ctx, AssetPreviewData& data)
    {
        data.m_MissingItems.clear();
        data.m_LimitRejections.clear();
        LOG_INFO("asset-preview を開始します");
        data.m_TickCount = 0;
        data.m_bPlaced = false;
        data.m_bReloadStarted = false;
        data.m_bReady = false;
        Game::Scenes::BeginSceneAssembly(ctx.EngineRef);

        const Game::Scenes::SceneDescriptor* scene = Game::Scenes::FindScene(Game::Scenes::kAssetPreviewSceneId);
        Game::Scenes::FreeCameraPose pose{};
        if (scene == nullptr || !Game::Scenes::ResolveFreeCameraPose(*scene, data.m_ViewName.c_str(), pose))
        {
            LOG_ERROR("asset-preview: シーンの一覧に視点の定義がありません");
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }

        ApplyEnvironment(ctx);
        if (!CreateGround(ctx) || !CreateAxes(ctx, data))
        {
            LOG_ERROR("asset-preview: 地面または原点の印を作れませんでした");
            ResetEnvironment(ctx);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }
        MaterialCreateData fallback;
        fallback.DebugName = "AssetPreviewFallbackSkin";
        fallback.Metallic = 0.0f;
        fallback.Roughness = 0.7f;
        data.m_FallbackMaterial = ctx.RenderResourcesRef.Materials().Create(fallback);
        if (!data.m_FallbackMaterial.IsValid())
        {
            LOG_ERROR("asset-preview: 既定のスキン材質を作れませんでした");
            ResetEnvironment(ctx);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }
        ctx.ScopeRef.TrackMaterial(data.m_FallbackMaterial);

        data.m_Rig.ConfigurePath(scene->CameraPath, data.m_CameraPathTime, data.m_bCameraPathPlay);
        if (!data.m_Rig.Enter(ctx, pose, data.m_CameraScriptPath.c_str()))
        {
            LOG_ERROR("asset-preview: カメラを作れませんでした");
            ResetEnvironment(ctx);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }
        Component::CameraComponent* camera = data.m_Rig.GetCamera();
        camera->SetAperture(16.0f);
        camera->SetISO(100.0f);
        camera->SetShutterSpeed(ComputeShutterSpeedForEV100(camera->GetAperture(), camera->GetISO(), 15.0f));
        camera->SetExposureCompensation(0.0f);
        camera->SetAntiAliasingMode(CameraAntiAliasingMode::FXAA);

#if defined(NORVES_ENABLE_IMGUI)
        if (data.m_bDebugImGui)
        {
            if (data.m_bOwnsCanvas)
            {
                if (auto canvas = ctx.EngineRef.GetRenderWorld().GetRenderingCoordinator().GetCanvasView())
                {
                    canvas->SetEnabled(true);
                }
            }

            // 最初の要求の最終処理も記録できるよう、読み込みを始める前に登録する。
            data.m_LoadProfileTap.Clear();
            NorvesLib::Core::Logging::Logger::GetInstance().AddSink(&data.m_LoadProfileTap);
            data.m_bLoadProfileTapRegistered = true;
            data.m_TextureBoard.Create(ctx);
            data.m_TextureBoardBinding = MakeShared<Game::CameraLateUpdateBinding>();
            data.m_TextureBoardBinding->Callback = Delegate<void, float>([&data](float)
            {
                if (auto* engine = NorvesLib::Core::Engine::GEngine)
                {
                    data.m_TextureBoard.Submit(engine->GetRenderWorld().GetRenderingCoordinator());
                }
            });
            data.m_View.Attach(ctx, data, &data.m_TextureBoard, &data.m_LoadProfileTap);
        }
#endif

        // 板で材質の画像全体を確認できるよう、モデルの読み込みと再読み込みでは全体を常駐させる。
        ctx.RenderResourcesRef.Textures().SetMaterialVirtualTextureEnabled(false);
        data.m_MaterialBuilder = MakeShared<ResourceIO::SkinnedMaterialBuilder>(
            ctx.RenderResourcesRef, NorvesLib::Thread::Thread::GetCurrentThreadId());
        data.m_ModelLoads.clear();
        data.m_ModelLoads.reserve(data.m_Arguments.ModelPaths.size());
        for (const String& path : data.m_Arguments.ModelPaths)
        {
            AssetPreviewModelLoad load;
            load.m_Path = path;
            load.m_State = MakeShared<AssetPreviewModelState>();
            const auto state = load.m_State;
            state->m_RequestedAt = std::chrono::steady_clock::now();
            load.m_RequestId = ctx.RenderResourcesRef.MegaGeometry().LoadModelAsync(path,
                [state](ModelHandle handle)
                {
                    state->m_LoadMilliseconds = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - state->m_RequestedAt).count();
                    state->m_Handle = handle;
                    state->m_bCompleted.Store(true);
                });
            if (load.m_RequestId == 0)
            {
                state->m_bCompleted.Store(true);
                ReportMissing(data, path, "admission_rejected");
            }
            data.m_ModelLoads.push_back(load);
        }
        if (!data.m_Arguments.SkeletalPaths.empty())
        {
            SkeletalAssetRuntime* runtime = nullptr;
            try
            {
                runtime = data.m_GetSkeletalRuntime.InvokeIfBound();
            }
            catch (...)
            {
                runtime = nullptr;
            }
            if (runtime != nullptr)
            {
                data.m_SkeletalLoads.Start(*runtime, data.m_Arguments.SkeletalPaths, data.m_Arguments.ClipName);
            }
            else
            {
                data.m_SkeletalLoads.FailAll(data.m_Arguments.SkeletalPaths, "skeletal_runtime_unavailable");
            }
        }
        if (data.m_Arguments.ModelPaths.empty() && data.m_Arguments.SkeletalPaths.empty())
        {
            LOG_WARNING_F("ASSET_PREVIEW_EMPTY --asset-preview-model・--asset-preview-skeletal で資産を指定してください");
        }

        data.m_Instances.clear();
        data.m_bSkeletonLines = data.m_Arguments.bSkeletonLines;
        // 予約先は弱参照だけを持ち、Leave で束縛を破棄してから記録を解放する。
        data.m_SkeletonLinesBinding = MakeShared<Game::CameraLateUpdateBinding>();
        data.m_SkeletonLinesBinding->Callback = Delegate<void, float>([&data](float)
        {
            DrawAssetPreviewSkeletonLines(data.m_Instances);
        });

        auto& draw = GEngine.GetDebugDraw();
        data.m_bRestoreDebugDrawSuppression = data.m_bSkeletonLines && draw.IsSuppressed();
        if (data.m_bRestoreDebugDrawSuppression)
        {
            draw.SetSuppressed(false);
        }
        return GameModeEnterResult::Succeeded;
    }

    void AssetPreviewRoutine::Tick(GameModeContext& ctx, AssetPreviewData& data, float deltaTime)
    {
        ++data.m_TickCount;
        if (const Game::Scenes::SceneDescriptor* scene = Game::Scenes::FindScene(Game::Scenes::kAssetPreviewSceneId))
        {
            data.m_Rig.ApplyRequestedView(data.m_pViewSwitch, *scene);
        }
        const bool bSuspended = data.m_pPauseMenu != nullptr && data.m_pPauseMenu->IsOpen();
        data.m_Rig.Tick(ctx, deltaTime, bSuspended);
        if (!data.m_bPlaced && AllModelsComplete(data) && data.m_SkeletalLoads.IsComplete())
        {
            PlaceAssets(ctx, data);
        }
        if (data.m_bPlaced)
        {
            if (!data.m_bReloadStarted)
            {
                for (const auto& instance : data.m_Instances)
                {
                    LogAssetPreviewAssetReport(ctx.RenderResourcesRef,
                        {instance.Path, instance.Version, instance.bSkeletal, instance.MegaMesh,
                         instance.Skeletal.get(), instance.ResolveSkinnedMesh(ctx.WorldRef), instance.LoadMilliseconds});
                }
                data.m_Reloader.Start(ctx, data);
                LogAssetViewerResources(ctx.RenderResourcesRef, "initial", "", 0);
                data.m_bReloadStarted = true;
            }
            // 一時停止中も実時間で元のファイルの変更を監視する。
            data.m_Reloader.Tick(ctx, data);
#if defined(NORVES_ENABLE_IMGUI)
            data.m_View.RefreshAfterSwap();
#endif
            TickAssetPreviewTurntables(ctx.WorldRef, data.m_Instances, deltaTime);
            // World がこのフレームの姿勢を評価した後で関節の位置を読む。
            if (data.m_bSkeletonLines)
            {
                if (auto slot = data.m_LateCameraSlot.lock())
                {
                    slot->Arm(data.m_SkeletonLinesBinding);
                }
            }
        }
#if defined(NORVES_ENABLE_IMGUI)
        if (data.m_TextureBoardBinding && data.m_TextureBoard.IsVisible())
        {
            if (auto slot = data.m_PreRenderSlot.lock())
            {
                slot->Arm(data.m_TextureBoardBinding);
            }
        }
#endif
        data.m_bReady = data.m_TickCount >= kReadyTickCount && data.m_bPlaced && !data.m_Rig.IsScriptRunning();
        if (data.m_bReady)
        {
            data.m_Rig.NotifySceneReady();
        }
        Game::Scenes::UpdateSceneAssembly(ctx.EngineRef, Game::Scenes::kAssetPreviewSceneId, data.m_bReady);
    }

    void AssetPreviewRoutine::Leave(GameModeContext& ctx, AssetPreviewData& data, GameModeExitReason)
    {
#if defined(NORVES_ENABLE_IMGUI)
        data.m_View.Detach();
#endif
        data.m_Reloader.Shutdown();
        data.m_bReloadStarted = false;
#if defined(NORVES_ENABLE_IMGUI)
        data.m_TextureBoard.Destroy();
        data.m_TextureBoardBinding.reset();
        if (data.m_bLoadProfileTapRegistered)
        {
            NorvesLib::Core::Logging::Logger::GetInstance().RemoveSink(&data.m_LoadProfileTap);
            data.m_bLoadProfileTapRegistered = false;
        }
        data.m_LoadProfileTap.Clear();
        if (data.m_bOwnsCanvas)
        {
            if (auto canvas = ctx.EngineRef.GetRenderWorld().GetRenderingCoordinator().GetCanvasView())
            {
                canvas->SetEnabled(false);
            }
        }
#endif

        data.m_SkeletonLinesBinding.reset();
        if (data.m_bRestoreDebugDrawSuppression)
        {
            GEngine.GetDebugDraw().SetSuppressed(true);
            data.m_bRestoreDebugDrawSuppression = false;
        }
        data.m_Instances.clear();
        data.m_MissingItems.clear();
        data.m_LimitRejections.clear();
        Game::Scenes::EndSceneAssembly(ctx.EngineRef);
        data.m_Rig.Leave(ctx);
        auto& mega = ctx.RenderResourcesRef.MegaGeometry();
        for (AssetPreviewModelLoad& load : data.m_ModelLoads)
        {
            if (!load.m_State->m_bCompleted.Load() && load.m_RequestId != 0)
            {
                mega.CancelModelLoad(load.m_RequestId);
            }
            if (load.m_State->m_bCompleted.Load() && load.m_State->m_Handle.IsValid())
            {
                mega.ReleaseModel(load.m_State->m_Handle);
                load.m_State->m_Handle = ModelHandle::Invalid();
            }
        }
        data.m_ModelLoads.clear();
        data.m_SkeletalLoads.Cancel();
        if (data.m_MaterialBuilder)
        {
            data.m_MaterialBuilder->Clear();
            data.m_MaterialBuilder.reset();
        }
        ctx.RenderResourcesRef.Textures().SetMaterialVirtualTextureEnabled(true);
        ResetEnvironment(ctx);
        LOG_INFO("asset-preview を終了します");
    }
} // namespace Game::GameModes

#endif
