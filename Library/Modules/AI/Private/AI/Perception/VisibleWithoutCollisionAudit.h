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
    /// 下限半径以上の可視メッシュで、描画境界球に自身または子孫の有効な固体形状が重なると確認できない Entity を列挙し、総数を返す。
    /// 他の Entity の形状や Entity を持たないコライダーとの重なりでは一覧から外さない。
    /// 草や岩など、Entity を持たないインスタンス描画は対象外。
    uint32_t AuditVisibleWithoutCollision(const Core::World& world, const Core::Scene::SceneQuery& query, float minBoundingRadiusMeters);
}
#endif
