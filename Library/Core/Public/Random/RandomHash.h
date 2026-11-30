#pragma once

// GLSL の Assets/Shaders/Common/Hash.glsl と同じ式を使う。式を変えるときは両方を同時に変える。
// 整数の関数は CPU と GPU で完全に同じ値を返す。
// NvHashPosition はセルの境界から数 ULP 以内で、除算の丸めの差により別のセルを選ぶことがある。

#include "Math/MathForward.h"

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

    // 各成分を正の cellSize で割り、floor した整数セルをハッシュする。
    uint32_t NvHashPosition(const Math::Vector3& position, float cellSize, uint32_t seed);
} // namespace NorvesLib::Random
