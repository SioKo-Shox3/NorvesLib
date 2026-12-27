#pragma once

#include <cstddef>

namespace NorvesLib::Core::Rendering
{
    struct alignas(16) GPULetterboxParams
    {
        float innerMin[2] = {};
        float innerMax[2] = {1.0f, 1.0f};
        float fadeColor[3] = {};
        float fadeAmount = 0.0f;
    };

    // Letterbox.frag の std140 ブロックと同じ配置にする。
    static_assert(alignof(GPULetterboxParams) == 16);
    static_assert(sizeof(GPULetterboxParams) == 32);
    static_assert(offsetof(GPULetterboxParams, innerMin) == 0);
    static_assert(offsetof(GPULetterboxParams, innerMax) == 8);
    static_assert(offsetof(GPULetterboxParams, fadeColor) == 16);
    static_assert(offsetof(GPULetterboxParams, fadeAmount) == 28);
}
