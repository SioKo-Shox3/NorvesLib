// 地図と同じ順にカメラの腕を探し、追従対象から親を辿って移動する根を決める。
#include "FastTravelPlayer.h"

#include "Component/SpringArmComponent.h"
#include "Container/VariableArray.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

namespace Game::FastTravel
{
    namespace
    {
        using NorvesLib::Core::Component::SpringArmComponent;
        using NorvesLib::Core::Entity;

        FastTravelPlayer FindPlayerIn(const NorvesLib::Core::Container::VariableArray<Entity*>& entities)
        {
            for (const Entity* entity : entities)
            {
                if (entity->IsPendingDestroy())
                {
                    continue;
                }

                for (auto* inner : entity->GetInners())
                {
                    auto* arm = NorvesLib::Core::CastTo<SpringArmComponent>(inner);
                    if (!arm || arm->IsPendingDestroy())
                    {
                        continue;
                    }

                    // HasValidPivot と同じ判定で、破棄待ちの階層を除いた対象を一度だけ探す。
                    Entity* root = arm->ResolvePivot();
                    if (!root)
                    {
                        continue;
                    }
                    while (Entity* parent = root->GetParentEntity())
                    {
                        root = parent;
                    }
                    return {root, arm};
                }

                if (const auto player = FindPlayerIn(entity->GetChildEntities()); player.IsValid())
                {
                    return player;
                }
            }
            return {};
        }
    }

    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world)
    {
        return FindPlayerIn(world.GetRootEntities());
    }
} // namespace Game::FastTravel
