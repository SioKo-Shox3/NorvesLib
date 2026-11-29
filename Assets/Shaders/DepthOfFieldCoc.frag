#version 450

// 全解像度の深度から符号付きのCoC半径を求め、2×2画素の色とCoCを半解像度の1画素にまとめる。
// 色とCoCは1 / (1 + max(輝度, 0))の重みで平均する。色が非有限ならCoCだけを重み1で含める。
// 全解像度の4画素のCoCもRGBAに詰め、合成時は深度を読み直さずにこの値を使う。

#include "Common/DepthConvention.glsl"

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outHalfColor;
layout(location = 1) out float outHalfCoc;
layout(location = 2) out vec4 outFullCoc;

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

void main()
{
    ivec2 size = ivec2(params.imageSizeAndLimits.xy);
    ivec2 origin = 2 * ivec2(gl_FragCoord.xy);
    vec3 colorSum = vec3(0.0);
    float colorWeightSum = 0.0;
    float cocSum = 0.0;
    float cocWeightSum = 0.0;
    for (int y = 0; y < 2; ++y)
    {
        for (int x = 0; x < 2; ++x)
        {
            ivec2 texel = clamp(origin + ivec2(x, y), ivec2(0), size - 1);
            float coc = SignedCocRadius(texel, size);
            outFullCoc[x + 2 * y] = coc;

            vec4 color = texelFetch(sceneColorTexture, texel, 0);
            float weight = 1.0;
            if (!any(isnan(color)) && !any(isinf(color)))
            {
                float luma = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722));
                weight = 1.0 / (1.0 + max(luma, 0.0));
                colorSum += weight * color.rgb;
                colorWeightSum += weight;
            }
            cocSum += weight * coc;
            cocWeightSum += weight;
        }
    }
    outHalfColor = vec4(colorWeightSum > 0.0 ? colorSum / colorWeightSum : vec3(0.0), 1.0);
    outHalfCoc = cocSum / cocWeightSum;
}
