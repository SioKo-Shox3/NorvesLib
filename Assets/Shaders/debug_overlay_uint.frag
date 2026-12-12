#version 450

#include "Common/DebugOverlayColor.glsl"

// 名前つきテクスチャのデバッグ表示で、R32_UINT などの符号なし整数の形式を読む。
// C++ の DebugOverlayPass がテクスチャの形式を見てこの版を選ぶ。

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform usampler2D sourceTexture;

layout(std140, set = 0, binding = 1) uniform DebugOverlayParams
{
    // x: 形（0 = rgb、1 = heat、2 = vector）、y: 範囲の最小、z: 範囲の最大、w: 予備（0）
    vec4 params;
} overlayParams;

void main()
{
    const ivec2 size = textureSize(sourceTexture, 0);
    const ivec2 pixel = clamp(ivec2(fragUV * vec2(size)), ivec2(0), max(size - ivec2(1), ivec2(0)));
    // 2^24 を超える整数は単精度への変換で丸められることがある。
    const vec4 value = vec4(texelFetch(sourceTexture, pixel, 0));

    const int mode = int(overlayParams.params.x + 0.5);
    const float rangeMin = overlayParams.params.y;
    const float rangeMax = overlayParams.params.z;

    outColor = vec4(DebugOverlayColor(value, mode, rangeMin, rangeMax), 1.0);
}
