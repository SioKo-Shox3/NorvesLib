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
    // 個別 ID が空なら rest@ と poi@ に同じ Entity の LevelMarkerComponent の Key を続ける。
    // Key がなければ省き、あれば個別 ID が空の同型部品を配置順に数え、2つ目から #2、#3… を付ける。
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
