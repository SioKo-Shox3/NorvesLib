// メッシュ Component ごとの LOD0 固定と表面アンカーの通知を管理する。
#pragma once

#include "Container/VariableArray.h"
#include "Delegate/MulticastDelegate.h"
#include "Gameplay/Grip/SurfaceAnchorEvents.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::Gameplay::Grip
{
    class SurfaceAnchorRuntime
    {
    public:
        bool AcquireLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId);
        void ReleaseLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId);
        void Reset(Core::World* world);
        uint64_t GetEpoch() const { return m_Epoch; }

        void NotifyStuck(const SurfaceAnchorEvent& event) const;
        void NotifyPulled(const SurfaceAnchorEvent& event) const;

        Core::MulticastDelegate<const SurfaceAnchorEvent&> OnStuck;
        Core::MulticastDelegate<const SurfaceAnchorEvent&> OnPulled;

    private:
        struct LodLock
        {
            // 元の LOD を戻すときに最初に探す Entity。
            Core::EntityHandle Target;
            uint64_t MeshComponentId;
            size_t Count;
            int32_t PreviousLod;
        };

        Core::Container::VariableArray<LodLock> m_LodLocks;
        uint64_t m_Epoch = 0;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
