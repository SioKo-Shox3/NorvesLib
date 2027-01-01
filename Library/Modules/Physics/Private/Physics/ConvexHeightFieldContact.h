#pragma once

#include "Math/ConvexGeometry.h"

namespace NorvesLib::Core::Rendering::Terrain
{
    class TerrainHeightField;
    class TerrainHoleStates;
    class TerrainTileResidency;
}

namespace NorvesLib::Modules::Physics
{
    /// 地表の下を固体とみなし、凸包との最も深い接触を世界座標で返す。法線は地形から凸包へ向く上向きの単位ベクトル。
    /// fieldOrigin は高さ場の原点の世界座標。residency が空なら全タイルを常駐とみなす。
    /// 開いた地表の穴の升目は除く。holes が空ならすべて塞がっている。当たらなければ outContact を変えない。
    bool ComputeConvexHeightFieldContact(const Core::Rendering::Terrain::TerrainHeightField& heightField,
        const Math::Vector3& fieldOrigin, const Core::Rendering::Terrain::TerrainTileResidency* residency,
        const Core::Rendering::Terrain::TerrainHoleStates* holes, const Math::ConvexHull& hull, Math::GeometryContact& outContact);
} // namespace NorvesLib::Modules::Physics
