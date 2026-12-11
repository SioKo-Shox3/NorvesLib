#include "Gameplay/Grip/SurfaceAnchorLockOnTarget.h"

#include "Gameplay/Grip/SurfaceAttachComponent.h"
#include "Math/MatrixUtils.h"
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
        const auto local = attach->GetAnchorLocalPosition();
        if (!frame.bValid || !std::isfinite(local.x) || !std::isfinite(local.y) || !std::isfinite(local.z))
        {
            return false;
        }

        // 相手ローカルのアンカー点に回転とスケールを含む描画用のワールド変換を適用し、描画中のスキン上の注視点を求める。
        const auto render = target->GetRenderWorldTransform();
        const auto renderMatrix = Math::MatrixUtils::CreateWorldRowVector(render.position, render.rotation, render.scale);
        const auto point = Math::MatrixUtils::TransformPointRowVector(renderMatrix, local);
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
        {
            return false;
        }

        out = {point, m_Radius};
        return true;
    }
} // namespace NorvesLib::Modules::Gameplay::Grip
