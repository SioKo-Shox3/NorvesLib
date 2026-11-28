// 世界地図の供給元、カテゴリ別の表示規則、ID ごとの発見と噂を管理する。
#pragma once

#include "MapMarkerTypes.h"
#include "Container/Map.h"
#include "Container/Set.h"

namespace NorvesLib::Core
{
    class JsonValue;
    class JsonWriter;
}

namespace Game::UI::Map
{
    struct MapMarkerCategoryRule
    {
        Container::String Id;
        bool bEnabled = true;
        MapMarkerVisibility Initial = MapMarkerVisibility::Hidden;
        MapMarkerVisibility OnRumor = MapMarkerVisibility::Hidden;
        MapMarkerVisibility OnDiscovered = MapMarkerVisibility::Exact;
        double ApproximateRadiusMeters = 50.0;
        double DiscoverRadiusMeters = 0.0;
        Container::String Icon;
    };

    class MapMarkerRegistry
    {
    public:
        static constexpr const char* DefaultRulesAssetPath = "UI/map_markers.json";
        static constexpr const char* PlayerMarkerId = "player";

        // 全カテゴリを読み終えた時点で規則を入れ替える。
        bool LoadRulesFromJsonText(const Container::String& text, Container::String* outError = nullptr);
        bool LoadRulesFromAsset(const Container::String& assetPath, Container::String* outError = nullptr);
        const MapMarkerCategoryRule* FindRule(const Container::String& categoryId) const;

        // 同じ名前の供給元を元の表示順で更新する。発見と噂は供給元を外しても残る。
        void RefreshFrom(const IMapMarkerSource& source);
        void RemoveSource(const char* sourceName);
        void SetPlayer(double worldX, double worldZ, double yawDegrees);
        void ClearPlayer();

        uint32_t UpdateDiscovery(double playerWorldX, double playerWorldZ);
        void MarkDiscovered(const Container::String& markerId);
        void MarkRumored(const Container::String& markerId);
        bool IsDiscovered(const Container::String& markerId) const;
        bool IsRumored(const Container::String& markerId) const;

        // 可視なマーカーで出力を置き換える。供給元の登録順に並べ、末尾にプレイヤーを置く。
        void CollectVisible(Container::VariableArray<MapMarkerView>& out) const;
        MapMarkerVisibility ResolveVisibility(const Container::String& markerId) const;

        // 開いている保存オブジェクトに印を書き、読み込み時は全件の検証後に反映する。
        void WriteProgressJsonFields(NorvesLib::Core::JsonWriter& writer) const;
        bool ReadProgressJson(const NorvesLib::Core::JsonValue& object, Container::String* outError = nullptr);
        void ClearProgress();
        bool IsProgressDirty() const;
        void ClearProgressDirty();

    private:
        struct MarkerSource
        {
            Container::String Name;
            Container::VariableArray<Container::String> Ids;
        };

        struct MarkerProgress
        {
            bool bDiscovered = false;
            bool bRumored = false;
            bool operator==(const MarkerProgress&) const = default;
        };

        // 供給元は ID の順序だけを持ち、全供給元で共有する表が ID の一意性を保つ。
        Container::VariableArray<MarkerSource> m_Sources;
        Container::Map<Container::String, MapMarkerDesc> m_Markers;
        MapMarkerDesc m_Player;
        Container::Map<Container::String, MapMarkerCategoryRule> m_Rules;
        Container::Set<Container::String> m_WarnedCategories;
        Container::Map<Container::String, MarkerProgress> m_Progress;
        bool m_bProgressDirty = false;

        MapMarkerVisibility GetVisibility(const MapMarkerCategoryRule* rule, const MarkerProgress& progress) const;
        MarkerProgress GetProgress(const Container::String& id) const;
    };
}
