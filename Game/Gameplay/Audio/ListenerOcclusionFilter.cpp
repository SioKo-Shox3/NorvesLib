// リスナーとその子孫の剛体とコライダーを遮蔽判定の除外枠に追加する。
#include "ListenerOcclusionFilter.h"

#include "Object/Entity.h"
#include "Physics/ColliderComponent.h"
#include "Physics/RigidBodyComponent.h"

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace Physics = NorvesLib::Modules::Physics;

    namespace
    {
        // 深い階層でも再帰でスタックを使い切らないように、リスナーを含めた段数を制限する。
        constexpr size_t kMaxListenerLevels = 64;

        template <typename Handle, size_t N>
        void AddUnique(Handle (&slots)[N], Handle handle)
        {
            if (!handle.IsValid())
            {
                return;
            }

            // 空き枠の後ろに同じハンドルがある場合も、重複して書かない。
            Handle* empty = nullptr;
            for (auto& slot : slots)
            {
                if (slot == handle)
                {
                    return;
                }
                if (!empty && !slot.IsValid())
                {
                    empty = &slot;
                }
            }
            // 物理照会の除外枠は種類ごとに 4 件まで。満杯なら先に登録したものを優先する。
            if (empty)
            {
                *empty = handle;
            }
        }

        bool HasFreeSlot(const auto& slots)
        {
            for (const auto& slot : slots)
            {
                if (!slot.IsValid())
                {
                    return true;
                }
            }
            return false;
        }

        // 両方の除外枠が埋まったら true を返し、残りの子孫の探索を打ち切る。
        bool CollectHandles(const Core::Entity& entity, Core::Scene::PhysicsQueryFilter& filter, size_t levelsLeft)
        {
            if (entity.IsPendingDestroy())
            {
                return false;
            }

            const auto& inners = entity.GetInners();
            for (const auto* inner : inners)
            {
                if (const auto* body = Core::CastTo<Physics::RigidBodyComponent>(inner))
                {
                    if (!body->IsPendingDestroy())
                    {
                        AddUnique(filter.IgnoreBodies, body->GetBodyHandle());
                    }
                }
                else if (const auto* collider = Core::CastTo<Physics::ColliderComponent>(inner))
                {
                    if (!collider->IsPendingDestroy())
                    {
                        AddUnique(filter.IgnoreColliders, collider->GetColliderHandle());
                    }
                }
            }

            if (!HasFreeSlot(filter.IgnoreBodies) && !HasFreeSlot(filter.IgnoreColliders))
            {
                return true;
            }

            // 親の部品を優先し、子は追加順の逆にたどる。
            if (levelsLeft > 1)
            {
                for (size_t i = inners.size(); i > 0; --i)
                {
                    const auto* child = Core::CastTo<Core::Entity>(inners[i - 1]);
                    if (child && CollectHandles(*child, filter, levelsLeft - 1))
                    {
                        return true;
                    }
                }
            }
            return false;
        }
    } // 無名名前空間

    void ListenerOcclusionFilter::FillListenerQueryFilter(const Core::Entity& listener,
                                                          Core::Scene::PhysicsQueryFilter& inOutFilter) const
    {
        CollectHandles(listener, inOutFilter, kMaxListenerLevels);
    }
} // 名前空間 Game::Gameplay::Audio
