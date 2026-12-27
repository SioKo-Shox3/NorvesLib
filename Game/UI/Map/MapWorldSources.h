// 世界地図に追従カメラの対象の位置と向き、敵のマーカーを供給する。
#pragma once

#include "MapMarkerTypes.h"
#include "Container/Map.h"
#include "Container/Set.h"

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
        // +Y 軸まわりの向き（度）。QuadrupedLocomotionComponent の Yaw と同じく、0 は世界の +Z、90 は +X を向く。
        double YawDegrees = 0.0;
    };

    // 使用中の腕の追従対象の位置と向きを返す。使用中の腕がなければ最初の有効な腕を使う。
    // 使用中の腕が複数あれば FollowCameraComponent を優先し、次にカメラの描画順、最後に走査順で選ぶ。
    // 対象が見つからないか、位置が非有限なら out を変えずに false を返す。
    bool FindMapPlayerPose(const NorvesLib::Core::World& world, MapPlayerPose& out);

    // 撃破済みでない敵を地図に出す。World は呼び出し側が所有し、この供給元より長く保持する。
    class MapEnemySource final : public IMapMarkerSource
    {
    public:
        static constexpr const char* SourceName = "enemy";
        explicit MapEnemySource(const NorvesLib::Core::World* world = nullptr);
        void ResetMarkerIds();
        void SetWorld(const NorvesLib::Core::World* world);

        const char* GetSourceName() const override;
        void CollectMarkers(Container::VariableArray<MapMarkerDesc>& out) const override;

    private:
        const Container::String& GetOrAssignMarkerId(uint64_t objectId, const Container::String& enemyId) const;

        const NorvesLib::Core::World* m_World;
        mutable Container::Map<uint64_t, Container::String> m_MarkerIdByObjectId;
        mutable Container::Map<Container::String, size_t> m_NextOrdinalByEnemyId;
        mutable Container::Set<Container::String> m_UsedMarkerIds;
    };
}
