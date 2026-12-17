// 確認ビューアで表示中の資産 1 本の位置と再生状態を引き継ぎ、新しい親子に差し替える。
#include "GameModes/AssetPreview/AssetPreviewSwap.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Component/MegaGeometryComponent.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "GameModes/AssetPreview/AssetPreviewMode.h"

#include <algorithm>
#include <utility>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    using Core::Entity;
    using Core::GameMode::GameModeContext;

    namespace
    {
        bool RemovePlacement(GameModeContext& ctx, Entity* parent)
        {
            // 骨格の取り付けが途中で失敗すると、コンポーネントのない子も追跡されている。
            const auto children = parent->GetChildEntities();
            for (Entity* child : children)
            {
                ctx.ScopeRef.Untrack(child);
            }
            ctx.ScopeRef.Untrack(parent);
            if (ctx.WorldRef.RemoveEntity(parent))
            {
                return true;
            }

            // 削除を受け付けなかった親子はモード終了時に回収する。
            ctx.ScopeRef.TrackObject(parent);
            for (Entity* child : children)
            {
                ctx.ScopeRef.TrackObject(child);
            }
            return false;
        }
    } // namespace

    AssetViewerCarryState CaptureAssetPreviewCarryState(GameModeContext& ctx, const AssetPreviewData& data,
                                                        const AssetPreviewInstance& instance)
    {
        AssetViewerCarryState state;
        const auto& controller = data.m_Rig.GetController();
        state.bHasCamera = data.m_Rig.GetCamera() != nullptr;
        state.CameraPosition = controller.GetPosition();
        state.CameraYaw = controller.GetYaw();
        state.CameraPitch = controller.GetPitch();
        state.TurntableAngleDegrees = instance.TurntableAngleDegrees;
        state.TurntableDegreesPerSecond = instance.TurntableDegreesPerSecond;
        state.bTurntablePaused = instance.bTurntablePaused;
        if (instance.Skeletal && instance.Skeletal->Asset)
        {
            if (const auto* component = instance.ResolveSkinnedMesh(ctx.WorldRef))
            {
                state.Playback = CaptureAssetPreviewPlayback(*component, *instance.Skeletal->Asset);
            }
        }
        return state;
    }

    bool ReplaceAssetPreviewInstance(GameModeContext& ctx, AssetPreviewData& data, size_t index,
                                     AssetPreviewReplacement&& replacement, const AssetViewerCarryState& state,
                                     Core::Container::String& outReason)
    {
        outReason.clear();
        Entity* parent = nullptr;
        const auto fail = [&](const char* reason)
        {
            if (parent)
            {
                RemovePlacement(ctx, parent);
            }
            if (replacement.Model.IsValid())
            {
                ctx.RenderResourcesRef.MegaGeometry().ReleaseModel(replacement.Model);
                replacement.Model = Core::Rendering::ModelHandle::Invalid();
            }
            outReason = reason;
            return false;
        };

        if (index >= data.m_Instances.size())
        {
            return fail("invalid_index");
        }
        auto& instance = data.m_Instances[index];
        Entity* oldParent = ctx.WorldRef.FindEntityByObjectId(instance.ParentId);
        Entity* oldChild = ctx.WorldRef.FindEntityByObjectId(instance.ChildId);
        if (!oldParent || !oldChild || oldChild->GetParentEntity() != oldParent ||
            oldParent->IsPendingDestroy() || oldChild->IsPendingDestroy())
        {
            return fail("missing_instance");
        }
        if (!IsValidAssetPreviewBounds(replacement.Bounds))
        {
            return fail("invalid_bounds");
        }
        if (instance.bSkeletal)
        {
            if (!replacement.Skeletal || !replacement.Skeletal->Asset || !replacement.Skeletal->Asset->IsLoaded() ||
                !replacement.Skeletal->Asset->IsValid() || !data.m_MaterialBuilder ||
                replacement.Model.IsValid() || replacement.MegaMesh.IsValid())
            {
                return fail("invalid_skeletal");
            }
        }
        else if (!replacement.Model.IsValid() || !replacement.MegaMesh.IsValid() || replacement.Skeletal)
        {
            return fail("invalid_model");
        }

        parent = ctx.ScopeRef.SpawnObject<Entity>();
        if (!parent)
        {
            return fail("parent_spawn_failed");
        }
        parent->SetPosition(oldParent->GetPosition());
        const float radians = state.TurntableAngleDegrees * Math::Constants::PI / 180.0f;
        parent->SetLocalRotation(Math::Quaternion(Math::Vector3::UnitY, radians));

        // 回転の中心を動かさず、新しい境界の底を床に合わせる。
        const auto& bounds = replacement.Bounds;
        const Math::Vector3 center = bounds.Min * 0.5f + bounds.Max * 0.5f;
        const Math::Vector3 localPosition(-center.x, -bounds.Min.y, -center.z);
        uint64_t childId = 0;
        Core::Container::VariableArray<AssetViewerBonePair> bonePairs;
        if (instance.bSkeletal)
        {
            const auto& result = *replacement.Skeletal;
            auto* component = AttachAssetPreviewSkeletal(ctx, *data.m_MaterialBuilder, result,
                                                        data.m_FallbackMaterial, localPosition, 0.0f, parent);
            if (!component)
            {
                return fail("skeletal_attach_failed");
            }
            const auto& materials = replacement.SkinSlotMaterials;
            if (std::any_of(materials.begin(), materials.end(), [](const auto& handle) { return handle.IsValid(); }))
            {
                const uint32_t slotCount = component->GetMaterialSlotCount();
                if (slotCount != materials.size())
                {
                    return fail("material_slot_mismatch");
                }
                for (uint32_t i = 0; i < slotCount; ++i)
                {
                    const auto material = materials[i].IsValid() ? materials[i] : data.m_FallbackMaterial;
                    if (!component->SetSlotMaterial(i, material))
                    {
                        return fail("material_bind_failed");
                    }
                }
            }
            childId = component->GetOwnerId();
            // クリップがなくなった場合も、バインド姿勢で新版を表示する。
            (void)RestoreAssetPreviewPlayback(*component, *result.Asset, state.Playback);
            if (const auto& skeleton = result.Asset->GetSkeleton())
            {
                BuildAssetViewerBonePairs(skeleton->GetPoseRuntime().Parents, bonePairs);
            }
        }
        else
        {
            Entity* child = ctx.ScopeRef.SpawnObject<Entity>(parent);
            if (!child)
            {
                return fail("child_spawn_failed");
            }
            child->SetLocalPosition(localPosition);
            auto* component = ctx.WorldRef.CreateComponent<Core::Component::MegaGeometryComponent>(child);
            if (!component)
            {
                return fail("model_attach_failed");
            }
            component->SetMegaMeshHandle(replacement.MegaMesh);
            component->SetCastShadow(true);
            childId = child->GetObjectId();
        }

        if (childId == 0)
        {
            return fail("missing_child");
        }
        if (!instance.bSkeletal)
        {
            ctx.ScopeRef.TrackModel(replacement.Model);
            replacement.Model = Core::Rendering::ModelHandle::Invalid();
        }
        if (!RemovePlacement(ctx, oldParent))
        {
            return fail("remove_failed");
        }
        instance.ParentId = parent->GetObjectId();
        instance.ChildId = childId;
        instance.MegaMesh = replacement.MegaMesh;
        instance.Skeletal = std::move(replacement.Skeletal);
        instance.BonePairs = std::move(bonePairs);
        instance.Version = replacement.Version;
        instance.LoadMilliseconds = replacement.LoadMilliseconds;
        instance.RequestId = 0;
        instance.TurntableDegreesPerSecond = state.TurntableDegreesPerSecond;
        instance.bTurntablePaused = state.bTurntablePaused;
        instance.TurntableAngleDegrees = state.TurntableAngleDegrees;
        return true;
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
