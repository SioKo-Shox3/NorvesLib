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
    /// 境界球が下限以上で衝突形状のない Entity をログに出し、該当する Entity の総数を返す。
    /// 草や岩など、Entity を持たないインスタンス描画は対象外。
    uint32_t AuditVisibleWithoutCollision(const Core::World& world, const Core::Scene::SceneQuery& query, float minBoundingRadiusMeters);
}
#endif
