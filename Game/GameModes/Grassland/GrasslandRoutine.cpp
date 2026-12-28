// 草原の谷と尾根を、既定の 1 層の材質・物理空・太陽で描く開発用シーン。
// 地形の出どころは GrasslandTerrain.json と GenerateGrasslandHeight.py。近景 4×4 と外周の区画を使う。
// near は地表から 0.6 m、valley は谷底から尾根、low は谷沿いを低い角度で見る固定視点。
#include "GameModes/Grassland/GrasslandMode.h"
#include "GameModes/Grassland/GrasslandScatter.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Asset/AssetFileReader.h"
#include "Core/Public/Rendering/HeroSilhouettePass.h"
#include "Core/Public/Text/JsonDocument.h"
#include "Core/Public/Text/JsonWriter.h"
#include "Core/Public/Vegetation/Vegetation.h"
#endif
#include "Core/Public/Component/CameraComponent.h"
#include "Core/Public/Component/GrassFieldComponent.h"
#include "Core/Public/Component/MeshComponent.h"
#include "Core/Public/Component/SpringArmComponent.h"
#include "Core/Public/Component/TerrainComponent.h"
#include "Core/Public/Component/ViewClearanceComponent.h"
#include "Core/Public/Component/WorldFieldInteractorComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Input/InputRouter.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Math/MathTypes.h"
#include "Core/Public/Math/QuaternionUtils.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/ProceduralMeshGenerator.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/SkyAtmosphere.h"
#include "Core/Public/Rendering/SkyOcclusion.h"
#include "Core/Public/Rendering/Terrain/TerrainHeightField.h"
#include "Core/Public/Rendering/VolumetricFog.h"
#include "Core/Public/Rendering/Wind.h"
#include "GameModes/Rendering3DTest/SkySunControl.h"
#include "AI/Navigation/NavTilePayload.h"
#include "Physics/TerrainColliderBinding.h"
#include "Scenes/SceneCatalog.h"
#include "Scenes/SceneReadiness.h"

#include <cmath>
#include <cstdint>

using namespace NorvesLib::Core;
using namespace NorvesLib::Core::GameMode;
using namespace NorvesLib::Core::Rendering;

namespace P = NorvesLib::Modules::Physics;
namespace I = NorvesLib::Core::Input;
namespace Math = NorvesLib::Math;

namespace Game::GameModes
{

#if NORVES_BUILD_DEVELOPMENT
    bool GrasslandViewInputCollector::OnKey(const I::KeyEvent& event)
    {
        if (event.Code != I::KeyCode::H)
        {
            return false;
        }
        if (event.Action == I::InputAction::Pressed)
        {
            m_bToggleRequested = true;
        }
        return true;
    }

    bool GrasslandViewInputCollector::ConsumeToggleRequest()
    {
        const bool bRequested = m_bToggleRequested;
        m_bToggleRequested = false;
        return bRequested;
    }
#endif

    namespace
    {
        // 空の太陽は仰角 40°・方位 30°（Rendering3DTest の既定と同じ）
        constexpr float kSunAltitudeDegrees = 40.0f;
        constexpr float kSunAzimuthDegrees = 30.0f;
        // 晴天の昼の手動露出（絞り f/16・ISO 100 のままシャッター速度で合わせる）。
        constexpr float kExposureEV100 = 15.0f;
        // 草原では +X 方向に吹く共通の風を有効にする。
        constexpr bool kWindEnabled = true;
        constexpr float kWindDirectionYawDegrees = 0.0f;
        constexpr float kWindBaseSpeed = 3.5f;
        // 突風の強さ・周期・広がりと、直交方向の乱流の強さ。
        constexpr float kWindGustStrength = 0.6f;
        constexpr float kWindGustFrequencyHz = 0.125f;
        constexpr float kWindGustScaleMeters = 25.0f;
        constexpr float kWindTurbulence = 0.2f;
        // SceneReady を出すまでの Tick の数。決定的な撮影は「読み込み中」を一度観測してから数え始めるので、
        // 最初のフレームは組み立て中として見せる。
        constexpr uint32_t kReadyTickCount = 3;

        constexpr float kRunRadius = 10.0f;
        constexpr float kRunSpeed = 5.0f;
        constexpr float kRunCenterDistance = 18.0f;
        constexpr float kTwoPi = 6.28318530717958647692f;

        void UpdateRunningBody(GrasslandData& data, float deltaTime)
        {
            if (data.m_pRunningBody == nullptr)
            {
                return;
            }
            const auto heightField = data.m_pTerrain != nullptr ? data.m_pTerrain->GetHeightField() : nullptr;
            if (heightField == nullptr)
            {
                data.m_pRunningBody->SetActive(false);
                return;
            }
            if (std::isfinite(deltaTime) && deltaTime > 0.0f)
            {
                data.m_RunAngle = std::fmod(data.m_RunAngle + deltaTime * (kRunSpeed / kRunRadius), kTwoPi);
            }
            const float cosine = std::cos(data.m_RunAngle);
            const float sine = std::sin(data.m_RunAngle);
            const float x = data.m_RunCenter.x + kRunRadius * cosine;
            const float z = data.m_RunCenter.z + kRunRadius * sine;
            const float height = heightField->SampleHeight(x, z);
            if (!std::isfinite(height))
            {
                data.m_pRunningBody->SetActive(false);
                return;
            }
            data.m_pRunningBody->SetPosition(x, height, z);
            // 局所の +Z を円の接線へ向ける。高さだけを地形に合わせ、胴は水平に保つ。
            data.m_pRunningBody->SetRotation(NorvesLib::Math::QuaternionUtils::LookRotation(NorvesLib::Math::Vector3(-sine, 0.0f, cosine)));
            data.m_pRunningBody->SetActive(true);
        }

        bool CreateRunningBody(GameModeContext& ctx, GrasslandData& data, const Game::Scenes::FreeCameraPose& pose)
        {
            Entity* body = ctx.ScopeRef.SpawnObject<Entity>();
            if (body == nullptr)
            {
                LOG_ERROR("grassland: 走行体の Entity を作れませんでした");
                return false;
            }
            data.m_pRunningBody = body;
            // 地形を読めるまでは、原点で草を押さない。
            body->SetActive(false);
            auto* component = ctx.WorldRef.CreateComponent<Component::WorldFieldInteractorComponent>(body);
            if (component == nullptr)
            {
                LOG_ERROR("grassland: 走行体の Component を作れませんでした");
                return false;
            }
            // +Z が前。前胴・後胴を半径 0.28 m、高さ 0.45 m の球で仮置きする。
            // 四肢は骨格が決まるまでソケットを使わず、局所位置の球で仮置きする。
            const NorvesLib::Math::Vector3 centers[] = {
                {0.0f, 0.45f, 0.30f}, {0.0f, 0.45f, -0.30f},
                {-0.22f, 0.13f, 0.40f}, {0.22f, 0.13f, 0.40f},
                {-0.22f, 0.13f, -0.40f}, {0.22f, 0.13f, -0.40f}
            };
            for (uint32_t i = 0; i < 6; ++i)
            {
                Component::WorldFieldInteractorShape shape;
                shape.P0 = centers[i];
                shape.Radius = i < 2 ? 0.28f : 0.13f;
                if (!component->AddShape(shape))
                {
                    LOG_ERROR("grassland: 走行体の形を追加できませんでした");
                    return false;
                }
            }
            const NorvesLib::Math::Vector3 forward = NorvesLib::Core::Input::FreeFlyCameraController::ForwardFromAngles(pose.Yaw, 0.0f);
            data.m_RunCenter = NorvesLib::Math::Vector3(pose.Position[0], 0.0f, pose.Position[2]) + forward * kRunCenterDistance;
            // 最初はカメラに近い円周上（前方 8 m）に置く。
            data.m_RunAngle = std::atan2(-forward.z, -forward.x);
            UpdateRunningBody(data, 0.0f);
            return true;
        }

        // 風の頂点アニメ（GR46）を見るための仮の木。実際の木の資産（GR47/GR48）に置き換える。
        void GenerateWindTreeMesh(Container::VariableArray<Mesh3DVertex>& vertices,
                                  Container::VariableArray<uint32_t>& indices)
        {
            vertices.reserve(384);
            indices.reserve(552);
            const auto appendQuad = [&](const Math::Vector3 (&points)[4], const Math::Vector3& normal)
            {
                const uint32_t base = static_cast<uint32_t>(vertices.size());
                for (uint32_t corner = 0; corner < 4; ++corner)
                {
                    const auto& point = points[corner];
                    vertices.push_back({{point.x, point.y, point.z}, {normal.x, normal.y, normal.z},
                                        {corner == 1 || corner == 2 ? 1.0f : 0.0f,
                                         corner >= 2 ? 1.0f : 0.0f}});
                }
                constexpr uint32_t kFaceIndices[] = {0, 1, 2, 0, 2, 3};
                for (const uint32_t index : kFaceIndices)
                {
                    indices.push_back(base + index);
                }
            };

            constexpr uint32_t kSides = 8;
            constexpr float kTrunkHeight = 5.0f;
            constexpr float kBottomRadius = 0.18f;
            constexpr float kTopRadius = 0.10f;
            constexpr float kHeights[] = {0.0f, 0.5f, 1.5f, 2.5f, 3.5f, 4.25f, kTrunkHeight};
            const float slope = (kBottomRadius - kTopRadius) / kTrunkHeight * std::cos(kTwoPi / (2.0f * kSides));
            const float normalScale = 1.0f / std::sqrt(1.0f + slope * slope);
            // 高さ方向にも分割し、幹の曲がりを頂点の高さマスクに沿わせる。
            for (uint32_t side = 0; side < kSides; ++side)
            {
                const float angle0 = kTwoPi * static_cast<float>(side) / kSides;
                const float angle1 = kTwoPi * static_cast<float>(side + 1) / kSides;
                const float cosine0 = std::cos(angle0);
                const float sine0 = std::sin(angle0);
                const float cosine1 = std::cos(angle1);
                const float sine1 = std::sin(angle1);
                const float middle = (angle0 + angle1) * 0.5f;
                const Math::Vector3 normal(std::cos(middle) * normalScale, slope * normalScale,
                                           std::sin(middle) * normalScale);
                for (uint32_t level = 0; level + 1 < sizeof(kHeights) / sizeof(kHeights[0]); ++level)
                {
                    const float y0 = kHeights[level];
                    const float y1 = kHeights[level + 1];
                    const float radius0 = kBottomRadius + (kTopRadius - kBottomRadius) * y0 / kTrunkHeight;
                    const float radius1 = kBottomRadius + (kTopRadius - kBottomRadius) * y1 / kTrunkHeight;
                    const Math::Vector3 points[] = {
                        {radius0 * cosine0, y0, radius0 * sine0},
                        {radius1 * cosine0, y1, radius1 * sine0},
                        {radius1 * cosine1, y1, radius1 * sine1},
                        {radius0 * cosine1, y0, radius0 * sine1}};
                    appendQuad(points, normal);
                }

                // 上下面の三角形も外から見て反時計回りにする。
                for (uint32_t cap = 0; cap < 2; ++cap)
                {
                    const bool bTop = cap == 1;
                    const float y = bTop ? kTrunkHeight : 0.0f;
                    const float radius = bTop ? kTopRadius : kBottomRadius;
                    const float normalY = bTop ? 1.0f : -1.0f;
                    const uint32_t base = static_cast<uint32_t>(vertices.size());
                    vertices.push_back({{0.0f, y, 0.0f}, {0.0f, normalY, 0.0f}, {0.5f, 0.5f}});
                    const float firstCosine = bTop ? cosine1 : cosine0;
                    const float firstSine = bTop ? sine1 : sine0;
                    const float secondCosine = bTop ? cosine0 : cosine1;
                    const float secondSine = bTop ? sine0 : sine1;
                    vertices.push_back({{radius * firstCosine, y, radius * firstSine}, {0.0f, normalY, 0.0f},
                                        {0.5f + 0.5f * firstCosine, 0.5f + 0.5f * firstSine}});
                    vertices.push_back({{radius * secondCosine, y, radius * secondSine}, {0.0f, normalY, 0.0f},
                                        {0.5f + 0.5f * secondCosine, 0.5f + 0.5f * secondSine}});
                    indices.push_back(base);
                    indices.push_back(base + 1);
                    indices.push_back(base + 2);
                }
            }

            struct TreeBox
            {
                Math::Vector3 Center;
                Math::Vector3 HalfExtent;
            };
            const TreeBox branches[] = {
                {{0.80f, 3.00f, 0.0f}, {0.80f, 0.45f, 0.50f}},
                {{-0.80f, 3.50f, 0.0f}, {0.80f, 0.40f, 0.50f}},
                {{0.0f, 3.35f, 0.80f}, {0.50f, 0.45f, 0.80f}},
                {{0.0f, 3.95f, -0.80f}, {0.50f, 0.45f, 0.80f}},
                {{0.55f, 4.55f, 0.55f}, {0.55f, 0.45f, 0.55f}},
                {{-0.55f, 4.95f, -0.55f}, {0.55f, 0.45f, 0.55f}}};
            const Math::Vector3 normals[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                              {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            const Math::Vector3 corners[6][4] = {
                {{1,-1,-1},{1,1,-1},{1,1,1},{1,-1,1}},
                {{-1,-1,1},{-1,1,1},{-1,1,-1},{-1,-1,-1}},
                {{-1,1,-1},{-1,1,1},{1,1,1},{1,1,-1}},
                {{-1,-1,1},{-1,-1,-1},{1,-1,-1},{1,-1,1}},
                {{1,-1,1},{1,1,1},{-1,1,1},{-1,-1,1}},
                {{-1,-1,-1},{-1,1,-1},{1,1,-1},{1,-1,-1}}};
            for (const TreeBox& branch : branches)
            {
                for (uint32_t face = 0; face < 6; ++face)
                {
                    Math::Vector3 points[4];
                    for (uint32_t corner = 0; corner < 4; ++corner)
                    {
                        const auto& point = corners[face][corner];
                        points[corner] = {branch.Center.x + point.x * branch.HalfExtent.x,
                                          branch.Center.y + point.y * branch.HalfExtent.y,
                                          branch.Center.z + point.z * branch.HalfExtent.z};
                    }
                    appendQuad(points, normals[face]);
                }
            }
        }

        bool CreateWindTrees(GameModeContext& ctx, GrasslandData& data, const Game::Scenes::FreeCameraPose& pose)
        {
            constexpr uint8_t kTreeColor[] = {88, 104, 56, 255};
            TextureCreateInfo textureInfo;
            textureInfo.Width = 1;
            textureInfo.Height = 1;
            textureInfo.PixelFormat = TextureCreateInfo::Format::RGBA8_UNORM;
            textureInfo.DebugName = "GrasslandWindTree";
            const auto texture = ctx.RenderResourcesRef.Textures().CreateTexture(textureInfo, kTreeColor, sizeof(kTreeColor));
            if (!texture.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackTexture(texture);

            MaterialCreateData materialInfo;
            materialInfo.DebugName = "GrasslandWindTree";
            materialInfo.AlbedoTexture = texture;
            materialInfo.Roughness = 0.8f;
            materialInfo.Metallic = 0.0f;
            materialInfo.VertexAnimation = {VertexAnimationMode::Tree, 0.25f, 0.5f, 5.5f, 1.0f, 0.4f, 1.0f, 0.4f};
            const auto material = ctx.RenderResourcesRef.Materials().Create(materialInfo);
            if (!material.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackMaterial(material);

            Container::VariableArray<Mesh3DVertex> vertices;
            Container::VariableArray<uint32_t> indices;
            GenerateWindTreeMesh(vertices, indices);
            const MeshDataHandle mesh{961};
            if (ctx.RenderResourcesRef.Meshes().GetGPUData(mesh) != nullptr ||
                !ctx.RenderResourcesRef.Meshes().Register(mesh, vertices.data(), vertices.size() * sizeof(Mesh3DVertex),
                                                          indices.data(), static_cast<uint32_t>(indices.size())))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(mesh);

            const Math::Vector3 forward = I::FreeFlyCameraController::ForwardFromAngles(pose.Yaw, 0.0f);
            const Math::Vector3 right(-forward.z, 0.0f, forward.x);
            const Math::Vector3 origin(pose.Position[0], 0.0f, pose.Position[2]);
            constexpr float kForwardDistances[] = {18.0f, 21.0f, 16.0f, 20.0f};
            constexpr float kRightDistances[] = {-9.0f, -3.0f, 3.0f, 9.0f};
            Entity* trees[GrasslandData::kWindTreeCount] = {};
            for (uint32_t i = 0; i < GrasslandData::kWindTreeCount; ++i)
            {
                trees[i] = ctx.ScopeRef.SpawnObject<Entity>();
                if (trees[i] == nullptr)
                {
                    return false;
                }
                trees[i]->SetActive(false);
                const Math::Vector3 position = origin + forward * kForwardDistances[i] + right * kRightDistances[i];
                trees[i]->SetPosition(position);
                auto* component = ctx.WorldRef.CreateComponent<Component::MeshComponent>(trees[i]);
                if (component == nullptr)
                {
                    return false;
                }
                component->SetMeshHandle(mesh);
                component->SetMaterial(0, material);
            }
            for (uint32_t i = 0; i < GrasslandData::kWindTreeCount; ++i)
            {
                data.m_pWindTrees[i] = trees[i];
                data.m_bWindTreePending[i] = true;
            }
            return true;
        }

        void PlaceWindTrees(GrasslandData& data)
        {
            const auto heightField = data.m_pTerrain != nullptr ? data.m_pTerrain->GetHeightField() : nullptr;
            if (heightField == nullptr)
            {
                return;
            }
            for (uint32_t i = 0; i < GrasslandData::kWindTreeCount; ++i)
            {
                Entity* tree = data.m_pWindTrees[i];
                if (tree == nullptr || !data.m_bWindTreePending[i])
                {
                    continue;
                }
                const Math::Vector3 position = tree->GetPosition();
                const float height = heightField->SampleHeight(position.x, position.z);
                if (!std::isfinite(height))
                {
                    continue;
                }
                tree->SetPosition(position.x, height, position.z);
                tree->SetActive(true);
                data.m_bWindTreePending[i] = false;
            }
        }

#if NORVES_BUILD_DEVELOPMENT
        /// 代役の箱は幅 0.35 m・高さ 0.55 m・前後の長さ 0.9 m。原点は体の中心に置く。
        bool CreateHeroView(GameModeContext& ctx, GrasslandData& data)
        {
            data.m_bHeroCreationAttempted = true;
            constexpr uint8_t kBrown[] = {112, 68, 40, 255};
            TextureCreateInfo textureInfo;
            textureInfo.Width = 1;
            textureInfo.Height = 1;
            textureInfo.PixelFormat = TextureCreateInfo::Format::RGBA8_UNORM;
            textureInfo.DebugName = "GrasslandHeroBrown";
            const auto texture = ctx.RenderResourcesRef.Textures().CreateTexture(textureInfo, kBrown, sizeof(kBrown));
            if (!texture.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackTexture(texture);
            MaterialCreateData materialInfo;
            materialInfo.DebugName = "GrasslandHero";
            materialInfo.AlbedoTexture = texture;
            materialInfo.Metallic = 0.0f;
            materialInfo.Roughness = 0.85f;
            const auto material = ctx.RenderResourcesRef.Materials().Create(materialInfo);
            if (!material.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackMaterial(material);

            const Math::Vector3 normals[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                              {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            // AnimationDebugScene の箱と同じく、各面を外側から見て反時計回りに並べる。
            const Math::Vector3 corners[6][4] = {
                {{1,-1,-1},{1,1,-1},{1,1,1},{1,-1,1}},
                {{-1,-1,1},{-1,1,1},{-1,1,-1},{-1,-1,-1}},
                {{-1,1,-1},{-1,1,1},{1,1,1},{1,1,-1}},
                {{-1,-1,1},{-1,-1,-1},{1,-1,-1},{1,-1,1}},
                {{1,-1,1},{1,1,1},{-1,1,1},{-1,-1,1}},
                {{-1,-1,-1},{-1,1,-1},{1,1,-1},{1,-1,-1}}};
            Mesh3DVertex vertices[24]{};
            uint32_t indices[36]{};
            constexpr uint32_t kFaceIndices[] = {0, 1, 2, 0, 2, 3};
            for (uint32_t face = 0; face < 6; ++face)
            {
                for (uint32_t corner = 0; corner < 4; ++corner)
                {
                    const auto& point = corners[face][corner];
                    vertices[face * 4 + corner] = {
                        {point.x * 0.175f, point.y * 0.275f, point.z * 0.45f},
                        {normals[face].x, normals[face].y, normals[face].z},
                        {corner == 1 || corner == 2 ? 1.0f : 0.0f, corner >= 2 ? 1.0f : 0.0f}};
                }
                for (uint32_t index = 0; index < 6; ++index)
                {
                    indices[face * 6 + index] = face * 4 + kFaceIndices[index];
                }
            }
            // シーンの手続きメッシュ用の番号。既存の登録を上書きしない。
            const MeshDataHandle mesh{960};
            if (ctx.RenderResourcesRef.Meshes().GetGPUData(mesh) != nullptr ||
                !ctx.RenderResourcesRef.Meshes().Register(mesh, vertices, sizeof(vertices), indices, 36))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(mesh);

            auto* hero = ctx.ScopeRef.SpawnObject<Entity>();
            auto* cameraObject = ctx.ScopeRef.SpawnObject<Entity>();
            if (hero == nullptr || cameraObject == nullptr)
            {
                return false;
            }
            auto* heroMesh = ctx.WorldRef.CreateComponent<Component::MeshComponent>(hero);
            if (heroMesh == nullptr)
            {
                return false;
            }
            heroMesh->SetVisible(false);
            heroMesh->SetMeshHandle(mesh);
            heroMesh->SetMaterial(0, material);
            auto* arm = ctx.WorldRef.CreateComponent<Component::SpringArmComponent>(cameraObject);
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(cameraObject);
            auto* clearance = ctx.WorldRef.CreateComponent<Component::ViewClearanceComponent>(cameraObject);
            if (arm == nullptr || camera == nullptr || clearance == nullptr || !arm->SetPivot(hero))
            {
                return false;
            }
            arm->SetArmLength(2.5f);
            arm->SetPitch(-10.0f);
            arm->SetTargetOffset(Math::Vector3(0.0f, 0.4f, 0.0f));
            camera->SetAperture(16.0f);
            camera->SetISO(100.0f);
            camera->SetShutterSpeed(ComputeShutterSpeedForEV100(camera->GetAperture(), camera->GetISO(), kExposureEV100));
            camera->SetExposureCompensation(0.0f);
            camera->SetAntiAliasingMode(CameraAntiAliasingMode::FXAA);
            if (data.m_TerrainFarPlane > 0.0f)
            {
                camera->SetFarPlane(std::fmax(camera->GetFarPlane(), data.m_TerrainFarPlane));
            }

            // 視界の確保で抜く細い幹。主人公と同じ面構成で、断面 0.25 m・高さ 2 m にする。
            constexpr uint8_t kBark[] = {48, 32, 24, 255};
            textureInfo.DebugName = "GrasslandHeroOccluderBark";
            const auto barkTexture = ctx.RenderResourcesRef.Textures().CreateTexture(textureInfo, kBark, sizeof(kBark));
            if (!barkTexture.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackTexture(barkTexture);
            MaterialCreateData barkMaterialInfo;
            barkMaterialInfo.DebugName = "GrasslandHeroOccluder";
            barkMaterialInfo.AlbedoTexture = barkTexture;
            barkMaterialInfo.Metallic = 0.0f;
            barkMaterialInfo.Roughness = 0.95f;
            barkMaterialInfo.Blend = BlendMode::Opaque;
            barkMaterialInfo.bViewClearanceOccluder = true;
            const auto barkMaterial = ctx.RenderResourcesRef.Materials().Create(barkMaterialInfo);
            if (!barkMaterial.IsValid())
            {
                return false;
            }
            ctx.ScopeRef.TrackMaterial(barkMaterial);
            for (uint32_t face = 0; face < 6; ++face)
            {
                for (uint32_t corner = 0; corner < 4; ++corner)
                {
                    const auto& point = corners[face][corner];
                    auto& vertex = vertices[face * 4 + corner];
                    vertex.Position[0] = point.x * 0.125f;
                    vertex.Position[1] = point.y;
                    vertex.Position[2] = point.z * 0.125f;
                }
            }
            const MeshDataHandle occluderMesh{961};
            if (ctx.RenderResourcesRef.Meshes().GetGPUData(occluderMesh) != nullptr ||
                !ctx.RenderResourcesRef.Meshes().Register(occluderMesh, vertices, sizeof(vertices), indices, 36))
            {
                return false;
            }
            ctx.ScopeRef.TrackMesh(occluderMesh);
            auto* occluder = ctx.ScopeRef.SpawnObject<Entity>();
            if (occluder == nullptr)
            {
                return false;
            }
            auto* occluderComponent = ctx.WorldRef.CreateComponent<Component::MeshComponent>(occluder);
            if (occluderComponent == nullptr)
            {
                return false;
            }
            occluderComponent->SetVisible(false);
            occluderComponent->SetMeshHandle(occluderMesh);
            occluderComponent->SetMaterial(0, barkMaterial);
            data.m_pHeroOccluder = occluder;
            data.m_pHeroOccluderMesh = occluderComponent;
            data.m_pHero = hero;
            data.m_pHeroMesh = heroMesh;
            data.m_pHeroCamera = camera;
            data.m_pHeroSpringArm = arm;
            return true;
        }

        void SetHeroView(GrasslandData& data, bool bEnabled)
        {
            data.m_bHeroView = bEnabled;
            if (data.m_pHeroCamera != nullptr)
            {
                data.m_pHeroCamera->SetActiveCamera(bEnabled);
            }
            if (data.m_pHeroMesh != nullptr)
            {
                data.m_pHeroMesh->SetVisible(bEnabled);
            }
            if (data.m_pHeroOccluderMesh != nullptr)
            {
                data.m_pHeroOccluderMesh->SetVisible(bEnabled);
            }
            if (auto* freeCamera = data.m_Rig.GetCamera())
            {
                freeCamera->SetActiveCamera(!bEnabled);
            }
        }

        void EnterHeroView(GameModeContext& ctx, GrasslandData& data)
        {
            if (data.m_pHero == nullptr && (data.m_bHeroCreationAttempted || !CreateHeroView(ctx, data)))
            {
                LOG_WARNING("grassland: 主人公視点を作れませんでした。シーンへ入り直すと再試行します");
                return;
            }
            const auto& controller = data.m_Rig.GetController();
            const float yawRadians = controller.GetYaw() * Math::Constants::PI / 180.0f;
            const Math::Vector3 forward(-std::sin(yawRadians), 0.0f, std::cos(yawRadians));
            Math::Vector3 position = controller.GetPosition() + forward * 3.0f;
            bool bHeightSampled = false;
            if (data.m_pTerrain != nullptr)
            {
                const auto heightField = data.m_pTerrain->GetHeightField();
                if (heightField)
                {
                    // 地形の Entity は原点配置。高さ場はクック時の OriginY を含む世界座標の高さを返す。
                    const float height = heightField->SampleHeight(position.x, position.z);
                    if (std::isfinite(height))
                    {
                        position.y = height;
                        bHeightSampled = true;
                    }
                }
            }
            if (!bHeightSampled)
            {
                position.y = controller.GetPosition().y - 0.6f;
                LOG_WARNING("grassland: 地面の高さを取得できず、主人公をカメラの高さから 0.6 m 下へ仮置きします");
            }
            position.y += 0.275f;
            data.m_pHero->SetPosition(position);
            // 従来の描画の向きを保つため、箱の局所 +Z をカメラの水平前方の鏡写し（X 成分だけ反転）にする。
            data.m_pHero->SetRotation(Math::QuaternionUtils::Conjugate(
                Math::QuaternionUtils::LookRotation(forward, Math::Vector3::Up)));
            // 自由飛行のヨーは前方の角度、アームのヨーは支点からカメラへの角度なので変換する。
            data.m_pHeroSpringArm->SetYaw(180.0f - controller.GetYaw());
            ctx.WorldRef.UpdateWorldTransforms();
            data.m_pHeroSpringArm->RefreshOwnerTransform();
            // アームが置いたカメラと主人公の中間の地面へ、幹の底面を合わせる。
            Math::Vector3 occluderPosition = (position + data.m_pHeroCamera->GetOwner()->GetPosition()) * 0.5f;
            occluderPosition.y = position.y - 0.275f;
            if (data.m_pTerrain != nullptr)
            {
                const auto heightField = data.m_pTerrain->GetHeightField();
                if (heightField)
                {
                    const float height = heightField->SampleHeight(occluderPosition.x, occluderPosition.z);
                    if (std::isfinite(height))
                    {
                        occluderPosition.y = height;
                    }
                }
            }
            occluderPosition.y += 1.0f;
            data.m_pHeroOccluder->SetPosition(occluderPosition);
            ctx.WorldRef.UpdateWorldTransforms();
            SetHeroView(data, true);
        }

        void PublishHeroCamera(GameModeContext& ctx, GrasslandData& data)
        {
            data.m_pHeroSpringArm->RefreshOwnerTransform();
            CameraProxy proxy = data.m_Rig.ProxyTemplate();
            if (data.m_pHeroCamera->BuildCameraProxy(proxy))
            {
                ctx.EngineRef.GetRenderWorld().SetMainCamera(proxy);
            }
        }
#endif

        bool CreateTerrain(GameModeContext& ctx, GrasslandData& data)
        {
            Entity* terrain = ctx.ScopeRef.SpawnObject<Entity>();
            if (terrain == nullptr)
            {
                LOG_ERROR("grassland: 地形の Entity を作れませんでした");
                return false;
            }
            auto* component = ctx.WorldRef.CreateComponent<Component::TerrainComponent>(terrain);
            if (component == nullptr)
            {
                LOG_ERROR("grassland: 地形の Component を作れませんでした");
                return false;
            }
            component->SetTerrainPath("Assets/Terrain/Grassland/Grassland.nvtrn");
            component->SetLayerTablePath("TerrainSpecs/Grassland/GrasslandLayers.json");
            component->SetTilePathPrefix("Assets/Terrain/Grassland/Tiles/GrasslandTile_");
            data.m_pTerrain = component;
#if NORVES_BUILD_DEVELOPMENT
            if (data.m_bStreaming)
            {
                component->SetTileStreaming(true);
            }
#endif
            return true;
        }

        bool CreateGrassField(GameModeContext& ctx, Component::GrassFieldComponent*& outComponent)
        {
            Entity* field = ctx.ScopeRef.SpawnObject<Entity>();
            if (field == nullptr)
            {
                LOG_ERROR("grassland: 草の場の Entity を作れませんでした");
                return false;
            }
            Component::GrassFieldComponent* component = nullptr;
            try
            {
                component = new Component::GrassFieldComponent();
            }
            catch (...)
            {
                LOG_ERROR("grassland: 草の場の Component を作れませんでした");
                return false;
            }
            if (component == nullptr)
            {
                LOG_ERROR("grassland: 草の場の Component を作れませんでした");
                return false;
            }
            // AddComponent が BeginPlay を呼ぶ前に、読み込む草の場のパスを設定する。
            component->SetCookedFieldPath("Assets/Vegetation/Grassland/GrasslandGrassField.nvgfld");
            if (!field->AddComponent(component))
            {
                delete component;
                LOG_ERROR("grassland: 草の場の Component を追加できませんでした");
                return false;
            }
            outComponent = component;
            return true;
        }

#if NORVES_BUILD_DEVELOPMENT
        constexpr Streaming::StreamingScopeId kGrasslandStreamingScopeId = 0x47524153534c414eULL;

        void StopGrasslandStreaming(GameModeContext& ctx, GrasslandData& data)
        {
            auto& system = ctx.EngineRef.GetStreamingSystem();
            if (data.m_bStreamingSnapRequested && !data.m_bStreamingSnapReceived)
            {
                system.CancelSnapLoad();
            }
            if (data.m_bStreamingManifestLoaded)
            {
                system.StopAndJoin(kGrasslandStreamingScopeId);
                data.m_bStreamingManifestLoaded = false;
            }
            if (data.m_TerrainHandler)
            {
                data.m_TerrainHandler->UnbindSite("grassland");
            }
            if (data.m_bScatterHandlerRegistered)
            {
                system.UnregisterHandler(data.m_ScatterHandler.get());
                data.m_bScatterHandlerRegistered = false;
            }
            if (data.m_bTerrainHandlerRegistered)
            {
                system.UnregisterHandler(data.m_TerrainHandler.get());
                data.m_bTerrainHandlerRegistered = false;
            }
            data.m_ScatterHandler.reset();
            data.m_TerrainHandler.reset();
            if (data.m_bStreamingSettingsChanged)
            {
                system.SetSettings(data.m_PreviousStreamingSettings);
                data.m_bStreamingSettingsChanged = false;
            }
            data.m_StreamingManifest = Streaming::CellManifest{};
            data.m_bPreviousStreamingFocus = false;
        }

        bool StartGrasslandStreaming(GameModeContext& ctx, GrasslandData& data)
        {
            auto& scatter = ctx.EngineRef.GetScatterSystem();
            if (data.m_Scatter == Scatter::kInvalidScatterHandle ||
                !scatter.SetScatterName(data.m_Scatter, "grassland") ||
                !scatter.SetDistanceResidency(data.m_Scatter, false))
            {
                LOG_ERROR("GRASSLAND_STREAMING 散布の登録または常駐設定に失敗しました");
                return false;
            }

            Asset::AssetReadRequest request;
            request.InputPath = "World/Grassland.cells.json";
            request.bAllowAbsolutePath = false;
            request.MaxReadBytes = 1024u * 1024u;
            const auto file = Asset::AssetFileReader().Read(request);
            if (!file.Succeeded())
            {
                LOG_ERROR("GRASSLAND_STREAMING status=%u reason=%s セルのマニフェストを読めません",
                          static_cast<unsigned>(file.Status), file.Reason.c_str());
                return false;
            }
            const uint8_t* bytes = file.Blob.GetData();
            size_t size = file.Blob.GetSize();
            if (size >= 3 && bytes[0] == 0xefu && bytes[1] == 0xbbu && bytes[2] == 0xbfu)
            {
                bytes += 3;
                size -= 3;
            }
            Container::String text;
            if (size != 0)
            {
                text.append(reinterpret_cast<const char*>(bytes), size);
            }
            const char* kinds[] = {Streaming::kTerrainTilePayloadKind, Streaming::kScatterChunkPayloadKind,
                                   Streaming::kStaticCollidersPayloadKind, NorvesLib::Modules::AI::kNavTilePayloadKind};
            Streaming::CellManifestError error;
            if (!Streaming::CellManifest::TryParse(text, {kinds, 4}, data.m_StreamingManifest, &error))
            {
                LOG_ERROR("GRASSLAND_STREAMING error=%s cell=%d payload=%d %s",
                          Streaming::ToString(error.Code), error.CellIndex, error.PayloadIndex, error.Message.c_str());
                return false;
            }

            auto& system = ctx.EngineRef.GetStreamingSystem();
            data.m_TerrainHandler = Container::MakeUnique<Streaming::TerrainTilePayloadHandler>(ctx.EngineRef.GetTerrainSystem());
            data.m_ScatterHandler = Container::MakeUnique<Streaming::ScatterChunkPayloadHandler>(scatter);
            if (!data.m_TerrainHandler->BindSite("grassland", &data.m_pTerrain->GetTileSite()))
            {
                LOG_ERROR("GRASSLAND_STREAMING 地形の配置先を束ねられません");
                return false;
            }
            if (!system.RegisterHandler(data.m_TerrainHandler.get()))
            {
                LOG_ERROR("GRASSLAND_STREAMING 地形のハンドラーを登録できません");
                return false;
            }
            data.m_bTerrainHandlerRegistered = true;
            if (!system.RegisterHandler(data.m_ScatterHandler.get()))
            {
                LOG_ERROR("GRASSLAND_STREAMING 散布のハンドラーを登録できません");
                return false;
            }
            data.m_bScatterHandlerRegistered = true;

            data.m_PreviousStreamingSettings = system.GetSettings();
            Streaming::StreamingSystemSettings settings;
            settings.Ring.ActiveRadius = 192.0f;
            settings.Ring.DormantRadius = 320.0f;
            settings.Ring.UnloadRadius = 448.0f;
            if (!system.SetSettings(settings))
            {
                LOG_ERROR("GRASSLAND_STREAMING セルの距離を設定できません");
                return false;
            }
            data.m_bStreamingSettingsChanged = true;
            if (!system.LoadManifestFromText(text, &error, kGrasslandStreamingScopeId))
            {
                LOG_ERROR("GRASSLAND_STREAMING error=%s cell=%d payload=%d %s",
                          Streaming::ToString(error.Code), error.CellIndex, error.PayloadIndex, error.Message.c_str());
                return false;
            }
            data.m_bStreamingManifestLoaded = true;
            ctx.ScopeRef.TrackStreaming(system, kGrasslandStreamingScopeId);
            if (const auto* camera = data.m_Rig.GetCamera())
            {
                if (const auto* owner = camera->GetOwner())
                {
                    system.SetFocus({owner->GetPosition(), Math::Vector3::Zero});
                }
            }
            data.m_bPreviousStreamingFocus = false;
            LOG_INFO("GRASSLAND_STREAMING cells=%u セルの流し込みを開始します",
                     static_cast<unsigned>(data.m_StreamingManifest.GetCells().size()));
            return true;
        }
#endif

        void PublishSkyOcclusionGround(GameModeContext& ctx, GrasslandData& data)
        {
            if (data.m_bSkyOcclusionGroundPublished || data.m_pTerrain == nullptr)
            {
                return;
            }
            const auto heightField = data.m_pTerrain->GetHeightField();
            if (!heightField)
            {
                return;
            }
            SkyOcclusionFieldLayout layout{};
            Container::VariableArray<float> heights;
            const float fallbackHeight = MakeDefaultSkyOcclusionParameters().GroundHeightMeters;
            if (!BuildSkyOcclusionGroundHeights(*heightField, 1024u, fallbackHeight, layout, heights))
            {
                return;
            }
            auto& renderWorld = ctx.EngineRef.GetRenderWorld();
            renderWorld.SetExtensionData(kSkyOcclusionGroundLayoutKey, layout);
            renderWorld.SetExtensionArray(kSkyOcclusionGroundHeightsKey,
                Container::Span<const float>{heights.data(), heights.size()});
            data.m_bSkyOcclusionGroundPublished = true;
            LOG_INFO("GRASSLAND_SKY_OCCLUSION width=%u height=%u texel=%.2f 地形の高さを空の遮蔽へ渡しました",
                     layout.Width, layout.Height, static_cast<double>(layout.TexelMeters));
        }

        void ApplyEnvironment(GameModeContext& ctx)
        {
            SkyAtmosphereParameters sky = MakeDefaultSkyAtmosphereParameters();
            sky.bEnabled = true;
            sky.SunAltitudeDegrees = kSunAltitudeDegrees;
            sky.SunAzimuthDegrees = kSunAzimuthDegrees;
            ctx.EngineRef.GetRenderWorld().SetSkyAtmosphere(sky);
            SkyOcclusionParameters skyOcclusion = MakeDefaultSkyOcclusionParameters();
            skyOcclusion.bEnabled = true;
            ctx.EngineRef.GetRenderWorld().SetSkyOcclusionParameters(skyOcclusion);
            ctx.EngineRef.GetRenderWorld().SetVolumetricFogParameters(MakeDefaultVolumetricFogParameters());
            WindParameters wind = MakeDefaultWindParameters();
            wind.bEnabled = kWindEnabled;
            wind.DirectionYawDegrees = kWindDirectionYawDegrees;
            wind.BaseSpeed = kWindBaseSpeed;
            wind.GustStrength = kWindGustStrength;
            wind.GustFrequencyHz = kWindGustFrequencyHz;
            wind.GustScaleMeters = kWindGustScaleMeters;
            wind.Turbulence = kWindTurbulence;
            ctx.EngineRef.GetRenderWorld().SetWindParameters(wind);
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentIntensityScale(1.0f);
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentMaxRadiance(0.0f);
        }

        /// 環境の設定を、ほかのモードへ持ち越さないよう既定へ戻す
        void ResetEnvironment(GameModeContext& ctx, GrasslandData& data)
        {
            ctx.EngineRef.GetRenderWorld().SetSkyAtmosphere(MakeDefaultSkyAtmosphereParameters());
            auto& renderWorld = ctx.EngineRef.GetRenderWorld();
            renderWorld.SetSkyOcclusionParameters(MakeDefaultSkyOcclusionParameters());
            renderWorld.RemoveExtensionData(kSkyOcclusionGroundLayoutKey.Name);
            renderWorld.RemoveExtensionData(kSkyOcclusionGroundHeightsKey.Name);
            data.m_bSkyOcclusionGroundPublished = false;
            ctx.EngineRef.GetRenderWorld().SetVolumetricFogParameters(MakeDefaultVolumetricFogParameters());
            ctx.EngineRef.GetRenderWorld().SetWindParameters(MakeDefaultWindParameters());
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentIntensityScale(1.0f);
            ctx.EngineRef.GetRenderWorld().SetStaticEnvironmentMaxRadiance(0.0f);
            ctx.EngineRef.GetRenderWorld().SetSunShadowMaxDistance(0.0f);
        }
    } // namespace

    GameModeEnterResult GrasslandRoutine::Enter(GameModeContext& ctx, GrasslandData& data)
    {
        LOG_INFO("grassland を開始します");
        data.m_TickCount = 0;
        data.m_bSkyOcclusionGroundPublished = false;
#if NORVES_BUILD_DEVELOPMENT
        data.m_bStreamingSnapRequested = false;
        data.m_bStreamingSnapReceived = false;
        data.m_StreamingSnapResult = {};
        data.m_bStreamingSnapHandled = false;
        data.m_bStreamingSnapTeleported = false;
#endif
        data.m_pRunningBody = nullptr;
        data.m_RunAngle = 0.0f;
        for (uint32_t i = 0; i < GrasslandData::kWindTreeCount; ++i)
        {
            data.m_pWindTrees[i] = nullptr;
            data.m_bWindTreePending[i] = false;
        }
        data.m_pTerrain = nullptr;
        data.m_TerrainFarPlane = 0.0f;
        data.m_Scatter = Scatter::kInvalidScatterHandle;
        data.m_bScatterPending = data.m_ScatterStressCount > 0;
        data.m_Forest = Scatter::kInvalidScatterHandle;
        data.m_bForestPending = data.m_bForestPlacement;
        data.m_pTerrainCollider = nullptr;
        data.m_bTerrainColliderAttempted = false;
        Game::Scenes::BeginSceneAssembly(ctx.EngineRef);

        const Game::Scenes::SceneDescriptor* scene = Game::Scenes::FindScene(Game::Scenes::kGrasslandSceneId);
        Game::Scenes::FreeCameraPose pose{};
        if (scene == nullptr || !Game::Scenes::ResolveFreeCameraPose(*scene, data.m_ViewName.c_str(), pose))
        {
            LOG_ERROR("grassland: シーンの一覧に視点の定義がありません");
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }

        ApplyEnvironment(ctx);
        Component::GrassFieldComponent* grassField = nullptr;
        if (!CreateTerrain(ctx, data) || !CreateGrassField(ctx, grassField) || !CreateRunningBody(ctx, data, pose))
        {
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Scatter);
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Forest);
            data.m_Forest = Scatter::kInvalidScatterHandle;
            data.m_bForestPending = false;
            ResetEnvironment(ctx, data);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }
        if (!data.m_bScatterPending)
        {
            data.m_Scatter = LoadGrasslandScatter(ctx, 0);
        }
        data.m_Rig.ConfigurePath(scene->CameraPath, data.m_CameraPathTime, data.m_bCameraPathPlay);
        if (!data.m_Rig.Enter(ctx, pose, data.m_CameraScriptPath.c_str()))
        {
            LOG_ERROR("grassland: カメラを作れませんでした");
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Scatter);
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Forest);
            data.m_Forest = Scatter::kInvalidScatterHandle;
            data.m_bForestPending = false;
            data.m_Scatter = Scatter::kInvalidScatterHandle;
            ResetEnvironment(ctx, data);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }

        Component::CameraComponent* camera = data.m_Rig.GetCamera();
        camera->SetAperture(16.0f);
        camera->SetISO(100.0f);
        camera->SetShutterSpeed(ComputeShutterSpeedForEV100(camera->GetAperture(), camera->GetISO(), kExposureEV100));
        camera->SetExposureCompensation(0.0f);
        camera->SetAntiAliasingMode(CameraAntiAliasingMode::FXAA);
#if NORVES_BUILD_DEVELOPMENT
        if (data.m_bStreaming && !StartGrasslandStreaming(ctx, data))
        {
            StopGrasslandStreaming(ctx, data);
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Scatter);
            ctx.EngineRef.GetScatterSystem().Unload(data.m_Forest);
            data.m_Forest = Scatter::kInvalidScatterHandle;
            data.m_bForestPending = false;
            data.m_Scatter = Scatter::kInvalidScatterHandle;
            data.m_Rig.Leave(ctx);
            ResetEnvironment(ctx, data);
            Game::Scenes::EndSceneAssembly(ctx.EngineRef);
            return GameModeEnterResult::Failed;
        }
        data.m_ViewInput.OnInputReset();
        ctx.EngineRef.GetInputRouter().RegisterController(&data.m_ViewInput, I::InputRouter::PriorityGame);
        data.m_bViewInputRegistered = true;
        // 既定は無効。代役はスキンではない箱なので、有効にしてもシルエットの描画対象にはならない。
        data.m_bHeroSilhouetteRegistered = RegisterHeroSilhouetteExtension(ctx.EngineRef.GetRenderWorld());
        if (!data.m_bHeroSilhouetteRegistered)
        {
            LOG_WARNING("grassland: 主人公シルエットの描画拡張を登録できませんでした");
        }
        auto& drynessMap = ctx.EngineRef.GetVegetation().GetDrynessMap();
        if (data.m_bGrasslandWither)
        {
            // 減衰の幅は見え方を確かめるため、仮に半径の 1/4 とする。
            data.m_GrasslandWitherSourceId = drynessMap.AddCircle(data.m_GrasslandWitherX, data.m_GrasslandWitherZ,
                data.m_GrasslandWitherRadius, data.m_GrasslandWitherRadius * 0.25f, 1.0f);
            if (data.m_GrasslandWitherSourceId != Vegetation::InvalidDrynessSourceId)
            {
                LOG_INFO("GRASSLAND_WITHER id=%u x=%.9g z=%.9g radius=%.9g 枯れ度 1 の円形の源を配置しました",
                    data.m_GrasslandWitherSourceId, static_cast<double>(data.m_GrasslandWitherX),
                    static_cast<double>(data.m_GrasslandWitherZ), static_cast<double>(data.m_GrasslandWitherRadius));
            }
            else
            {
                LOG_WARNING("GRASSLAND_WITHER status=AddFailed 枯れ源を配置できませんでした");
            }
        }
        if (data.m_bGrasslandWitherRoundtrip)
        {
            JsonWriter writer;
            drynessMap.Serialize(writer);
            JsonDocument document;
            if (!writer.IsComplete())
            {
                LOG_WARNING("GRASSLAND_WITHER_ROUNDTRIP status=SerializeFailed sources=%zu 枯れ度マップを書き出せませんでした",
                    drynessMap.GetSourceCount());
            }
            else if (!JsonDocument::TryParse(writer.ToString(), document))
            {
                LOG_WARNING("GRASSLAND_WITHER_ROUNDTRIP status=ParseFailed sources=%zu 枯れ度マップの保存文字列を読み直せませんでした",
                    drynessMap.GetSourceCount());
            }
            else
            {
                // 保存形式が源の ID を保持するため、退場時にも同じ ID で取り除ける。
                const auto result = drynessMap.Restore(document.GetRoot());
                if (result.Succeeded())
                {
                    LOG_INFO("GRASSLAND_WITHER_ROUNDTRIP status=Succeeded sources=%zu 枯れ度マップを保存して復元しました",
                        drynessMap.GetSourceCount());
                }
                else
                {
                    LOG_WARNING("GRASSLAND_WITHER_ROUNDTRIP status=RestoreFailed error=%s sources=%zu 枯れ度マップを復元できませんでした",
                        Vegetation::GetDrynessRestoreErrorName(result.Error), drynessMap.GetSourceCount());
                }
            }
        }
#endif
        if (!CreateWindTrees(ctx, data, pose))
        {
            LOG_ERROR("grassland: 風の確認用の木を作れませんでした");
        }
        data.m_GrassTuning.Register(*grassField,
            data.m_pRunningBody->GetComponent<Component::WorldFieldInteractorComponent>());
        return GameModeEnterResult::Succeeded;
    }

    void GrasslandRoutine::Tick(GameModeContext& ctx, GrasslandData& data, float deltaTime)
    {
        ++data.m_TickCount;
        PublishSkyOcclusionGround(ctx, data);
        if (data.m_TerrainFarPlane == 0.0f && data.m_pTerrain != nullptr)
        {
            float minX = 0.0f;
            float minZ = 0.0f;
            float maxX = 0.0f;
            float maxZ = 0.0f;
            if (data.m_pTerrain->GetTerrainBoundsXZ(minX, minZ, maxX, maxZ))
            {
                const float width = maxX - minX;
                const float depth = maxZ - minZ;
                const float diagonal = std::sqrt(width * width + depth * depth);
                // 地形内のどの視点からも端まで描き、影も地形全体に落とす。
                auto* camera = data.m_Rig.GetCamera();
                data.m_TerrainFarPlane = std::fmax(camera->GetFarPlane(), diagonal * 1.1f);
                camera->SetFarPlane(data.m_TerrainFarPlane);
#if NORVES_BUILD_DEVELOPMENT
                if (data.m_pHeroCamera != nullptr)
                {
                    data.m_pHeroCamera->SetFarPlane(std::fmax(data.m_pHeroCamera->GetFarPlane(), data.m_TerrainFarPlane));
                }
#endif
                ctx.EngineRef.GetRenderWorld().SetSunShadowMaxDistance(diagonal);
                LOG_INFO("GRASSLAND_TERRAIN_EXTENT min=(%.3f,%.3f) max=(%.3f,%.3f) far_m=%.3f shadow_m=%.3f",
                         static_cast<double>(minX), static_cast<double>(minZ), static_cast<double>(maxX),
                         static_cast<double>(maxZ), static_cast<double>(data.m_TerrainFarPlane), static_cast<double>(diagonal));
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        const bool bViewRequested = data.m_pViewSwitch != nullptr && data.m_pViewSwitch->IsRequested();
        if (bViewRequested && data.m_bHeroView)
        {
            // 名前付き視点の依頼は自由飛行へ戻してから受け、撮影の経路を優先する。
            SetHeroView(data, false);
        }
#endif
        // 撮影の視点の切り替えは、このフレームのカメラを渡す前に置き直す
        if (const Game::Scenes::SceneDescriptor* scene = Game::Scenes::FindScene(Game::Scenes::kGrasslandSceneId))
        {
            data.m_Rig.ApplyRequestedView(data.m_pViewSwitch, *scene);
        }
        const bool bSuspended = data.m_pPauseMenu != nullptr && data.m_pPauseMenu->IsOpen();
#if NORVES_BUILD_DEVELOPMENT
        const bool bToggle = data.m_ViewInput.ConsumeToggleRequest();
        if (bToggle && !bSuspended && !data.m_Rig.IsScriptRunning() && !bViewRequested)
        {
            if (data.m_bHeroView)
            {
                SetHeroView(data, false);
            }
            else
            {
                EnterHeroView(ctx, data);
            }
        }
        // 停止中のリグにも入力を捨てさせる。リグの公開後、同じ Tick の最後のカメラを主人公で上書きする。
        data.m_Rig.Tick(ctx, deltaTime, bSuspended || data.m_bHeroView);
        if (data.m_bHeroView)
        {
            PublishHeroCamera(ctx, data);
        }
#else
        data.m_Rig.Tick(ctx, deltaTime, bSuspended);
#endif
        UpdateRunningBody(data, bSuspended ? 0.0f : deltaTime);
        PlaceWindTrees(data);
#if NORVES_BUILD_DEVELOPMENT
        bool bTeleportedThisTick = false;
        if (data.m_bStreamingSnapReceived && !data.m_bStreamingSnapHandled)
        {
            data.m_bStreamingSnapHandled = true;
            const auto& result = data.m_StreamingSnapResult;
            if (result.Status == Streaming::EStreamingSnapStatus::Ready)
            {
                LOG_INFO("STREAMING_SNAP ready_ms=%.1f cells=%u スナップロードが済みました", result.ElapsedMs, result.Cells);
                const auto& controller = data.m_Rig.GetController();
                const Math::Vector3 position = controller.GetPosition();
                float y = position.y;
                const auto heightField = data.m_pTerrain != nullptr ? data.m_pTerrain->GetHeightField() : nullptr;
                if (heightField)
                {
                    const float currentHeight = heightField->SampleHeight(position.x, position.z);
                    const float targetHeight = heightField->SampleHeight(data.m_StreamingSnapTestX, data.m_StreamingSnapTestZ);
                    if (std::isfinite(currentHeight) && std::isfinite(targetHeight))
                    {
                        y = targetHeight + (position.y - currentHeight);
                    }
                }
                // 主人公視点でも主人公は動かさず、自由飛行カメラだけを今の向きのまま置き直す。
                const Game::Scenes::FreeCameraPose pose{
                    {data.m_StreamingSnapTestX, y, data.m_StreamingSnapTestZ}, controller.GetYaw(), controller.GetPitch()};
                data.m_Rig.PlaceAt(pose);
                bTeleportedThisTick = true;
                data.m_bStreamingSnapTeleported = true;
                data.m_bPreviousStreamingFocus = false;
                LOG_INFO("STREAMING_SNAP teleported x=%.1f z=%.1f y=%.1f 自由飛行カメラを移しました",
                         data.m_StreamingSnapTestX, data.m_StreamingSnapTestZ, y);
            }
            else
            {
                const char* status = result.Status == Streaming::EStreamingSnapStatus::Cancelled ? "Cancelled" : "Failed";
                LOG_WARNING("STREAMING_SNAP status=%s cells=%u カメラを移さずスナップロードを終了します", status, result.Cells);
            }
        }
#endif
        // 台本を流し終えるまで、決定的な撮影を待たせる（撮影は台本の後のカメラで撮る）
        // 通常は全区画、流し込みではカメラを含むセルが揃うまで準備完了を待つ。
        bool bTerrainReady = data.m_pTerrain != nullptr && data.m_pTerrain->IsFullyPlaced() &&
                             data.m_pTerrain->GetPlacedTileCount() == data.m_pTerrain->GetTileCount();
        bool bCanAttachTerrainCollider = bTerrainReady;
#if NORVES_BUILD_DEVELOPMENT
        if (data.m_bStreaming)
        {
            bCanAttachTerrainCollider = data.m_pTerrain != nullptr && data.m_pTerrain->GetHeightField() != nullptr;
            bTerrainReady = false;
            const Component::CameraComponent* camera = data.m_bHeroView ? data.m_pHeroCamera : data.m_Rig.GetCamera();
            if (camera != nullptr && camera->GetOwner() != nullptr)
            {
                // PlaceAt はコントローラーだけを置き直し、カメラの実体は次のリグの Tick で追いつくため、この Tick だけその位置を使う。
                const Math::Vector3 position = bTeleportedThisTick && !data.m_bHeroView
                    ? data.m_Rig.GetController().GetPosition() : camera->GetOwner()->GetPosition();
                Math::Vector3 velocity = Math::Vector3::Zero;
                if (data.m_bPreviousStreamingFocus && std::isfinite(deltaTime) && deltaTime > 0.0f)
                {
                    velocity = (position - data.m_PreviousStreamingFocus) / deltaTime;
                }
                data.m_PreviousStreamingFocus = position;
                data.m_bPreviousStreamingFocus = true;
                auto& system = ctx.EngineRef.GetStreamingSystem();
                system.SetFocus({position, velocity});
                for (const auto& cell : data.m_StreamingManifest.GetCells())
                {
                    if (Streaming::ContainsHorizontalPoint(cell.Bounds, position.x, position.z))
                    {
                        bTerrainReady = bCanAttachTerrainCollider &&
                            system.GetCellState(cell.Id) == Streaming::EStreamingCellState::Active;
                        break;
                    }
                }
            }
        }
#endif
        if (bCanAttachTerrainCollider && !data.m_bTerrainColliderAttempted)
        {
            data.m_bTerrainColliderAttempted = true;
            const P::EPhysicsResult result = P::AttachTerrainCollider(ctx.WorldRef, *data.m_pTerrain, data.m_pTerrainCollider);
            if (result != P::EPhysicsResult::Success)
            {
                LOG_WARNING("grassland: 地形のコライダーを作れませんでした (result=%u)", static_cast<unsigned>(result));
            }
        }
        if (data.m_bScatterPending && bTerrainReady)
        {
            data.m_Scatter = LoadGrasslandScatter(ctx, data.m_ScatterStressCount);
            data.m_bScatterPending = false;
        }
        if (data.m_bForestPending && data.m_bForestPlacement && bTerrainReady)
        {
            data.m_Forest = LoadGrasslandForest(ctx);
            data.m_bForestPending = false;
        }
        Component::CameraComponent* scatterCamera = data.m_Rig.GetCamera();
#if NORVES_BUILD_DEVELOPMENT
        if (data.m_bHeroView)
        {
            scatterCamera = data.m_pHeroCamera;
        }
#endif
        if (Component::CameraComponent* camera = scatterCamera)
        {
            if (const Entity* owner = camera->GetOwner())
            {
                ctx.EngineRef.GetScatterSystem().Update(owner->GetPosition());
            }
        }
        const bool bScatterReady = !data.m_bScatterPending &&
            (data.m_Scatter == Scatter::kInvalidScatterHandle || ctx.EngineRef.GetScatterSystem().IsSettled(data.m_Scatter));
        const bool bReady = bTerrainReady && bScatterReady && data.m_TickCount >= kReadyTickCount && !data.m_Rig.IsScriptRunning();
        if (bReady)
        {
            data.m_Rig.NotifySceneReady();
#if NORVES_BUILD_DEVELOPMENT
            if (data.m_bStreaming && data.m_bStreamingSnapTest && !data.m_bStreamingSnapRequested)
            {
                data.m_bStreamingSnapRequested = true;
                auto& system = ctx.EngineRef.GetStreamingSystem();
                if (!system.RequestSnapLoad({data.m_StreamingSnapTestX, 0.0f, data.m_StreamingSnapTestZ},
                                            system.GetSettings().Ring.ActiveRadius,
                                            [pData = &data](const Streaming::StreamingSnapResult& result)
                                            {
                                                pData->m_StreamingSnapResult = result;
                                                pData->m_bStreamingSnapReceived = true;
                                            }))
                {
                    LOG_ERROR("STREAMING_SNAP スナップロードの要求を受理できませんでした");
                }
            }
#endif
        }
        Game::Scenes::UpdateSceneAssembly(ctx.EngineRef, Game::Scenes::kGrasslandSceneId, bReady);
    }

    void GrasslandRoutine::Leave(GameModeContext& ctx, GrasslandData& data, GameModeExitReason)
    {
        Game::Scenes::EndSceneAssembly(ctx.EngineRef);
#if NORVES_BUILD_DEVELOPMENT
        if (data.m_GrasslandWitherSourceId != Vegetation::InvalidDrynessSourceId)
        {
            ctx.EngineRef.GetVegetation().GetDrynessMap().Remove(data.m_GrasslandWitherSourceId);
            data.m_GrasslandWitherSourceId = Vegetation::InvalidDrynessSourceId;
        }
        if (data.m_bStreaming)
        {
            StopGrasslandStreaming(ctx, data);
        }
#endif
        ctx.EngineRef.GetScatterSystem().Unload(data.m_Scatter);
        data.m_Scatter = Scatter::kInvalidScatterHandle;
        data.m_bScatterPending = false;
        ctx.EngineRef.GetScatterSystem().Unload(data.m_Forest);
        data.m_Forest = Scatter::kInvalidScatterHandle;
        data.m_bForestPending = false;
#if NORVES_BUILD_DEVELOPMENT
        if (data.m_bViewInputRegistered)
        {
            ctx.EngineRef.GetInputRouter().UnregisterController(&data.m_ViewInput);
            data.m_bViewInputRegistered = false;
        }
        data.m_ViewInput.OnInputReset();
        SetHeroView(data, false);
        if (data.m_bHeroSilhouetteRegistered)
        {
            UnregisterHeroSilhouetteExtension(ctx.EngineRef.GetRenderWorld());
            data.m_bHeroSilhouetteRegistered = false;
        }
        data.m_pHero = nullptr;
        data.m_pHeroMesh = nullptr;
        data.m_pHeroOccluder = nullptr;
        data.m_pHeroOccluderMesh = nullptr;
        data.m_pHeroCamera = nullptr;
        data.m_pHeroSpringArm = nullptr;
        data.m_bHeroCreationAttempted = false;
#endif
        data.m_Rig.Leave(ctx);
        data.m_GrassTuning.Unregister();
        if (data.m_pRunningBody != nullptr)
        {
            // 除去が予約になる場合も、その場で形を空にして次のシーンへ持ち越さない。
            if (auto* component = data.m_pRunningBody->GetComponent<Component::WorldFieldInteractorComponent>())
            {
                component->ClearShapes();
            }
            ctx.ScopeRef.Untrack(data.m_pRunningBody);
            ctx.WorldRef.RemoveObject(data.m_pRunningBody);
            data.m_pRunningBody = nullptr;
        }
        data.m_RunAngle = 0.0f;
        for (uint32_t i = 0; i < GrasslandData::kWindTreeCount; ++i)
        {
            data.m_pWindTrees[i] = nullptr;
            data.m_bWindTreePending[i] = false;
        }
        data.m_pTerrain = nullptr;
        data.m_TerrainFarPlane = 0.0f;
        data.m_pTerrainCollider = nullptr;
        data.m_bTerrainColliderAttempted = false;
        // 地形・草の場・カメラの Entity は GameModeScope::Cleanup が返す。各 Component の EndPlay で登録を返す。
        // 空は RenderWorld の設定なので戻す。
        ResetEnvironment(ctx, data);
        LOG_INFO("grassland を終了します");
    }

} // namespace Game::GameModes
