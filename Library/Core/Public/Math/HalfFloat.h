// 単精度浮動小数点数と IEEE 754 半精度ビット列を相互に変換する。
#pragma once

#include <bit>
#include <cstdint>

namespace NorvesLib::Math
{
    inline constexpr float HalfMax = 65504.0f;

    /** @brief float32 を最近接偶数丸めで float16 のビット列に変換する。 */
    [[nodiscard]] constexpr uint16_t FloatToHalfRne(float value) noexcept
    {
        const uint32_t f32 = std::bit_cast<uint32_t>(value);

        const uint16_t sign = static_cast<uint16_t>((f32 >> 16u) & 0x8000u);
        const uint32_t exponentBits = (f32 >> 23u) & 0xFFu;
        const uint32_t mantissa = f32 & 0x007FFFFFu;
        if (exponentBits == 0xFFu)
        {
            return mantissa == 0u ? sign | 0x7C00u : 0x7E00u;
        }

        const int32_t exponent = static_cast<int32_t>(exponentBits) - 127;
        if (exponent > 15)
        {
            return sign | 0x7C00u;
        }
        if (exponent >= -14)
        {
            uint32_t roundedMantissa = mantissa;
            const uint32_t truncated = roundedMantissa >> 13u;
            const uint32_t remainder = roundedMantissa & 0x1FFFu;
            const bool bRoundUp = remainder > 0x1000u ||
                                   (remainder == 0x1000u && (truncated & 1u) != 0u);
            roundedMantissa = truncated + (bRoundUp ? 1u : 0u);
            int32_t roundedExponent = exponent;
            if (roundedMantissa >= 0x400u)
            {
                roundedMantissa = 0u;
                ++roundedExponent;
            }
            if (roundedExponent > 15)
            {
                return sign | 0x7C00u;
            }
            return sign |
                   static_cast<uint16_t>((roundedExponent + 15) << 10u) |
                   static_cast<uint16_t>(roundedMantissa);
        }
        if (exponent >= -25)
        {
            const uint32_t normalizedMantissa = mantissa | 0x00800000u;
            const uint32_t shift = static_cast<uint32_t>(-exponent - 1);
            const uint32_t truncated = normalizedMantissa >> shift;
            const uint32_t remainderMask = (1u << shift) - 1u;
            const uint32_t remainder = normalizedMantissa & remainderMask;
            const uint32_t halfway = 1u << (shift - 1u);
            const bool bRoundUp = remainder > halfway ||
                                   (remainder == halfway && (truncated & 1u) != 0u);
            return sign | static_cast<uint16_t>(truncated + (bRoundUp ? 1u : 0u));
        }
        return sign;
    }

    /** @brief float16 のビット列を float32 に変換し、符号と NaN のペイロードを保つ。 */
    [[nodiscard]] constexpr float HalfToFloat(uint16_t value) noexcept
    {
        const uint32_t sign = static_cast<uint32_t>(value & 0x8000u) << 16u;
        uint32_t exponent = (value >> 10u) & 0x1Fu;
        uint32_t mantissa = value & 0x03FFu;

        if (exponent == 0u)
        {
            if (mantissa == 0u)
            {
                return std::bit_cast<float>(sign);
            }

            // 半精度の非正規化数は、仮数の先頭の 1 をそろえて単精度の正規化数にする。
            exponent = 113u;
            while ((mantissa & 0x0400u) == 0u)
            {
                mantissa <<= 1u;
                --exponent;
            }
            mantissa &= 0x03FFu;
        }
        else
        {
            exponent = exponent == 0x1Fu ? 0xFFu : exponent + 112u;
        }

        return std::bit_cast<float>(sign | (exponent << 23u) | (mantissa << 13u));
    }
} // namespace NorvesLib::Math
