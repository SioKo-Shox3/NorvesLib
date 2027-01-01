// レベルのマーカー配置の問題を列挙する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class Entity;
    class World;
}

namespace NorvesLib::Core::Vegetation
{
    struct ProtectionRegionValidation;
}

namespace NorvesLib::Modules::Gameplay::Level
{
    enum class ELevelMarkerIssue : uint8_t
    {
        EmptyKey,
        DuplicateKey,
        MissingLevelMarker,
        TerritoryWithoutZone,
        OrphanTrailPoint,
        /// 寝床の PointId と見どころの PoiId は型ごとに検証し、同じ Entity 内も含め、空でない ID の2件目以降はその ID を Key に入れる。
        DuplicateMarkerId,
        InvalidProtectionRegion
    };

    struct LevelMarkerIssue
    {
        ELevelMarkerIssue Kind;
        Core::Entity* Target = nullptr;
        Core::Container::String Key;
        Core::Container::String Description = {};
    };

    /// 保護の領域の誤りに、該当する頂点の番号を添える。問題がなければ空文字列を返す。
    Core::Container::String DescribeProtectionRegionIssue(const Core::Vegetation::ProtectionRegionValidation& validation);

    /// 問題が無ければ true。outIssues は最初に空にし、ルートとその子孫をすべて検証する。
    bool ValidateLevelMarkers(const Core::World& world, Core::Container::VariableArray<LevelMarkerIssue>& outIssues);
} // namespace NorvesLib::Modules::Gameplay::Level
