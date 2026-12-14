// UI の sRGB 色指定を板の線形色に変換する。
#pragma once

#include "Container/StringView.h"
#include "Math/Vector4.h"
#include <cstdint>

namespace NorvesLib::Core::UI
{
    /// sRGB の 1 成分を [0, 1] に収め、線形値に戻す。
    float SrgbToLinear(float encoded);

    /// 板の Tint は線形色を使う。UI の sRGB 色を線形色に変換する箇所はこの関数に集約する。
    /// 0xRRGGBBAA の RGB を変換し、線形のアルファは 255 で割る。
    Math::Vector4 SrgbHexToLinear(uint32_t rgba);

    /// 先頭の # を省略できる RRGGBB または RRGGBBAA を読み、成功したときだけ線形色を返す。
    bool TryParseSrgbHex(Container::AnsiStringView text, Math::Vector4& outLinear);
} // namespace NorvesLib::Core::UI
