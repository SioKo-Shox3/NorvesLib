// 地図変換の読み込みと、縦横比を保った表示窓への投影を実装する。
#include "UI/Map/MapProjection.h"

#include "Asset/AssetFileReader.h"
#include <algorithm>
#include <cmath>

namespace Game::UI::Map
{
    namespace
    {
        double FiniteOr(double value, double fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }

        Scene::MapUV CenterUV(const MapWindow& window)
        {
            return {FiniteOr(window.CenterU, 0.5), FiniteOr(window.CenterV, 0.5)};
        }

        MapWindowPoint CenterPoint(const MapWindow& window)
        {
            const double x = FiniteOr(window.X, 0.0);
            const double y = FiniteOr(window.Y, 0.0);
            return {FiniteOr(x + window.Width * 0.5, x), FiniteOr(y + window.Height * 0.5, y)};
        }

        MapWindowPoint PixelsPerUV(const MapPixelRect& viewport, double zoom)
        {
            zoom = std::isfinite(zoom) && zoom > 0.0 ? zoom : 1.0;
            const double width = viewport.Width * zoom;
            const double height = viewport.Height * zoom;
            if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
            {
                return {};
            }
            return {width, height};
        }
    }

    bool MapProjection::SetTransform(const Scene::MapTransform& transform, Container::String* outError)
    {
        if (!Scene::ValidateMapTransform(transform, outError))
        {
            return false;
        }
        m_Transform = transform;
        m_bValid = true;
        return true;
    }

    bool MapProjection::LoadFromJsonText(const Container::String& text, Container::String* outError)
    {
        // 読み込み側は検証に成功したときだけ変換先に書き込む。
        if (!Scene::ReadMapTransformJson(text, m_Transform, outError))
        {
            return false;
        }
        m_bValid = true;
        return true;
    }

    bool MapProjection::LoadFromAsset(const Container::String& assetPath, Container::String* outError)
    {
        const auto file = NorvesLib::Core::Asset::AssetFileReader().Read(
            Container::AnsiStringView(assetPath.data(), assetPath.size()));
        if (!file.Succeeded())
        {
            if (outError != nullptr)
            {
                *outError = assetPath + ": 地図変換の資産を読み込めません。";
            }
            return false;
        }
        const auto* bytes = file.Blob.GetData();
        auto size = file.Blob.GetSize();
        if (size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        {
            bytes += 3;
            size -= 3;
        }
        Container::String text;
        if (size != 0)
        {
            text.append(reinterpret_cast<const char*>(bytes), size);
        }
        return LoadFromJsonText(text, outError);
    }

    bool MapProjection::IsValid() const
    {
        return m_bValid;
    }

    const Scene::MapTransform& MapProjection::GetTransform() const
    {
        return m_Transform;
    }

    Scene::MapUV MapProjection::WorldToUV(double worldX, double worldZ) const
    {
        if (!m_bValid || !std::isfinite(worldX) || !std::isfinite(worldZ))
        {
            return {};
        }
        return Scene::WorldToMapUV(m_Transform, worldX, worldZ);
    }

    bool MapProjection::TryWorldToUV(double worldX, double worldZ, Scene::MapUV& out) const
    {
        if (!m_bValid || !std::isfinite(worldX) || !std::isfinite(worldZ))
        {
            return false;
        }
        const auto uv = Scene::WorldToMapUV(m_Transform, worldX, worldZ);
        if (!IsInsideMap(uv))
        {
            return false;
        }
        out = uv;
        return true;
    }

    Scene::MapWorldXZ MapProjection::UVToWorld(const Scene::MapUV& uv) const
    {
        if (!m_bValid || !std::isfinite(uv.U) || !std::isfinite(uv.V))
        {
            return {};
        }
        return Scene::MapUVToWorld(m_Transform, uv);
    }

    bool MapProjection::IsInsideMap(const Scene::MapUV& uv)
    {
        return uv.U >= 0.0 && uv.U <= 1.0 && uv.V >= 0.0 && uv.V <= 1.0;
    }

    MapPixelRect MapProjection::ViewportRect(const MapWindow& window) const
    {
        const auto center = CenterPoint(window);
        if (!m_bValid || !std::isfinite(window.Width) || !std::isfinite(window.Height) ||
            window.Width <= 0.0 || window.Height <= 0.0)
        {
            return {center.X, center.Y, 0.0, 0.0};
        }
        const double fit = (std::min)(window.Width / m_Transform.ImageWidth, window.Height / m_Transform.ImageHeight);
        const double width = fit * m_Transform.ImageWidth;
        const double height = fit * m_Transform.ImageHeight;
        if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0 || height <= 0.0)
        {
            return {center.X, center.Y, 0.0, 0.0};
        }
        return {center.X - width * 0.5, center.Y - height * 0.5, width, height};
    }

    bool MapProjection::IsInsideViewport(const MapWindowPoint& point, const MapWindow& window) const
    {
        const auto viewport = ViewportRect(window);
        return viewport.Width > 0.0 && viewport.Height > 0.0 &&
               point.X >= viewport.X && point.X <= viewport.X + viewport.Width &&
               point.Y >= viewport.Y && point.Y <= viewport.Y + viewport.Height;
    }

    double MapProjection::PixelsPerU(const MapWindow& window) const
    {
        return PixelsPerUV(ViewportRect(window), window.Zoom).X;
    }

    double MapProjection::PixelsPerV(const MapWindow& window) const
    {
        return PixelsPerUV(ViewportRect(window), window.Zoom).Y;
    }

    MapWindowPoint MapProjection::UVToWindow(const Scene::MapUV& uv, const MapWindow& window) const
    {
        const auto pixels = PixelsPerUV(ViewportRect(window), window.Zoom);
        const auto center = CenterUV(window);
        const auto point = CenterPoint(window);
        return {FiniteOr(point.X + (uv.U - center.U) * pixels.X, point.X),
                FiniteOr(point.Y + (uv.V - center.V) * pixels.Y, point.Y)};
    }

    Scene::MapUV MapProjection::WindowToUV(const MapWindowPoint& point, const MapWindow& window) const
    {
        const auto center = CenterUV(window);
        const auto pixels = PixelsPerUV(ViewportRect(window), window.Zoom);
        if (pixels.X == 0.0)
        {
            return center;
        }
        const auto origin = CenterPoint(window);
        return {FiniteOr(center.U + (point.X - origin.X) / pixels.X, center.U),
                FiniteOr(center.V + (point.Y - origin.Y) / pixels.Y, center.V)};
    }

    bool MapProjection::TryWindowToUV(const MapWindowPoint& point, const MapWindow& window, Scene::MapUV& out) const
    {
        if (!IsInsideViewport(point, window))
        {
            return false;
        }
        const auto uv = WindowToUV(point, window);
        if (!IsInsideMap(uv))
        {
            return false;
        }
        out = uv;
        return true;
    }

    MapWindowPoint MapProjection::WorldToWindow(double worldX, double worldZ, const MapWindow& window) const
    {
        return UVToWindow(WorldToUV(worldX, worldZ), window);
    }

    Scene::MapWorldXZ MapProjection::WindowToWorld(const MapWindowPoint& point, const MapWindow& window) const
    {
        return UVToWorld(WindowToUV(point, window));
    }

    MapUVRect MapProjection::VisibleUVRect(const MapWindow& window) const
    {
        const auto center = CenterUV(window);
        const auto viewport = ViewportRect(window);
        const auto pixels = PixelsPerUV(viewport, window.Zoom);
        if (pixels.X == 0.0)
        {
            return {center.U, center.V, center.U, center.V};
        }
        const double halfU = viewport.Width * 0.5 / pixels.X;
        const double halfV = viewport.Height * 0.5 / pixels.Y;
        return {center.U - halfU, center.V - halfV, center.U + halfU, center.V + halfV};
    }
}
