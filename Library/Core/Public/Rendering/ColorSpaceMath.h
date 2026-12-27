#pragma once

// Common/ColorSpace.glsl と同じ表示用の色変換を CPU で計算する。
#include "Math/Vector3.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering::ColorSpaceMath
{
    // ITU-R BT.2087 の変換行列。各行は出力の R、G、B に対応する。
    inline constexpr float kRec709ToRec2020[3][3] = {
        {0.6274040f, 0.3292820f, 0.0433136f},
        {0.0690970f, 0.9195400f, 0.0113612f},
        {0.0163916f, 0.0880132f, 0.8955950f}
    };

    // kRec709ToRec2020 の逆行列。Rec.709 の色域外にある色の負の成分も残す。
    inline constexpr float kRec2020ToRec709[3][3] = {
        {1.660490296f, -0.587639106f, -0.072851598f},
        {-0.124549970f, 1.132899922f, -0.008347964f},
        {-0.018151119f, -0.100578724f, 1.118729878f}
    };

    inline constexpr float kPqM1 = 2610.0f / 16384.0f;
    inline constexpr float kPqM2 = 2523.0f / 4096.0f * 128.0f;
    inline constexpr float kPqC1 = 3424.0f / 4096.0f;
    inline constexpr float kPqC2 = 2413.0f / 4096.0f * 32.0f;
    inline constexpr float kPqC3 = 2392.0f / 4096.0f * 32.0f;
    inline constexpr float kPqMaxNits = 10000.0f;
    inline constexpr float kScRgbWhiteNits = 80.0f;

    inline Math::Vector3 ApplyColorMatrix(const float (&matrix)[3][3], const Math::Vector3& rgb)
    {
        const auto dot = [&rgb](const float (&row)[3])
        {
            return row[0] * rgb.x + row[1] * rgb.y + row[2] * rgb.z;
        };
        return {dot(matrix[0]), dot(matrix[1]), dot(matrix[2])};
    }

    /** @brief 線形 Rec.709 の RGB を線形 Rec.2020 に変換する。 */
    inline Math::Vector3 Rec709ToRec2020(const Math::Vector3& rgb)
    {
        return ApplyColorMatrix(kRec709ToRec2020, rgb);
    }

    /** @brief 線形 Rec.2020 の RGB を線形 Rec.709 に変換する。 */
    inline Math::Vector3 Rec2020ToRec709(const Math::Vector3& rgb)
    {
        return ApplyColorMatrix(kRec2020ToRec709, rgb);
    }

    /** @brief 10000 nit を 1 とする線形値を ST 2084 の PQ 符号値に変換する。 */
    inline float PqOetf(float linear)
    {
        const float y = std::pow(std::clamp(linear, 0.0f, 1.0f), kPqM1);
        return std::pow((kPqC1 + kPqC2 * y) / (1.0f + kPqC3 * y), kPqM2);
    }

    /** @brief ST 2084 の PQ 符号値を 10000 nit を 1 とする線形値に戻す。 */
    inline float PqEotf(float encoded)
    {
        const float e = std::pow(std::clamp(encoded, 0.0f, 1.0f), 1.0f / kPqM2);
        return std::pow((std::max)(e - kPqC1, 0.0f) / (kPqC2 - kPqC3 * e), 1.0f / kPqM1);
    }

    /** @brief 線形 Rec.709 の値域を制限せず、scRGB の白を 80 nit として換算する。 */
    inline Math::Vector3 EncodeScRgb(const Math::Vector3& rgb, float paperWhiteNits)
    {
        return rgb * (paperWhiteNits / kScRgbWhiteNits);
    }

    /** @brief Rec.2020 に変換した各成分をピーク輝度で制限し、PQ で符号化する。 */
    inline Math::Vector3 EncodeHdr10Pq(const Math::Vector3& rgb, float paperWhiteNits, float peakNits)
    {
        const Math::Vector3 linear = Rec709ToRec2020(rgb) * (paperWhiteNits / kPqMaxNits);
        const float peak = (std::max)(peakNits / kPqMaxNits, 0.0f);
        const auto encode = [peak](float value)
        {
            return PqOetf(std::clamp(value, 0.0f, peak));
        };
        return {encode(linear.x), encode(linear.y), encode(linear.z)};
    }
} // namespace NorvesLib::Core::Rendering::ColorSpaceMath
