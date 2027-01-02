#pragma once

#include "AI/Navigation/NavGrid.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::AI
{
    class NavDynamicOverlay;

    /// A* の隣接セル列を地面の高さのセル中心に間引き、始点と終点を残す。
    /// 入力の全セルは同じ層にあること。1 セルなら中心を 1 点返す。隣接する中心への見通しも傾きを含めて確かめ直す。
    /// 動く障害物の割増が増えるときは折れ点を残す。傾きの上限か登り・下りの割増があるときは、
    /// 直線と元のセル列を探索と同じ一歩で比べ、折り返しの割増だけを除いた合計が増えない範囲で間引く。
    /// 入力が空、または隣接セルにも進めない場合は出力を空にして false を返す。
    bool SmoothNavPath(const NavGrid& grid, Core::Container::Span<const NavCellCoord> cells, const NavAgentProfile& profile,
                       Core::Container::VariableArray<Math::Vector3>& outPoints, const NavDynamicOverlay* overlay = nullptr);
} // namespace NorvesLib::Modules::AI
