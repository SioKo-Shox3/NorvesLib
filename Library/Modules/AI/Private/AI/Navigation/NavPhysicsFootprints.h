// 足跡の投影に使う物理のワールド衝突形状を組み立てる。
#pragma once

#include "AI/Navigation/NavStaticFootprints.h"

namespace NorvesLib::Modules::Physics
{
    struct PhysicsShapeProxy;
}

namespace NorvesLib::Modules::AI
{
    /// 物理の登録と同じ寸法・変換の検査を通った形状を返す。失敗時は出力を保持する。
    bool BuildNavColliderWorldShape(const NavStaticCollider& collider, Physics::PhysicsShapeProxy& out);
} // namespace NorvesLib::Modules::AI
