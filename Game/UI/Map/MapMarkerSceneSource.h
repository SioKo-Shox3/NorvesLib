// シーンに配置された寝床と見どころを世界地図に供給する。
#pragma once

#include "MapMarkerTypes.h"

namespace NorvesLib::Core
{
    class World;
}

namespace Game::UI::Map
{
    // World は呼び出し側が所有し、この供給元より長く保持する。
    // シーンの読み込み後と配置を変更したときに、呼び出し側が MapMarkerRegistry::RefreshFrom で更新する。
    // 寝床と見どころの保存用 ID は、それぞれ rest: と poi: に個別 ID を続ける。
    // 個別 ID が空なら同じ Entity の LevelMarkerComponent の Key を使い、Key も空ならマーカーを省く。
    // 個別 ID が空の同型部品を配置順に数え、最初は rest@<Key>・poi@<Key>、2つ目からは rest#2@<Key>・poi#2@<Key> の形にする。
    // GR93 のキー検証は個別 ID の重なりを調べないため、地図側で ID を一意にする。
    // 重なった最初の配置は元の ID を保つ。2件目以降は <元の ID>@<Key> を試し、空きがなければ
    // <元の ID>#<n>@<Key>、Key が空なら <元の ID>#<n> を使う。n は 2 から数え、割り当てた ID を警告ログで知らせる。
    class MapMarkerSceneSource final : public IMapMarkerSource
    {
    public:
        static constexpr const char* SourceName = "scene";
        explicit MapMarkerSceneSource(const NorvesLib::Core::World* world = nullptr);
        void SetWorld(const NorvesLib::Core::World* world);

        const char* GetSourceName() const override;
        void CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const override;

    private:
        const NorvesLib::Core::World* m_World;
    };
}
