// 物理のコライダー記述をナビの静的形状に変換する。
#pragma once

#include "AI/Navigation/NavStaticFootprints.h"

namespace NorvesLib::Modules::Physics
{
    struct StaticColliderDesc;
}

namespace NorvesLib::Modules::AI
{
    /// 静的な衝突形状を写す。トリガーまたは未対応の形状なら出力を保持する。
    bool MakeNavStaticCollider(const Physics::StaticColliderDesc& desc, NavStaticCollider& out);
} // namespace NorvesLib::Modules::AI
