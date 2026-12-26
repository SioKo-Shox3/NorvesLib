// マスクの境を明度の差で描き、最も手前の対象までの距離に応じて弱める。
#version 450
#extension GL_GOOGLE_include_directive : require

#include "Common/DepthConvention.glsl"

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D toneMappedColor;
layout(set = 0, binding = 1) uniform sampler2D highlightMask;
layout(set = 0, binding = 2) uniform sampler2D highlightDepth;

layout(std140, set = 0, binding = 3) uniform OutlineParams
{
    mat4 inverseProjection;
    vec2 colorSize;
    vec2 maskSize;
    vec2 colorToMask;
    float baseAmount;
    float widthPx;
    float fadeStart;
    float fadeEnd;
    float farWeight;
    float padding;
    vec2 depthRange;
} params;

const vec3 Rec709 = vec3(0.2126, 0.7152, 0.0722);
const float Gamma = 2.2;

struct NearestTarget
{
    ivec2 pixel;
    float depth;
    bool found;
};

float ReadTag(vec2 colorPixel, inout NearestTarget nearest)
{
    // マスクと専用の深度を同じ画素で読む。画像の外は端の画素を使う。
    ivec2 pixel = ivec2(clamp(floor(colorPixel * params.colorToMask), vec2(0.0), params.maskSize - 1.0));
    float tag = round(texelFetch(highlightMask, pixel, 0).r * 255.0);
    if (tag != 0.0)
    {
        float depth = texelFetch(highlightDepth, pixel, 0).r;
        if (!nearest.found || IsCloserDepth(depth, nearest.depth))
        {
            nearest = NearestTarget(pixel, depth, true);
        }
    }
    return tag;
}

float SobelEdge(vec2 center, inout NearestTarget nearest)
{
    // 中央の係数は両方向とも 0。タグの違う物が隣り合う境も拾う。
    // マスクと出力が同じ解像度なら、幅 W の設定で縦横の境に W 画素の帯ができる。
    // 幅 1 では隣の画素との差だけを見る。
    float radius = params.widthPx * 0.5;
    vec2 x = vec2(radius, 0.0);
    vec2 y = vec2(0.0, radius);
    float tl = ReadTag(center - x - y, nearest);
    float t  = ReadTag(center - y, nearest);
    float tr = ReadTag(center + x - y, nearest);
    float l  = ReadTag(center - x, nearest);
    float r  = ReadTag(center + x, nearest);
    float bl = ReadTag(center - x + y, nearest);
    float b  = ReadTag(center + y, nearest);
    float br = ReadTag(center + x + y, nearest);
    float gx = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl);
    float gy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
    return clamp(length(vec2(gx, gy)), 0.0, 1.0);
}

float DistanceFade(NearestTarget nearest)
{
    if (!nearest.found)
    {
        return params.farWeight;
    }

    vec2 uv = (vec2(nearest.pixel) + 0.5) / params.maskSize;
    float depth = (nearest.depth - params.depthRange.x) / (params.depthRange.y - params.depthRange.x);
    vec4 view = params.inverseProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    float d = length(view.xyz / view.w);
    float t = clamp((d - params.fadeStart) / (params.fadeEnd - params.fadeStart), 0.0, 1.0);
    return mix(1.0, params.farWeight, t);
}

float Lightness(float luminance)
{
    return pow(max(luminance, 0.0), 1.0 / Gamma);
}

void main()
{
    vec2 center = gl_FragCoord.xy;
    vec4 color = texelFetch(toneMappedColor, ivec2(center), 0);
    NearestTarget nearest = NearestTarget(ivec2(0), kDepthClear, false);
    float edge = SobelEdge(center, nearest);
    if (edge == 0.0)
    {
        outColor = color;
        return;
    }

    // 距離を決めるときは Sobel の周囲 8 画素に中央の画素も加える。
    ReadTag(center, nearest);

    // 上下左右の輝度を平均してから知覚の明度に直し、明るい背景では輪郭を暗くする。
    vec2 colorUV = center / params.colorSize;
    vec2 offset = (params.widthPx + 2.0) / params.colorSize;
    vec3 meanColor = 0.25 * (textureLod(toneMappedColor, colorUV - vec2(offset.x, 0.0), 0.0).rgb
                           + textureLod(toneMappedColor, colorUV + vec2(offset.x, 0.0), 0.0).rgb
                           + textureLod(toneMappedColor, colorUV - vec2(0.0, offset.y), 0.0).rgb
                           + textureLod(toneMappedColor, colorUV + vec2(0.0, offset.y), 0.0).rgb);
    float direction = Lightness(dot(meanColor, Rec709)) > 0.5 ? -1.0 : 1.0;
    float amount = params.baseAmount * edge * DistanceFade(nearest);
    float luminance = dot(color.rgb, Rec709);
    float adjusted = clamp(Lightness(luminance) + direction * amount, 0.0, 1.0);
    float target = pow(adjusted, Gamma);
    vec3 rgb = luminance > 1e-4 ? color.rgb * (target / luminance) : vec3(target);
    outColor = vec4(rgb, color.a);
}
