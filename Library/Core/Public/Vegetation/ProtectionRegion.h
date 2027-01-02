// ワールド XZ 上で植生と踏み跡を保護する形を定め、位置ごとの覆いの強さを求める。
// 保護はプレイヤーや敵の移動や行動を制限しない。
#pragma once

#include "Container/VariableArray.h"
#include "Math/Vector2.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Vegetation
{
    enum class ProtectionShape : uint8_t
    {
        Circle = 0,
        Box = 1,
        Polygon = 2
    };

    enum class ProtectionStage : uint8_t
    {
        Freeze = 0, // 植生も踏み跡も変えない。
        NoTrail = 1 // 踏み跡による道だけを作らせない。
    };

    /**
     * @brief 長さは m、Yaw はラジアン。Entity と同じく正の回転で局所 +Z がワールド +X に向く。
     * DrynessMap の Yaw とは逆向きで、局所の (lx, lz) は次のワールド座標になる。
     * x = CenterX + lx*cos(Yaw) + lz*sin(Yaw)
     * z = CenterZ - lx*sin(Yaw) + lz*cos(Yaw)
     * Yaw が 90 度の整数倍とみなせるとき、cos と sin には 0、1、-1 のいずれかを正確に使う。
     */
    struct ProtectionRegion
    {
        ProtectionShape Shape = ProtectionShape::Circle;
        ProtectionStage Stage = ProtectionStage::Freeze;
        int32_t Priority = 0;
        float Falloff = 0; // 境界の外側で強さが 0 になるまでの幅。
        float CenterX = 0, CenterZ = 0;
        float Yaw = 0;
        float Radius = 0;
        float HalfExtentX = 0, HalfExtentZ = 0; // 箱の局所軸に沿った半分の寸法。
        Container::VariableArray<Math::Vector2> Points; // x は局所 X、y は局所 Z。始点は末尾に重ねない。

        bool operator==(const ProtectionRegion&) const = default;
    };

    enum class ProtectionRegionError : uint8_t
    {
        None,
        UnknownShape,
        UnknownStage,
        NonFinite,
        NegativeFalloff,
        NonPositiveRadius,
        NonPositiveExtent,
        TooFewPoints,
        DuplicatePoint,
        SelfIntersection,
        ZeroArea,
        InvalidPlacement
    };

    struct ProtectionRegionValidation
    {
        ProtectionRegionError Error = ProtectionRegionError::None;
        size_t PointIndex = SIZE_MAX; // 0 から数えた頂点。辺の場合は始点。該当しなければ SIZE_MAX。
        size_t OtherEdgeIndex = SIZE_MAX; // 交差するもう一辺の始点。
        bool Succeeded() const
        {
            return Error == ProtectionRegionError::None;
        }
    };

    /**
     * @brief 円を含むすべての形で中心と向き、保護段階、ぼかし幅を調べる。
     * 寸法と頂点はその形で使う欄だけを調べる。多角形の頂点はどちら回りでもよい。
     */
    ProtectionRegionValidation ValidateProtectionRegion(const ProtectionRegion& region);
    const char* GetProtectionRegionErrorName(ProtectionRegionError error);
    const char* GetProtectionRegionErrorDescription(ProtectionRegionError error);

    struct ProtectionBounds
    {
        double MinX, MinZ, MaxX, MaxZ;
    };

    /** @brief 検査済みの領域について、ぼかしを含むワールド XZ の外接矩形を返す。 */
    ProtectionBounds GetProtectionBounds(const ProtectionRegion& region);

    /** @brief 検査済みの領域の内側と境界では 1、外側では境界からの距離に応じて 0 まで減らす。 */
    float EvaluateProtectionCoverage(const ProtectionRegion& region, float x, float z);
} // namespace NorvesLib::Core::Vegetation
