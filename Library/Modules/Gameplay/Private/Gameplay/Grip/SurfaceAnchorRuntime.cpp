#include "Gameplay/Grip/SurfaceAnchorRuntime.h"

#include "Component/SkinnedMeshComponent.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

#include <algorithm>

namespace NorvesLib::Modules::Gameplay::Grip
{
    namespace
    {
        Core::Component::SkinnedMeshComponent* FindMeshInEntity(const Core::Entity* entity, uint64_t meshComponentId)
        {
            if (!entity)
            {
                return nullptr;
            }

            for (auto* component : entity->GetComponents())
            {
                auto* mesh = Core::CastTo<Core::Component::SkinnedMeshComponent>(component);
                if (mesh && mesh->GetComponentId() == meshComponentId && !mesh->IsPendingDestroy())
                {
                    return mesh;
                }
            }
            return nullptr;
        }

        Core::Component::SkinnedMeshComponent* FindMeshForRestoreInEntity(const Core::Entity* entity,
                                                                          uint64_t meshComponentId)
        {
            if (!entity)
            {
                return nullptr;
            }

            // World が破棄するまでは、破棄予約中のメッシュにも元の値を戻せる。
            for (auto* inner : entity->GetInners())
            {
                auto* mesh = Core::CastTo<Core::Component::SkinnedMeshComponent>(inner);
                if (mesh && mesh->GetComponentId() == meshComponentId)
                {
                    return mesh;
                }
            }
            return nullptr;
        }

        Core::Component::SkinnedMeshComponent* FindMeshInSubtree(const Core::Entity& entity, uint64_t meshComponentId)
        {
            if (auto* mesh = FindMeshForRestoreInEntity(&entity, meshComponentId))
            {
                return mesh;
            }

            for (auto* inner : entity.GetInners())
            {
                if (auto* child = Core::CastTo<Core::Entity>(inner))
                {
                    if (auto* mesh = FindMeshInSubtree(*child, meshComponentId))
                    {
                        return mesh;
                    }
                }
            }
            return nullptr;
        }

        // 付け替えられたメッシュを探すため、相手に見つからなければ World 全体をたどる。
        Core::Component::SkinnedMeshComponent* FindMeshForRestore(const Core::World& world, Core::EntityHandle target,
                                                                 uint64_t meshComponentId, Core::EntityHandle releaseTarget = {})
        {
            if (auto* mesh = FindMeshForRestoreInEntity(world.ResolveEntityHandle(target), meshComponentId))
            {
                return mesh;
            }

            if (releaseTarget.IsValid() && releaseTarget != target)
            {
                if (auto* mesh = FindMeshForRestoreInEntity(world.ResolveEntityHandle(releaseTarget), meshComponentId))
                {
                    return mesh;
                }
            }

            for (auto* inner : world.GetInners())
            {
                if (auto* root = Core::CastTo<Core::Entity>(inner))
                {
                    if (auto* mesh = FindMeshInSubtree(*root, meshComponentId))
                    {
                        return mesh;
                    }
                }
            }
            return nullptr;
        }

        bool IsLiveTarget(const Core::World& world, Core::EntityHandle target)
        {
            const auto* entity = world.ResolveEntityHandle(target);
            return entity && !entity->IsPendingDestroy();
        }
    }

    bool SurfaceAnchorRuntime::AcquireLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId)
    {
        auto* mesh = FindMeshInEntity(world.ResolveEntityHandle(target), meshComponentId);
        if (!mesh)
        {
            return false;
        }

        for (auto& lock : m_LodLocks)
        {
            if (lock.MeshComponentId == meshComponentId)
            {
                if (lock.bPendingRestore)
                {
                    const int32_t currentLod = mesh->GetForcedLod();
                    if (currentLod != 0)
                    {
                        lock.PreviousLod = currentLod;
                    }
                    SetPendingRestore(lock, false);
                    mesh->SetForcedLod(0);
                }
                ++lock.Count;
                lock.Target = target;
                return true;
            }
        }
        m_LodLocks.push_back({target, meshComponentId, 1, mesh->GetForcedLod()});
        mesh->SetForcedLod(0);
        return true;
    }

    void SurfaceAnchorRuntime::ReleaseLodLock(Core::World& world, Core::EntityHandle target, uint64_t meshComponentId)
    {
        const auto lock = std::find_if(m_LodLocks.begin(), m_LodLocks.end(), [meshComponentId](const LodLock& entry)
        {
            return entry.MeshComponentId == meshComponentId;
        });
        if (lock == m_LodLocks.end() || lock->bPendingRestore || --lock->Count != 0)
        {
            return;
        }

        if (auto* mesh = FindMeshForRestore(world, lock->Target, meshComponentId, target))
        {
            mesh->SetForcedLod(lock->PreviousLod);
        }
        else if (IsLiveTarget(world, lock->Target) || IsLiveTarget(world, target))
        {
            lock->ReleaseTarget = target;
            SetPendingRestore(*lock, true);
            return;
        }
        m_LodLocks.erase(lock);
    }

    void SurfaceAnchorRuntime::Reset(Core::World* world)
    {
        for (auto lock = m_LodLocks.begin(); lock != m_LodLocks.end();)
        {
            auto* mesh = world ? FindMeshForRestore(*world, lock->Target, lock->MeshComponentId, lock->ReleaseTarget)
                               : nullptr;
            if (mesh)
            {
                mesh->SetForcedLod(lock->PreviousLod);
            }
            else if (!world || IsLiveTarget(*world, lock->Target) || IsLiveTarget(*world, lock->ReleaseTarget))
            {
                SetPendingRestore(*lock, true);
                ++lock;
                continue;
            }

            SetPendingRestore(*lock, false);
            lock = m_LodLocks.erase(lock);
        }
        ++m_Epoch;
    }

    void SurfaceAnchorRuntime::ServicePendingRestores(Core::World& world)
    {
        if (m_PendingRestoreCount == 0)
        {
            return;
        }

        constexpr uint64_t initialSearchTicks = 120;
        constexpr uint64_t searchInterval = 30;
        for (auto lock = m_LodLocks.begin(); lock != m_LodLocks.end();)
        {
            if (!lock->bPendingRestore)
            {
                ++lock;
                continue;
            }

            const uint64_t ticks = ++lock->PendingTicks;
            if (ticks > initialSearchTicks && (ticks - initialSearchTicks) % searchInterval != 0)
            {
                ++lock;
                continue;
            }

            auto* mesh = FindMeshForRestore(world, lock->Target, lock->MeshComponentId, lock->ReleaseTarget);
            if (!mesh)
            {
                ++lock;
                continue;
            }

            if (mesh->GetForcedLod() == 0)
            {
                mesh->SetForcedLod(lock->PreviousLod);
            }
            SetPendingRestore(*lock, false);
            lock = m_LodLocks.erase(lock);
        }
    }

    void SurfaceAnchorRuntime::SetPendingRestore(LodLock& lock, bool pending)
    {
        if (lock.bPendingRestore == pending)
        {
            return;
        }

        lock.bPendingRestore = pending;
        lock.PendingTicks = 0;
        if (pending)
        {
            lock.Count = 0;
            ++m_PendingRestoreCount;
        }
        else
        {
            lock.ReleaseTarget = {};
            --m_PendingRestoreCount;
        }
    }

    void SurfaceAnchorRuntime::NotifyStuck(const SurfaceAnchorEvent& event) const
    {
        const auto listeners = OnStuck;
        listeners.Broadcast(event);
    }

    void SurfaceAnchorRuntime::NotifyPulled(const SurfaceAnchorEvent& event) const
    {
        const auto listeners = OnPulled;
        listeners.Broadcast(event);
    }
} // namespace NorvesLib::Modules::Gameplay::Grip
