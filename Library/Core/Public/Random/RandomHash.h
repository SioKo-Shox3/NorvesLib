#pragma once

// GLSL の Assets/Shaders/Common/Hash.glsl と同じ式を使う。式を変えるときは両方を同時に変える。
// 整数の関数は CPU と GPU で完全に同じ値を返す。
// NvHashPosition も整数演算だけでセルを求め、入力のビット列が同じなら CPU と GPU で同じ値を返す。

#include "Math/MathForward.h"

#include <bit>
#include <cstdint>

namespace NorvesLib::Random
{
    struct NvInt3
    {
        int32_t X = 0;
        int32_t Y = 0;
        int32_t Z = 0;
    };

    inline constexpr uint32_t NvHash32(uint32_t v)
    {
        const uint32_t state = v * 747796405u + 2891336453u;
        const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        return (word >> 22u) ^ word;
    }

    inline constexpr uint32_t NvHashCombine(uint32_t seed, uint32_t value)
    {
        return NvHash32(seed ^ (value + 0x9E3779B9u + (seed << 6u) + (seed >> 2u)));
    }

    inline constexpr uint32_t NvHashCell(NvInt3 cell, uint32_t seed)
    {
        uint32_t h = NvHashCombine(seed, static_cast<uint32_t>(cell.X));
        h = NvHashCombine(h, static_cast<uint32_t>(cell.Y));
        h = NvHashCombine(h, static_cast<uint32_t>(cell.Z));
        return h;
    }

    // [0, 1) に変換する。
    inline constexpr float NvHashToUnit(uint32_t x)
    {
        return static_cast<float>(x >> 8u) * (1.0f / 16777216.0f);
    }

    // 座標とセルの大きさのビット列から正確な商を切り下げ、int32 の範囲に収める。
    inline constexpr int32_t NvFloorToCell(float coordinate, float cellSize)
    {
        const uint32_t pb = std::bit_cast<uint32_t>(coordinate);
        const uint32_t cb = std::bit_cast<uint32_t>(cellSize);
        const uint32_t ce = (cb >> 23u) & 0xFFu;
        if ((cb >> 31u) != 0u || ce == 0u || ce == 0xFFu)
        {
            return 0;
        }

        const uint32_t pe = (pb >> 23u) & 0xFFu;
        const bool negative = (pb >> 31u) != 0u;
        if (pe == 0u)
        {
            return 0;
        }
        if (pe == 0xFFu)
        {
            if ((pb & 0x7FFFFFu) != 0u)
            {
                return 0;
            }
            return negative ? INT32_MIN : INT32_MAX;
        }

        const uint32_t pm = (pb & 0x7FFFFFu) | 0x800000u;
        const uint32_t cm = (cb & 0x7FFFFFu) | 0x800000u;
        uint32_t q = 0u;
        bool inexact = true;
        bool saturated = false;
        if (pe >= ce)
        {
            const uint32_t d = pe - ce;
            if (d >= 32u)
            {
                saturated = true;
            }
            else
            {
                // 仮数同士の商に、指数差の分だけ二進の桁を足す。
                q = pm / cm;
                uint32_t r = pm - q * cm;
                for (uint32_t i = 0u; i < d; ++i)
                {
                    r <<= 1u;
                    q <<= 1u;
                    if (r >= cm)
                    {
                        r -= cm;
                        q |= 1u;
                    }
                }
                inexact = (r != 0u);
            }
        }

        if (!negative)
        {
            return saturated || q > 0x7FFFFFFFu ? INT32_MAX : static_cast<int32_t>(q);
        }
        if (saturated || q >= 0x80000000u)
        {
            return INT32_MIN;
        }

        const uint32_t mag = q + (inexact ? 1u : 0u);
        return static_cast<int32_t>(0u - mag);
    }

    // 各成分を整数セルへ変換してハッシュする。座標の NaN・±0・非正規化数はセル 0、
    // 無限大や int32 の範囲外は端の値。cellSize が正の正規化数でなければ全軸がセル 0。
    uint32_t NvHashPosition(const Math::Vector3& position, float cellSize, uint32_t seed);
} // namespace NorvesLib::Random
