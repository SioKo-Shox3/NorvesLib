#pragma once

#include "AI/Navigation/NavTypes.h"

namespace NorvesLib::Modules::AI
{
    struct NavCellRef;

    /// 同じ格子とプロファイルで繰り返し使う通行条件。傾きは水平 1 m あたりの高低差（m）で表す。
    struct NavTraversal
    {
        NavTraversal() = default;
        NavTraversal(const NavAgentProfile& profile, float cellSize);

        /// セルの印と障害物までの余裕だけを調べる。進む向きや動く障害物は考慮しない。
        bool IsCellPassable(NavCellRef ref) const;

        uint16_t ThresholdQ = 0;
        bool bFiniteRadius = true;     // 線分の照会では非有限の半径を始点での当たりとする。
        bool bDirectionalSlope = false; // 向きによって通れる急斜面を候補に含める。
        bool bNeedsHeight = false;      // 上限または追加コストの計算に高さが要る。
        double MaxClimbGrade = 0.0;
        double MaxDescentGrade = 0.0;
        uint16_t ClimbExtraPer128 = 0;
        uint16_t DescentExtraPer128 = 0;
        uint16_t SwitchbackExtraPer128 = 0;
    };

    struct NavStepResult
    {
        bool bPassable = false;
        uint32_t Cost = kNavCostImpassable;
    };

    /// 一歩の高低差と水平距離（m）から通行可否とコストを求める。
    /// extraPer128 は地形、動く障害物、折り返しの追加量の合計。高さが不要なときは両方の高さを無視する。
    NavStepResult EvaluateNavStep(const NavTraversal& traversal, float fromHeight, float toHeight,
                                  double horizontalDistance, uint32_t baseCost, uint64_t extraPer128);
} // namespace NorvesLib::Modules::AI
