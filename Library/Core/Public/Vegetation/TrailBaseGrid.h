// 地形に記録された踏み跡の起点をワールド座標から引く。
#pragma once

#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    struct CookedTerrainData;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Core::Vegetation
{
    struct TrailBaseSample
    {
        float Strength = 0;    // 踏み跡の強さ（0～1）。
        float Persistence = 0; // 踏み跡の消えにくさ（0～1）。
    };

    struct TrailBaseGrid
    {
        double OriginX = 0, OriginZ = 0; // 標本 (0, 0) のワールド座標。
        double Spacing = 0; // X と Z に共通の標本間隔（m）。
        uint32_t Columns = 0, Rows = 0;
        // Z の行ごとに X の昇順。各標本は R（強さ）、G（消えにくさ）の順に 1 バイトずつ並ぶ。
        Container::VariableArray<uint8_t> Samples;
        uint64_t ContentHash = 0; // 構築時の原点、間隔、寸法、標本の FNV-1a 64。空の格子では 0。

        /** @brief 範囲内では双線形補間し、範囲外や格子が空または寸法が合わない場合は両方の値を 0 にする。 */
        TrailBaseSample Sample(double x, double z) const;
    };

    /** @brief 近景の TRL0 を高さ場と同じ格子に集める。層が無ければ空で成功し、失敗時は格子を空にして理由を返す。 */
    bool BuildTrailBaseGrid(const Asset::CookedTerrainData& terrain, TrailBaseGrid& out, const char*& outError);
} // namespace NorvesLib::Core::Vegetation
