// 世界座標と地図の UV、表示窓のピクセル座標を相互に変換する。
#pragma once

#include "Scene/MapTransform.h"

namespace Game::UI::Map
{
    namespace Scene = NorvesLib::Core::Scene;
    namespace Container = NorvesLib::Core::Container;

    struct MapWindow
    {
        double CenterU = 0.5;
        double CenterV = 0.5;
        double Zoom = 1.0; // 1 で地図全体が窓に収まる。
        // 地図を置ける窓。地図はこの中で縦横比を保った表示域に描く。
        double X = 0.0; // 窓の左上をピクセルで表す。
        double Y = 0.0;
        double Width = 0.0;
        double Height = 0.0;
    };

    struct MapPixelRect
    {
        double X = 0.0;
        double Y = 0.0;
        double Width = 0.0;
        double Height = 0.0;
    };

    struct MapUVRect
    {
        double MinU = 0.0;
        double MinV = 0.0;
        double MaxU = 1.0;
        double MaxV = 1.0;
    };

    struct MapWindowPoint
    {
        double X = 0.0;
        double Y = 0.0;
    };

    class MapProjection
    {
    public:
        MapProjection() = default;

        // いずれも成功時だけ地図を置き換え、失敗時には理由を返す。
        bool SetTransform(const Scene::MapTransform& transform, Container::String* outError = nullptr);
        bool LoadFromJsonText(const Container::String& text, Container::String* outError = nullptr);
        bool LoadFromAsset(const Container::String& assetPath, Container::String* outError = nullptr);

        bool IsValid() const;
        const Scene::MapTransform& GetTransform() const;

        // 地図の外も外挿する。TryWorldToUV は地図の境界を含む内側だけを out に書く。
        Scene::MapUV WorldToUV(double worldX, double worldZ) const;
        bool TryWorldToUV(double worldX, double worldZ, Scene::MapUV& out) const;
        Scene::MapWorldXZ UVToWorld(const Scene::MapUV& uv) const;
        static bool IsInsideMap(const Scene::MapUV& uv);

        // ズームに依らず窓に収まる表示域を返す。内側の判定は縁を含む。
        MapPixelRect ViewportRect(const MapWindow& window) const;
        bool IsInsideViewport(const MapWindowPoint& point, const MapWindow& window) const;

        // 現在の窓で UV の 1 単位が占めるピクセル数を返す。
        double PixelsPerU(const MapWindow& window) const;
        double PixelsPerV(const MapWindow& window) const;
        MapWindowPoint UVToWindow(const Scene::MapUV& uv, const MapWindow& window) const;
        // 表示域の外（窓の余白）の点は外挿する。当たり判定には TryWindowToUV を使う。
        Scene::MapUV WindowToUV(const MapWindowPoint& point, const MapWindow& window) const;
        bool TryWindowToUV(const MapWindowPoint& point, const MapWindow& window, Scene::MapUV& out) const;
        MapWindowPoint WorldToWindow(double worldX, double worldZ, const MapWindow& window) const;
        Scene::MapWorldXZ WindowToWorld(const MapWindowPoint& point, const MapWindow& window) const;

        // 表示域に映る UV の矩形を、地図の縁で切らずに返す。MapViewState が中心をクランプした後は [0,1] の内側。
        MapUVRect VisibleUVRect(const MapWindow& window) const;

    private:
        Scene::MapTransform m_Transform;
        bool m_bValid = false;
    };
}
