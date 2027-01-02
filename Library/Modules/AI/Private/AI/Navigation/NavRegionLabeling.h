#pragma once

namespace NorvesLib::Modules::AI
{
    struct NavTile;

    /// タイルの印から通常の 4 連結成分に番号を振る。成分数が 16 ビットに収まらなければ false を返す。
    bool LabelNavRegions(NavTile& tile);

    /// 向きによって通れる急斜面を含めて 4 連結成分に番号を振る。該当するセルがなければ配列を空にする。
    /// 成分数が 16 ビットに収まらなければ false を返す。
    bool LabelDirectionalRegions(NavTile& tile);
} // namespace NorvesLib::Modules::AI
