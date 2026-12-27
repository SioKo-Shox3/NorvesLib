#include "Gameplay/GameplayModule.h"

#include "Asset/AssetFileReader.h"
#include "Container/Containers.h"
#include "Debug/DebugConfig.h"
#include "Engine/Engine.h"
#include "Gameplay/Combat/HealthComponent.h"
#include "Gameplay/Combat/HitboxComponent.h"
#include "Gameplay/Combat/HurtboxSetComponent.h"
#include "Gameplay/Enemy/EnemyComponent.h"
#include "Gameplay/Grip/SurfaceAttachComponent.h"
#include "Gameplay/Level/GameplayComponentClasses.h"
#include "Gameplay/World/EncounterZoneComponent.h"
#include "Gameplay/World/InteractableComponent.h"
#include "Gameplay/World/ZoneSensorComponent.h"
#include "Logging/LogMacros.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "Engine/NorvesEngine.h"
#include "Gameplay/Combat/CombatDebugDraw.h"
#endif

#include <cmath>

namespace NorvesLib::Modules::Gameplay
{
    namespace
    {
        constexpr const char* kGameplayModuleName = "NorvesGameplayModule";

        void RegisterCombatEntity(Core::Entity& entity, Combat::CombatRuntime& runtime)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }
            for (auto* component : entity.GetComponents())
            {
                if (auto* hitbox = Core::CastTo<Combat::HitboxComponent>(component))
                {
                    runtime.Register(*hitbox);
                }
                else if (auto* hurtbox = Core::CastTo<Combat::HurtboxSetComponent>(component))
                {
                    runtime.Register(*hurtbox);
                }
            }
            for (auto* child : entity.GetChildEntities())
            {
                RegisterCombatEntity(*child, runtime);
            }
        }
    }

    GameplayModule::GameplayModule()
        : m_OwnerThreadId(Thread::Thread::GetCurrentThreadId()),
          m_CombatRuntime(*this),
          m_CombatResponse(m_CombatRuntime),
          m_EncounterService(m_ProgressionState),
          m_IsDefeatHoldOwnerAlive(this, &GameplayModule::IsDefeatHoldOwnerAlive)
    {
        m_DefeatGate.OnProgressionDefeatCompleted.Add(&m_ProgressionState, &ProgressionState::MarkDefeated);
        m_InteractionService.SetEngagedQuery(Core::MakeDelegate(&m_EncounterService, &World::EncounterService::IsSensorEngaged));
    }

    Core::Identity GameplayModule::GetModuleId() const
    {
        return Core::Identity(kGameplayModuleName);
    }

    const char* GameplayModule::GetName() const
    {
        return kGameplayModuleName;
    }

    uint64_t GameplayModule::GetRunSeed() const
    {
        return m_RunSeed;
    }

    void GameplayModule::SetRunSeed(uint64_t seed)
    {
        m_RunSeed = seed;
    }

    bool GameplayModule::PushEnemyPause()
    {
        if (!IsOwnerThread() || m_EnemyPauseCount == UINT32_MAX)
        {
            return false;
        }
        ++m_EnemyPauseCount;
        return true;
    }

    void GameplayModule::PopEnemyPause()
    {
        if (IsOwnerThread() && m_EnemyPauseCount > 0)
        {
            --m_EnemyPauseCount;
        }
    }

    bool GameplayModule::IsEnemyPaused() const
    {
        return IsOwnerThread() && m_EnemyPauseCount > 0;
    }

    bool GameplayModule::IsEnemyAttackPaused(const Combat::HitboxComponent& hitbox) const
    {
        if (!IsEnemyPaused())
        {
            return false;
        }
        const auto* owner = hitbox.GetOwner();
        if (owner == nullptr)
        {
            return false;
        }
        const auto hasLiveEnemy = [](const Core::Entity& entity)
        {
            for (auto* inner : entity.GetInners())
            {
                const auto* enemy = Core::CastTo<Enemy::EnemyComponent>(inner);
                if (enemy != nullptr && !enemy->IsPendingDestroy())
                {
                    return true;
                }
            }
            return false;
        };
        if (hasLiveEnemy(*owner))
        {
            return true;
        }
        const uint64_t actorId = hitbox.GetActorId();
        if (actorId == 0 || actorId == owner->GetObjectId())
        {
            return false;
        }
        const auto* world = owner->GetWorld();
        const auto* actor = world != nullptr ? world->FindEntityByObjectId(actorId) : nullptr;
        return actor != nullptr && hasLiveEnemy(*actor);
    }

    void GameplayModule::SetCombatResponseSettings(const Combat::CombatResponseSettings& settings)
    {
        if (!IsOwnerThread())
        {
            return;
        }
        Combat::CombatResponseSettings validated = settings;
        const Combat::CombatResponseSettings defaults;
        if (!std::isfinite(validated.HitStopTimeScale) || validated.HitStopTimeScale < 0.0f)
        {
            validated.HitStopTimeScale = defaults.HitStopTimeScale;
        }
        if (!std::isfinite(validated.MaxHitStopSeconds) || validated.MaxHitStopSeconds < 0.0f)
        {
            validated.MaxHitStopSeconds = defaults.MaxHitStopSeconds;
        }
        m_CombatResponse.SetSettings(validated);
    }

    const Combat::CombatResponseSettings& GameplayModule::GetCombatResponseSettings() const
    {
        return m_CombatResponse.GetSettings();
    }

    bool GameplayModule::Install(Core::Engine::Engine& engine)
    {
        if (m_OwnerThreadId != Thread::Thread::GetCurrentThreadId() || m_Engine != nullptr)
        {
            return false;
        }

        m_Engine = &engine;
        m_CombatResponse.SetEngine(m_Engine);
        RegisterWorldSystems(engine.GetWorld());
        m_SurfaceAnchorRuntime.BindWorld(&engine.GetWorld());
        return true;
    }

    void GameplayModule::RegisterWorldSystems(Core::World& world)
    {
        Enemy::EnemyComponent::RegisterTick(world);
        Grip::SurfaceAttachComponent::RegisterTick(world);
    }

    void GameplayModule::RegisterReflectedTypes()
    {
        Level::RegisterGameplayComponentClasses();
    }

    bool GameplayModule::Initialize()
    {
        if (!IsOwnerThread())
        {
            return false;
        }
        m_CombatResponse.Reset();
        m_CombatRuntime.ResetTransientState();
        m_SurfaceAnchorRuntime.Reset(m_Engine ? &m_Engine->GetWorld() : nullptr);
        m_CombatRuntime.OnAnyHit.Remove(this, &GameplayModule::QueueSurfaceStabHit);
        m_SurfaceStab.Reset();
        m_bInitialized = m_Engine != nullptr;
        if (!m_bInitialized)
        {
            return false;
        }
        m_CombatResponse.SetEngine(m_Engine);
        m_CombatRuntime.OnAnyHit.Add(this, &GameplayModule::QueueSurfaceStabHit);

        const auto definition = Core::Asset::AssetFileReader().Read("Gameplay/progression.json");
        if (!definition.Succeeded())
        {
            NORVES_LOG_WARNING("Gameplay", "進行条件の資産を読み込めませんでした。");
        }
        else
        {
            Core::Container::String text;
            if (definition.Blob.GetSize() != 0)
            {
                text.append(reinterpret_cast<const char*>(definition.Blob.GetData()), definition.Blob.GetSize());
            }
            if (!m_ProgressionState.LoadDefinitionFromJson(text))
            {
                NORVES_LOG_WARNING("Gameplay", "進行条件を適用できませんでした。");
            }
        }
        RegisterCombatComponents(m_Engine->GetWorld());
        return true;
    }

    void GameplayModule::Tick(float)
    {
        if (m_bInitialized && m_Engine != nullptr)
        {
            m_DefeatGate.Update(m_IsDefeatHoldOwnerAlive);
        }
    }

    bool GameplayModule::IsDefeatHoldOwnerAlive(Core::EntityHandle owner) const
    {
        return m_Engine != nullptr && m_Engine->GetWorld().ResolveEntityHandle(owner) != nullptr;
    }

    bool GameplayModule::IsOwnerThread() const
    {
        return m_OwnerThreadId == Thread::Thread::GetCurrentThreadId();
    }

    GameplayModule* GameplayModule::FindBoundModule(const Core::World& world)
    {
        return FindBoundModule(&world);
    }

    GameplayModule* GameplayModule::FindBoundModule(const Core::World* world)
    {
        auto* module = dynamic_cast<GameplayModule*>(FindGameplayModule(Core::Module::GetModuleRegistry()));
        if (module == nullptr || !module->m_bInitialized || module->m_Engine == nullptr ||
            &module->m_Engine->GetWorld() != world)
        {
            return nullptr;
        }
        return module;
    }

    void GameplayModule::RegisterCombatComponents(Core::World& world)
    {
        // 初期化前に作られた Component を登録し、登録待ちはランタイムで再試行する。
        for (auto* entity : world.GetRootEntities())
        {
            RegisterCombatEntity(*entity, m_CombatRuntime);
        }
    }

    void GameplayModule::QueueSurfaceStabHit(const Combat::CombatHitEvent& event)
    {
        if (IsOwnerThread() && m_bInitialized)
        {
            m_SurfaceStab.QueueHit(event);
        }
    }

    void GameplayModule::LateTick(float)
    {
        if (!IsOwnerThread() || !m_bInitialized || m_Engine == nullptr)
        {
            return;
        }
        // 攻撃判定を先に評価し(先頭で Transform をそろえる)、遭遇領域と近接の操作はそろった位置を読む。
        auto& world = m_Engine->GetWorld();
        const auto& times = m_Engine->GetTimeSystem().GetFrameTimes();
        m_CombatRuntime.Evaluate(world, times.World);
        m_SurfaceStab.Process(world, m_CombatRuntime);
        m_SurfaceAnchorRuntime.ServicePendingRestores(world);
        m_CombatResponse.Flush();
#if NORVES_ENABLE_DEBUG_OUTPUT
        if (m_CombatResponse.GetSettings().bDebugDraw)
        {
            Combat::SubmitCombatDebugShapes(m_CombatRuntime.GetLastEvaluatedVolumes(), Core::GEngine.GetDebugDraw());
        }
#endif
        m_EncounterService.Evaluate(world, times.GetDelta(Core::Engine::TimeChannel::World));
        // 近接の操作は遭遇領域の Engaged を読むので、遭遇領域の後に評価する。
        m_InteractionService.Evaluate(world);
    }

    void GameplayModule::Shutdown()
    {
        if (!IsOwnerThread())
        {
            return;
        }
        m_CombatResponse.Reset();
        m_CombatResponse.SetEngine(nullptr);
        m_CombatRuntime.ResetTransientState();
        m_SurfaceAnchorRuntime.Reset(m_Engine ? &m_Engine->GetWorld() : nullptr);
        m_bInitialized = false;
        m_CombatRuntime.OnAnyHit.Remove(this, &GameplayModule::QueueSurfaceStabHit);
        m_SurfaceStab.Reset();
        m_InteractionService.Reset();
        m_EncounterService.Reset();
        m_EnemyPauseCount = 0;
    }

    void GameplayModule::Uninstall(Core::Engine::Engine&)
    {
        if (!IsOwnerThread())
        {
            return;
        }
        m_SurfaceAnchorRuntime.BindWorld(nullptr);
        m_CombatResponse.Reset();
        m_CombatResponse.SetEngine(nullptr);
        m_CombatRuntime.ResetTransientState();
        m_bInitialized = false;
        m_Engine = nullptr;
    }

    IGameplayModule* RegisterGameplayModule(Core::Module::ModuleRegistry& registry)
    {
        if (IGameplayModule* existing = FindGameplayModule(registry))
        {
            return existing;
        }

        return dynamic_cast<IGameplayModule*>(
            registry.Register(Core::Container::MakeUnique<GameplayModule>()));
    }

    IGameplayModule* FindGameplayModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IGameplayModule*>(registry.FindModule(Core::Identity(kGameplayModuleName)));
    }
}
