// 地図と寝床から旅行を始める画面の流れを管理する。
#pragma once

#include "FastTravelNodeSource.h"
#include "UI/Map/MapScreen.h"
#include "UI/Screens/RestPointScreen.h"
#include "UI/Screens/TravelConfirmScreen.h"
#include "UI/Screens/TravelCoverScreen.h"

namespace NorvesLib::Core::UI
{
    class UiScreenStack;
} // namespace NorvesLib::Core::UI

namespace Game::UI::Map
{
    class MapRuntime;
} // namespace Game::UI::Map

namespace Game::FastTravel
{
    class FastTravelController;

    // すべて借用する。Detach まで参照先を生かしておく。
    struct FastTravelMenuSources
    {
        NorvesLib::Core::UI::UiScreenStack* Screens = nullptr;
        UI::Map::MapRuntime* Map = nullptr;
        const FastTravelRegistry* Registry = nullptr;
        FastTravelController* Travel = nullptr;
        const FastTravelRegistry* RestRegistry = nullptr;
        FastTravelController* Rest = nullptr;
    };

    // GameThread 専用。画面と地図が借りるフィルターのアドレスを固定する。
    class FastTravelMenuFlow
    {
    public:
        FastTravelMenuFlow() = default;
        ~FastTravelMenuFlow();
        FastTravelMenuFlow(const FastTravelMenuFlow&) = delete;
        FastTravelMenuFlow& operator=(const FastTravelMenuFlow&) = delete;
        FastTravelMenuFlow(FastTravelMenuFlow&&) = delete;
        FastTravelMenuFlow& operator=(FastTravelMenuFlow&&) = delete;

        bool Attach(const FastTravelMenuSources& sources);
        void Detach();
        // シーンを離れる前に画面を外し、確定前の選択を取り消す。
        void Reset();
        void RequestRest(const FastTravelRestPoint& point);
        // MapRuntime::Tick の後、両コントローラの Update の前に毎フレーム呼ぶ。
        void Tick();
        bool GetFocusedDestination(NorvesLib::Math::Vector3& outPosition) const;

    private:
        class DestinationFilter final : public UI::Map::IMapDestinationFilter
        {
        public:
            explicit DestinationFilter(const FastTravelMenuSources& sources) : m_Sources(sources) {}
            bool CanSelect(const UI::Map::MapMarkerView& marker, Container::String& outReasonKey) const override;
            const FastTravelNode* FindSelectable(const Container::String& markerId, Container::String& outReasonKey) const;

        private:
            const FastTravelMenuSources& m_Sources;
        };

        bool IsTravelling() const;
        void SetScreen(NorvesLib::Core::UI::UiScreen* next);
        void TickMap();
        void ResumeSelection();
        void TickConfirm();
        void TickRest();

        FastTravelMenuSources m_Sources;
        DestinationFilter m_Filter{m_Sources};
        UI::TravelConfirmScreen m_Confirm;
        UI::RestPointScreen m_Rest;
        UI::TravelCoverScreen m_Cover;
        // 次の UI 更新で表示する画面。地図自体は MapRuntime が管理する。
        NorvesLib::Core::UI::UiScreen* m_Screen = nullptr;
        bool m_bMapWasOpen = false;
        bool m_bRestPushPending = false;
        Container::String m_RestNodeId;
        UI::RestPointScreen::Options m_RestOptions;
    };
} // namespace Game::FastTravel
