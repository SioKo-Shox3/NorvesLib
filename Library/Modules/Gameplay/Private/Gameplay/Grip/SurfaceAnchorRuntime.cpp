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

        Core::Component::SkinnedMeshComponent* FindMeshInSubtree(const Core::Entity& entity, uint64_t meshComponentId)
        {
            if (auto* mesh = FindMeshInEntity(&entity, meshComponentId))
            {
                return mesh;
            }

            for (const auto* child : entity.GetChildEntities())
            {
                if (auto* mesh = FindMeshInSubtree(*child, meshComponentId))
                {
                    return mesh;
                }
            }
            return nullptr;
        }

        // 付け替えられた Component の LOD も戻すため、固定の解除時だけ World をたどる。
        Core::Component::SkinnedMeshComponent* FindMeshForRestore(const Core::World& world, Core::EntityHandle target,
                                                                 uint64_t meshComponentId, Core::EntityHandle releaseTarget = {})
        {
            if (auto* mesh = FindMeshInEntity(world.ResolveEntityHandle(target), meshComponentId))
            {
                return mesh;
            }

            if (releaseTarget.IsValid() && releaseTarget != target)
            {
                if (auto* mesh = FindMeshInEntity(world.ResolveEntityHandle(releaseTarget), meshComponentId))
                {
                    return mesh;
                }
            }

            for (const auto* root : world.GetRootEntities())
            {
                if (auto* mesh = FindMeshInSubtree(*root, meshComponentId))
                {
                    return mesh;
                }
            }
            return nullptr;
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
        if (lock == m_LodLocks.end() || --lock->Count != 0)
        {
            return;
        }

        if (auto* mesh = FindMeshForRestore(world, lock->Target, meshComponentId, target))
        {
            mesh->SetForcedLod(lock->PreviousLod);
        }
        m_LodLocks.erase(lock);
    }

    void SurfaceAnchorRuntime::Reset(Core::World* world)
    {
        if (world)
        {
            for (const auto& lock : m_LodLocks)
            {
                if (auto* mesh = FindMeshForRestore(*world, lock.Target, lock.MeshComponentId))
                {
                    mesh->SetForcedLod(lock.PreviousLod);
                }
            }
        }
        m_LodLocks.clear();
        ++m_Epoch;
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
