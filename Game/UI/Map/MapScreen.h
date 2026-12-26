// 全画面の地図と、目的地に選べるマーカーを判定する方法を定義する。
#pragma once

#include "Container/Set.h"
#include "Container/Span.h"
#include "Rendering/RenderResourcesFwd.h"
#include "UI/Map/MapFogBoards.h"
#include "UI/Map/MapMarkerBoards.h"
#include "UI/Map/MapMarkerRegistry.h"
#include "UI/Map/MapScreenInput.h"
#include "UI/Map/MapTileCache.h"
#include "UI/Map/MapViewState.h"
#include "UI/UiScreen.h"
#include <cstdint>

namespace Game::UI::Map
{
    class MapTilePyramid;

    class IMapDestinationFilter
    {
    public:
        virtual ~IMapDestinationFilter() = default;
        // 選べないときは、画面に表示する理由のキーを返す。
        virtual bool CanSelect(const MapMarkerView& marker, Container::String& outReasonKey) const = 0;
    };

    // 到達済みのマーカーのうち、プレイヤーと敵を除いたものを目的地にできる。
    class MapReachedDestinationFilter final : public IMapDestinationFilter
    {
    public:
        void SetReached(Container::Span<const Container::String> markerIds);
        void AddReached(const Container::String& markerId);
        void Clear();
        bool CanSelect(const MapMarkerView& marker, Container::String& outReasonKey) const override;

    private:
        Container::Set<Container::String> m_Reached;
    };

    struct MapScreenSettings
    {
        bool bPauseSimulation = true;
        double InitialZoom = 2.0;
        float MarginDp = 32.0f;
        MapFogStyle Fog;
        MapMarkerStyle Markers;
        MapScreenInputSettings Input;
        MapTileSettings Tiles;
    };

    // 参照先は地図の所有者が画面より長く保持する。
    struct MapScreenSources
    {
        const MapProjection* Projection = nullptr;
        const DiscoveredGrid* Grid = nullptr;
        const MapMarkerRegistry* Markers = nullptr;
        MapBoardTexture Texture;
        const NorvesLib::Core::Input::InputState* Input = nullptr; // 未指定ならポインタとホイールだけを読む。
        // タイルを使うときだけ、地図の所有者から目録とテクスチャの読み込み先を借りる。
        const MapTilePyramid* Tiles = nullptr;
        NorvesLib::Core::Rendering::TextureResources* Textures = nullptr;
    };

    // GameThread 専用。所有者が値で持ち、破棄する前に UiScreenStack から外す。
    // 地図が渡されていないときは、見出しと未発見の表示と戻るボタンだけを出す。
    class MapScreen final : public NorvesLib::Core::UI::UiScreen
    {
    public:
        enum class EChoice : uint8_t
        {
            None = 0,
            Back = 1
        };

        MapScreen();
        // シミュレーションを止めるかどうかは画面を積む前に設定する。
        void Configure(const MapScreenSettings& settings);
        void SetSources(const MapScreenSources& sources);

        // 選択を終えるか画面を閉じるまで filter を借りる。
        void BeginDestinationSelect(const IMapDestinationFilter& filter);
        void EndDestinationSelect();
        bool IsDestinationSelectMode() const { return m_Filter != nullptr; }
        // 選択結果と閉じる要求は、画面を外した後もそれぞれ一度だけ受け取れる。
        bool ConsumeSelectedDestination(Container::String& outMarkerId);
        bool ConsumeCloseRequest();
        // ConsumeCloseRequest と同じ閉じる要求を、Back として一度だけ受け取る。
        EChoice ConsumeChoice();

        const MapViewState& GetViewState() const { return m_View; }
        MapViewState& GetViewState() { return m_View; }
        int32_t GetFocusedIndex() const { return m_FocusedIndex; }
        const Container::String& GetFocusedMarkerId() const { return m_FocusedId; }
        // 目的地の選択中だけ理由を表示し、フォーカスが移ったら消す。
        void SetBlockedReason(const Container::String& reasonKey);
        const Container::String& GetBlockedReasonKey() const { return m_BlockedReasonKey; }

        /// 直近の OnTick で受け付けた縮小版、タイル、マーカーの板を数える。
        uint32_t GetLastMapBoardCount() const { return m_LastMapBoardCount; }

        void OnEnter() override;
        void OnTick(const NorvesLib::Core::UI::UiScreenTickContext& context) override;
        void OnLeave() override;
        bool OnAction(NorvesLib::Core::UI::UiAction action) override;
        const char* DebugName() const override { return "MapScreen"; }

    private:
        bool HasMap() const;
        bool SyncProjection();
        void RefreshMarkers();
        void CenterOnMarker(const MapMarkerView& marker);
        void UpdateInput(const NorvesLib::Core::UI::UiScreenTickContext& context);
        void Confirm();
        void RequestClose();
        void DrawMap(const NorvesLib::Core::UI::UiWidgetContext& widgets, const NorvesLib::Core::UI::UiRect& rect);
        void DrawPlaceholder(const NorvesLib::Core::UI::UiScreenTickContext& context);

        MapScreenSettings m_Settings;
        MapScreenSources m_Sources;
        MapViewState m_View;
        Scene::MapTransform m_AppliedTransform;
        MapScreenInput m_Input;
        bool m_bNeedsInitialView = true;
        int32_t m_PendingSteps = 0;
        int32_t m_FocusedIndex = -1;
        Container::String m_FocusedId;

        const IMapDestinationFilter* m_Filter = nullptr;
        Container::String m_SelectedId;
        Container::String m_BlockedReasonKey;
        bool m_bCloseRequested = false;
        bool m_bNeedsInitialFocus = false;

        uint32_t m_LastMapBoardCount = 0;
        MapTileCache m_TileCache;
        Container::VariableArray<uint32_t> m_VisibleTiles;
        Container::VariableArray<MapTileDrawItem> m_ReadyTiles;
        Container::VariableArray<MapMarkerView> m_Visible;
        Container::VariableArray<DiscoveredGridRun> m_Runs;
        Container::VariableArray<NorvesLib::Core::UI::UiQuad> m_Quads;
        Container::VariableArray<MapMarkerLabel> m_Labels;
    };
}
