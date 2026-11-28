// 静的コライダーと散布の衝突形状を、ナビの焼き込み用に XZ 平面へ投影する。
#pragma once

#include "AI/Navigation/NavGridBaker.h"
#include "Container/VariableArray.h"
#include "Math/Transform.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    struct CookedScatterData;
}

namespace NorvesLib::Modules::AI
{
    enum class ENavStaticShape : uint8_t
    {
        Sphere,
        Box,
        Capsule,
    };

    struct NavStaticCollider
    {
        ENavStaticShape Shape = ENavStaticShape::Sphere;
        float Radius = 0.5f;
        float CapsuleHalfHeight = 0.5f; // ローカル Y 軸に沿う線分の長さの半分。
        Math::Vector3 HalfExtents{0.5f, 0.5f, 0.5f};
        Math::Transform WorldTransform;
    };

    /// コライダーの投影を覆う回転箱を一つ追加する。形状や寸法が不正なら出力を保持する。
    bool AppendNavColliderFootprint(const NavStaticCollider& collider,
                                    Core::Container::VariableArray<NavObstacleFootprint>& out);

    /// 全チャンクの散布個体の衝突形状を投影し、追加した足跡の数を返す。
    uint32_t AppendNavScatterFootprints(const Core::Asset::CookedScatterData& scatter,
                                        Core::Container::VariableArray<NavObstacleFootprint>& out);
} // namespace NorvesLib::Modules::AI
