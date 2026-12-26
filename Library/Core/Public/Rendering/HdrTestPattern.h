#pragma once

#include "Rendering/RenderExtension/RenderExtensionData.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct ViewRenderContext;

    /// 画面の左上を (0, 0)、右下を (1, 1) とする。右端と下端は含めない。
    struct HdrTestRect
    {
        float Left = 0.0f;
        float Top = 0.0f;
        float Right = 0.0f;
        float Bottom = 0.0f;
        float Nits = 0.0f;
    };

    /// HDR 表示時に黒地に指定の輝度で灰色の矩形を描く。後の矩形ほど手前に描く。
    struct HdrTestPattern
    {
        static constexpr uint32_t MaxRects = 4u;
        static constexpr float MaxNits = 10000.0f;

        uint32_t RectCount = 0u;
        HdrTestRect Rects[MaxRects] = {};
    };

    /// ゲーム側から RenderWorld::SetExtensionData(kHdrTestPatternKey, pattern) で表示し、
    /// RemoveExtensionData(kHdrTestPatternKey.Name) または矩形数 0 で解除する。
    inline constexpr RenderExtensionDataKey<HdrTestPattern> kHdrTestPatternKey{
        Identity::Literal("HdrTestPattern", sizeof("HdrTestPattern") - 1)};

    /// 表示中の模様をフレームのスナップショットから借りる。通常の描画では nullptr。
    const HdrTestPattern* FindActiveHdrTestPattern(const ViewRenderContext& context);
}
