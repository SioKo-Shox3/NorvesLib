// 刺さった物の表面のアンカーの点を注視点にする。
#pragma once

#include "Camera/LockOnTarget.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Modules::Gameplay::Grip
{
    class SurfaceAttachComponent;

    // 呼び出し側が共有参照を持ち、カメラは弱参照で毎フレーム解決する。
    class SurfaceAnchorLockOnTarget final : public Core::Camera::ILockOnTarget
    {
    public:
        SurfaceAnchorLockOnTarget(uint64_t propEntityId, uint64_t targetEntityId, float radius);

        // 取り付け済みのコンポーネントから作る。持ち主と相手の ID が必要。
        static Core::Container::TSharedPtr<SurfaceAnchorLockOnTarget> Create(const SurfaceAttachComponent& attach,
                                                                           float radius);

        bool TryResolve(const Core::World& world, Core::Camera::LockOnPoint& out) const override;
        uint64_t GetEntityId() const override { return m_TargetEntityId; }
        uint64_t GetPropEntityId() const { return m_PropEntityId; }

    private:
        uint64_t m_PropEntityId;
        uint64_t m_TargetEntityId;
        float m_Radius;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
