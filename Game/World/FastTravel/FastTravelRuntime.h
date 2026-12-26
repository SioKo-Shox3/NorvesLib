// ファストトラベルと休息の行き先、禁止条件、画面と移動の進行をまとめて管理する。
#pragma once

#include "FastTravelConditions.h"
#include "FastTravelController.h"
#include "FastTravelHost.h"
#include "FastTravelMenuFlow.h"
#include "FastTravelRegistry.h"
#include <chrono>
#include <cstdint>

namespace Game::FastTravel
{
    // GameThread 専用。コントローラと画面がメンバーを参照するため、構築後は移動しない。
    class FastTravelRuntime
    {
    public:
        FastTravelRuntime();
        ~FastTravelRuntime();
        FastTravelRuntime(const FastTravelRuntime&) = delete;
        FastTravelRuntime& operator=(const FastTravelRuntime&) = delete;
        FastTravelRuntime(FastTravelRuntime&&) = delete;
        FastTravelRuntime& operator=(FastTravelRuntime&&) = delete;

        // engine と map は Detach まで生かし、MapRuntime::Detach より先に外す。
        bool Attach(NorvesLib::Core::Engine::Engine& engine, Game::UI::Map::MapRuntime& map);
        void Detach();
        bool IsAttached() const { return m_Engine != nullptr; }

        // Enter 成功後に地図の地域名を渡す。空なら保存した定義は使わない。
        void BeginScene(const Container::String& mapRegion);
        // Leave 直前に呼ぶ。
        void EndScene();
        void BeginCutscene();
        void EndCutscene();

        // ポーズ中も MapRuntime::Tick の直後に呼ぶ。
        void Tick();
        // 物理と追従カメラの更新を終えた OnLateUpdate の先頭で呼ぶ。
        void LateUpdate(float dt);
        bool IsTravelling() const;
        void DeferCloseRequest();
        bool ConsumeDeferredCloseRequest();

        void SetClingingQuery(NorvesLib::Core::Delegate<bool> query);
        // 事前通知を受けた相手は、登録を外しても事後通知まで生かしておく。
        bool AddTeleportListener(ITeleportListener* pListener);
        bool RemoveTeleportListener(ITeleportListener* pListener);

        // 到達記録は Attach の前や Detach の後でも読み書きできる。
        void WriteReached(Game::Save::ProgressSaveData& data) const;
        void ReadReached(const Game::Save::ProgressSaveData& data);

    private:
        using Clock = std::chrono::steady_clock;

        void ResetScene(bool detach);
        void OnInteractionTriggered(const Container::String& actionId, uint64_t objectId);
        void RefreshPoints();
        // 到達済みの地点を発見済みにし、区画の読み込みが解除された後も地図に残す。
        void UpdateReachedMarkers();
        void RequestRest(uint64_t objectId);
        void UnlockNearby();
        void NotifyUnlock(const Container::String& id, EFastTravelUnlockEvent event);
        void UpdatePrefetch();
        const FastTravelController* TravellingController() const;
        void RecordCompletion(const FastTravelController* previous);

        NorvesLib::Core::Engine::Engine* m_Engine = nullptr;
        Game::UI::Map::MapRuntime* m_Map = nullptr;
        bool m_bInScene = false;
        bool m_bMapWasOpen = false;
        bool m_bDeferredClose = false;
        uint32_t m_CutsceneCount = 0;
        Clock::time_point m_LastTick{};
        double m_CollectElapsed = 0.0;
        double m_UnlockElapsed = 0.0;
        Container::String m_PendingActionId;
        uint64_t m_PendingObjectId = 0;
        Container::VariableArray<FastTravelRestPoint> m_Points;
        bool m_bPrefetching = false;
        NorvesLib::Math::Vector3 m_PrefetchPosition;

        // 後のメンバーが前のメンバーを借り、破棄は画面から逆順に行う。
        FastTravelHost m_Host;
        FastTravelRegistry m_Registry;
        FastTravelRegistry m_RestRegistry;
        FastTravelQueryCondition m_NoPlayer{FastTravelReasonKeys::NoPlayer};
        FastTravelQueryCondition m_Cutscene{FastTravelReasonKeys::Cutscene};
        FastTravelQueryCondition m_Engaged{FastTravelReasonKeys::Engaged};
        FastTravelQueryCondition m_Clinging{FastTravelReasonKeys::Clinging};
        FastTravelController m_Travel;
        FastTravelController m_Rest;
        FastTravelMenuFlow m_Menu;
    };
} // namespace Game::FastTravel
