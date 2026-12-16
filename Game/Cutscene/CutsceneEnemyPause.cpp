// 敵の思考と攻撃をまとめて止め、個別に無効にした攻撃判定を終了時に戻す。
#include "CutsceneEnemyPause.h"

#include "CutsceneWorldActors.h"
#include "Gameplay/Combat/HitboxComponent.h"
#include "Gameplay/Enemy/EnemyComponent.h"
#include "Gameplay/IGameplayModule.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"
#include "Object/ObjectCast.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using NorvesLib::Modules::Gameplay::FindGameplayModule;
    using NorvesLib::Modules::Gameplay::Combat::HitboxComponent;
    using NorvesLib::Modules::Gameplay::Enemy::EnemyComponent;

    void CutsceneEnemyPause::Begin(World& world)
    {
        if (m_bActive)
        {
            return;
        }
        m_bActive = true;
        auto* module = FindGameplayModule(Module::GetModuleRegistry());
        if (module && module->PushEnemyPause())
        {
            m_PausedModule = module;
        }
        DisableEnemyHitboxes(world);

        NORVES_LOG_INFO("Cutscene", "CUTSCENE_ENEMY_PAUSE stage=begin count=%zu paused=%d 敵の攻撃判定を無効にしました。",
                        m_PausedHitboxes.size(), static_cast<int>(m_PausedModule != nullptr));
    }

    void CutsceneEnemyPause::Refresh(World& world)
    {
        if (!m_bActive)
        {
            return;
        }

#if NORVES_ENABLE_LOGGING
        const auto previousCount = m_PausedHitboxes.size();
#endif
        DisableEnemyHitboxes(world);
#if NORVES_ENABLE_LOGGING
        const auto addedCount = m_PausedHitboxes.size() - previousCount;
        if (addedCount > 0)
        {
            NORVES_LOG_INFO("Cutscene", "CUTSCENE_ENEMY_PAUSE stage=refresh count=%zu 敵の攻撃判定を無効にしました。",
                            addedCount);
        }
#endif
    }

    void CutsceneEnemyPause::DisableEnemyHitboxes(World& world)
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
                break;
            }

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
                        m_PausedHitboxes.push_back(
                            {entity.GetObjectId(), world.GetEntityHandle(entity), hitbox->GetComponentId()});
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

        for (const auto& paused : m_PausedHitboxes)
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
                auto* hitbox = CastTo<HitboxComponent>(inner);
                if (hitbox && hitbox->GetComponentId() == paused.ComponentId && !hitbox->IsPendingDestroy())
                {
                    hitbox->Enable();
                    break;
                }
            }
        }
        m_PausedHitboxes.clear();

        auto* current = FindGameplayModule(Module::GetModuleRegistry());
        if (current && current == m_PausedModule)
        {
            current->PopEnemyPause();
        }
        m_PausedModule = nullptr;
        m_bActive = false;
    }
} // namespace Game::Cutscene
