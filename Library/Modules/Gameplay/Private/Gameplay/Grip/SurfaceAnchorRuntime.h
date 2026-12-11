// メッシュ Component ごとの LOD0 固定と表面アンカーの通知を管理する。
// メッシュが World の外にあり相手が生きていれば復元を保留し、World に戻ったときに元の LOD を戻す。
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
        void ServicePendingRestores(Core::World& world);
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
            bool bPendingRestore = false;
            uint64_t PendingTicks = 0;
            Core::EntityHandle ReleaseTarget{};
        };

        void SetPendingRestore(LodLock& lock, bool pending);

        Core::Container::VariableArray<LodLock> m_LodLocks;
        size_t m_PendingRestoreCount = 0;
        uint64_t m_Epoch = 0;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
