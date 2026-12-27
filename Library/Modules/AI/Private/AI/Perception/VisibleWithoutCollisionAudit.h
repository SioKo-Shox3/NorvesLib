// 描画されるメッシュのうち、視線を遮る衝突形状がないものを列挙する。
#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include <cstdint>

namespace NorvesLib::Core
{
    class World;
    namespace Scene
    {
        class SceneQuery;
    }
}

namespace NorvesLib::Modules::AI::Perception
{
    /// 下限半径以上の可視メッシュで、描画境界球に自身・子孫、または祖先の Entity が直接持つ有効な固体形状が重なると確認できない Entity を列挙し、総数を返す。
    /// 無効または破棄待ちの Entity とその子孫、描画用のデータを作れないメッシュは対象外。
    /// 祖先のほかの子や関係のない Entity の形状、Entity を持たないコライダーとの重なりでは一覧から外さない。
    /// 草や岩など、Entity を持たないインスタンス描画は対象外。
    uint32_t AuditVisibleWithoutCollision(const Core::World& world, const Core::Scene::SceneQuery& query, float minBoundingRadiusMeters);
}
#endif
