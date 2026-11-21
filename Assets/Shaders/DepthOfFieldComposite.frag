// Wide の被写界深度の合成。PT と同じ FilmScale で出力画素を入力画像へ写し、
// 全解像度の鮮鋭な色に半解像度の背景層と近景層を重ねて全解像度の中間画像へ書く。
#version 450

#include "Common/DepthConvention.glsl"

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sceneColorTexture;
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTexture;

layout(std140, set = 0, binding = 2) uniform DepthOfFieldParams
{
    mat4 inverseViewProjection;
    vec4 cameraPositionAndFocusDistance;
    vec4 cameraForwardAndCocScale;
    vec4 imageSizeAndLimits;
    vec4 bokehParams;
    vec4 halfSizeAndTiles;
} params;

layout(set = 0, binding = 3) uniform sampler2D nearLayerTexture;
layout(set = 0, binding = 4) uniform sampler2D farLayerTexture;

const float FocusBand = 1.0;

// 符号付きのCoCの半径（入力画像の画素）。負はピント面より手前。空（クリア値の深度）は無限遠の値。
float SignedCocRadius(ivec2 texel, ivec2 size)
{
    float depth = texelFetch(sceneDepthTexture, texel, 0).r;
    float focusDistance = params.cameraPositionAndFocusDistance.w;
    float cocScale = params.cameraForwardAndCocScale.w;
    float maxRadius = params.imageSizeAndLimits.z;
    if (isnan(depth) || isinf(depth) || IsBackgroundDepth(depth))
    {
        return min(0.5 * cocScale, maxRadius);
    }
    vec2 uv = (vec2(texel) + 0.5) / vec2(size);
    vec4 world = params.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    if (abs(world.w) <= 1.0e-8)
    {
        return 0.0;
    }
    float viewDepth = dot(world.xyz / world.w - params.cameraPositionAndFocusDistance.xyz,
                          params.cameraForwardAndCocScale.xyz);
    if (!(viewDepth > 1.0e-4))
    {
        return -maxRadius;
    }
    float radius = 0.5 * cocScale * (viewDepth - focusDistance) / viewDepth;
    return clamp(radius, -maxRadius, maxRadius);
}

// 半解像度の層を半画素ずつずらして読み、被覆を掛けた色と被覆を一緒に平均する。
vec4 SampleTent(sampler2D layer, vec2 uv, vec2 texelStep)
{
    return 0.25 * (textureLod(layer, uv + texelStep * vec2(-1.0, -1.0), 0.0) +
                   textureLod(layer, uv + texelStep * vec2( 1.0, -1.0), 0.0) +
                   textureLod(layer, uv + texelStep * vec2(-1.0,  1.0), 0.0) +
                   textureLod(layer, uv + texelStep * vec2( 1.0,  1.0), 0.0));
}

void main()
{
    vec2 size = params.imageSizeAndLimits.xy;
    float filmScale = params.imageSizeAndLimits.w;
    vec2 p = 0.5 * size + (gl_FragCoord.xy - 0.5 * size) * filmScale;
    ivec2 texel = clamp(ivec2(floor(p)), ivec2(0), ivec2(size) - 1);
    vec4 sharp = textureLod(sceneColorTexture, p / size, 0.0);
    float coc = SignedCocRadius(texel, ivec2(size));

    vec2 halfSize = params.halfSizeAndTiles.xy;
    vec2 uv = p / (2.0 * halfSize);
    vec2 texelStep = 0.5 / halfSize;
    vec4 nearLayer = SampleTent(nearLayerTexture, uv, texelStep);
    vec4 farLayer = SampleTent(farLayerTexture, uv, texelStep);

    vec3 farColor = farLayer.a > 1.0e-4 ? farLayer.rgb / farLayer.a : sharp.rgb;
    float blend = clamp(farLayer.a, 0.0, 1.0) * max(smoothstep(FocusBand, 2.0 * FocusBand, coc),
                                                    smoothstep(FocusBand, 2.0 * FocusBand, -coc));
    vec3 base = mix(sharp.rgb, farColor, blend);
    float nearAlpha = clamp(nearLayer.a, 0.0, 1.0);
    vec3 result = base * (1.0 - nearAlpha) + nearLayer.rgb;
    if (any(isnan(result)) || any(isinf(result)))
    {
        result = sharp.rgb;
    }
    outColor = vec4(result, sharp.a);
}
