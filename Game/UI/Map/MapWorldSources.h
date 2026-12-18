// 世界地図に追従カメラの対象の位置と向き、敵のマーカーを供給する。
#pragma once

#include "MapMarkerTypes.h"

namespace NorvesLib::Core
{
    class World;
}

namespace Game::UI::Map
{
    struct MapPlayerPose
    {
        double WorldX = 0.0;
        double WorldZ = 0.0;
        double YawDegrees = 0.0; // +Y 軸まわり。0 は世界の -Z を向き、上から見て反時計回りが正。
    };

    // 根から深さ優先で最初に見つけた、有効な追従対象の位置と向きを返す。
    // 対象が見つからないか、位置が非有限なら out を変えずに false を返す。
    bool FindMapPlayerPose(const NorvesLib::Core::World& world, MapPlayerPose& out);

    // 撃破済みでない敵を地図に出す。World は呼び出し側が所有し、この供給元より長く保持する。
    class MapEnemySource final : public IMapMarkerSource
    {
    public:
        static constexpr const char* SourceName = "enemy";
        explicit MapEnemySource(const NorvesLib::Core::World* world = nullptr);
        void SetWorld(const NorvesLib::Core::World* world);

        const char* GetSourceName() const override;
        void CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const override;

    private:
        const NorvesLib::Core::World* m_World;
    };
}
