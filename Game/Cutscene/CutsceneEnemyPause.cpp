// 敵の Tick と攻撃判定を個別に止め、終了時に同じコンポーネントだけを再開する。
#include "CutsceneEnemyPause.h"

#include "CutsceneWorldActors.h"
#include "Gameplay/Combat/HitboxComponent.h"
#include "Gameplay/Enemy/EnemyComponent.h"
#include "Logging/LogMacros.h"
#include "Object/ObjectCast.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using NorvesLib::Modules::Gameplay::Combat::HitboxComponent;
    using NorvesLib::Modules::Gameplay::Enemy::EnemyComponent;

    void CutsceneEnemyPause::Begin(World& world)
    {
        if (m_bActive)
        {
            return;
        }
        m_bActive = true;
        PauseEnemies(world);

        NORVES_LOG_INFO("Cutscene", "CUTSCENE_ENEMY_PAUSE stage=begin count=%zu 敵の思考と攻撃判定を停止しました。",
                        m_Paused.size());
    }

    void CutsceneEnemyPause::Refresh(World& world)
    {
        if (!m_bActive)
        {
            return;
        }

        const auto previousCount = m_Paused.size();
        PauseEnemies(world);
        const auto addedCount = m_Paused.size() - previousCount;
        if (addedCount > 0)
        {
            NORVES_LOG_INFO("Cutscene", "CUTSCENE_ENEMY_PAUSE stage=refresh count=%zu 敵の思考と攻撃判定を停止しました。",
                            addedCount);
        }
    }

    void CutsceneEnemyPause::PauseEnemies(World& world)
    {
        VisitWorldActors(world, [&](Entity& entity)
        {
            bool bHasEnemy = false;
            for (auto* inner : entity.GetInners())
            {
                auto* enemy = CastTo<EnemyComponent>(inner);
                if (!enemy || enemy->IsPendingDestroy())
                {
                    continue;
                }
                bHasEnemy = true;
                if (enemy->IsTickEnabled())
                {
                    enemy->SetTickEnabled(false);
                    m_Paused.push_back({entity.GetObjectId(), world.GetEntityHandle(entity),
                                        enemy->GetComponentId(), EKind::EnemyTick});
                }
            }

            // Tick が既に停止していても、開いている攻撃判定は閉じる。
            if (!bHasEnemy)
            {
                return false;
            }
            for (auto* inner : entity.GetInners())
            {
                auto* hitbox = CastTo<HitboxComponent>(inner);
                if (hitbox && !hitbox->IsPendingDestroy() && hitbox->IsEnabled())
                {
                    hitbox->Disable();
                    if (!hitbox->IsEnabled())
                    {
                        m_Paused.push_back({entity.GetObjectId(), world.GetEntityHandle(entity),
                                            hitbox->GetComponentId(), EKind::Hitbox});
                    }
                }
            }
            return false;
        });
    }

    void CutsceneEnemyPause::End(World& world)
    {
        if (!m_bActive)
        {
            return;
        }

        for (const auto& paused : m_Paused)
        {
            auto* entity = world.ResolveEntityHandle(paused.Handle);
            if (!entity)
            {
                entity = world.FindEntityByObjectId(paused.ObjectId);
            }
            if (!entity || entity->IsPendingDestroy() || entity->GetObjectId() != paused.ObjectId)
            {
                continue;
            }

            for (auto* inner : entity->GetInners())
            {
                auto* component = CastTo<Component::Component>(inner);
                if (!component || component->GetComponentId() != paused.ComponentId || component->IsPendingDestroy())
                {
                    continue;
                }
                if (paused.Kind == EKind::EnemyTick)
                {
                    if (auto* enemy = CastTo<EnemyComponent>(component))
                    {
                        enemy->SetTickEnabled(true);
                    }
                }
                else if (auto* hitbox = CastTo<HitboxComponent>(component))
                {
                    hitbox->Enable();
                }
                break;
            }
        }
        m_Paused.clear();
        m_bActive = false;
    }
} // namespace Game::Cutscene
