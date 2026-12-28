// 骨を固定した円筒にファー材質を割り当て、移動と風を制御する。
#include "GameModes/Rendering3DTest/FurDebugScene.h"

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Component/FurCoatComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Debug/TuningRegistry.h"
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

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Private/Asset/FurMaterialJson.h"
#endif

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
            mesh.SetVertices(std::move(vertices));
            mesh.SetIndices(std::move(indices));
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
        if (m_World)
        {
            Stop();
        }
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
        RegisterCoatTuning(*coat);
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

    void FurDebugScene::RegisterCoatTuning(const Component::FurCoatComponent& coat)
    {
        if (!Engine::GEngine)
        {
            return;
        }
        auto* group = Engine::GEngine->GetTuningRegistry().RegisterGroup("fur_coat");
        if (!group)
        {
            return;
        }
        m_CoatGroup = group;
        group->SetLabel("毛の力");
        auto& values = m_CoatValues;
        values = {coat.getStiffness(), coat.getGravityScale(), coat.getInertiaScale(),
                  coat.getFrequencyHz(), coat.getDampingRatio(), coat.getMaxForce()};
        const auto initial = values;
        group->Float("stiffness", &values.Stiffness, 1.0f, 1000.0f, "m/s²", "毛の硬さ");
        group->Float("gravityScale", &values.GravityScale, 0.0f, 4.0f, "倍", "重力の倍率");
        group->Float("inertiaScale", &values.InertiaScale, 0.0f, 4.0f, "倍", "慣性の倍率");
        group->Float("frequencyHz", &values.FrequencyHz, 0.01f, 60.0f, "Hz", "ばねの周波数");
        group->Float("dampingRatio", &values.DampingRatio, 0.05f, 1.0f, {}, "減衰比");
        group->Float("maxForce", &values.MaxForce, 0.0f, Rendering::FurCoatMaxForce, {}, "毛の力の上限");
        group->SetChangedHandler([this, previous = initial]() mutable
        {
            auto* target = GetCylinderCoat();
            if (!target || !Rendering::IsValidFurCoatDynamicsParams(m_CoatValues))
            {
                m_CoatValues = previous;
                return false;
            }
            target->getStiffness() = m_CoatValues.Stiffness;
            target->getGravityScale() = m_CoatValues.GravityScale;
            target->getInertiaScale() = m_CoatValues.InertiaScale;
            target->getFrequencyHz() = m_CoatValues.FrequencyHz;
            target->getDampingRatio() = m_CoatValues.DampingRatio;
            target->getMaxForce() = m_CoatValues.MaxForce;
            previous = m_CoatValues;
            return true;
        });
    }

#if NORVES_BUILD_DEVELOPMENT
    void FurDebugScene::SyncMaterialTuning()
    {
        m_MaterialValues = m_Material.GetDesc().Params;
        const auto& color = m_MaterialValues.UndercoatColor;
        m_UndercoatColor = {color[0], color[1], color[2]};
    }

    void FurDebugScene::RegisterMaterialTuning()
    {
        if (!Engine::GEngine)
        {
            return;
        }
        NorvesLib::Debug::TuningSource source;
        source.Path = m_Material.GetSourceJsonPath();
        if (source.Path.empty())
        {
            return;
        }
        source.Validate = [](Container::Span<const uint8_t> bytes)
        {
            Asset::FurMaterialDesc parsed;
            Container::AnsiString error;
            return Asset::ParseFurMaterialJson(bytes, parsed, error);
        };
        source.Reload = [this]()
        {
            if (!m_Material.ReloadJsonValues(m_FixedShellCount != 0))
            {
                return false;
            }
            SyncMaterialTuning();
            return true;
        };
        auto* group = Engine::GEngine->GetTuningRegistry().RegisterGroup("fur", std::move(source));
        if (!group)
        {
            return;
        }
        m_MaterialGroup = group;
        SyncMaterialTuning();
        group->SetLabel("ファー材質");

        // 登録と反映で同じ欄を使い、密度や起動時に固定した殻数、距離ごとの段は書き換えない。
        using Params = Rendering::FurParams;
        struct Field
        {
            const char* Name;
            float Params::*Member;
            float Min;
            float Max;
            const char* Label;
            const char* Unit = "";
        };
        static constexpr Field fields[] = {
            {"maxLengthMeters", &Params::MaxLengthMeters, 0.001f, 0.2f, "毛の最大長", "m"},
            {"lengthScale", &Params::LengthScale, 0.0f, 4.0f, "長さの倍率", "倍"},
            {"clumpSize", &Params::ClumpSize, 0.0001f, 1.0f, "毛束の幅"},
            {"clumpStrength", &Params::ClumpStrength, 0.0f, 1.0f, "束ねる強さ"},
            {"rootRadius", &Params::RootRadius, 0.0001f, 1.0f, "根元の半径"},
            {"tipRadius", &Params::TipRadius, 0.0f, 1.0f, "毛先の半径"},
            {"thicknessExponent", &Params::ThicknessExponent, 0.0001f, 16.0f, "細りの指数"},
            {"undercoatAlbedoMix", &Params::UndercoatAlbedoMix, 0.0f, 1.0f, "下毛に地色を混ぜる割合"},
            {"aoRoot", &Params::AoRoot, 0.0f, 1.0f, "根元の明るさ"},
            {"aoExponent", &Params::AoExponent, 0.0001f, 16.0f, "遮蔽の指数"},
            {"tilt", &Params::Tilt, 0.0f, 1.0f, "毛の傾き"},
            {"windResponse", &Params::WindResponse, 0.0f, 1.0f, "風への応答"},
            {"wetDarken", &Params::WetDarken, 0.0f, 1.0f, "濡れたときの暗さの増加"},
            {"wetDesaturate", &Params::WetDesaturate, 0.0f, 1.0f, "濡れたときの彩度の低下"},
            {"wetRoughness", &Params::WetRoughness, 0.0f, 1.0f, "濡れたときの粗さの低下"},
            {"wetGloss", &Params::WetGloss, 0.0f, 1.0f, "濡れたときの光沢の増加"},
            {"wetLengthCollapse", &Params::WetLengthCollapse, 0.0f, 1.0f, "濡れたときの長さの縮み"},
            {"wetThicken", &Params::WetThicken, 0.0f, 4.0f, "濡れたときの半径の増加率"},
            {"wetClump", &Params::WetClump, 0.0f, 1.0f, "濡れたときの束ねる強さの増加"},
            {"wetSag", &Params::WetSag, 0.0f, 1.0f, "濡れたときの垂れ下がり"},
        };
        for (const auto& field : fields)
        {
            group->Float(field.Name, &(m_MaterialValues.*field.Member), field.Min, field.Max, field.Unit, field.Label)
                .Key(Container::String("fur.") + field.Name);
        }
        group->Color("undercoatColor", &m_UndercoatColor, "下毛の色").Key("fur.undercoatColor");
        group->SetChangedHandler([this]()
        {
            const auto& desc = m_Material.GetDesc();
            auto params = desc.Params;
            for (const auto& field : fields)
            {
                params.*field.Member = m_MaterialValues.*field.Member;
            }
            params.UndercoatColor[0] = m_UndercoatColor.x;
            params.UndercoatColor[1] = m_UndercoatColor.y;
            params.UndercoatColor[2] = m_UndercoatColor.z;
            if (!m_Material.SetValues(params, desc.Regions, desc.RegionCount))
            {
                SyncMaterialTuning();
                return false;
            }
            return true;
        });
    }
#endif

    void FurDebugScene::UnregisterTuning()
    {
        const auto unregister = [](NorvesLib::Debug::TuningGroup*& group)
        {
            if (group && Engine::GEngine)
            {
                Engine::GEngine->GetTuningRegistry().UnregisterGroup(group);
            }
            group = nullptr;
        };
#if NORVES_BUILD_DEVELOPMENT
        unregister(m_MaterialGroup);
        m_MaterialValues = {};
        m_UndercoatColor = {};
#endif
        unregister(m_CoatGroup);
        m_CoatValues = {};
    }

    void FurDebugScene::UpdateMaterial(Component::SkinnedMeshComponent& skin)
    {
        const auto state = m_Material.GetState();
        if (state == Rendering::FurMaterialAssetState::Loading)
        {
            return;
        }
        m_bMaterialPending = false;
        if (state != Rendering::FurMaterialAssetState::Ready)
        {
            UnregisterTuning();
            if (state == Rendering::FurMaterialAssetState::Failed)
            {
                LOG_ERROR("FUR_DEBUG ファー材質を読み込めないため石畳を使います。%s", m_Material.GetError().c_str());
            }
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
                UnregisterTuning();
                LOG_ERROR("FUR_DEBUG 殻数を固定できないため石畳を使います");
                return;
            }
        }
        if (!skin.SetMaterial(0u, m_Material.GetMaterial()))
        {
            UnregisterTuning();
            LOG_ERROR("FUR_DEBUG ファー材質を円筒に割り当てられないため石畳を使います");
            return;
        }
#if NORVES_BUILD_DEVELOPMENT
        RegisterMaterialTuning();
#endif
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
        UnregisterTuning();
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
