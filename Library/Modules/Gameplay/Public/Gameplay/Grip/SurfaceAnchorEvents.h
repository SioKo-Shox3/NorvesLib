// 表面アンカーの取り付けと取り外しを通知する。
#pragma once

#include "Math/Vector3.h"

#include <cstdint>
#include <type_traits>

namespace NorvesLib::Modules::Gameplay::Grip
{
    enum class ESurfaceDetachReason : uint8_t
    {
        Pulled,
        TargetDestroyed,
        MeshChanged,
        InvalidFrame,
        Manual
    };

    /// Entity への参照を持たない通知。位置と単位法線はワールド空間。
    struct SurfaceAnchorEvent
    {
        uint64_t PropEntityId = 0;
        uint64_t TargetEntityId = 0;
        Math::Vector3 Position;
        Math::Vector3 Normal;
        ESurfaceDetachReason Reason = ESurfaceDetachReason::Pulled; // OnStuck では使わない。
    };

    static_assert(std::is_trivially_copyable_v<SurfaceAnchorEvent>);
} // namespace NorvesLib::Modules::Gameplay::Grip
