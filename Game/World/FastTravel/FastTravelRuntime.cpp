// 地図と寝床の操作を受け取り、移動と休息を進めて到達を記録する。
#include "FastTravelRuntime.h"

#include "FastTravelPlayer.h"
#include "Engine/Engine.h"
#include "Engine/SimulationPauseState.h"
#include "Gameplay/IGameplayModule.h"
#include "Gameplay/World/InteractionService.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"
#include "Object/Entity.h"
#include "UI/Map/MapMarkerSceneSource.h"
#include "UI/Map/MapRuntime.h"
#include "UI/UiSystem.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::FastTravel
{
    namespace Core = NorvesLib::Core;

    namespace
    {
        // 寝床の InteractableComponent の ActionId にこの値を置く。
        constexpr const char* kRestActionId = "rest";
        constexpr double kCollectIntervalSeconds = 1.0;
        constexpr double kUnlockIntervalSeconds = 0.25;

        auto* FindGameplay()
        {
            return NorvesLib::Modules::Gameplay::FindGameplayModule(Core::Module::GetModuleRegistry());
        }

        bool IsDue(double& elapsed, double dt, double interval)
        {
            elapsed += dt;
            if (elapsed < interval)
            {
                return false;
            }
            elapsed = std::fmod(elapsed, interval);
            return true;
        }
    } // namespace

    FastTravelRuntime::FastTravelRuntime()
        : m_Travel(m_Host, m_Registry)
        , m_Rest(m_Host, m_RestRegistry, FastTravelSettings{.AutosaveReason = "rest"})
    {
        m_NoPlayer.SetQuery([this] { return !m_Engine || IsFastTravelPlayerMissing(m_Engine->GetWorld()); });
        m_Cutscene.SetQuery([this]
        {
            // サブルーチンや編集プレビューでは CutsceneMode に入らない。
            // どの再生経路でも GameCutsceneHost が準備時に敵を停止し、終了・中断・破棄時に解除する。
            const auto* gameplay = FindGameplay();
            return m_CutsceneCount > 0 || (gameplay && gameplay->IsEnemyPaused());
        });
        m_Engaged.SetQuery([this]
        {
            auto* gameplay = FindGameplay();
            return gameplay && IsFastTravelPlayerEngaged(m_Engine->GetWorld(), gameplay->GetEncounterService());
        });

        for (auto* controller : {&m_Travel, &m_Rest})
        {
            controller->AddCondition(&m_NoPlayer);
            controller->AddCondition(&m_Cutscene);
            controller->AddCondition(&m_Engaged);
            controller->AddCondition(&m_Clinging);
        }
    }

    FastTravelRuntime::~FastTravelRuntime()
    {
        Detach();
    }

    bool FastTravelRuntime::Attach(Core::Engine::Engine& engine, Game::UI::Map::MapRuntime& map)
    {
        Detach();
        m_Engine = &engine;
        m_Map = &map;
        m_Host.Attach(engine);
        if (!m_Menu.Attach({&engine.GetUiSystem().GetScreenStack(), &map, &m_Registry, &m_Travel, &m_RestRegistry, &m_Rest}))
        {
            Detach();
            return false;
        }
        if (auto* gameplay = FindGameplay())
        {
            gameplay->GetInteractionService().OnInteractionTriggered.Add(this, &FastTravelRuntime::OnInteractionTriggered);
        }
        return true;
    }

    void FastTravelRuntime::Detach()
    {
        if (!IsAttached())
        {
            return;
        }
        ResetScene(true);
        if (auto* gameplay = FindGameplay())
        {
            gameplay->GetInteractionService().OnInteractionTriggered.Remove(this, &FastTravelRuntime::OnInteractionTriggered);
        }
        m_Host.Detach();
        m_Map = nullptr;
        m_Engine = nullptr;
        m_CutsceneCount = 0;
        m_bDeferredClose = false;
    }

    void FastTravelRuntime::BeginScene(const Container::String& mapRegion)
    {
        if (!IsAttached() || m_bInScene)
        {
            return;
        }
        m_bInScene = true;
        m_bMapWasOpen = false;
        m_LastTick = Clock::now();
        m_CollectElapsed = 0.0;
        m_UnlockElapsed = kUnlockIntervalSeconds;
        m_Registry.BeginScene(mapRegion);
        RefreshPoints();
    }

    void FastTravelRuntime::EndScene()
    {
        if (m_bInScene)
        {
            ResetScene(false);
        }
    }

    void FastTravelRuntime::ResetScene(bool detach)
    {
        m_bInScene = false;
        m_PendingActionId.clear();
        m_PendingObjectId = 0;

        const auto* previous = TravellingController();
        m_Travel.Shutdown();
        m_Rest.Shutdown();
        RecordCompletion(previous);
        // 読み込みが済んでも、到着先の区画が保持されている場合がある。
        m_Host.CancelSnapLoad();
        if (detach)
        {
            m_Menu.Detach();
        }
        else
        {
            m_Menu.Reset();
        }
        m_Host.ClearPrefetch();
        m_bPrefetching = false;
        m_Points.clear();
        m_Registry.EndScene();
        UpdateReachedMarkers();
        m_RestRegistry.EndScene();
    }

    void FastTravelRuntime::BeginCutscene()
    {
        ++m_CutsceneCount;
    }

    void FastTravelRuntime::EndCutscene()
    {
        if (m_CutsceneCount > 0)
        {
            --m_CutsceneCount;
        }
    }

    void FastTravelRuntime::OnInteractionTriggered(const Container::String& actionId, uint64_t objectId)
    {
        // モジュールの更新中は画面に触れず、次の Tick で操作先を引き直す。
        if (m_bInScene && !IsTravelling())
        {
            m_PendingActionId = actionId;
            m_PendingObjectId = objectId;
        }
    }

    void FastTravelRuntime::RefreshPoints()
    {
        CollectRestPoints(m_Engine->GetWorld(), m_Points);
        MergeFastTravelNodes(m_Points, m_Registry);
        UpdateReachedMarkers();

        // 休息の可否は移動先の解放とは独立に扱い、休めなくなった寝床も表から外す。
        Container::VariableArray<FastTravelRestPoint> beds;
        for (const auto& point : m_Points)
        {
            auto& bed = beds.emplace_back(point);
            bed.bFastTravel = point.bCanRest;
            bed.Node.Unlock = EFastTravelUnlock::Always;
        }
        MergeFastTravelNodes(beds, m_RestRegistry);
    }

    void FastTravelRuntime::UpdateReachedMarkers()
    {
        if (!m_Map)
        {
            return;
        }

        Container::VariableArray<Container::String> reached;
        m_Registry.GetReachedNodeIds(reached);
        Container::VariableArray<UI::Map::MapMarkerDesc> markers;
        markers.reserve(reached.size());
        // 到達済みの ID は登録順に並ぶので、行き先の定義も同じ順に一度だけたどる。
        auto id = reached.begin();
        for (const auto& node : m_Registry.GetNodes())
        {
            if (id == reached.end())
            {
                break;
            }
            if (node.Id != *id)
            {
                continue;
            }
            ++id;

            auto& marker = markers.emplace_back();
            marker.Id = UI::Map::MapMarkerSceneSource::MakeRestMarkerId(node.Id);
            marker.Category = UI::Map::MapMarkerCategory::Bed;
            marker.LabelKey = node.NameKey;
            marker.WorldX = node.Position.x;
            marker.WorldZ = node.Position.z;
            marker.YawDegrees = node.YawDegrees;
            m_Map->GetMarkers().MarkDiscovered(marker.Id);
        }
        m_Map->SetRetainedSceneMarkers(std::move(markers));
    }

    void FastTravelRuntime::RequestRest(uint64_t objectId)
    {
        const auto point = std::ranges::find(m_Points, objectId, &FastTravelRestPoint::ObjectId);
        if (point == m_Points.end())
        {
            NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(
                u8"FAST_TRAVEL_REST_MISSING object_id=%llu: 操作した寝床が見つからない"),
                static_cast<unsigned long long>(objectId));
            return;
        }
        NotifyUnlock(point->Node.Id, EFastTravelUnlockEvent::Visit);
        m_Menu.RequestRest(*point);
    }

    void FastTravelRuntime::UnlockNearby()
    {
        if (m_Points.empty())
        {
            return;
        }
        const auto player = FindFastTravelPlayer(m_Engine->GetWorld());
        if (!player.IsValid())
        {
            return;
        }

        const auto position = player.Root->GetWorldTransform().position;
        for (const auto& point : m_Points)
        {
            const float radius = point.UnlockRadiusMeters > 0.0f ? point.UnlockRadiusMeters
                                                                 : kFastTravelDefaultUnlockRadiusMeters;
            if (point.bFastTravel && (position - point.Node.Position).LengthSquared() <= radius * radius)
            {
                NotifyUnlock(point.Node.Id, EFastTravelUnlockEvent::Visit);
            }
        }
    }

    void FastTravelRuntime::NotifyUnlock(const Container::String& id, EFastTravelUnlockEvent event)
    {
        if (m_Registry.NotifyUnlockEvent(id, event))
        {
            UpdateReachedMarkers();
            NORVES_LOG_INFO("FastTravel", "FAST_TRAVEL_REACHED node=%s", id.c_str());
        }
    }

    void FastTravelRuntime::UpdatePrefetch()
    {
        if (IsTravelling())
        {
            return;
        }

        NorvesLib::Math::Vector3 position;
        if (m_Menu.GetFocusedDestination(position))
        {
            if (!m_bPrefetching || position != m_PrefetchPosition)
            {
                m_Host.Prefetch(position);
                m_PrefetchPosition = position;
                m_bPrefetching = true;
            }
        }
        else if (m_bPrefetching)
        {
            m_Host.ClearPrefetch();
            m_bPrefetching = false;
        }
    }

    void FastTravelRuntime::Tick()
    {
        if (!m_bInScene)
        {
            return;
        }

        // 停止中も基準時刻を更新し、再開時に停止していた時間を加算しない。
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double>(now - m_LastTick).count();
        m_LastTick = now;
        const auto reasons = m_Engine->GetSimulationPauseState().GetActiveReasons();
        const auto loading = Core::Engine::PauseReasonBit(Core::Engine::EPauseReason::Loading);
        const double dt = (reasons & ~loading) ? 0.0 : (std::min)(elapsed, 1.0);

        if (!IsTravelling())
        {
            const bool rest = m_PendingActionId == kRestActionId;
            m_PendingActionId.clear();
            const auto objectId = std::exchange(m_PendingObjectId, 0);
            const bool mapOpen = m_Map->IsMapOpen();
            const bool collect = IsDue(m_CollectElapsed, dt, kCollectIntervalSeconds);
            if (rest || (mapOpen && !m_bMapWasOpen) || collect)
            {
                RefreshPoints();
            }
            m_bMapWasOpen = mapOpen;
            if (rest)
            {
                RequestRest(objectId);
            }
            if (IsDue(m_UnlockElapsed, dt, kUnlockIntervalSeconds))
            {
                UnlockNearby();
            }
        }

        m_Menu.Tick();
        UpdatePrefetch();
        const auto* previous = TravellingController();
        m_Travel.Update(static_cast<float>(dt));
        m_Rest.Update(static_cast<float>(dt));
        RecordCompletion(previous);
    }

    void FastTravelRuntime::LateUpdate(float dt)
    {
        m_Host.LateUpdate(dt);
    }

    const FastTravelController* FastTravelRuntime::TravellingController() const
    {
        if (m_Travel.IsTravelling())
        {
            return &m_Travel;
        }
        return m_Rest.IsTravelling() ? &m_Rest : nullptr;
    }

    bool FastTravelRuntime::IsTravelling() const
    {
        return TravellingController() != nullptr;
    }

    void FastTravelRuntime::RecordCompletion(const FastTravelController* previous)
    {
        if (!previous || previous->GetState() != EFastTravelState::Idle)
        {
            return;
        }
        const auto& result = previous->GetLastResult();
        const bool arrived = result.Outcome == EFastTravelOutcome::Arrived;
        const bool rest = previous == &m_Rest;
        NORVES_LOG_INFO("FastTravel", "FAST_TRAVEL result=%s kind=%s node=%s hold_frames=%llu black_seconds=%.3f timed_out=%d",
                        arrived ? "arrived" : "aborted", rest ? "rest" : "travel", result.NodeId.c_str(),
                        static_cast<unsigned long long>(result.HoldFrames), result.BlackSeconds, static_cast<int>(result.bTimedOut));
        if (arrived)
        {
            NotifyUnlock(result.NodeId, rest ? EFastTravelUnlockEvent::Sleep : EFastTravelUnlockEvent::Visit);
        }
    }

    void FastTravelRuntime::DeferCloseRequest()
    {
        if (IsTravelling())
        {
            m_bDeferredClose = true;
        }
    }

    bool FastTravelRuntime::ConsumeDeferredCloseRequest()
    {
        return !IsTravelling() && std::exchange(m_bDeferredClose, false);
    }

    void FastTravelRuntime::SetClingingQuery(Core::Delegate<bool> query)
    {
        m_Clinging.SetQuery(std::move(query));
    }

    bool FastTravelRuntime::AddTeleportListener(ITeleportListener* pListener)
    {
        return m_Travel.AddTeleportListener(pListener) && m_Rest.AddTeleportListener(pListener);
    }

    bool FastTravelRuntime::RemoveTeleportListener(ITeleportListener* pListener)
    {
        return m_Travel.RemoveTeleportListener(pListener) && m_Rest.RemoveTeleportListener(pListener);
    }

    void FastTravelRuntime::WriteReached(Game::Save::ProgressSaveData& data) const
    {
        m_Registry.WriteReached(data);
    }

    void FastTravelRuntime::ReadReached(const Game::Save::ProgressSaveData& data)
    {
        m_Registry.ReadReached(data);
        if (m_bInScene)
        {
            MergeFastTravelNodes(m_Points, m_Registry);
        }
        UpdateReachedMarkers();
    }
} // namespace Game::FastTravel
