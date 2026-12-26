// 全画面の地図を描き、表示位置と倍率の操作、マーカーの巡回、目的地の選択を処理する。
// 地図が渡されていないときは、見出しと未発見の表示と戻るボタンを出す。
#include "UI/Map/MapScreen.h"

#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Text/StringTable.h"
#include "UI/Map/MapTilePyramid.h"
#include "UI/Screens/MenuScreenLayout.h"
#include "UI/UiScaleModel.h"
#include <cmath>

namespace Game::UI::Map
{
    using namespace NorvesLib::Core::UI;
    using namespace NorvesLib::Core::literals;
    using NorvesLib::Core::Identity;
    using NorvesLib::Core::TextAlign;

    void MapReachedDestinationFilter::SetReached(Container::Span<const Container::String> markerIds)
    {
        m_Reached.clear();
        m_Reached.insert(markerIds.begin(), markerIds.end());
    }

    void MapReachedDestinationFilter::AddReached(const Container::String& markerId)
    {
        m_Reached.insert(markerId);
    }

    void MapReachedDestinationFilter::Clear()
    {
        m_Reached.clear();
    }

    bool MapReachedDestinationFilter::CanSelect(const MapMarkerView& marker, Container::String& outReasonKey) const
    {
        if (marker.Category == MapMarkerCategory::Player || marker.Category == MapMarkerCategory::Enemy)
        {
            outReasonKey = "map.travel.not_destination";
            return false;
        }
        if (!m_Reached.contains(marker.Id))
        {
            outReasonKey = "map.travel.unreached";
            return false;
        }
        outReasonKey.clear();
        return true;
    }

    MapScreen::MapScreen()
    {
        bBlocksInput = true;
        bShowsCursor = true;
        bPausesSimulation = true;
    }

    void MapScreen::Configure(const MapScreenSettings& settings)
    {
        m_Settings = settings;
        m_TileCache.Configure(settings.Tiles);
        bPausesSimulation = settings.bPauseSimulation;
    }

    void MapScreen::SetSources(const MapScreenSources& sources)
    {
        m_TileCache.Bind(sources.Textures, sources.Tiles, sources.Texture.Texture);
        m_VisibleTiles.clear();
        m_ReadyTiles.clear();
        m_Sources = sources;
        SyncProjection();
    }

    bool MapScreen::HasMap() const
    {
        return m_Sources.Projection && m_Sources.Projection->IsValid();
    }

    bool MapScreen::SyncProjection()
    {
        if (!HasMap()) return false;

        // 同じオブジェクトに地図を読み直した場合も、表示窓が持つ変換のコピーを更新する。
        const auto& next = m_Sources.Projection->GetTransform();
        const auto& prev = m_AppliedTransform;
        if (next.WorldMinX != prev.WorldMinX || next.WorldMinZ != prev.WorldMinZ ||
            next.WorldMaxX != prev.WorldMaxX || next.WorldMaxZ != prev.WorldMaxZ ||
            next.PixelSizeMeters != prev.PixelSizeMeters || next.UpAxis != prev.UpAxis ||
            next.RightAxis != prev.RightAxis || next.ImageWidth != prev.ImageWidth || next.ImageHeight != prev.ImageHeight)
        {
            m_View.SetProjection(*m_Sources.Projection);
            m_AppliedTransform = next;
        }
        return true;
    }

    void MapScreen::BeginDestinationSelect(const IMapDestinationFilter& filter)
    {
        m_Filter = &filter;
        m_SelectedId.clear();
        m_BlockedReasonKey.clear();
    }

    void MapScreen::EndDestinationSelect()
    {
        m_Filter = nullptr;
        m_BlockedReasonKey.clear();
    }

    void MapScreen::SetBlockedReason(const Container::String& reasonKey)
    {
        m_BlockedReasonKey = reasonKey;
    }

    bool MapScreen::ConsumeSelectedDestination(Container::String& outMarkerId)
    {
        if (m_SelectedId.empty()) return false;
        outMarkerId = m_SelectedId;
        m_SelectedId.clear();
        return true;
    }

    bool MapScreen::ConsumeCloseRequest()
    {
        const bool requested = m_bCloseRequested;
        m_bCloseRequested = false;
        return requested;
    }

    MapScreen::EChoice MapScreen::ConsumeChoice()
    {
        return ConsumeCloseRequest() ? EChoice::Back : EChoice::None;
    }

    void MapScreen::OnEnter()
    {
        m_SelectedId.clear();
        m_bCloseRequested = false;
        m_BlockedReasonKey.clear();
        m_FocusedId.clear();
        m_FocusedIndex = -1;
        m_PendingSteps = 0;
        m_Input.Reset(m_Sources.Input);
        m_bNeedsInitialView = true;
        m_bNeedsInitialFocus = true;
    }

    void MapScreen::OnLeave()
    {
        EndDestinationSelect();
    }

    void MapScreen::RefreshMarkers()
    {
        if (m_Sources.Markers)
        {
            m_Sources.Markers->CollectVisible(m_Visible);
        }
        else
        {
            m_Visible.clear();
        }

        m_FocusedIndex = -1;
        if (m_FocusedId.empty()) return;
        for (size_t i = 0; i < m_Visible.size(); ++i)
        {
            if (m_Visible[i].Id == m_FocusedId)
            {
                m_FocusedIndex = static_cast<int32_t>(i);
                return;
            }
        }
        m_FocusedId.clear();
        m_BlockedReasonKey.clear();
    }

    void MapScreen::CenterOnMarker(const MapMarkerView& marker)
    {
        m_View.CenterOn(m_Sources.Projection->WorldToUV(marker.WorldX, marker.WorldZ));
    }

    void MapScreen::UpdateInput(const UiScreenTickContext& context)
    {
        const auto viewport = m_View.GetViewportRect();
        const UiRect mapRect{static_cast<float>(viewport.X), static_cast<float>(viewport.Y),
                             static_cast<float>(viewport.Width), static_cast<float>(viewport.Height)};
        const auto commands = m_Input.Update(m_Sources.Input, context.Interaction, MakeUiWidgetId("map.view"),
                                             mapRect, context.RealDeltaSeconds, m_Settings.Input);
        // 移動量が 0 のときに PanBy を呼ぶと、ズーム中の基準点が解除される。
        if (commands.PanXPx != 0.0 || commands.PanYPx != 0.0)
        {
            m_View.PanBy(commands.PanXPx, commands.PanYPx);
        }
        if (commands.ZoomFactor != 1.0)
        {
            m_View.ZoomAt(commands.ZoomCenterXPx, commands.ZoomCenterYPx, commands.ZoomFactor);
        }

        const int32_t steps = m_PendingSteps + commands.CycleSteps;
        m_PendingSteps = 0;
        if (steps == 0 || m_Visible.empty()) return;

        const auto count = static_cast<int32_t>(m_Visible.size());
        // 未選択から逆順に進むときは、先頭の一つ前を末尾とする。
        const int32_t start = m_FocusedIndex < 0 && steps < 0 ? 0 : m_FocusedIndex;
        m_FocusedIndex = (start + steps) % count;
        if (m_FocusedIndex < 0) m_FocusedIndex += count;
        const auto& marker = m_Visible[m_FocusedIndex];
        m_FocusedId = marker.Id;
        m_BlockedReasonKey.clear();
        CenterOnMarker(marker);
    }

    void MapScreen::OnTick(const UiScreenTickContext& context)
    {
        m_LastMapBoardCount = 0;
        if (!SyncProjection())
        {
            DrawPlaceholder(context);
            return;
        }

        const auto& widgets = context.Widgets;
        const auto screen = widgets.Scale.GetViewportRect();
        const auto rect = screen.Inset(UiInsets::Uniform(widgets.Scale.DpToPx(m_Settings.MarginDp)));
        const auto window = m_View.GetCurrentWindow();
        if (window.X != rect.X || window.Y != rect.Y || window.Width != rect.Width || window.Height != rect.Height)
        {
            m_View.SetWindowRect(rect.X, rect.Y, rect.Width, rect.Height);
        }

        // 初期位置、巡回、描画で同じフレームの可視マーカーを使う。
        RefreshMarkers();
        if (m_bNeedsInitialView && !rect.IsEmpty())
        {
            // 先に倍率を決め、全体表示の制限でプレイヤーの位置が中央に戻るのを防ぐ。
            m_View.SetZoom(m_Settings.InitialZoom);
            if (!m_Visible.empty() && m_Visible.back().Id == MapMarkerRegistry::PlayerMarkerId)
            {
                CenterOnMarker(m_Visible.back());
            }
            else
            {
                m_View.CenterOn({0.5, 0.5});
            }
            m_View.SnapToTarget();
            m_bNeedsInitialView = false;
        }
        if (context.bIsTop) UpdateInput(context);
        m_View.Tick(context.RealDeltaSeconds);

        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);
        DrawPanel(widgets, screen, {0.015f, 0.018f, 0.02f, 1.0f}, UiDrawCategory::Surface);
        DrawMap(widgets, rect);
        widgets.DrawList.SetLayer(previousLayer);
    }

    void MapScreen::DrawPlaceholder(const UiScreenTickContext& context)
    {
        const auto frame = DrawMenuFrame(context, EMenuScreen::Map, "map.title"_id, false);
        const auto& widgets = context.Widgets;
        const auto previousLayer = widgets.DrawList.GetLayer();
        widgets.DrawList.SetLayer(UiLayer::Screen);
        UiLabelParams label;
        label.Align = TextAlign::Center;
        label.VerticalAlign = 0.5f;
        label.MaxLines = 1;
        DrawLabel(widgets, frame.ViewPx,
                  NorvesLib::Core::Engine::GEngine->GetStringTable().Get("map.undiscovered"_id), label);
        widgets.DrawList.SetLayer(previousLayer);

        const UiWidgetId ids[]{frame.BackId};
        SetMenuInitialFocus(context, ids, frame.BackId, m_bNeedsInitialFocus);
        if (DrawMenuBack(context, frame))
        {
            RequestClose();
        }
    }

    void MapScreen::DrawMap(const UiWidgetContext& widgets, const UiRect& rect)
    {
        const auto& projection = *m_Sources.Projection;
        const auto window = m_View.GetCurrentWindow();
        const auto viewport = projection.ViewportRect(window);
        // 霧の下地の板と同じ規則で、整数境界の誤差を許容して内側に丸める。
        constexpr double pixelTolerance = 1e-6;
        const UiRect inner = UiRect::FromEdges(
            static_cast<float>(std::ceil(viewport.X - pixelTolerance)),
            static_cast<float>(std::ceil(viewport.Y - pixelTolerance)),
            static_cast<float>(std::floor(viewport.X + viewport.Width + pixelTolerance)),
            static_cast<float>(std::floor(viewport.Y + viewport.Height + pixelTolerance)));
        const UiRect clip = UiRect::Intersect(inner, rect);

        const auto* engine = NorvesLib::Core::Engine::GEngine;
        const auto* strings = widgets.TextStyles && engine ? &engine->GetStringTable() : nullptr;
        UiLabelParams label;
        label.MaxLines = 1;
        if (!clip.IsEmpty())
        {
            widgets.DrawList.PushClipRect(clip);
            const DiscoveredGrid emptyGrid;
            m_LastMapBoardCount = AppendMapFogBoards(
                widgets.DrawList, projection, window, m_Sources.Grid ? *m_Sources.Grid : emptyGrid,
                m_Sources.Texture, m_Settings.Fog, m_Runs, m_Quads);

            if (m_Sources.Tiles && m_Sources.Textures)
            {
                const auto& tiles = *m_Sources.Tiles;
                const int32_t level = tiles.SelectLevel(projection.PixelsPerU(window));
                if (level >= 0)
                {
                    tiles.CollectVisibleTiles(level, m_View.GetVisibleUVRect(), m_VisibleTiles);
                }
                else
                {
                    m_VisibleTiles.clear();
                }

                m_TileCache.Update(m_VisibleTiles);
                m_TileCache.CollectReady(m_VisibleTiles, m_ReadyTiles);
                for (const auto& tile : m_ReadyTiles)
                {
                    m_LastMapBoardCount += AppendMapTileFogBoards(
                        widgets.DrawList, projection, window, tiles, tile.TileIndex, tile.Texture, m_Quads);
                }
            }

            m_Quads.clear();
            BuildMapMarkerQuads(projection, window, widgets.Atlas, m_Visible, m_FocusedIndex, m_Settings.Markers, m_Quads);
            for (const auto& quad : m_Quads)
            {
                if (widgets.DrawList.AddQuad(quad)) ++m_LastMapBoardCount;
            }

            if (strings)
            {
                CollectMapMarkerLabels(projection, window, m_Visible, m_FocusedIndex, m_Settings.Markers, m_Labels);
                label.Style = "caption";
                label.VerticalAlign = 0.5f;
                for (const auto& markerLabel : m_Labels)
                {
                    DrawLabel(widgets, markerLabel.BoxPx, strings->Get(Identity(markerLabel.LabelKey)), label);
                }
            }
            widgets.DrawList.PopClipRect();
        }

        if (!strings) return;
        const UiRect box = UiScaleModel::SnapRect(rect);
        label.Style = "heading";
        label.VerticalAlign = 0.0f;
        DrawLabel(widgets, box, strings->Get("map.title"_id), label);
        label.Style = "caption";
        label.Align = TextAlign::Right;
        label.VerticalAlign = 1.0f;
        DrawLabel(widgets, box, strings->Get("map.close"_id), label);
        if (IsDestinationSelectMode() && !m_BlockedReasonKey.empty())
        {
            label.Style = "body";
            label.Align = TextAlign::Center;
            DrawLabel(widgets, box, strings->Get(Identity(m_BlockedReasonKey)), label);
        }
    }

    void MapScreen::Confirm()
    {
        // 決定は OnTick より先に届く。前の描画から消えたマーカーは選択しない。
        if (m_FocusedIndex >= 0) RefreshMarkers();
        const auto* marker = m_FocusedIndex >= 0 ? &m_Visible[m_FocusedIndex] : nullptr;
        if (!m_Filter)
        {
            if (marker && m_Sources.Projection && m_Sources.Projection->IsValid()) CenterOnMarker(*marker);
            return;
        }

        if (!marker)
        {
            m_BlockedReasonKey = "map.travel.no_focus";
        }
        else if (m_Filter->CanSelect(*marker, m_BlockedReasonKey))
        {
            m_SelectedId = marker->Id;
            m_BlockedReasonKey.clear();
            LOG_INFO("MAP_SCREEN action=select id=%s", m_SelectedId.c_str());
            return;
        }
        LOG_INFO("MAP_SCREEN action=blocked reason=%s", m_BlockedReasonKey.c_str());
    }

    void MapScreen::RequestClose()
    {
        EndDestinationSelect();
        m_bCloseRequested = true;
        LOG_INFO("MAP_SCREEN action=close");
    }

    bool MapScreen::OnAction(UiAction action)
    {
        if (action == UiAction::Cancel)
        {
            RequestClose();
            return true;
        }
        // 地図が無い間は、決定と巡回の操作を受け取らない。
        if (!HasMap()) return false;

        switch (action)
        {
        case UiAction::Confirm:
            Confirm();
            return true;
        case UiAction::TabPrev:
            --m_PendingSteps;
            return true;
        case UiAction::TabNext:
            ++m_PendingSteps;
            return true;
        default:
            return false;
        }
    }
}
