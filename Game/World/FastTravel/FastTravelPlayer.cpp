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
            Entity* Root = nullptr;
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

        // 条件を満たす描画順 0 の FollowCameraComponent があれば、残りの階層の探索を打ち切る。
        bool FindPlayerIn(const NorvesLib::Core::Container::VariableArray<Entity*>& entities,
                          const Entity* requiredRoot, PlayerCandidate& best)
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
                        Entity* root = FastTravelPlayer::ResolveRoot(*arm);
                        if (root && (!requiredRoot || root == requiredRoot))
                        {
                            best = {root, arm, camera, bFollow, order};
                            if (bFollow && order == 0)
                            {
                                return true;
                            }
                        }
                    }
                }

                if (FindPlayerIn(entity->GetChildEntities(), requiredRoot, best))
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    Entity* FastTravelPlayer::ResolveRoot(const SpringArmComponent& arm)
    {
        Entity* root = nullptr;
        for (Entity* current = arm.ResolvePivot(); current; current = current->GetParentEntity())
        {
            root = current;
        }
        return root;
    }

    FastTravelPlayer FindFastTravelPlayer(NorvesLib::Core::World& world, const Entity* requiredRoot)
    {
        PlayerCandidate best;
        FindPlayerIn(world.GetRootEntities(), requiredRoot, best);
        return {best.Root, best.Arm, best.Camera};
    }
} // namespace Game::FastTravel
