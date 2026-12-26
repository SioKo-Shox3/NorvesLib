// トーンマップ後の色に、重要な物のマスクの境を明度の差で描く。
#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D toneMappedColor;
layout(set = 0, binding = 1) uniform sampler2D highlightMask;
layout(set = 0, binding = 2) uniform sampler2D sceneDepth;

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
    float clearDepth;
} params;

const vec3 Rec709 = vec3(0.2126, 0.7152, 0.0722);
const float Gamma = 2.2;

float ReadTag(vec2 colorPixel)
{
    // 画素の中心をマスクへ写し、画像の外は端のタグを使う。
    vec2 pixel = clamp(floor(colorPixel * params.colorToMask), vec2(0.0), params.maskSize - 1.0);
    return round(texelFetch(highlightMask, ivec2(pixel), 0).r * 255.0);
}

float SobelEdge(vec2 center)
{
    // 中央の係数は両方向とも 0。タグの違う物が隣り合う境も拾う。
    // マスクと出力が同じ解像度なら、幅 W の設定で縦横の境に W 画素の帯ができる。
    // 幅 1 では隣の画素との差だけを見る。
    float radius = params.widthPx * 0.5;
    vec2 x = vec2(radius, 0.0);
    vec2 y = vec2(0.0, radius);
    float tl = ReadTag(center - x - y);
    float t  = ReadTag(center - y);
    float tr = ReadTag(center + x - y);
    float l  = ReadTag(center - x);
    float r  = ReadTag(center + x);
    float bl = ReadTag(center - x + y);
    float b  = ReadTag(center + y);
    float br = ReadTag(center + x + y);
    float gx = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl);
    float gy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
    return clamp(length(vec2(gx, gy)), 0.0, 1.0);
}

float DistanceFade(vec2 uv)
{
    // 標準 Z と逆 Z のどちらも、遠方面の深度なら空として扱う。
    float depth = textureLod(sceneDepth, uv, 0.0).r;
    if (depth == params.clearDepth)
    {
        return params.farWeight;
    }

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
    float edge = SobelEdge(center);
    if (edge == 0.0)
    {
        outColor = color;
        return;
    }

    // 上下左右の輝度を平均してから知覚の明度に直し、明るい背景では輪郭を暗くする。
    vec2 offset = (params.widthPx + 2.0) / params.colorSize;
    vec3 meanColor = 0.25 * (textureLod(toneMappedColor, fragUV - vec2(offset.x, 0.0), 0.0).rgb
                           + textureLod(toneMappedColor, fragUV + vec2(offset.x, 0.0), 0.0).rgb
                           + textureLod(toneMappedColor, fragUV - vec2(0.0, offset.y), 0.0).rgb
                           + textureLod(toneMappedColor, fragUV + vec2(0.0, offset.y), 0.0).rgb);
    float direction = Lightness(dot(meanColor, Rec709)) > 0.5 ? -1.0 : 1.0;
    float amount = params.baseAmount * edge * DistanceFade(fragUV);
    float luminance = dot(color.rgb, Rec709);
    float adjusted = clamp(Lightness(luminance) + direction * amount, 0.0, 1.0);
    float target = pow(adjusted, Gamma);
    vec3 rgb = luminance > 1e-4 ? color.rgb * (target / luminance) : vec3(target);
    outColor = vec4(rgb, color.a);
}
