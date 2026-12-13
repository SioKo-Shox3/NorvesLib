// 攻撃判定の評価後に、当たりから突き立てを処理する。
#pragma once

#include "Animation/SkinnedSurfaceAnchor.h"
#include "Container/VariableArray.h"
#include "Delegate/MulticastDelegate.h"
#include "Gameplay/Combat/CombatHitEvent.h"
#include "Gameplay/Grip/SurfaceAnchorEvents.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::Gameplay::Combat
{
    class CombatRuntime;
}

namespace NorvesLib::Modules::Gameplay::Grip
{
    class SurfaceStab
    {
    public:
        void QueueHit(const Combat::CombatHitEvent& event);
        void Process(Core::World& world, Combat::CombatRuntime& runtime);
        void Reset();

        Core::MulticastDelegate<const SurfaceStabRejectedEvent&> OnStabRejected;

    private:
        void ProcessHit(Core::World& world, Combat::CombatRuntime& runtime, const Combat::CombatHitEvent& event);
        const Core::Animation::JointTriangleBuckets* FindOrBuildBuckets(const Core::SkinnedMeshResource& mesh,
                                                                       uint32_t jointCount);
        void NotifyRejected(SurfaceStabRejectedEvent event, Core::Animation::StabMissReason reason) const;

        Core::Container::VariableArray<Combat::CombatHitEvent> m_PendingHits;
        Core::Container::VariableArray<Core::Animation::JointTriangleBuckets> m_Buckets;
        Core::Container::VariableArray<uint32_t> m_AllJoints;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
