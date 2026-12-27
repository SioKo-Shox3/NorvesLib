// 表面アンカーの取り付け、取り外し、突き立ての弾かれを通知する。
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

    struct SurfaceStabRejectedEvent
    {
        uint64_t PropEntityId = 0;   // 刺さろうとした物の Entity の ObjectId。
        uint64_t TargetEntityId = 0; // 部位の束縛先の Entity の ObjectId。
        Math::Vector3 Point;         // 当たりの点。ワールド空間。
        Math::Vector3 Normal;        // 当たりの法線。ワールド空間。
        uint8_t MissReason = 0;      // Core::Animation::StabMissReason の値。
    };

    static_assert(std::is_trivially_copyable_v<SurfaceStabRejectedEvent>);
} // namespace NorvesLib::Modules::Gameplay::Grip
