// カットシーンの終了時に、Gameplay が受け付けた敵の停止要求だけを解除する。
#include "CutsceneEnemyPause.h"

#include "Gameplay/IGameplayModule.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using NorvesLib::Modules::Gameplay::FindGameplayModule;

    void CutsceneEnemyPause::Begin()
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

#if NORVES_ENABLE_LOGGING
        NORVES_LOG_INFO("Cutscene", "CUTSCENE_ENEMY_PAUSE stage=begin paused=%d %s",
                        static_cast<int>(m_PausedModule != nullptr),
                        m_PausedModule ? "敵の思考と攻撃を停止しました。" : "敵の停止要求が通りませんでした。");
#endif
    }

    void CutsceneEnemyPause::End()
    {
        if (!m_bActive)
        {
            return;
        }

        auto* current = FindGameplayModule(Module::GetModuleRegistry());
        if (current && current == m_PausedModule)
        {
            current->PopEnemyPause();
        }
        m_PausedModule = nullptr;
        m_bActive = false;
    }
} // namespace Game::Cutscene
