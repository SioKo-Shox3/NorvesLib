// AI モジュールが所有する各サービスと部品の登録先を定義する。
#pragma once

#include "AI/IAIModule.h"
#include "AI/Archetype/SteeringArchetype.h"
#include "AI/Behavior/AnimalArchetype.h"
#include "AI/Behavior/BrainSystem.h"
#include "AI/Flight/EngineNavTerrainSource.h"
#include "AI/Flight/SceneQueryFlightProbe.h"
#include "AI/Motor/LocomotionProfileCache.h"
#include "AI/Navigation/NavObstacleSystem.h"
#include "AI/Navigation/NavTilePayloadHandler.h"
#include "AI/Navigation/NavigationService.h"
#include "AI/Perception/PerceptionService.h"
#include "AI/Scent/ScentTrailDisplay.h"
#include "AI/Steering/SteeringSystem.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "Module/IRenderModule.h"
#include "Rendering/ScentTrailPass.h"
#include "Thread/Thread.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "AI/Perception/PerceptionDebugDraw.h"
#endif

namespace NorvesLib::Modules::AI
{
    class AnimalBrainComponent;
    class SteeringAgentComponent;

    class AIModule final : public IAIModule, public Core::Module::IRenderModule
    {
    public:
        AIModule();
        Core::Identity GetModuleId() const override;
        const char* GetName() const override;

        bool Install(Core::Engine::Engine& engine) override;
        void RegisterRenderExtensions(Core::Rendering::RenderExtensionRegistry& registry) override;
        Core::Rendering::IViewPass* GetOverlayPass() override { return nullptr; }
        void RegisterReflectedTypes() override;
        bool Initialize() override;
        // World の固定更新がモーターを動かす前に、この歩の操舵速度を確定する。
        void PreFixedTick(float fixedDeltaTime) override;
        void LateTick(float deltaTime) override;
        void Shutdown() override;
        void Uninstall(Core::Engine::Engine& engine) override;

        INavigationService& GetNavigation() override { return m_Navigation; }
        const INavigationService& GetNavigation() const override { return m_Navigation; }
        IPerceptionService& GetPerception() override { return m_Perception; }
        const IPerceptionService& GetPerception() const override { return m_Perception; }
        BehaviorFactoryRegistry& GetBehaviorFactories() override { return m_BehaviorFactories; }
        uint32_t ReloadAnimalArchetypes() override;
        uint32_t LogVisibleWithoutCollision(float minBoundingRadiusMeters) override;
        void SetFlightTerrainSource(const INavTerrainSource* source) override;
        const INavTerrainSource& GetFlightTerrainSource() const override;
        ScentTrailService& GetScentTrails() override { return m_ScentTrails; }
        const ScentTrailService& GetScentTrails() const override { return m_ScentTrails; }
        void SubmitScentDisplay(uint64_t requesterId, const ScentDisplayRequest& request) override;
        void ClearScentDisplay(uint64_t requesterId) override;
        bool GetActiveScentDisplay(Core::Rendering::ScentTrailRenderData& outData) const override;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t GetScentTrailRecordedDraws() const override;
#endif
        bool SetNavObstacleSettings(const NavObstacleSettings& settings) override;
        NavObstacleSettings GetNavObstacleSettings() const override;
        void SetNavDebugDrawEnabled(bool bEnabled) override;
        bool IsNavDebugDrawEnabled() const override;
        void SetSteeringDebugDrawEnabled(bool bEnabled) override;
        bool IsSteeringDebugDrawEnabled() const override;
        void SetPerceptionDebugDrawEnabled(bool bEnabled) override;
        bool IsPerceptionDebugDrawEnabled() const override;

        const Core::World* GetEngineWorld() const;
        void RegisterObstacle(NavObstacleComponent& obstacle);
        void UnregisterObstacle(NavObstacleComponent& obstacle);
        void RegisterAgent(SteeringAgentComponent& agent);
        void UnregisterAgent(SteeringAgentComponent& agent);
        void RegisterBrain(AnimalBrainComponent& brain);
        void UnregisterBrain(AnimalBrainComponent& brain);
        bool ReloadBrain(AnimalBrainComponent& brain);
        void RegisterPerceiver(PerceiverComponent& perceiver);
        void UnregisterPerceiver(PerceiverComponent& perceiver);
        void RegisterEmitter(StimulusEmitterComponent& emitter);
        void UnregisterEmitter(StimulusEmitterComponent& emitter);
        Perception::PerceptionService& GetPerceptionService() { return m_Perception; }
        uint32_t GetAgentCount() const;
        Core::Locomotion::QuadrupedLocomotionParams GetLocomotionProfile(Core::Container::AnsiStringView path);
        const Spatial::UniformGridHash& GetNeighborHash() const { return m_Steering.GetNeighborHash(); }
        /// GetNeighborHash() の添字 i の個体は GetNeighborEntities()[i] で参照する。
        /// 直近の固定歩の収集にだけ対応し、ハンドルが取れていない個体は無効のハンドルになる。
        Core::Container::Span<const Core::EntityHandle> GetNeighborEntities() const;

    private:
        bool IsOwnerThread() const;

        const Thread::Thread::ThreadId m_OwnerThreadId = Thread::Thread::GetCurrentThreadId();
        Core::Engine::Engine* m_Engine = nullptr;
        EngineFlightTerrainSource m_EngineTerrain;
        const INavTerrainSource* m_FlightTerrain = nullptr;
        NavigationService m_Navigation;
        NavTilePayloadHandler m_NavTilePayloads{m_Navigation};
        ScentTrailService m_ScentTrails;
        ScentTrailDisplay m_ScentDisplay;
#if NORVES_BUILD_DEVELOPMENT
        const Core::Container::TSharedPtr<Core::Rendering::ScentTrailDrawFeedback> m_ScentDrawFeedback =
            Core::Container::MakeShared<Core::Rendering::ScentTrailDrawFeedback>();
#endif
        bool m_bScentExtensionRegistered = false;
        NavObstacleSystem m_Obstacles;
        NavObstacleSettings m_ObstacleSettings;
        LocomotionProfileCache m_LocomotionProfiles;
        SteeringArchetypeCache m_Archetypes;
        Flight::SceneQueryFlightProbe m_FlightProbe;
        SteeringSystem m_Steering{m_Archetypes};
        Perception::PerceptionService m_Perception{m_Archetypes};
        BehaviorFactoryRegistry m_BehaviorFactories;
        AnimalArchetypeCache m_AnimalArchetypes;
        BrainSystem m_Brains{m_AnimalArchetypes, m_BehaviorFactories};
        Core::Container::VariableArray<AnimalBrainComponent*> m_BrainComponents;
        bool m_bInitialized = false;
#if NORVES_ENABLE_DEBUG_OUTPUT
        // 経路探索の可視化の印は Debug::VisFlag::Nav が正本（DebugDrawQueue が持つ）
        bool m_bSteeringDebugDrawEnabled = false;
        bool m_bPerceptionDebugDrawEnabled = false;
        PerceptionSightLineHistory m_PerceptionSightLineHistory;
        PerceptionDebugDrawSettings m_PerceptionDebugDrawSettings;
#endif
    };
} // namespace NorvesLib::Modules::AI
