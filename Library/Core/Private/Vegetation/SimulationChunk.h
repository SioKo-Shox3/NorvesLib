// チャンクの座標と範囲を扱い、全升目の値が同じ面を一つの値にまとめる。
#pragma once

#include "Vegetation/ProtectionRegion.h"
#include "Container/VariableArray.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Vegetation::Simulation
{
    template<typename Coord>
    uint64_t MakeChunkKey(Coord coord) noexcept
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(coord.X)) << 32) |
               static_cast<uint32_t>(coord.Z);
    }

    template<typename Coord>
    bool CoordLess(Coord a, Coord b) noexcept
    {
        return a.Z == b.Z ? a.X < b.X : a.Z < b.Z;
    }

    inline ProtectionBounds GetChunkRange(const ProtectionBounds& bounds, float chunkSizeMeters,
                                          float cellSizeMeters) noexcept
    {
        // 升目一つ分広げる。遠方では中心を float に丸めたときのずれが一辺より大きくなり得る。
        // 全域も扱えるよう、チャンク番号の上下限は整数に変換しない。
        const double size = chunkSizeMeters;
        const double cell = cellSizeMeters;
        const auto margin = [cell](double edge)
        {
            return (std::max)(cell, std::abs(edge) * std::numeric_limits<float>::epsilon());
        };
        const double firstX = std::floor((bounds.MinX - margin(bounds.MinX)) / size);
        const double firstZ = std::floor((bounds.MinZ - margin(bounds.MinZ)) / size);
        const double lastX = std::floor((bounds.MaxX + margin(bounds.MaxX)) / size);
        const double lastZ = std::floor((bounds.MaxZ + margin(bounds.MaxZ)) / size);
        constexpr double limit = (std::numeric_limits<float>::max)();
        const bool bEntireMap = bounds.MinX <= -limit && bounds.MinZ <= -limit &&
                                bounds.MaxX >= limit && bounds.MaxZ >= limit;
        return bEntireMap ? bounds : ProtectionBounds{firstX, firstZ, lastX, lastZ};
    }

    inline bool SameBits(float a, float b) noexcept
    {
        return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
    }

    template<typename Coord>
    bool OverlapsChunk(const Container::VariableArray<ProtectionBounds>& ranges, Coord coord) noexcept
    {
        return std::any_of(ranges.begin(), ranges.end(), [coord](const ProtectionBounds& range)
        {
            return range.MinX <= coord.X && coord.X <= range.MaxX && range.MinZ <= coord.Z && coord.Z <= range.MaxZ;
        });
    }

    template<typename Plane>
    void Compact(Plane& plane) noexcept
    {
        if (plane.Cells.empty())
        {
            return;
        }
        const float first = plane.Cells.front();
        for (float value : plane.Cells)
        {
            if (!SameBits(first, value))
            {
                return;
            }
        }
        plane = Plane{first, {}};
    }
} // namespace NorvesLib::Core::Vegetation::Simulation
