// 世界地図の表示窓と、実時間で追従する中心・ズームを保持する。
#pragma once

#include "UI/Map/MapProjection.h"

namespace Game::UI::Map
{
    class MapViewState
    {
    public:
        static constexpr double DefaultZoomMax = 8.0;
        static constexpr double DefaultFollowTimeConstantSeconds = 0.08;

        void SetProjection(const MapProjection& projection);
        void SetWindowRect(double x, double y, double width, double height);
        void SetZoomMax(double zoomMax);
        double GetZoomMax() const;
        void SetFollowTimeConstant(double seconds);

        void CenterOn(const Scene::MapUV& uv);
        // 地図をドラッグしたピクセル数だけ、目標の倍率で移動する。
        void PanBy(double deltaXPx, double deltaYPx);
        // 現在カーソルの下にある地点を保ちながら、目標の倍率を変える。
        void ZoomAt(double cursorXPx, double cursorYPx, double factor);
        void SetZoom(double zoom);

        void Tick(double realDeltaSeconds);
        void SnapToTarget();

        MapWindow GetCurrentWindow() const;
        MapWindow GetTargetWindow() const;
        MapPixelRect GetViewportRect() const;
        MapUVRect GetVisibleUVRect() const;
        bool IsSettled() const;

    private:
        void SetZoomAt(const MapWindowPoint& cursor, double zoom);
        void ConstrainWindow(MapWindow& window) const;
        void RefreshWindows();

        MapProjection m_Projection;
        MapWindow m_Current;
        MapWindow m_Target;
        double m_ZoomMax = DefaultZoomMax;
        double m_FollowTimeConstant = DefaultFollowTimeConstantSeconds;
        bool m_bHasAnchor = false;
        MapWindowPoint m_AnchorPoint;
        Scene::MapUV m_AnchorUV;
    };
}
