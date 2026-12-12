#pragma once

#include "AI/Scent/ScentTrail.h"

namespace NorvesLib::Modules::AI
{
    /// 嗅いでいる痕跡と、表示する窓の中心・強度。
    struct ScentDisplayRequest
    {
        ScentTrailId TrailId = kInvalidScentTrailId; ///< 表示する痕跡。
        float S = 0.0f;          ///< 痕跡の始点から直近の照会位置までの弧長（m）。
        float Intensity = 0.0f;  ///< 嗅ぎの表示強度（0〜1）。
        float Strength = 1.0f;   ///< 照会位置の匂いの強さ（0〜1）。
    };
}
