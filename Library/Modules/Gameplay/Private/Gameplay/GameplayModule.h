#pragma once

#include "Gameplay/IGameplayModule.h"
#include "Gameplay/Combat/CombatRuntime.h"
#include "Gameplay/Combat/CombatResponse.h"
#include "Gameplay/Grip/SurfaceAnchorRuntime.h"
#include "Gameplay/Grip/SurfaceStab.h"
#include "Gameplay/Progression/DefeatGate.h"
#include "Gameplay/Progression/ProgressionState.h"
#include "Gameplay/World/EncounterService.h"
#include "Gameplay/World/InteractionService.h"
#include "Thread/Thread.h"

namespace NorvesLib::Core
{
    class Entity;
    class World;
}

namespace NorvesLib::Modules::Gameplay
{
    class GameplayModule final : public IGameplayModule
    {
    public:
        GameplayModule();
        ~GameplayModule() override = default;

        Core::Identity GetModuleId() const override;
        const char* GetName() const override;

        bool Install(Core::Engine::Engine& engine) override;
        void RegisterReflectedTypes() override;
        bool Initialize() override;
        void Tick(float deltaTime) override;
        void LateTick(float deltaTime) override;
        void Shutdown() override;
        void Uninstall(Core::Engine::Engine& engine) override;

        uint64_t GetRunSeed() const override;
        void SetRunSeed(uint64_t seed) override;
        bool PushEnemyPause() override;
        void PopEnemyPause() override;
        bool IsEnemyPaused() const override;
        bool IsEnemyAttackPaused(const Core::Entity* owner) const;
        void SetCombatResponseSettings(const Combat::CombatResponseSettings& settings) override;
        const Combat::CombatResponseSettings& GetCombatResponseSettings() const override;

        ProgressionState& GetProgressionState() override { return m_ProgressionState; }
        DefeatGate& GetDefeatGate() override { return m_DefeatGate; }
        Core::MulticastDelegate<const Combat::CombatHitEvent&>& GetOnAnyHit() override { return m_CombatRuntime.OnAnyHit; }
        Core::MulticastDelegate<const Grip::SurfaceAnchorEvent&>& GetOnSurfaceStuck() override
        {
            return m_SurfaceAnchorRuntime.OnStuck;
        }
        Core::MulticastDelegate<const Grip::SurfaceAnchorEvent&>& GetOnSurfacePulled() override
        {
            return m_SurfaceAnchorRuntime.OnPulled;
        }
        Core::MulticastDelegate<const Grip::SurfaceStabRejectedEvent&>& GetOnSurfaceStabRejected() override
        {
            return m_SurfaceStab.OnStabRejected;
        }
        Combat::CombatRuntime& GetCombatRuntime() { return m_CombatRuntime; }
        Grip::SurfaceAnchorRuntime& GetSurfaceAnchorRuntime() { return m_SurfaceAnchorRuntime; }
        static GameplayModule* FindBoundModule(const Core::World& world);
        static GameplayModule* FindBoundModule(const Core::World* world);
        bool IsOwnerThread() const;
        World::EncounterService& GetEncounterService() override { return m_EncounterService; }
        World::InteractionService& GetInteractionService() override { return m_InteractionService; }

    private:
        void RegisterWorldSystems(Core::World& world);
        void RegisterCombatComponents(Core::World& world);
        bool IsDefeatHoldOwnerAlive(Core::EntityHandle owner) const;
        void QueueSurfaceStabHit(const Combat::CombatHitEvent& event);

        Core::Engine::Engine* m_Engine = nullptr;
        Thread::Thread::ThreadId m_OwnerThreadId;
        bool m_bInitialized = false;
        uint64_t m_RunSeed = 0;
        uint32_t m_EnemyPauseCount = 0;
        Combat::CombatRuntime m_CombatRuntime;
        Grip::SurfaceAnchorRuntime m_SurfaceAnchorRuntime;
        Grip::SurfaceStab m_SurfaceStab;
        Combat::CombatResponse m_CombatResponse;
        ProgressionState m_ProgressionState;
        DefeatGate m_DefeatGate;
        World::EncounterService m_EncounterService;
        World::InteractionService m_InteractionService;
        Core::Delegate<bool, Core::EntityHandle> m_IsDefeatHoldOwnerAlive;
    };
}
