// 整数と float のビット列はリトルエンディアンで保存する。
// 面が一様なら先頭の 1 バイトに 1 を書き、値を 1 個続ける。
// 一様でなければ 0 を書き、全升目の値を順に並べる。
#pragma once

#include "SimulationChunk.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <bit>
#include <cmath>
#include <type_traits>

namespace NorvesLib::Core::Vegetation::Simulation
{
    using Bytes = Container::VariableArray<uint8_t>;

    template<typename T>
    void Write(Bytes& bytes, T value) noexcept
    {
        using Bits = std::conditional_t<sizeof(T) == 8, uint64_t, uint32_t>;
        const auto bits = std::bit_cast<Bits>(value);
        for (size_t i = 0; i < sizeof(T); ++i)
        {
            bytes.push_back(static_cast<uint8_t>(bits >> (8 * i)));
        }
    }

    template<typename Plane>
    void WritePlane(Bytes& bytes, const Plane& plane) noexcept
    {
        bytes.push_back(plane.Cells.empty() ? 1 : 0);
        if (plane.Cells.empty())
        {
            Write(bytes, plane.Uniform);
            return;
        }
        for (float value : plane.Cells)
        {
            Write(bytes, value);
        }
    }

    inline bool IsRatio(float value) noexcept
    {
        return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
    }

    struct SaveReader
    {
        Container::Span<const uint8_t> Data;
        size_t Offset = 0;

        size_t Remaining() const noexcept
        {
            return Data.size() - Offset;
        }

        template<typename T>
        bool Read(T& value) noexcept
        {
            if (Remaining() < sizeof(T))
            {
                return false;
            }
            using Bits = std::conditional_t<sizeof(T) == 8, uint64_t, uint32_t>;
            Bits bits = 0;
            for (size_t i = 0; i < sizeof(T); ++i)
            {
                bits |= static_cast<Bits>(Data[Offset++]) << (8 * i);
            }
            value = std::bit_cast<T>(bits);
            return true;
        }

        bool ReadFlag(bool& value) noexcept
        {
            if (Remaining() == 0 || Data[Offset] > 1)
            {
                return false;
            }
            value = Data[Offset++] == 1;
            return true;
        }

        template<typename Plane>
        bool ReadPlane(Plane& plane, uint32_t cellCount) noexcept
        {
            bool bUniform;
            if (!ReadFlag(bUniform))
            {
                return false;
            }
            if (bUniform)
            {
                return Read(plane.Uniform) && IsRatio(plane.Uniform);
            }
            if (cellCount > Remaining() / sizeof(float))
            {
                return false;
            }
            plane.Cells.resize(cellCount);
            for (float& value : plane.Cells)
            {
                if (!Read(value) || !IsRatio(value))
                {
                    return false;
                }
            }
            Compact(plane);
            return true;
        }
    };
} // namespace NorvesLib::Core::Vegetation::Simulation
