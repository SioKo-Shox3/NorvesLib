// シーンのマーカーから AI が照会する匂いの痕跡を作る。
#pragma once

#include "AI/Scent/ScentTrailBuilder.h"

namespace NorvesLib::Modules::Gameplay::Level
{
    class ScentTrailComponent;
}

namespace NorvesLib::Modules::AI
{
    class ScentTrailService;
}

namespace Game::Gameplay::Scent
{
    /// 子の並び順で出力を置き換える。制御点が 2 点に満たなければ偽を返す。
    bool GatherScentControlPoints(const NorvesLib::Modules::Gameplay::Level::ScentTrailComponent& marker,
        NorvesLib::Core::Container::VariableArray<NorvesLib::Modules::AI::ScentControlPoint>& out);

    /// 所有 Entity に対応する痕跡の ID を返す。未登録なら作成し、失敗時は無効な ID を返す。
    NorvesLib::Modules::AI::ScentTrailId RegisterScentTrailFromMarker(
        const NorvesLib::Modules::Gameplay::Level::ScentTrailComponent& marker,
        NorvesLib::Modules::AI::ScentTrailService& trails, const NorvesLib::Modules::AI::INavTerrainSource* terrain);
}
