// 骨を固定した円筒にファー材質を割り当て、移動と風を制御する。
#include "GameModes/Rendering3DTest/FurDebugScene.h"

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Asset/SurfaceSampleTable.h"
#include "Core/Public/Component/FurCoatComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "Core/Public/Resource/SkinnedMeshResource.h"
#include "Gameplay/Weather/RainShelterVolume.h"
#include "Physics/ColliderComponent.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;

    namespace
    {
        constexpr uint32_t kSides = 48;
        constexpr uint32_t kRows = 16;
        constexpr float kRadius = 0.25f;
        constexpr float kHalfHeight = 0.45f;

        NorvesLib::Math::Vector3 GetRainShelterPosition(bool bOverCylinder)
        {
            auto position = FurDebugScene::GetCenter();
            if (!bOverCylinder)
            {
                position.x += 1.0f;
            }
            return position;
        }

        Component::FurCoatComponent* FindCoat(const Entity* cylinder)
        {
            auto* coat = cylinder ? cylinder->GetComponent<Component::FurCoatComponent>() : nullptr;
            return coat && !coat->IsPendingDestroy() ? coat : nullptr;
        }

        Container::VariableArray<Skeletal::SurfaceSampleRecord> BuildCylinderSurfaceSamples(
            const Container::VariableArray<Skeletal::SkeletalVertex>& vertices,
            const Container::VariableArray<uint32_t>& indices)
        {
            Container::VariableArray<double> cumulativeAreas;
            cumulativeAreas.reserve(indices.size() / 3);
            double totalArea = 0.0;
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                const auto& p0 = vertices[indices[i]].Position;
                const auto& p1 = vertices[indices[i + 1]].Position;
                const auto& p2 = vertices[indices[i + 2]].Position;
                const double ax = double(p1.X) - p0.X, ay = double(p1.Y) - p0.Y, az = double(p1.Z) - p0.Z;
                const double bx = double(p2.X) - p0.X, by = double(p2.Y) - p0.Y, bz = double(p2.Z) - p0.Z;
                const double cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
                totalArea += 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
                cumulativeAreas.push_back(totalArea);
            }
            if (totalArea <= 0.0)
            {
                return {};
            }

            constexpr uint32_t sampleCount = 4096;
            constexpr uint32_t one = Skeletal::SurfaceSampleBarycentricOne;
            Container::VariableArray<Skeletal::SurfaceSampleRecord> samples;
            samples.reserve(sampleCount);
            size_t triangle = 0;
            for (uint32_t j = 0; j < sampleCount; ++j)
            {
                // 面積を等分した区間の中央を順にたどり、面積が 0 の三角形は飛ばす。
                const double target = (j + 0.5) * totalArea / sampleCount;
                while (cumulativeAreas[triangle] <= target)
                {
                    ++triangle;
                }

                // 正方形に分散させた点を対角線で折り返し、三角形の中に収める。
                double b1 = 0.5 + j * 0.7548776662466927;
                double b2 = 0.5 + j * 0.5698402909980532;
                b1 -= std::floor(b1);
                b2 -= std::floor(b2);
                if (b1 + b2 > 1.0)
                {
                    b1 = 1.0 - b1;
                    b2 = 1.0 - b2;
                }
                const auto q1 = static_cast<uint16_t>(std::lround(b1 * one));
                const auto q2 = std::min(static_cast<uint32_t>(std::lround(b2 * one)), one - q1);
                const size_t first = triangle * 3;
                samples.push_back(Skeletal::PackSurfaceSampleRecord(indices[first], indices[first + 1],
                    indices[first + 2], q1, static_cast<uint16_t>(q2), 0xffffffffu));
            }
            return samples;
        }

        void BuildCylinder(SkinnedMeshResource& mesh)
        {
            Container::VariableArray<Skeletal::SkeletalVertex> vertices;
            Container::VariableArray<uint32_t> indices;
            constexpr uint32_t stride = kSides + 1;
            vertices.reserve(stride * (kRows + 1) + 2 * (kSides + 1));
            indices.reserve(6 * kSides * (kRows + 1));

            Skeletal::SkeletalVertex vertex{};
            vertex.JointWeights[0] = 1.0f;
            for (uint32_t row = 0; row <= kRows; ++row)
            {
                const float v = static_cast<float>(row) / kRows;
                for (uint32_t side = 0; side <= kSides; ++side)
                {
                    // 継ぎ目は同じ位置と法線で、周方向の座標だけを 0 と 1 に分ける。
                    const float u = static_cast<float>(side) / kSides;
                    const float angle = side == kSides ? 0.0f : u * NorvesLib::Math::Constants::TWO_PI;
                    const float x = std::sin(angle);
                    const float z = std::cos(angle);
                    vertex.Position = {kRadius * x, (2.0f * v - 1.0f) * kHalfHeight, kRadius * z};
                    vertex.Normal = {x, 0.0f, z};
                    vertex.TexCoord = {u, v};
                    vertices.push_back(vertex);
                    if (row < kRows && side < kSides)
                    {
                        const uint32_t a = row * stride + side;
                        const uint32_t b = a + stride;
                        indices.insert(indices.end(), {a, a + 1, b, a + 1, b + 1, b});
                    }
                }
            }

            // ふたの縁は側面と位置をそろえ、法線と平面の UV を別に持つ。
            for (uint32_t cap = 0; cap < 2; ++cap)
            {
                const bool top = cap == 1;
                const float sign = top ? 1.0f : -1.0f;
                const uint32_t center = static_cast<uint32_t>(vertices.size());
                vertex.Position = {0.0f, sign * kHalfHeight, 0.0f};
                vertex.Normal = {0.0f, sign, 0.0f};
                vertex.TexCoord = {0.5f, 0.5f};
                vertices.push_back(vertex);
                for (uint32_t side = 0; side < kSides; ++side)
                {
                    const auto& rim = vertices[cap * kRows * stride + side];
                    vertex.Position = rim.Position;
                    vertex.TexCoord = {0.5f + 0.5f * rim.Normal.X, 0.5f - sign * 0.5f * rim.Normal.Z};
                    vertices.push_back(vertex);
                    const uint32_t a = center + 1 + side;
                    const uint32_t b = center + 1 + (side + 1) % kSides;
                    indices.insert(indices.end(), {center, top ? a : b, top ? b : a});
                }
            }
            auto samples = BuildCylinderSurfaceSamples(vertices, indices);
            mesh.SetVertices(std::move(vertices));
            mesh.SetIndices(std::move(indices));
            mesh.SetSurfaceSamples(std::move(samples));
        }

        Container::TSharedPtr<SkeletalAssetResource> CreateCylinderAsset()
        {
            auto& registry = NorvesLib::Core::GEngine.GetResourceRegistry();
            auto mesh = registry.CreateTransient<SkinnedMeshResource>(TEXT("FurDebugMesh"));
            auto skeleton = registry.CreateTransient<SkeletonResource>(TEXT("FurDebugSkeleton"));
            auto animation = registry.CreateTransient<AnimationClipResource>(TEXT("FurDebugClip"));
            auto asset = registry.CreateTransient<SkeletalAssetResource>(TEXT("FurDebugAsset"));
            if (!mesh || !skeleton || !animation || !asset)
            {
                return {};
            }
            BuildCylinder(*mesh);

            Skeletal::SkeletalJoint joint;
            joint.Name = TEXT("Root");
            joint.InverseBindMatrix = {1.0f, 0.0f, 0.0f, 0.0f,
                                       0.0f, 1.0f, 0.0f, 0.0f,
                                       0.0f, 0.0f, 1.0f, 0.0f,
                                       0.0f, 0.0f, 0.0f, 1.0f};
            Container::VariableArray<Skeletal::SkeletalJoint> joints;
            joints.push_back(std::move(joint));
            skeleton->SetJoints(std::move(joints));

            Skeletal::SkeletalAnimationChannel channel;
            channel.Path = Skeletal::SkeletalAnimationPath::Rotation;
            channel.Samples.push_back({0.0f, {0.0f, 0.0f, 0.0f, 1.0f}});
            channel.Samples.push_back({1.0f, {0.0f, 0.0f, 0.0f, 1.0f}});
            Skeletal::SkeletalAnimationClip clip;
            clip.Name = TEXT("Rest");
            clip.DurationSeconds = 1.0f;
            clip.Channels.push_back(std::move(channel));
            animation->SetClip(std::move(clip));
            if (!mesh->Load() || !skeleton->Load() || !animation->Load())
            {
                return {};
            }
            asset->SetResources(mesh, skeleton, animation);
            return asset->IsLoaded() ? asset : nullptr;
        }
    }

    NorvesLib::Math::Vector3 FurDebugScene::GetCenter()
    {
        // 球や岩より手前に置くと、+Z 側のどの視点からも円筒までの視線が通る。
        return {0.0f, -0.5f, 8.0f};
    }

    FurDebugScene::~FurDebugScene()
    {
        Stop();
    }

    bool FurDebugScene::Prepare(GameMode::GameModeContext& ctx, const AssetSystemGetter& getAssets,
                                Rendering::MaterialHandle fallback, uint32_t fixedShellCount,
                                float initialWetness)
    {
        if (!fallback.IsValid())
        {
            return false;
        }
        auto asset = CreateCylinderAsset();
        if (!asset)
        {
            return false;
        }
        auto* cylinder = ctx.ScopeRef.SpawnObject<Entity>();
        if (!cylinder)
        {
            return false;
        }
        cylinder->SetPosition(GetCenter());
        auto* skin = ctx.WorldRef.CreateComponent<Component::SkinnedMeshComponent>(cylinder);
        if (!skin)
        {
            return false;
        }
        auto* coat = ctx.WorldRef.CreateComponent<Component::FurCoatComponent>(cylinder);
        if (!coat)
        {
            return false;
        }
        using NorvesLib::Modules::Physics::ColliderComponent;
        using NorvesLib::Modules::Physics::EPhysicsResult;
        auto* capsule = ctx.WorldRef.CreateComponent<ColliderComponent>(cylinder);
        if (!capsule || capsule->SetCapsule(0.20f, 0.20f) != EPhysicsResult::Success)
        {
            LOG_ERROR("FUR_DEBUG %s", "円筒のカプセルコライダーを設定できません");
            return false;
        }

        auto* shelter = ctx.ScopeRef.SpawnObject<Entity>();
        if (!shelter)
        {
            LOG_ERROR("FUR_DEBUG %s", "雨宿りの体積を置く Entity を作成できません");
            return false;
        }
        shelter->SetPosition(GetRainShelterPosition(false));
        // 左右の振れを含めた円筒の半幅は 0.40 m。各方向に 0.05 m の余裕を取る。
        auto* box = ctx.WorldRef.CreateComponent<ColliderComponent>(shelter);
        if (!box || box->SetBox({0.45f, 0.50f, 0.30f}) != EPhysicsResult::Success)
        {
            LOG_ERROR("FUR_DEBUG %s", "雨宿りの箱のコライダーを設定できません");
            return false;
        }
        if (!ctx.WorldRef.CreateComponent<Gameplay::RainShelterVolume>(shelter))
        {
            LOG_ERROR("FUR_DEBUG %s", "雨宿りの体積を追加できません");
            return false;
        }

        if (initialWetness >= 0.0f)
        {
            coat->SetWetness(initialWetness);
            coat->SetWetnessFrozen(true);
        }
        skin->SetSkeletalAsset(asset);
        skin->SetPlaying(false);
        skin->SetMaterial(fallback);
        skin->SetCastShadow(true);
        skin->SetVisible(true);
        m_World = &ctx.WorldRef;
        m_CylinderId = cylinder->GetObjectId();
        m_RainShelterId = shelter->GetObjectId();

        Container::TSharedPtr<const Asset::AssetSystem> assets;
        if (getAssets.IsBound())
        {
            assets = getAssets.Invoke();
        }
#if NORVES_BUILD_DEVELOPMENT
        // 目録がないときは資産フォルダーの JSON を読む。
        if (!assets)
        {
            assets = Container::MakeShared<Asset::AssetSystem>();
        }
#endif
        m_FixedShellCount = fixedShellCount;
        m_bMaterialPending = true;
        m_Material.Load(ctx.RenderResourcesRef, assets, "Assets/Materials/Fur/phantom.furmat.json");
        UpdateMaterial(*skin);

        m_RenderWorld = &ctx.EngineRef.GetRenderWorld();
        m_PreviousWind = m_RenderWorld->GetRenderingCoordinator().GetWindParameters();
        auto wind = Rendering::MakeDefaultWindParameters();
        wind.bEnabled = true;
        m_RenderWorld->SetWindParameters(wind);
        return true;
    }

#if NORVES_BUILD_DEVELOPMENT
    void FurDebugScene::ScheduleCoatShake(float atSeconds)
    {
        if (auto* coat = GetCylinderCoat())
        {
            m_ShakeAtSeconds = atSeconds;
            coat->SetWetnessFrozen(false);
        }
    }
#endif

    Component::FurCoatComponent* FurDebugScene::GetCylinderCoat() const
    {
        return FindCoat(m_World ? m_World->FindEntityByObjectId(m_CylinderId) : nullptr);
    }

    bool FurDebugScene::IsRainShelterOverCylinder() const
    {
        const auto* shelter = m_World ? m_World->FindEntityByObjectId(m_RainShelterId) : nullptr;
        return shelter && shelter->GetPosition() == GetCenter();
    }

    void FurDebugScene::SetRainShelterOverCylinder(bool bOverCylinder)
    {
        if (auto* shelter = m_World ? m_World->FindEntityByObjectId(m_RainShelterId) : nullptr)
        {
            shelter->SetPosition(GetRainShelterPosition(bOverCylinder));
        }
    }

    void FurDebugScene::UpdateMaterial(Component::SkinnedMeshComponent& skin)
    {
        const auto state = m_Material.GetState();
        if (state == Rendering::FurMaterialAssetState::Loading)
        {
            return;
        }
        m_bMaterialPending = false;
        if (state == Rendering::FurMaterialAssetState::Failed)
        {
            LOG_ERROR("FUR_DEBUG ファー材質を読み込めないため石畳を使います。%s", m_Material.GetError().c_str());
            return;
        }
        if (state != Rendering::FurMaterialAssetState::Ready)
        {
            return;
        }
        if (m_FixedShellCount != 0)
        {
            const auto& desc = m_Material.GetDesc();
            auto params = desc.Params;
            params.LayerCount = m_FixedShellCount;
            params.LodLevelCount = 1;
            params.LodLevels[0] = {0.0f, m_FixedShellCount};
            if (!m_Material.SetValues(params, desc.Regions, desc.RegionCount))
            {
                LOG_ERROR("FUR_DEBUG 殻数を固定できないため石畳を使います");
                return;
            }
        }
        if (!skin.SetMaterial(0u, m_Material.GetMaterial()))
        {
            LOG_ERROR("FUR_DEBUG ファー材質を円筒に割り当てられないため石畳を使います");
        }
    }

    void FurDebugScene::Tick(double worldDeltaSeconds, const Engine::DeterministicCapture& capture)
    {
        auto* cylinder = m_World ? m_World->FindEntityByObjectId(m_CylinderId) : nullptr;
        if (!cylinder)
        {
            Stop();
            return;
        }
        const bool bAtOrBeforeEpoch = capture.IsEnabled() && capture.GetEpochFrames() == 0;
#if NORVES_BUILD_DEVELOPMENT
        auto* coat = FindCoat(cylinder);
        // 濡れ度は PostPhysics で更新するので、ここでは前のフレームの時刻と組にする。
        if (coat && !bAtOrBeforeEpoch)
        {
            const double remaining = coat->GetShakeRemainingSeconds();
            const bool bShaking = remaining > 0.0;
            if (m_Seconds >= m_NextWetnessLogSeconds || bShaking != m_bWasShaking)
            {
                LOG_INFO("COAT_WETNESS time=%.3f wetness=%.6f shake_remaining=%.3f",
                         m_Seconds, coat->GetWetness(), remaining);
                m_NextWetnessLogSeconds = m_Seconds + (bShaking ? 0.1 : 1.0);
                m_bWasShaking = bShaking;
            }
        }
#endif
        if (m_bMaterialPending)
        {
            auto* skin = cylinder->GetComponent<Component::SkinnedMeshComponent>();
            if (!skin)
            {
                Stop();
                return;
            }
            UpdateMaterial(*skin);
        }
        m_Seconds = bAtOrBeforeEpoch ? 0.0 : m_Seconds + worldDeltaSeconds;
#if NORVES_BUILD_DEVELOPMENT
        if (bAtOrBeforeEpoch && capture.IsEpochActive())
        {
            // 次の Tick で基準フレームの終わりの濡れ度を 0 秒として記録する。
            m_NextWetnessLogSeconds = 0.0;
        }
        if (coat && m_ShakeAtSeconds >= 0.0f && m_Seconds >= m_ShakeAtSeconds &&
            (!capture.IsEnabled() || capture.IsEpochActive()))
        {
            const double frameStart = m_Seconds - worldDeltaSeconds;
            const double delaySeconds = std::clamp(m_ShakeAtSeconds - frameStart, 0.0, worldDeltaSeconds);
            coat->Shake(Rendering::CoatShakeDefaultDurationSeconds, delaySeconds);
            m_ShakeAtSeconds = -1.0f;
            // 1 フレームで身震いが終わっても、次の Tick で記録する。
            m_NextWetnessLogSeconds = m_Seconds;
        }
#endif
        auto position = GetCenter();
        position.x += 0.15f * static_cast<float>(std::sin(NorvesLib::Math::Constants::TWO_PI * m_Seconds));
        cylinder->SetPosition(position);
    }

    void FurDebugScene::Stop()
    {
        if (m_RenderWorld)
        {
            m_RenderWorld->SetWindParameters(m_PreviousWind);
            m_RenderWorld = nullptr;
        }
        // 円筒はモードのスコープが破棄する。材質の解放前にスキンから資産と割り当てを外す。
        if (m_World)
        {
            if (auto* cylinder = m_World->FindEntityByObjectId(m_CylinderId))
            {
                if (auto* skin = cylinder->GetComponent<Component::SkinnedMeshComponent>())
                {
                    skin->SetSkeletalAsset({});
                }
            }
            m_World = nullptr;
        }
        m_Material.Reset();
        m_bMaterialPending = false;
        m_CylinderId = 0;
        m_RainShelterId = 0;
        m_Seconds = 0.0;
#if NORVES_BUILD_DEVELOPMENT
        m_ShakeAtSeconds = -1.0f;
        m_NextWetnessLogSeconds = 0.0;
        m_bWasShaking = false;
#endif
    }
}
