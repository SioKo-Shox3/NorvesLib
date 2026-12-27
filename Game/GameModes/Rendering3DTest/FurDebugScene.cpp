// 骨を固定した円筒にファー材質を割り当て、移動と風を制御する。
#include "GameModes/Rendering3DTest/FurDebugScene.h"

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Asset/AssetSystem.h"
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

        NorvesLib::Math::Vector3 GetSkinPosition(const NorvesLib::Math::Vector3& cylinderPosition)
        {
            return {cylinderPosition.x + 1.5f, -1.0f, cylinderPosition.z};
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
                                const SkeletalAssetRef& skinPath)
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
        if (!skin || !ctx.WorldRef.CreateComponent<Component::FurCoatComponent>(cylinder))
        {
            return false;
        }
        skin->SetSkeletalAsset(asset);
        skin->SetPlaying(false);
        skin->SetMaterial(fallback);
        skin->SetCastShadow(true);
        skin->SetVisible(true);
        m_World = &ctx.WorldRef;
        m_CylinderId = cylinder->GetObjectId();

        Container::TSharedPtr<const Asset::AssetSystem> assets;
        if (getAssets.IsBound())
        {
            assets = getAssets.Invoke();
        }
        if (!skinPath.IsEmpty())
        {
            PrepareSkin(ctx, assets, skinPath, fallback);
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

    void FurDebugScene::PrepareSkin(GameMode::GameModeContext& ctx,
                                    const Container::TSharedPtr<const Asset::AssetSystem>& assets,
                                    const SkeletalAssetRef& skinPath, Rendering::MaterialHandle fallback)
    {
        const auto path = skinPath.GetLogicalPath();
        if (!assets)
        {
            LOG_WARNING("FUR_DEBUG 資産の目録がないためスキンを読み込めません path=%.*s",
                        static_cast<int>(path.size()), path.data());
            return;
        }
        auto& session = NorvesLib::Core::GEngine.GetSkeletalAssetSession();
        // 骨格とメッシュをまとめた資産は、目録ではモデルとして登録される。
        bool canLoad = assets->FindCookedVariant(path, Asset::AssetKind::Model).ShouldUseCooked();
#if NORVES_BUILD_DEVELOPMENT
        canLoad = canLoad || session.IsLooseSkeletalAllowed();
#endif
        if (!canLoad)
        {
            LOG_WARNING("FUR_DEBUG 指定したスキンが目録にありません path=%.*s",
                        static_cast<int>(path.size()), path.data());
            return;
        }
        const auto bound = session.BindSnapshot(assets);
        if (bound != SkeletalRuntimeStatus::Success && bound != SkeletalRuntimeStatus::Unchanged)
        {
            LOG_WARNING("FUR_DEBUG 骨格の読み込みに目録を設定できません path=%.*s status=%u",
                        static_cast<int>(path.size()), path.data(), static_cast<uint32_t>(bound));
            return;
        }

        auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
        auto* skin = entity ? ctx.WorldRef.CreateComponent<Component::SkinnedMeshComponent>(entity) : nullptr;
        if (!skin || !ctx.WorldRef.CreateComponent<Component::FurCoatComponent>(entity))
        {
            LOG_WARNING("FUR_DEBUG スキンの表示に必要なオブジェクトを作成できません path=%.*s",
                        static_cast<int>(path.size()), path.data());
            return;
        }
        entity->SetPosition(GetSkinPosition(GetCenter()));
        m_SkinId = entity->GetObjectId();
        skin->SetMaterial(fallback);
        skin->SetCastShadow(true);
        skin->SetVisible(true);
        m_SkinBinding.RequestSkeletal(skinPath);
        UpdateSkin(*skin);
    }

    Component::SkinnedMeshComponent* FurDebugScene::FindSkin() const
    {
        auto* entity = m_World && m_SkinId != 0 ? m_World->FindEntityByObjectId(m_SkinId) : nullptr;
        return entity ? entity->GetComponent<Component::SkinnedMeshComponent>() : nullptr;
    }

    void FurDebugScene::UpdateSkin(Component::SkinnedMeshComponent& skin)
    {
        const auto status = m_SkinBinding.GetStatus();
        if (status == Asset::AssetBindingStatus::Failed)
        {
            [[maybe_unused]] const auto path = m_SkinBinding.GetLogicalPath();
            LOG_WARNING("FUR_DEBUG スキンの読み込みに失敗しました path=%.*s",
                        static_cast<int>(path.size()), path.data());
            StopSkin();
            return;
        }
        if (status != Asset::AssetBindingStatus::Ready)
        {
            return;
        }
        Container::TSharedPtr<SkeletalAssetResource> asset;
        if (m_SkinBinding.TakeReadySkeletal(asset))
        {
            skin.SetSkeletalAsset(asset);
            m_SkinBinding.Reset();
        }
    }

    void FurDebugScene::StopSkin()
    {
        if (auto* skin = FindSkin())
        {
            skin->SetSkeletalAsset({});
            skin->SetMaterial(Rendering::MaterialHandle::Invalid());
        }
        m_SkinBinding.Reset();
        m_SkinId = 0;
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
            return;
        }
        if (auto* extraSkin = FindSkin())
        {
            // 共通材質は骨格の読み込み後も残り、すべてのスロットに適用される。
            extraSkin->SetMaterial(m_Material.GetMaterial());
        }
    }

    void FurDebugScene::Tick(float deltaTime, const Engine::DeterministicCapture& capture)
    {
        auto* cylinder = m_World ? m_World->FindEntityByObjectId(m_CylinderId) : nullptr;
        if (!cylinder)
        {
            Stop();
            return;
        }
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
        m_Seconds = capture.IsEnabled() ? capture.GetEpochSeconds() : m_Seconds + deltaTime;
        auto position = GetCenter();
        position.x += 0.15f * static_cast<float>(std::sin(NorvesLib::Math::Constants::TWO_PI * m_Seconds));
        cylinder->SetPosition(position);
        if (m_SkinId != 0)
        {
            auto* entity = m_World->FindEntityByObjectId(m_SkinId);
            auto* skin = entity ? entity->GetComponent<Component::SkinnedMeshComponent>() : nullptr;
            if (!skin)
            {
                StopSkin();
                return;
            }
            entity->SetPosition(GetSkinPosition(position));
            UpdateSkin(*skin);
        }
    }

    void FurDebugScene::Stop()
    {
        if (m_RenderWorld)
        {
            m_RenderWorld->SetWindParameters(m_PreviousWind);
            m_RenderWorld = nullptr;
        }
        StopSkin();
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
        m_Seconds = 0.0;
    }
}
