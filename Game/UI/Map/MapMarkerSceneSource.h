// シーンに配置された寝床と見どころを世界地図に供給する。
#pragma once

#include "MapMarkerTypes.h"

namespace NorvesLib::Core
{
    class World;
} // namespace NorvesLib::Core

namespace Game::UI::Map
{
    // World は呼び出し側が所有し、この供給元より長く保持する。
    // シーンの読み込み後と配置を変更したときに、呼び出し側が MapMarkerRegistry::RefreshFrom で更新する。
    // 個別 ID がある寝床と見どころの保存用 ID は常に rest:<PointId>・poi:<PoiId> とする。
    // 個別 ID が空なら同じ Entity の LevelMarkerComponent の Key を使い、Key も空ならマーカーを省く。
    // 個別 ID が空の同型部品を配置順に数え、最初は rest@<Key>・poi@<Key>、2つ目からは rest#2@<Key>・poi#2@<Key> の形にする。
    // 空でない個別 ID は型ごとに一意とし、GR93 の ValidateLevelMarkers は重複を DuplicateMarkerId で知らせる。
    // ID が重なる場合はシーンの順で最初の配置が ID を持ち、後の配置は警告をログに出して省く。
    // 非表示の見どころもその順で ID を確保し、地図への出力は省く。
    // 区画の読み込みが解除された地点の印は、保持した一覧から補う。
    // ワールドで使われた ID は警告なしで省き、ワールドがなければ何も出さない。
    class MapMarkerSceneSource final : public IMapMarkerSource
    {
    public:
        static constexpr const char* SourceName = "scene";
        // 個別 ID が空なら空文字列を返す。
        static Container::String MakeRestMarkerId(const Container::String& pointId);

        explicit MapMarkerSceneSource(const NorvesLib::Core::World* world = nullptr);
        void SetWorld(const NorvesLib::Core::World* world);
        // 補う印の一覧が変わったときだけ差し替え、true を返す。
        bool SetRetainedMarkers(Container::VariableArray<MapMarkerDesc> markers);

        const char* GetSourceName() const override;
        void CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const override;

    private:
        const NorvesLib::Core::World* m_World;
        Container::VariableArray<MapMarkerDesc> m_RetainedMarkers;
    };
} // namespace Game::UI::Map
