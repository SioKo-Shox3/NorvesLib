// UI の色指定を読み取り、sRGB の各成分から線形色を求める。
#include "UI/UiColor.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::UI
{
    float SrgbToLinear(float encoded)
    {
        const float c = std::clamp(encoded, 0.0f, 1.0f);
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    Math::Vector4 SrgbHexToLinear(uint32_t rgba)
    {
        return {SrgbToLinear((rgba >> 24) / 255.0f),
                SrgbToLinear(((rgba >> 16) & 0xFFu) / 255.0f),
                SrgbToLinear(((rgba >> 8) & 0xFFu) / 255.0f),
                (rgba & 0xFFu) / 255.0f};
    }

    bool TryParseSrgbHex(Container::AnsiStringView text, Math::Vector4& outLinear)
    {
        if (!text.empty() && text[0] == '#')
        {
            text.remove_prefix(1);
        }
        if (text.size() != 6 && text.size() != 8)
        {
            return false;
        }

        uint32_t rgba = 0;
        for (const char c : text)
        {
            uint32_t digit;
            if (c >= '0' && c <= '9')
            {
                digit = c - '0';
            }
            else if (c >= 'A' && c <= 'F')
            {
                digit = c - 'A' + 10;
            }
            else if (c >= 'a' && c <= 'f')
            {
                digit = c - 'a' + 10;
            }
            else
            {
                return false;
            }
            rgba = (rgba << 4) | digit;
        }
        if (text.size() == 6)
        {
            rgba = (rgba << 8) | 0xFFu;
        }
        outLinear = SrgbHexToLinear(rgba);
        return true;
    }
} // namespace NorvesLib::Core::UI
