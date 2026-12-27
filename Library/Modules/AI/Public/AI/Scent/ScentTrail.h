#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/PolylinePath.h"
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    class INavTerrainSource;

    using ScentTrailId = uint32_t;
    inline constexpr ScentTrailId kInvalidScentTrailId = 0;

    /// 始点の倍率から、目的地での倍率 1 までを弧長の累乗で補間する。
    struct ScentStrengthFalloff
    {
        float StartFactor = 0.25f;
        float Exponent = 1.0f;
    };

    /// 始点から目的地へ並ぶ折れ線と、各点に対応する匂いの強度。
    struct ScentTrail
    {
        ScentTrailId Id = kInvalidScentTrailId;
        Core::Container::String Name;
        Core::Container::String DestinationKey;
        uint64_t SourceObjectId = 0; // 作成元のオブジェクトがない場合は 0。
        bool bActive = true;
        Math::PolylinePath Path;
        Core::Container::VariableArray<float> Strengths;
        float Width = 1.0f;
        bool bSnapped = false;
        ScentStrengthFalloff StrengthFalloff;
    };

    /// 読み込み済みの点を地面に吸着し、全点の高さを取得できたら true を返す。
    bool SnapScentTrailToTerrain(ScentTrail& trail, const INavTerrainSource& terrain);
}
