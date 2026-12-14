// AI の各サービスを初期化し、固定ステップで行動の判断、操舵、知覚を順に実行する。
#include "AI/AIModule.h"

#include "AI/Behavior/AnimalBrainComponent.h"
#include "AI/Behavior/BuiltinBehaviors.h"
#include "AI/Flight/FlightPerchComponent.h"
#include "AI/Navigation/NavObstacleComponent.h"
#include "AI/Perception/PerceiverComponent.h"
#include "AI/Perception/StimulusEmitterComponent.h"
#include "AI/Steering/SteeringAgentComponent.h"
#include "Asset/AssetFileReader.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/IClass.h"
#include "Rendering/RenderExtension/RenderExtension.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/ScentTrailPass.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "AI/Navigation/NavDebugDraw.h"
#include "AI/Perception/VisibleWithoutCollisionAudit.h"
#include "AI/Steering/SteeringDebugDraw.h"
#include "Debug/DebugVisFlags.h"
#include "Engine/NorvesEngine.h"
#include "Rendering/DebugDrawQueue.h"
#include "Rendering/RenderingCoordinator.h"
#endif

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        constexpr const char* kAIModuleName = "NorvesAIModule";

#if NORVES_ENABLE_DEBUG_OUTPUT
        /// 匂いの跡を折れ線で重ね描きする（照会の対象の跡は桃色、外した跡は灰色）。入りきらない跡は列が捨てる
        void SubmitScentTrailDebug(const ScentTrailService& trails, Core::Rendering::DebugDrawQueue& queue)
        {
            const Math::Vector4 activeColor(1.0f, 0.4f, 0.8f, 1.0f);
            const Math::Vector4 inactiveColor(0.5f, 0.5f, 0.5f, 1.0f);
            for (uint32_t index = 0; index < trails.GetTrailCount(); ++index)
            {
                const ScentTrail* trail = trails.GetTrailAt(index);
                if (trail == nullptr)
                {
                    continue;
                }
                const Core::Container::Span<const Math::Vector3> points = trail->Path.GetPoints();
                queue.AddPolyline(points.data(), points.size(), trail->bActive ? activeColor : inactiveColor, false,
                                  Core::Rendering::DebugDrawDepth::Overlay);
            }
        }
#endif
    } // namespace

    AIModule::AIModule()
    {
        RegisterBuiltinBehaviors(m_BehaviorFactories);
    }

    Core::Identity AIModule::GetModuleId() const
    {
        return Core::Identity(kAIModuleName);
    }

    const char* AIModule::GetName() const
    {
        return kAIModuleName;
    }

    bool AIModule::IsOwnerThread() const
    {
        return m_OwnerThreadId == Thread::Thread::GetCurrentThreadId();
    }

    bool AIModule::Install(Core::Engine::Engine& engine)
    {
        if (!IsOwnerThread() || m_Engine != nullptr)
        {
            return false;
        }
        m_Engine = &engine;
        m_EngineTerrain.Bind(&engine);
        m_NavTilePayloads.SetAssetSystem(engine.GetTerrainSystem().GetAssetSystem());
        if (!engine.GetStreamingSystem().RegisterHandler(&m_NavTilePayloads))
        {
            NORVES_LOG_WARNING("AI", "NAV_TILE_HANDLER_SKIPPED マニフェストが既にあるか、同じ種類のハンドラが登録済みです");
        }
        return true;
    }

    void AIModule::RegisterRenderExtensions(Core::Rendering::RenderExtensionRegistry& registry)
    {
#if NORVES_BUILD_DEVELOPMENT
        m_bScentExtensionRegistered = Core::Rendering::RegisterScentTrailExtension(registry, &m_ScentDrawFeedback);
#else
        m_bScentExtensionRegistered = Core::Rendering::RegisterScentTrailExtension(registry);
#endif
        if (m_bScentExtensionRegistered)
        {
            registry.SetEnabled(Core::Rendering::kScentTrailExtensionName, false);
        }
        else
        {
            NORVES_LOG_WARNING("AI", "匂いの帯の描画拡張を登録できませんでした。");
        }
    }

    void AIModule::RegisterReflectedTypes()
    {
        Core::ClassRegistry::Get().RegisterClass(SteeringAgentComponent::StaticClass());
        Core::ClassRegistry::Get().RegisterClass(FlightPerchComponent::StaticClass());
        Core::ClassRegistry::Get().RegisterClass(NavObstacleComponent::StaticClass());
        Core::ClassRegistry::Get().RegisterClass(AnimalBrainComponent::StaticClass());
        Core::ClassRegistry::Get().RegisterClass(PerceiverComponent::StaticClass());
        Core::ClassRegistry::Get().RegisterClass(StimulusEmitterComponent::StaticClass());
    }

    const Core::World* AIModule::GetEngineWorld() const
    {
        return m_Engine ? &m_Engine->GetWorld() : nullptr;
    }

    void AIModule::RegisterObstacle(NavObstacleComponent& obstacle)
    {
        if (IsOwnerThread())
        {
            m_Obstacles.Register(obstacle);
        }
    }

    void AIModule::UnregisterObstacle(NavObstacleComponent& obstacle)
    {
        if (IsOwnerThread())
        {
            m_Obstacles.Unregister(obstacle, m_Navigation);
        }
    }

    void AIModule::SubmitScentDisplay(uint64_t requesterId, const ScentDisplayRequest& request)
    {
        if (IsOwnerThread())
        {
            m_ScentDisplay.Submit(requesterId, request);
        }
    }

    void AIModule::ClearScentDisplay(uint64_t requesterId)
    {
        if (IsOwnerThread())
        {
            m_ScentDisplay.Clear(requesterId);
        }
    }

    bool AIModule::GetActiveScentDisplay(Core::Rendering::ScentTrailRenderData& outData) const
    {
        return IsOwnerThread() && m_ScentDisplay.Get(outData);
    }

#if NORVES_BUILD_DEVELOPMENT
    uint64_t AIModule::GetScentTrailRecordedDraws() const
    {
        return IsOwnerThread() && m_ScentDrawFeedback ? m_ScentDrawFeedback->RecordedDraws.Load() : 0;
    }
#endif

    bool AIModule::SetNavObstacleSettings(const NavObstacleSettings& settings)
    {
        if (!IsOwnerThread() || !settings.IsValid())
        {
            return false;
        }
        if (m_ObstacleSettings != settings)
        {
            m_ObstacleSettings = settings;
            m_Obstacles.MarkAllForReevaluate();
        }
        return true;
    }

    NavObstacleSettings AIModule::GetNavObstacleSettings() const
    {
        return IsOwnerThread() ? m_ObstacleSettings : NavObstacleSettings{};
    }

    void AIModule::RegisterAgent(SteeringAgentComponent& agent)
    {
        if (IsOwnerThread())
        {
            m_Steering.RegisterAgent(agent);
        }
    }

    void AIModule::UnregisterAgent(SteeringAgentComponent& agent)
    {
        if (IsOwnerThread())
        {
            m_Steering.UnregisterAgent(agent, m_Navigation);
        }
    }

    void AIModule::RegisterBrain(AnimalBrainComponent& brain)
    {
        if (!IsOwnerThread() || brain.IsRegisteredToModule())
        {
            return;
        }
        if (auto* owner = brain.GetOwner())
        {
            m_Brains.Register(brain.GetState(), *owner);
            m_BrainComponents.push_back(&brain);
        }
    }

    void AIModule::UnregisterBrain(AnimalBrainComponent& brain)
    {
        if (!IsOwnerThread() || !brain.IsRegisteredToModule())
        {
            return;
        }
        const auto it = std::find(m_BrainComponents.rbegin(), m_BrainComponents.rend(), &brain);
        if (it != m_BrainComponents.rend())
        {
            m_BrainComponents.erase(it.base() - 1);
            m_Brains.Unregister(brain.GetState());
        }
    }

    bool AIModule::ReloadBrain(AnimalBrainComponent& brain)
    {
        return IsOwnerThread() && brain.IsRegisteredToModule() && m_Brains.Reload(brain.GetState());
    }

    uint32_t AIModule::ReloadAnimalArchetypes()
    {
        return IsOwnerThread() && m_bInitialized ? m_Brains.ReloadAll() : 0;
    }

    void AIModule::RegisterPerceiver(PerceiverComponent& perceiver)
    {
        if (IsOwnerThread())
        {
            m_Perception.RegisterPerceiver(perceiver);
        }
    }

    void AIModule::UnregisterPerceiver(PerceiverComponent& perceiver)
    {
        if (IsOwnerThread())
        {
            m_Perception.UnregisterPerceiver(perceiver);
        }
    }

    void AIModule::RegisterEmitter(StimulusEmitterComponent& emitter)
    {
        if (IsOwnerThread())
        {
            m_Perception.RegisterEmitter(emitter);
        }
    }

    void AIModule::UnregisterEmitter(StimulusEmitterComponent& emitter)
    {
        if (IsOwnerThread())
        {
            m_Perception.UnregisterEmitter(emitter);
        }
    }

    uint32_t AIModule::LogVisibleWithoutCollision(float minBoundingRadiusMeters)
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        if (!IsOwnerThread() || !m_bInitialized)
        {
            return 0;
        }
        return Perception::AuditVisibleWithoutCollision(m_Engine->GetWorld(), m_Engine->GetSceneQuery(), minBoundingRadiusMeters);
#else
        (void)minBoundingRadiusMeters;
        return 0;
#endif
    }

    uint32_t AIModule::GetAgentCount() const
    {
        return IsOwnerThread() ? m_Steering.GetAgentCount() : 0u;
    }

    Core::Container::Span<const Core::EntityHandle> AIModule::GetNeighborEntities() const
    {
        if (!IsOwnerThread())
        {
            return {};
        }
        return m_Steering.GetNeighborEntities();
    }

    Core::Locomotion::QuadrupedLocomotionParams AIModule::GetLocomotionProfile(Core::Container::AnsiStringView path)
    {
        return IsOwnerThread() ? m_LocomotionProfiles.Get(path) : Core::Locomotion::QuadrupedLocomotionParams{};
    }

    bool AIModule::Initialize()
    {
        if (!IsOwnerThread() || m_Engine == nullptr)
        {
            return false;
        }
        m_NavTilePayloads.SetAssetSystem(m_Engine->GetTerrainSystem().GetAssetSystem());
        if (m_bInitialized)
        {
            return true;
        }

        NavAgentProfileSet profiles;
        const auto asset = Core::Asset::AssetFileReader().Read("AI/NavProfiles.json");
        if (asset.Succeeded())
        {
            Core::Container::String text;
            if (asset.Blob.GetSize() != 0)
            {
                text.append(reinterpret_cast<const char*>(asset.Blob.GetData()), asset.Blob.GetSize());
            }
            if (!profiles.LoadFromJson(text))
            {
                NORVES_LOG_WARNING("AI", "AI/NavProfiles.json の内容が不正なため、組み込みのナビプロファイルを使います。");
            }
        }
        else
        {
            NORVES_LOG_WARNING("AI", "AI/NavProfiles.json を読み込めないため、組み込みのナビプロファイルを使います。");
        }
        m_Navigation.SetProfiles(std::move(profiles));
        Perception::PerceptionTuning tuning;
        const auto loaded = Perception::LoadPerceptionTuningFromAssetFile(tuning);
        if (!loaded.Succeeded())
        {
            NORVES_LOG_WARNING("AI", "AI/PerceptionTuning.json を読み込めないため、知覚の既定の調整値を使います（%s）。", loaded.Detail.c_str());
        }
        m_Perception.Initialize(*m_Engine, tuning);
        m_Navigation.SetAsyncWorld(&m_Engine->GetWorld());
        m_bInitialized = true;
        return true;
    }

    void AIModule::PreFixedTick(float dt)
    {
        if (IsOwnerThread() && m_bInitialized)
        {
            // プロパティへの直接代入も、判断の前に反映する。
            for (auto* brain : m_BrainComponents)
            {
                if (brain->SyncArchetypeName() && brain->IsRegisteredToModule())
                {
                    m_Brains.Reload(brain->GetState());
                }
            }
            // 前の固定ステップの知覚の記憶は次の知覚更新まで有効なので、判断で先に読む。
            // ここで出した要求を同じ固定ステップの操舵で使う。
            m_Brains.Step(dt, m_Engine->GetWorld(), m_Perception);

            m_NavTilePayloads.SetAssetSystem(m_Engine->GetTerrainSystem().GetAssetSystem());
            m_Obstacles.Step(dt, m_Navigation, m_Engine->GetWorld(), m_ObstacleSettings);
            const auto stepAgents = m_Steering.BeginStep(m_Navigation, m_Engine->GetWorld());
            m_Navigation.RunBudget();
            m_FlightProbe.Bind(&m_Engine->GetSceneQuery());
            m_Steering.Compute(dt, m_Navigation, stepAgents, GetFlightTerrainSource(), m_FlightProbe);
            m_Perception.Step(dt);
#if NORVES_ENABLE_DEBUG_OUTPUT
            if (m_bPerceptionDebugDrawEnabled)
            {
                m_PerceptionSightLineHistory.Capture(m_Perception.GetDebugSightLines(), dt, m_PerceptionDebugDrawSettings.HoldSeconds);
            }
#endif
        }
    }

    void AIModule::SetFlightTerrainSource(const INavTerrainSource* source)
    {
        if (IsOwnerThread())
        {
            m_FlightTerrain = source;
        }
    }

    const INavTerrainSource& AIModule::GetFlightTerrainSource() const
    {
        return m_FlightTerrain ? *m_FlightTerrain : m_EngineTerrain;
    }

    void AIModule::SetNavDebugDrawEnabled(bool bEnabled)
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        if (IsOwnerThread())
        {
            // 経路探索の可視化の正本は Debug::VisFlag::Nav（「デバッグ表示」の窓と同じ印を書く）
            Core::GEngine.GetDebugDraw().GetVisFlags().SetEnabled(::NorvesLib::Debug::VisFlag::Nav, bEnabled);
        }
#else
        (void)bEnabled;
#endif
    }

    bool AIModule::IsNavDebugDrawEnabled() const
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        return IsOwnerThread() &&
               Core::GEngine.GetDebugDraw().GetVisFlags().IsEnabled(::NorvesLib::Debug::VisFlag::Nav);
#else
        return false;
#endif
    }

    void AIModule::SetSteeringDebugDrawEnabled(bool bEnabled)
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        if (IsOwnerThread())
        {
            m_bSteeringDebugDrawEnabled = bEnabled;
        }
#else
        (void)bEnabled;
#endif
    }

    bool AIModule::IsSteeringDebugDrawEnabled() const
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        return IsOwnerThread() && m_bSteeringDebugDrawEnabled;
#else
        return false;
#endif
    }

    void AIModule::SetPerceptionDebugDrawEnabled(bool bEnabled)
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        if (IsOwnerThread())
        {
            m_bPerceptionDebugDrawEnabled = bEnabled;
            if (!bEnabled)
            {
                m_PerceptionSightLineHistory.Clear();
            }
        }
#else
        (void)bEnabled;
#endif
    }

    bool AIModule::IsPerceptionDebugDrawEnabled() const
    {
#if NORVES_ENABLE_DEBUG_OUTPUT
        return IsOwnerThread() && m_bPerceptionDebugDrawEnabled;
#else
        return false;
#endif
    }

    void AIModule::LateTick(float)
    {
        if (!IsOwnerThread() || !m_bInitialized)
        {
            return;
        }
        const auto& world = m_Engine->GetWorld();
        for (uint32_t i = 0; i < m_Steering.GetAgentCount(); ++i)
        {
            auto* agent = m_Steering.ResolveAgent(i, world);
            if (agent && SteeringSystem::CanSteer(*agent))
            {
                agent->PublishMotorVisual();
            }
        }

#if NORVES_ENABLE_DEBUG_OUTPUT
        auto& queue = Core::GEngine.GetDebugDraw();
        // 経路探索と匂いの可視化は Debug::VisFlag が有効なときだけ描く（撮影の起動では IsVisEnabled が偽）
        const bool bNavDebugDraw = queue.IsVisEnabled(::NorvesLib::Debug::VisFlag::Nav);
        const bool bScentDebugDraw = queue.IsVisEnabled(::NorvesLib::Debug::VisFlag::Scent);
        if (bNavDebugDraw || bScentDebugDraw || m_bSteeringDebugDrawEnabled || m_bPerceptionDebugDrawEnabled)
        {
            const auto& camera = m_Engine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
            const Math::Vector3 center(camera.PositionX, camera.PositionY, camera.PositionZ);
            if (bScentDebugDraw)
            {
                SubmitScentTrailDebug(m_ScentTrails, queue);
            }
            if (bNavDebugDraw)
            {
                const NavDebugDrawSettings settings{};
                SubmitNavGridDebug(m_Navigation.GetGrid(), center, settings, queue);
                const Math::Vector4 green(0.0f, 1.0f, 0.0f, 1.0f);
                const Math::Vector4 yellow(1.0f, 1.0f, 0.0f, 1.0f);
                for (uint32_t i = 0; i < m_Navigation.GetPathSlotCount(); ++i)
                {
                    const auto status = m_Navigation.GetSlotStatus(i);
                    if (status == ENavPathStatus::Succeeded || status == ENavPathStatus::Partial)
                    {
                        SubmitNavPathDebug(m_Navigation.GetSlotPath(i), center, settings,
                                           status == ENavPathStatus::Partial ? yellow : green, queue);
                    }
                }
            }
            if (m_bSteeringDebugDrawEnabled)
            {
                SubmitSteeringDebug(m_Steering, world, center, {}, queue);
            }
            if (m_bPerceptionDebugDrawEnabled)
            {
                SubmitPerceptionDebug(m_Perception, m_PerceptionSightLineHistory, center, m_PerceptionDebugDrawSettings, queue);
            }
        }
#endif
        if (m_bScentExtensionRegistered)
        {
            m_ScentDisplay.Update(m_ScentTrails, m_Engine->GetRenderWorld());
        }
    }

    void AIModule::Shutdown()
    {
        if (IsOwnerThread())
        {
#if NORVES_ENABLE_DEBUG_OUTPUT
            m_PerceptionSightLineHistory.Clear();
#endif
            m_Brains.Reset();
            m_BrainComponents.clear();
            m_AnimalArchetypes.Clear();
            m_Perception.Reset();
            m_Steering.Reset(m_Navigation, GetEngineWorld());
            m_FlightProbe.Bind(nullptr);
            m_Archetypes.Clear();
            m_Obstacles.Reset(m_Navigation);
            m_LocomotionProfiles.Clear();
            if (m_Engine)
            {
                auto& renderWorld = m_Engine->GetRenderWorld();
                m_ScentDisplay.Shutdown(renderWorld);
                if (m_bScentExtensionRegistered)
                {
                    renderWorld.UnregisterRenderExtension(Core::Rendering::kScentTrailExtensionName);
                    m_bScentExtensionRegistered = false;
                }
            }
            else
            {
                m_ScentDisplay.ClearAll();
            }
            m_ScentTrails.Clear();
            m_Navigation.Reset();
            m_Navigation.SetAsyncWorld(nullptr);
            m_bInitialized = false;
        }
    }

    void AIModule::Uninstall(Core::Engine::Engine& engine)
    {
        if (!IsOwnerThread())
        {
            return;
        }
        if (m_bInitialized || m_bScentExtensionRegistered || m_Steering.GetAgentCount() != 0 || m_Obstacles.HasRegisteredObstacles() ||
            m_Perception.GetPerceiverCount() != 0 || m_Perception.GetEmitterCount() != 0 || m_Brains.GetCount() != 0)
        {
            Shutdown();
        }
        engine.GetStreamingSystem().UnregisterHandler(&m_NavTilePayloads);
        m_NavTilePayloads.SetAssetSystem(nullptr);
        m_EngineTerrain.Bind(nullptr);
        m_FlightTerrain = nullptr;
        m_Engine = nullptr;
    }

    IAIModule* RegisterAIModule(Core::Module::ModuleRegistry& registry)
    {
        if (auto* existing = FindAIModule(registry))
        {
            return existing;
        }
        return dynamic_cast<IAIModule*>(registry.Register(Core::Container::MakeUnique<AIModule>()));
    }

    IAIModule* FindAIModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IAIModule*>(registry.FindModule(Core::Identity(kAIModuleName)));
    }
} // namespace NorvesLib::Modules::AI
