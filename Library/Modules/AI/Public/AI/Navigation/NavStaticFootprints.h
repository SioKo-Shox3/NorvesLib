// 静的コライダーと散布の衝突形状を、ナビの焼き込み用に XZ 平面へ投影する。
#pragma once

#include "AI/Navigation/NavGridBaker.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Transform.h"
#include "Streaming/StreamingTypes.h"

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
        /// Entity 付きなら所有者の世界変換、detached なら StaticColliderDesc::WorldTransform。
        Math::Transform WorldTransform;
        /// ColliderComponent::SetLocalPose と同じ局所姿勢（拡大は 1）。detached では単位変換。
        Math::Transform LocalPose;
        /// Entity 付きのカプセルだけは半長 0 も登録できる。
        bool bHasEntity = false;
    };

    struct NavScatterColliderOverride
    {
        Core::Container::AnsiString Species; // 散布の種の名前。
        ENavStaticShape Shape = ENavStaticShape::Sphere; // 球またはカプセル。
        float Radius = 1.0f;
        float HalfHeight = 1.0f;   // カプセルの線分の半長。
        float CenterHeight = 0.0f; // 個体の位置から中心までの高さ。個体の拡大を掛ける。
        /// その配置を中身に持つセルの範囲。X と Z の半開区間 [Min, Max) で個体を選び、Y は使わない。
        Core::Streaming::StreamingBounds CellBounds;
    };

    /// コライダーの投影を覆う回転箱を一つ追加する。形状や寸法が不正なら出力を保持する。
    bool AppendNavColliderFootprint(const NavStaticCollider& collider,
                                    Core::Container::VariableArray<NavObstacleFootprint>& out);

    /// 全チャンクの散布個体の衝突形状を投影し、追加した足跡の数を返す。
    uint32_t AppendNavScatterFootprints(const Core::Asset::CookedScatterData& scatter,
                                        Core::Container::VariableArray<NavObstacleFootprint>& out);

    /// 指定した種のうち CellBounds に入る個体だけに配置の上書きを適用し、追加数を outAppended に返す。
    /// 種の欠落・復号失敗・不正な形状、または X・Z のいずれかの境界が非有限か Min >= Max の場合は、
    /// false を返し、足跡を保持して追加数を 0 にする。
    bool AppendNavScatterOverrideFootprints(const Core::Asset::CookedScatterData& scatter,
                                            const NavScatterColliderOverride& entry,
                                            Core::Container::VariableArray<NavObstacleFootprint>& out, uint32_t& outAppended);
} // namespace NorvesLib::Modules::AI
