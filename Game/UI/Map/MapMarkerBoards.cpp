// 地図の表示窓にマーカーを投影し、アイコンの板とラベルの箱を作る。
#include "UI/Map/MapMarkerBoards.h"

#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        using NorvesLib::Core::UI::UiAtlas;
        using NorvesLib::Core::UI::UiAtlasRegion;
        using NorvesLib::Core::UI::UiQuad;
        using NorvesLib::Math::Vector4;

        constexpr Container::AnsiStringView PlayerIcon = "map.icon.player";
        constexpr Container::AnsiStringView ApproximateIcon = "map.icon.approximate";

        struct IconFallback
        {
            Container::AnsiStringView Name;
            Container::AnsiStringView Region;
        };

        constexpr IconFallback IconFallbacks[] = {
            {PlayerIcon, "icon_arrow_right"},
            {"map.icon.enemy", "icon_cross"},
            {"map.icon.bed", "icon_circle"},
            {"map.icon.landmark", "icon_arrow_down"},
            {"map.icon.destination", "icon_check"},
            {ApproximateIcon, "icon_ring"},
        };

        bool ProjectVisibleMarker(const MapProjection& projection, const MapWindow& window,
                                  const MapMarkerView& marker, MapWindowPoint& center)
        {
            if (marker.Visibility == MapMarkerVisibility::Hidden) return false;
            center = projection.WorldToWindow(marker.WorldX, marker.WorldZ, window);
            return projection.IsInsideViewport(center, window);
        }

        bool PlayerArrowFitsViewport(const UiQuad& arrow, const MapPixelRect& viewport)
        {
            // 左上をピクセル単位に丸めた後の板から、実際の回転中心を求める。
            const auto& rect = arrow.RectPx;
            const double centerX = rect.X + rect.Width * 0.5;
            const double centerY = rect.Y + rect.Height * 0.5;
            const double radius = rect.Width * std::sqrt(2.0) * 0.5;
            return centerX - radius >= viewport.X && centerX + radius <= viewport.X + viewport.Width &&
                   centerY - radius >= viewport.Y && centerY + radius <= viewport.Y + viewport.Height;
        }

        float ApproximateDiameterPx(const MapProjection& projection, const MapWindow& window,
                                    const MapMarkerView& marker, const MapWindowPoint& center)
        {
            const auto alongX = projection.WorldToWindow(marker.WorldX + marker.RadiusMeters, marker.WorldZ, window);
            const auto alongZ = projection.WorldToWindow(marker.WorldX, marker.WorldZ + marker.RadiusMeters, window);
            const double radiusX = std::hypot(alongX.X - center.X, alongX.Y - center.Y);
            const double radiusZ = std::hypot(alongZ.X - center.X, alongZ.Y - center.Y);
            // 2 軸の半径の平均を 2 倍した直径。
            return static_cast<float>(radiusX + radiusZ);
        }

        bool MakeIconQuad(const UiAtlas& atlas, Container::AnsiStringView iconName, double centerX, double centerY,
                          float sizePx, const Vector4& colorLinear, UiQuad& out)
        {
            const auto* region = ResolveMapIcon(atlas, iconName);
            if (!region) return false;

            out = UiQuad{};
            out.RectPx = {static_cast<float>(std::round(centerX - sizePx * 0.5)),
                          static_cast<float>(std::round(centerY - sizePx * 0.5)), sizePx, sizePx};
            out.Texture = atlas.GetTexture();
            out.UVRect = region->UVRect;
            out.ColorLinear = colorLinear;
            out.Category = NorvesLib::Core::UI::UiDrawCategory::Image;
            out.Sampler = NorvesLib::Core::Rendering::BoardSampler::LinearClamp;
            return true;
        }
    }

    const UiAtlasRegion* ResolveMapIcon(const UiAtlas& atlas, Container::AnsiStringView iconName)
    {
        Container::AnsiStringView fallback = "icon_circle";
        if (!iconName.empty())
        {
            const auto* region = atlas.FindRegion(iconName);
            if (region && region->bValid) return region;

            for (const auto& entry : IconFallbacks)
            {
                if (entry.Name == iconName)
                {
                    fallback = entry.Region;
                    break;
                }
            }
        }
        const auto* region = atlas.FindRegion(fallback);
        return region && region->bValid ? region : nullptr;
    }

    Vector4 GetMapMarkerColor(const Container::String& category)
    {
        if (category == MapMarkerCategory::Enemy) return {0.85f, 0.18f, 0.12f, 1.0f};
        if (category == MapMarkerCategory::Bed) return {0.35f, 0.6f, 1.0f, 1.0f};
        if (category == MapMarkerCategory::Landmark) return {1.0f, 0.82f, 0.3f, 1.0f};
        if (category == MapMarkerCategory::Destination) return {0.4f, 0.9f, 0.45f, 1.0f};
        return {1.0f, 1.0f, 1.0f, 1.0f}; // プレイヤーと未知のカテゴリ。
    }

    float WorldYawToScreenRadians(const MapProjection& projection, const MapWindow& window,
                                  double worldX, double worldZ, double yawDegrees)
    {
        constexpr double RadiansPerDegree = 3.14159265358979323846 / 180.0;
        const double yaw = yawDegrees * RadiansPerDegree;
        const auto p0 = projection.WorldToWindow(worldX, worldZ, window);
        const auto p1 = projection.WorldToWindow(worldX + std::sin(yaw), worldZ + std::cos(yaw), window);
        if (p0.X == p1.X && p0.Y == p1.Y) return 0.0f;
        return static_cast<float>(std::atan2(-(p1.Y - p0.Y), p1.X - p0.X));
    }

    bool MakePlayerArrowQuad(const UiAtlas& atlas, float centerXPx, float centerYPx,
                             float sizePx, float screenRadians, const Vector4& colorLinear, UiQuad& out)
    {
        if (!MakeIconQuad(atlas, PlayerIcon, centerXPx, centerYPx, sizePx, colorLinear, out)) return false;
        out.RotationRadians = screenRadians;
        out.RotationPivot = {0.5f, 0.5f};
        return true;
    }

    uint32_t BuildMapMarkerQuads(const MapProjection& projection, const MapWindow& window, const UiAtlas& atlas,
                                 Container::Span<const MapMarkerView> markers, int32_t focusedIndex,
                                 const MapMarkerStyle& style, Container::VariableArray<UiQuad>& out)
    {
        if (!atlas.IsValid()) return 0;

        const auto initialCount = out.size();
        for (size_t i = 0; i < markers.size(); ++i)
        {
            const auto& marker = markers[i];
            MapWindowPoint center;
            if (!ProjectVisibleMarker(projection, window, marker, center)) continue;

            auto color = GetMapMarkerColor(marker.Category);
            color.w *= style.Alpha;
            const float scale = static_cast<int32_t>(i) == focusedIndex ? style.FocusScale : 1.0f;
            UiQuad quad;
            if (marker.Visibility == MapMarkerVisibility::Approximate)
            {
                const float diameter = ApproximateDiameterPx(projection, window, marker, center);
                color.w *= style.ApproximateAlpha;
                if (!MakeIconQuad(atlas, ApproximateIcon, center.X, center.Y,
                                  (std::max)(diameter, style.IconSizePx), color, quad)) continue;
            }
            else if (marker.Category == MapMarkerCategory::Player)
            {
                const float angle = WorldYawToScreenRadians(projection, window, marker.WorldX, marker.WorldZ,
                                                            marker.YawDegrees);
                if (!MakePlayerArrowQuad(atlas, static_cast<float>(center.X), static_cast<float>(center.Y),
                                         style.PlayerIconSizePx * scale, angle, color, quad)) continue;
                if (!PlayerArrowFitsViewport(quad, projection.ViewportRect(window))) continue;
            }
            else
            {
                if (!MakeIconQuad(atlas, marker.Icon, center.X, center.Y, style.IconSizePx * scale, color, quad)) continue;
            }
            out.push_back(quad);
        }
        return static_cast<uint32_t>(out.size() - initialCount);
    }

    void CollectMapMarkerLabels(const MapProjection& projection, const MapWindow& window,
                                Container::Span<const MapMarkerView> markers, int32_t focusedIndex,
                                const MapMarkerStyle& style, Container::VariableArray<MapMarkerLabel>& out)
    {
        out.clear();
        const bool showAll = window.Zoom >= style.LabelZoomThreshold;
        for (size_t i = 0; i < markers.size(); ++i)
        {
            const auto& marker = markers[i];
            const auto index = static_cast<int32_t>(i);
            if ((!showAll && index != focusedIndex) || marker.LabelKey.empty()) continue;

            MapWindowPoint center;
            if (!ProjectVisibleMarker(projection, window, marker, center)) continue;

            auto& label = out.emplace_back();
            label.BoxPx = {static_cast<float>(std::round(center.X + style.IconSizePx * 0.75)),
                           static_cast<float>(std::round(center.Y - style.LabelHeightPx * 0.5)),
                           std::round(style.LabelWidthPx), std::round(style.LabelHeightPx)};
            label.LabelKey = marker.LabelKey;
            label.MarkerIndex = index;
        }
    }
}
