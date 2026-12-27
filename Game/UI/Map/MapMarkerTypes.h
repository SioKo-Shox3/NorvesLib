// 世界地図のマーカーを供給し、表示するための共通型。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;

    // 昇格時は値の大きい可視性を採る。
    enum class MapMarkerVisibility : uint8_t { Hidden, Approximate, Exact };

    namespace MapMarkerCategory
    {
        inline constexpr const char* Player = "Player";
        inline constexpr const char* Enemy = "Enemy";
        inline constexpr const char* Bed = "Bed";
        inline constexpr const char* Landmark = "Landmark";
        inline constexpr const char* Destination = "Destination";
    } // namespace MapMarkerCategory

    struct MapMarkerDesc
    {
        Container::String Id;       // 供給元をまたいで一意な保存用 ID。
        Container::String Category;
        double WorldX = 0.0;
        double WorldZ = 0.0;
        double YawDegrees = 0.0;
        Container::String Icon;     // 空ならカテゴリのアイコンを使う。
        Container::String LabelKey;
        double DiscoverRadiusMeters = -1.0; // 負ならカテゴリの半径を使う。

        bool operator==(const MapMarkerDesc&) const = default;
    };

    // 概略表示の座標は円の中心。ID の固定ハッシュから方向と半径の 0.25～0.5 倍の
    // 距離を決めて真の位置からずらし、真の位置を円の内側に保つ。
    struct MapMarkerView
    {
        Container::String Id;
        Container::String Category;
        Container::String Icon;
        Container::String LabelKey;
        double WorldX = 0.0;
        double WorldZ = 0.0;
        double YawDegrees = 0.0;
        double RadiusMeters = 0.0; // 正確な位置を示すときは 0。
        MapMarkerVisibility Visibility = MapMarkerVisibility::Exact;
        bool bDiscovered = false;
    };

    class IMapMarkerSource
    {
    public:
        virtual ~IMapMarkerSource() = default;
        virtual const char* GetSourceName() const = 0;
        // この供給元のマーカーを表示したい順に末尾へ足す。
        virtual void CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const = 0;
    };
} // namespace Game::UI::Map
