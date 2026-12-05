#include "Gameplay/Grip/SurfaceAnchorRuntime.h"

#include "Component/SkinnedMeshComponent.h"
#include "Object/World.h"

#include <algorithm>

namespace NorvesLib::Modules::Gameplay::Grip
{
    namespace
    {
        Core::Component::SkinnedMeshComponent* ResolveMesh(Core::World& world, Core::EntityHandle target)
        {
            const auto* entity = world.ResolveEntityHandle(target);
            return entity ? entity->GetComponent<Core::Component::SkinnedMeshComponent>() : nullptr;
        }
    }

    bool SurfaceAnchorRuntime::AcquireLodLock(Core::World& world, Core::EntityHandle target)
    {
        auto* mesh = ResolveMesh(world, target);
        if (!mesh || mesh->IsPendingDestroy())
        {
            return false;
        }

        for (auto& lock : m_LodLocks)
        {
            if (lock.Target == target)
            {
                ++lock.Count;
                return true;
            }
        }
        m_LodLocks.push_back({target, 1, mesh->GetForcedLod()});
        mesh->SetForcedLod(0);
        return true;
    }

    void SurfaceAnchorRuntime::ReleaseLodLock(Core::World& world, Core::EntityHandle target)
    {
        const auto lock = std::find_if(m_LodLocks.begin(), m_LodLocks.end(), [target](const LodLock& entry)
        {
            return entry.Target == target;
        });
        if (lock == m_LodLocks.end() || --lock->Count != 0)
        {
            return;
        }

        if (auto* mesh = ResolveMesh(world, lock->Target))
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
                if (auto* mesh = ResolveMesh(*world, lock.Target))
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
