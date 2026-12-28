#pragma once

#include <cstdint>

namespace NorvesLib::Modules::Video::Private
{
    struct VideoDisplayRect
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Width = 0.0f;
        float Height = 0.0f;
    };

    /// 縦横比を保ったまま出力に収まる最大の矩形を、画素単位で中央に置く。
    [[nodiscard]] constexpr VideoDisplayRect GetVideoDisplayRect(uint32_t outputWidth, uint32_t outputHeight,
                                                               uint32_t videoWidth, uint32_t videoHeight) noexcept
    {
        if (!outputWidth || !outputHeight || !videoWidth || !videoHeight)
        {
            return {};
        }

        const float width = static_cast<float>(outputWidth);
        const float height = static_cast<float>(outputHeight);
        if (static_cast<uint64_t>(outputWidth) * videoHeight <= static_cast<uint64_t>(outputHeight) * videoWidth)
        {
            const float fittedHeight = width * videoHeight / videoWidth;
            return {0.0f, (height - fittedHeight) * 0.5f, width, fittedHeight};
        }
        const float fittedWidth = height * videoWidth / videoHeight;
        return {(width - fittedWidth) * 0.5f, 0.0f, fittedWidth, height};
    }
} // namespace NorvesLib::Modules::Video::Private
