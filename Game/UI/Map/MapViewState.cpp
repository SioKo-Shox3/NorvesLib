// 地図の縁で表示窓を制限し、カーソルの下の地点を保ってズームする。
#include "UI/Map/MapViewState.h"

#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        double ClampCenter(double center, double half)
        {
            return half >= 0.5 ? 0.5 : std::clamp(center, half, 1.0 - half);
        }
    }

    void MapViewState::SetProjection(const MapProjection& projection)
    {
        m_Projection = projection;
        RefreshWindows();
    }

    void MapViewState::SetWindowRect(double x, double y, double width, double height)
    {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height))
        {
            return;
        }
        m_Current.X = m_Target.X = x;
        m_Current.Y = m_Target.Y = y;
        m_Current.Width = m_Target.Width = width;
        m_Current.Height = m_Target.Height = height;
        RefreshWindows();
    }

    void MapViewState::SetZoomMax(double zoomMax)
    {
        m_ZoomMax = std::isfinite(zoomMax) ? (std::max)(1.0, zoomMax) : 1.0;
        RefreshWindows();
    }

    double MapViewState::GetZoomMax() const
    {
        return m_ZoomMax;
    }

    void MapViewState::SetFollowTimeConstant(double seconds)
    {
        if (std::isfinite(seconds))
        {
            m_FollowTimeConstant = (std::max)(0.0, seconds);
        }
    }

    void MapViewState::CenterOn(const Scene::MapUV& uv)
    {
        if (!std::isfinite(uv.U) || !std::isfinite(uv.V))
        {
            return;
        }
        m_bHasAnchor = false;
        m_Target.CenterU = uv.U;
        m_Target.CenterV = uv.V;
        ConstrainWindow(m_Target);
    }

    void MapViewState::PanBy(double deltaXPx, double deltaYPx)
    {
        if (!std::isfinite(deltaXPx) || !std::isfinite(deltaYPx))
        {
            return;
        }
        m_bHasAnchor = false;
        const double pixelsU = m_Projection.PixelsPerU(m_Target);
        const double pixelsV = m_Projection.PixelsPerV(m_Target);
        if (pixelsU > 0.0 && pixelsV > 0.0)
        {
            m_Target.CenterU -= deltaXPx / pixelsU;
            m_Target.CenterV -= deltaYPx / pixelsV;
            ConstrainWindow(m_Target);
        }
    }

    void MapViewState::ZoomAt(double cursorXPx, double cursorYPx, double factor)
    {
        if (std::isfinite(cursorXPx) && std::isfinite(cursorYPx) && std::isfinite(factor))
        {
            SetZoomAt({cursorXPx, cursorYPx}, m_Target.Zoom * factor);
        }
    }

    void MapViewState::SetZoom(double zoom)
    {
        if (std::isfinite(zoom))
        {
            const auto center = m_Projection.UVToWindow({m_Current.CenterU, m_Current.CenterV}, m_Current);
            SetZoomAt(center, zoom);
        }
    }

    void MapViewState::SetZoomAt(const MapWindowPoint& cursor, double zoom)
    {
        if (m_Projection.PixelsPerU(m_Current) <= 0.0)
        {
            return;
        }
        const auto viewport = GetViewportRect();
        m_AnchorPoint = {std::clamp(cursor.X, viewport.X, viewport.X + viewport.Width),
                         std::clamp(cursor.Y, viewport.Y, viewport.Y + viewport.Height)};
        m_AnchorUV = m_Projection.WindowToUV(m_AnchorPoint, m_Current);
        m_bHasAnchor = true;
        m_Target.Zoom = std::clamp(zoom, 1.0, m_ZoomMax);
        ConstrainWindow(m_Target);
    }

    void MapViewState::ConstrainWindow(MapWindow& window) const
    {
        window.Zoom = std::clamp(window.Zoom, 1.0, m_ZoomMax);
        const double pixelsU = m_Projection.PixelsPerU(window);
        const double pixelsV = m_Projection.PixelsPerV(window);
        if (pixelsU <= 0.0 || pixelsV <= 0.0)
        {
            window.CenterU = window.CenterV = 0.5;
            window.Zoom = 1.0;
            return;
        }
        if (m_bHasAnchor)
        {
            // 中心を原点にすると、逆変換の結果が窓の中心から錨までの UV 差になる。
            window.CenterU = window.CenterV = 0.0;
            const auto offset = m_Projection.WindowToUV(m_AnchorPoint, window);
            window.CenterU = m_AnchorUV.U - offset.U;
            window.CenterV = m_AnchorUV.V - offset.V;
        }
        const auto viewport = m_Projection.ViewportRect(window);
        window.CenterU = ClampCenter(window.CenterU, viewport.Width * 0.5 / pixelsU);
        window.CenterV = ClampCenter(window.CenterV, viewport.Height * 0.5 / pixelsV);
    }

    void MapViewState::RefreshWindows()
    {
        ConstrainWindow(m_Current);
        ConstrainWindow(m_Target);
        if (IsSettled())
        {
            SnapToTarget();
        }
    }

    void MapViewState::Tick(double realDeltaSeconds)
    {
        if (m_FollowTimeConstant == 0.0)
        {
            SnapToTarget();
            return;
        }
        const double dt = std::isfinite(realDeltaSeconds) ? (std::max)(0.0, realDeltaSeconds) : 0.0;
        const double alpha = -std::expm1(-dt / m_FollowTimeConstant);
        if (alpha > 0.0)
        {
            m_Current.Zoom = std::exp(std::lerp(std::log(m_Current.Zoom), std::log(m_Target.Zoom), alpha));
            if (!m_bHasAnchor)
            {
                m_Current.CenterU = std::lerp(m_Current.CenterU, m_Target.CenterU, alpha);
                m_Current.CenterV = std::lerp(m_Current.CenterV, m_Target.CenterV, alpha);
            }
            ConstrainWindow(m_Current);
        }
        if (IsSettled())
        {
            SnapToTarget();
        }
    }

    void MapViewState::SnapToTarget()
    {
        m_Current = m_Target;
        m_bHasAnchor = false;
    }

    MapWindow MapViewState::GetCurrentWindow() const
    {
        return m_Current;
    }

    MapWindow MapViewState::GetTargetWindow() const
    {
        return m_Target;
    }

    MapPixelRect MapViewState::GetViewportRect() const
    {
        return m_Projection.ViewportRect(m_Current);
    }

    MapUVRect MapViewState::GetVisibleUVRect() const
    {
        const auto rect = m_Projection.VisibleUVRect(m_Current);
        // 表示域の縁が丸め誤差で [0,1] を越えた分だけを切り詰める。
        return {std::clamp(rect.MinU, 0.0, 1.0), std::clamp(rect.MinV, 0.0, 1.0),
                std::clamp(rect.MaxU, 0.0, 1.0), std::clamp(rect.MaxV, 0.0, 1.0)};
    }

    bool MapViewState::IsSettled() const
    {
        constexpr double tolerance = 1e-6;
        return std::abs(m_Current.CenterU - m_Target.CenterU) <= tolerance &&
               std::abs(m_Current.CenterV - m_Target.CenterV) <= tolerance &&
               std::abs(std::log(m_Current.Zoom) - std::log(m_Target.Zoom)) <= tolerance;
    }
}
