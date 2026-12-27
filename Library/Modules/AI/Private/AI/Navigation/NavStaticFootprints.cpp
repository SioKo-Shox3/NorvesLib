// コライダーと復号した散布個体の衝突形状を、焼き込み用の回転箱で覆う。
#include "AI/Navigation/NavStaticFootprints.h"

#include "Asset/CookedScatterFormat.h"
#include "Math/QuaternionUtils.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Container::VariableArray;
        using Math::Vector3;

        Math::Quaternion InstanceRotation(const Core::Asset::ScatterInstanceValue& value, float slopeFollow)
        {
            // ScatterSystem と同じく、Y 軸まわりに回してから地表の法線へ傾ける。
            const Vector3 normal = Vector3(value.Normal[0], value.Normal[1], value.Normal[2]).Normalized();
            const float angle = std::acos(std::clamp(normal.y, -1.0f, 1.0f));
            Vector3 axis(normal.z, 0.0f, -normal.x);
            if (axis.x * axis.x + axis.z * axis.z < 1.0e-12f)
            {
                axis = Vector3::UnitX;
            }
            const Math::Quaternion tilt(axis, angle * std::clamp(slopeFollow, 0.0f, 1.0f));
            return tilt * Math::Quaternion(Vector3::UnitY, value.YawRadians);
        }

        bool AppendScatterShape(const Core::Asset::CookedScatterCollisionShape& shape, const Math::Transform& instance,
                                VariableArray<NavObstacleFootprint>& out)
        {
            NavStaticCollider collider;
            const float scale = instance.scale.x;
            const Vector3 worldA = instance.TransformPoint({shape.A[0], shape.A[1], shape.A[2]});
            collider.WorldTransform.position = worldA;
            switch (shape.Type)
            {
            case Core::Asset::ScatterCollisionShapeType::Sphere:
                collider.Shape = ENavStaticShape::Sphere;
                collider.Radius = shape.Radius * scale;
                break;
            case Core::Asset::ScatterCollisionShapeType::Capsule:
            {
                const Vector3 worldB = instance.TransformPoint({shape.B[0], shape.B[1], shape.B[2]});
                const double dx = double(worldB.x) - worldA.x;
                const double dy = double(worldB.y) - worldA.y;
                const double dz = double(worldB.z) - worldA.z;
                const double length = std::hypot(dx, dy, dz);
                collider.Radius = shape.Radius * scale;
                collider.WorldTransform.position = worldA * 0.5f + worldB * 0.5f;
                if (length <= 1.0e-6)
                {
                    collider.Shape = ENavStaticShape::Sphere;
                    break;
                }
                collider.Shape = ENavStaticShape::Capsule;
                collider.CapsuleHalfHeight = static_cast<float>(length * 0.5);
                const double horizontal = std::hypot(dx, dz);
                if (horizontal > 0.0)
                {
                    const Vector3 axis(static_cast<float>(dz / horizontal), 0.0f, static_cast<float>(-dx / horizontal));
                    collider.WorldTransform.rotation = Math::Quaternion(axis, static_cast<float>(std::atan2(horizontal, dy)));
                }
                else if (dy < 0.0)
                {
                    collider.WorldTransform.rotation = Math::Quaternion(Vector3::UnitX, Math::Constants::PI);
                }
                break;
            }
            case Core::Asset::ScatterCollisionShapeType::Box:
                collider.Shape = ENavStaticShape::Box;
                collider.HalfExtents = Vector3(shape.B[0], shape.B[1], shape.B[2]) * scale;
                collider.WorldTransform.rotation = instance.rotation;
                break;
            default:
                return false;
            }
            return AppendNavColliderFootprint(collider, out);
        }

        bool DecodeInstance(const Core::Asset::CookedScatterData& scatter, uint32_t chunkIndex, uint32_t speciesIndex,
                            Core::Container::Span<const uint8_t> bytes, Core::Asset::ScatterInstanceValue& value)
        {
            Core::Asset::InstanceRecord16 record;
            return Core::Asset::ReadScatterInstance(bytes, record) &&
                   Core::Asset::DecodeScatterInstance(record, scatter.Chunks[chunkIndex], scatter.Species[speciesIndex],
                                                      scatter.ChunkSizeMeters, scatter.OriginX, scatter.OriginZ, value) &&
                   std::isfinite(value.Scale) && value.Scale > 0.0f;
        }
    } // namespace

    uint32_t AppendNavScatterFootprints(const Core::Asset::CookedScatterData& scatter, VariableArray<NavObstacleFootprint>& out)
    {
        using namespace Core::Asset;
        uint32_t appended = 0;
        for (uint32_t speciesIndex = 0; speciesIndex < scatter.Species.size(); ++speciesIndex)
        {
            const auto shapes = scatter.GetCollisionShapes(speciesIndex);
            if (shapes.empty())
            {
                continue;
            }
            const auto& species = scatter.Species[speciesIndex];
            for (uint32_t chunkIndex = 0; chunkIndex < scatter.Chunks.size(); ++chunkIndex)
            {
                const auto bytes = scatter.GetInstances(chunkIndex, speciesIndex);
                constexpr size_t recordSize = sizeof(InstanceRecord16);
                for (size_t i = 0; i < bytes.size() / recordSize; ++i)
                {
                    ScatterInstanceValue value;
                    if (!DecodeInstance(scatter, chunkIndex, speciesIndex, bytes.subspan(i * recordSize, recordSize), value))
                    {
                        continue;
                    }
                    const Vector3 position(static_cast<float>(value.PositionX), static_cast<float>(value.PositionY),
                                           static_cast<float>(value.PositionZ));
                    // Mega の種では描画と同じく、地表の傾きを反映した回転の共役を使う。
                    // Foliage の種では描画と同じく、地表に合わせて傾けずにヨーだけ回す。
                    const bool bMega = species.RenderPath == ScatterRenderPath::Mega;
                    const Math::Quaternion rotation = InstanceRotation(value, bMega ? species.SlopeFollow : 0.0f);
                    const Math::Transform instance(position,
                                                   bMega ? Math::QuaternionUtils::Conjugate(rotation) : rotation,
                                                   {value.Scale, value.Scale, value.Scale});
                    for (const auto& shape : shapes)
                    {
                        if (AppendScatterShape(shape, instance, out) && ++appended == UINT32_MAX)
                        {
                            return appended;
                        }
                    }
                }
            }
        }
        return appended;
    }

    bool AppendNavScatterOverrideFootprints(const Core::Asset::CookedScatterData& scatter,
                                            const NavScatterColliderOverride& entry,
                                            VariableArray<NavObstacleFootprint>& out, uint32_t& outAppended)
    {
        outAppended = 0;
        const auto& bounds = entry.CellBounds;
        if (!std::isfinite(bounds.Min.x) || !std::isfinite(bounds.Max.x) || bounds.Min.x >= bounds.Max.x ||
            !std::isfinite(bounds.Min.z) || !std::isfinite(bounds.Max.z) || bounds.Min.z >= bounds.Max.z ||
            (entry.Shape != ENavStaticShape::Sphere && entry.Shape != ENavStaticShape::Capsule) ||
            !std::isfinite(entry.Radius) || entry.Radius <= 0.0f || !std::isfinite(entry.CenterHeight) ||
            (entry.Shape == ENavStaticShape::Capsule && (!std::isfinite(entry.HalfHeight) || entry.HalfHeight <= 0.0f)))
        {
            return false;
        }
        uint32_t speciesIndex = 0;
        while (speciesIndex < scatter.Species.size() && scatter.Species[speciesIndex].Name != entry.Species)
        {
            ++speciesIndex;
        }
        if (speciesIndex == scatter.Species.size())
        {
            return false;
        }

        const size_t initialSize = out.size();
        // 物理と同じく、セルに重なるチャンクを選んでから、個体の中心を水平範囲で絞る。
        for (uint32_t chunkIndex = 0; chunkIndex < scatter.Chunks.size(); ++chunkIndex)
        {
            const auto& chunk = scatter.Chunks[chunkIndex];
            if (chunk.AabbMax[0] < bounds.Min.x || chunk.AabbMin[0] >= bounds.Max.x ||
                chunk.AabbMax[2] < bounds.Min.z || chunk.AabbMin[2] >= bounds.Max.z)
            {
                continue;
            }
            const auto bytes = scatter.GetInstances(chunkIndex, speciesIndex);
            constexpr size_t recordSize = sizeof(Core::Asset::InstanceRecord16);
            const size_t rangeIndex = size_t(chunkIndex) * scatter.Species.size() + speciesIndex;
            const size_t count = bytes.size() / recordSize;
            // 読み出せない範囲も空になるため、宣言された個体数と照合する。
            if (rangeIndex >= scatter.SpeciesRanges.size() || count != scatter.SpeciesRanges[rangeIndex].Count ||
                count > UINT32_MAX - (out.size() - initialSize))
            {
                out.resize(initialSize);
                return false;
            }
            for (size_t offset = 0; offset < bytes.size(); offset += recordSize)
            {
                Core::Asset::ScatterInstanceValue value;
                if (!DecodeInstance(scatter, chunkIndex, speciesIndex, bytes.subspan(offset, recordSize), value))
                {
                    out.resize(initialSize);
                    return false;
                }
                const float x = static_cast<float>(value.PositionX);
                const float z = static_cast<float>(value.PositionZ);
                if (!Core::Streaming::ContainsHorizontalPoint(bounds, x, z))
                {
                    continue;
                }
                NavStaticCollider collider;
                collider.Shape = entry.Shape;
                collider.Radius = entry.Radius * value.Scale;
                collider.CapsuleHalfHeight = entry.HalfHeight * value.Scale;
                collider.WorldTransform.position = Vector3(x,
                    static_cast<float>(value.PositionY + double(entry.CenterHeight) * value.Scale), z);
                if (!AppendNavColliderFootprint(collider, out))
                {
                    out.resize(initialSize);
                    return false;
                }
            }
        }
        outAppended = static_cast<uint32_t>(out.size() - initialSize);
        return true;
    }
} // namespace NorvesLib::Modules::AI
