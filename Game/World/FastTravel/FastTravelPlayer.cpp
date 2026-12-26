// 有効なカメラの腕から FollowCameraComponent を優先して選び、追従対象の根を求める。
#include "FastTravelPlayer.h"

#include "Component/CameraComponent.h"
#include "Component/SpringArmComponent.h"
#include "Container/VariableArray.h"
#include "Gameplay/Camera/FollowCameraComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"

#include <cstdint>

namespace Game::FastTravel
{
    namespace
    {
        using NorvesLib::Core::Component::CameraComponent;
        using NorvesLib::Core::Component::SpringArmComponent;
        using NorvesLib::Core::Entity;

        CameraComponent* FindActiveCamera(const Entity& entity)
        {
            if (!entity.IsTickEnabled())
            {
                return nullptr;
            }

            CameraComponent* best = nullptr;
            for (auto* inner : entity.GetInners())
            {
                auto* camera = NorvesLib::Core::CastTo<CameraComponent>(inner);
                if (camera && !camera->IsPendingDestroy() && camera->IsActive() && camera->IsActiveCamera() &&
                    (!best || camera->GetRenderOrder() < best->GetRenderOrder()))
                {
                    best = camera;
                    if (best->GetRenderOrder() == 0)
                    {
                        break;
                    }
                }
            }
            return best;
        }

        struct PlayerCandidate
        {
            Entity* Pivot = nullptr;
            SpringArmComponent* Arm = nullptr;
            CameraComponent* Camera = nullptr;
            bool bFollow = false;
            uint8_t RenderOrder = 0;

            bool CanImprove(bool bNewFollow, uint8_t newOrder) const
            {
                if (!Arm)
                {
                    return true;
                }
                return bNewFollow != bFollow ? bNewFollow : newOrder < RenderOrder;
            }
        };

        // 描画順が 0 の FollowCameraComponent を見つけたら、残りの階層も探索を打ち切る。
        bool FindPlayerIn(const NorvesLib::Core::Container::VariableArray<Entity*>& entities, PlayerCandidate& best)
        {
            for (const Entity* entity : entities)
            {
                if (entity->IsPendingDestroy() || !entity->IsActive())
                {
                    continue;
                }

                if (auto* camera = FindActiveCamera(*entity))
                {
                    const uint8_t order = camera->GetRenderOrder();
                    for (auto* inner : entity->GetInners())
                    {
                        auto* arm = NorvesLib::Core::CastTo<SpringArmComponent>(inner);
                        if (!arm || arm->IsPendingDestroy() || !arm->IsActive() || !arm->IsTickEnabled())
                        {
                            continue;
                        }

                        const bool bFollow = NorvesLib::Core::IsA<Gameplay::FollowCameraComponent>(arm);
                        if (!best.CanImprove(bFollow, order))
                        {
                            continue;
                        }
                        if (Entity* pivot = arm->ResolvePivot())
                        {
                            best = {pivot, arm, camera, bFollow, order};
                            if (bFollow && order == 0)
                            {
                                return true;
                            }
                        }
                    }
                }

                if (FindPlayerIn(entity->GetChildEntities(), best))
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world)
    {
        PlayerCandidate best;
        FindPlayerIn(world.GetRootEntities(), best);
        Entity* root = best.Pivot;
        if (!root)
        {
            return {};
        }
        while (Entity* parent = root->GetParentEntity())
        {
            root = parent;
        }
        return {root, best.Arm, best.Camera};
    }
} // namespace Game::FastTravel
