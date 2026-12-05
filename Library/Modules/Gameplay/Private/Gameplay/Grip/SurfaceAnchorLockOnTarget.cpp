#include "Gameplay/Grip/SurfaceAnchorLockOnTarget.h"

#include "Gameplay/Grip/SurfaceAttachComponent.h"
#include "Math/Transform.h"
#include "Object/Entity.h"
#include "Object/World.h"

#include <cmath>

namespace NorvesLib::Modules::Gameplay::Grip
{
    SurfaceAnchorLockOnTarget::SurfaceAnchorLockOnTarget(uint64_t propEntityId, uint64_t targetEntityId, float radius)
        : m_PropEntityId(propEntityId), m_TargetEntityId(targetEntityId), m_Radius(radius)
    {
    }

    Core::Container::TSharedPtr<SurfaceAnchorLockOnTarget> SurfaceAnchorLockOnTarget::Create(
        const SurfaceAttachComponent& attach, float radius)
    {
        if (!attach.IsAttached())
        {
            return nullptr;
        }

        const auto* prop = attach.GetOwner();
        const auto* world = prop ? prop->GetWorld() : nullptr;
        const auto* target = world ? world->ResolveEntityHandle(attach.GetTarget()) : nullptr;
        if (!target || prop->GetObjectId() == 0 || target->GetObjectId() == 0)
        {
            return nullptr;
        }

        return Core::Container::MakeShared<SurfaceAnchorLockOnTarget>(prop->GetObjectId(), target->GetObjectId(), radius);
    }

    bool SurfaceAnchorLockOnTarget::TryResolve(const Core::World& world, Core::Camera::LockOnPoint& out) const
    {
        const auto* prop = world.FindEntityByObjectId(m_PropEntityId);
        if (!prop || prop->IsPendingDestroy() || !prop->IsActive())
        {
            return false;
        }

        const auto* attach = prop->GetComponent<SurfaceAttachComponent>();
        if (!attach || !attach->IsAttached())
        {
            return false;
        }

        const auto* target = world.ResolveEntityHandle(attach->GetTarget());
        if (!target || target->IsPendingDestroy() || !target->IsActive() || target->GetObjectId() != m_TargetEntityId)
        {
            return false;
        }

        const auto& frame = attach->GetAnchorFrame();
        const auto& position = frame.Position;
        if (!frame.bValid || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            return false;
        }

        // 相手の描画補間による平行移動をアンカーの位置に反映する。
        const auto renderOffset = target->GetRenderWorldTransform().position - target->GetWorldTransform().position;
        out = {position + renderOffset, m_Radius};
        return true;
    }
} // namespace NorvesLib::Modules::Gameplay::Grip
