// メッシュ Component ごとの LOD0 固定と表面アンカーの通知を管理する。
// World の外にあるメッシュは、破棄が確認できるまで復元待ちに残し、World に戻ったときに元の LOD を戻す。
#pragma once

#include "Container/VariableArray.h"
#include "Delegate/MulticastDelegate.h"
#include "Gameplay/Grip/SurfaceAnchorEvents.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class Entity;
    class World;
}

namespace NorvesLib::Modules::Gameplay::Grip
{
    class SurfaceAnchorRuntime
    {
    public:
        // World の Entity 除去通知を購読する。nullptr で購読を解除する。
        void BindWorld(Core::World* world);

        // メッシュの元の LOD を記録し、表面アンカーが使う間は LOD0 に固定する。
        bool AcquireLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId);
        // 最後の固定を解除し、見つからないメッシュは破棄の確認が取れるまで復元を保留する。
        void ReleaseLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId);
        // すべての固定を解除する。World が無い間は復元を保留する。
        void Reset(Core::World* world);
        // 破棄を確認した復元待ちを回収し、World に戻ったメッシュを定期的に探す。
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
            // メッシュ自身・持ち主の Entity・その祖先のいずれかが破棄予約された部分木のまま
            // World から外れたメッシュを、破棄されたものとみなしてこの印を付ける。
            // 最後の固定を ReleaseLodLock または Reset（World を渡した場合）で解除するときに
            // メッシュが World の外にあれば、元の LOD は戻らない（既知の限界）。
            // たとえば破棄予約した相手を World::RemoveInner で外し、World の外にいる間に固定を解除してから
            // メッシュの Component を別の Entity へ付け替えると、LOD0 の固定が残る。
            // World の Entity 除去通知では破棄と World::RemoveInner による切り離しを区別できず、
            // Gameplay から Component の破棄を確認できる API も Core にない。
            bool bMeshDestroyed = false;
            uint64_t PendingTicks = 0;
            Core::EntityHandle ReleaseTarget{};
        };

        static void HandleEntityRemoved(void* user, Core::Entity& entity);
        void OnEntityRemoved(const Core::Entity& entity);
        void SetPendingRestore(LodLock& lock, bool pending);

        Core::World* m_BoundWorld = nullptr;
        Core::Container::VariableArray<LodLock> m_LodLocks;
        size_t m_PendingRestoreCount = 0;
        uint64_t m_Epoch = 0;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
