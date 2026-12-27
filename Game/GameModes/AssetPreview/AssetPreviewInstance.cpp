#include "GameModes/AssetPreview/AssetPreviewInstance.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Math/Transform.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"

#include <cmath>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using NorvesLib::Core::Container::Span;
    namespace Math = NorvesLib::Math;

    Component::SkinnedMeshComponent* AssetPreviewInstance::ResolveSkinnedMesh(World& world) const
    {
        if (!bSkeletal)
        {
            return nullptr;
        }
        Entity* child = world.FindEntityByObjectId(ChildId);
        if (!child || !child->IsActive() || child->IsPendingDestroy())
        {
            return nullptr;
        }
        Entity* parent = child->GetParentEntity();
        if (!parent || parent->GetObjectId() != ParentId || !parent->IsActive() || parent->IsPendingDestroy())
        {
            return nullptr;
        }
        auto* component = child->GetComponent<Component::SkinnedMeshComponent>();
        return component && component->IsActive() && !component->IsPendingDestroy() ? component : nullptr;
    }

    void TickAssetPreviewTurntables(World& world, Span<AssetPreviewInstance> instances, float deltaTime)
    {
        for (AssetPreviewInstance& instance : instances)
        {
            if (instance.bTurntablePaused || instance.TurntableDegreesPerSecond == 0.0f)
            {
                continue;
            }
            Entity* parent = world.FindEntityByObjectId(instance.ParentId);
            if (!parent || !parent->IsActive() || parent->IsPendingDestroy())
            {
                continue;
            }

            float angle = std::fmod(instance.TurntableAngleDegrees + instance.TurntableDegreesPerSecond * deltaTime,
                                    360.0f);
            if (angle < 0.0f)
            {
                angle += 360.0f;
            }
            // ごく小さい負の角度に 360 を足すと、丸めで 360 になることがある。
            instance.TurntableAngleDegrees = angle < 360.0f ? angle : 0.0f;
            const float radians = instance.TurntableAngleDegrees * Math::Constants::PI / 180.0f;
            parent->SetLocalRotation(Math::Quaternion(Math::Vector3::UnitY, radians));
        }
    }

    void DrawAssetPreviewSkeletonLines(Span<const AssetPreviewInstance> instances)
    {
        auto* engine = Engine::GEngine;
        if (!engine)
        {
            return;
        }
        auto& draw = GEngine.GetDebugDraw();
        const Math::Vector4 color(0.0f, 1.0f, 1.0f, 1.0f);
        for (const AssetPreviewInstance& instance : instances)
        {
            if (instance.BonePairs.empty())
            {
                continue;
            }
            const auto* component = instance.ResolveSkinnedMesh(engine->GetWorld());
            if (!component)
            {
                continue;
            }
            for (const AssetViewerBonePair& pair : instance.BonePairs)
            {
                Math::Transform parent, child;
                if (component->TryGetJointWorldTransform(pair.Parent, parent) &&
                    component->TryGetJointWorldTransform(pair.Child, child))
                {
                    draw.AddLine(parent.position, child.position, color, Rendering::DebugDrawDepth::Overlay);
                }
            }
        }
    }
} // namespace Game::GameModes

#endif
