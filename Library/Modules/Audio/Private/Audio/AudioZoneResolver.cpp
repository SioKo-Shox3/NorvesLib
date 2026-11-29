// リスナーの位置が入る音のゾーンの判定と選択を実装する。
#include "Audio/AudioZoneResolver.h"

#include "Audio/AudioZoneComponent.h"
#include "Math/QuaternionUtils.h"
#include "Object/Entity.h"

#include <cmath>

namespace NorvesLib::Modules::Audio::Private
{
    bool IsPointInsideAudioZone(const AudioZoneComponent& zone, const Math::Vector3& point) noexcept
    {
        const auto* owner = zone.GetOwner();
        if (!owner || !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
        {
            return false;
        }

        const auto world = owner->GetWorldTransform();
        switch (*zone.getShape())
        {
        case AudioZoneShape::Box:
        {
            const auto& half = *zone.getBoxHalfExtents();
            if (!std::isfinite(half.x) || !std::isfinite(half.y) || !std::isfinite(half.z))
            {
                return false;
            }
            const auto local = Math::QuaternionUtils::Inverse(world.rotation) * (point - world.position);
            return std::abs(local.x) <= half.x && std::abs(local.y) <= half.y && std::abs(local.z) <= half.z;
        }
        case AudioZoneShape::Sphere:
        {
            const double radius = zone.getSphereRadius();
            if (!std::isfinite(radius) || radius < 0.0)
            {
                return false;
            }
            // 有限の座標や半径を二乗したときの桁あふれを避ける。
            const double x = static_cast<double>(point.x) - world.position.x;
            const double y = static_cast<double>(point.y) - world.position.y;
            const double z = static_cast<double>(point.z) - world.position.z;
            return x * x + y * y + z * z <= radius * radius;
        }
        default:
            return false;
        }
    }

    AudioZoneComponent* SelectAudioZone(Core::Container::Span<AudioZoneComponent* const> zones,
                                        const Math::Vector3& point) noexcept
    {
        AudioZoneComponent* selected = nullptr;
        int32_t selectedPriority = 0;
        for (auto* zone : zones)
        {
            if (!zone || !IsPointInsideAudioZone(*zone, point))
            {
                continue;
            }
            const int32_t priority = zone->getPriority();
            if (!selected || priority > selectedPriority ||
                (priority == selectedPriority && zone->GetOwnerId() < selected->GetOwnerId()))
            {
                selected = zone;
                selectedPriority = priority;
            }
        }
        return selected;
    }
}
