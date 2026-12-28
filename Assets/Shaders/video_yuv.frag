#version 450

layout(std140, set = 0, binding = 0) uniform VideoConstants
{
    vec4 rect;
    float opacity;
    uint ptsLow;
    uint ptsHigh;
    uint padding;
} video;

layout(set = 0, binding = 1) uniform sampler2D planeY;
layout(set = 0, binding = 2) uniform sampler2D planeU;
layout(set = 0, binding = 3) uniform sampler2D planeV;

layout(location = 0) in vec4 black;
layout(location = 0) out vec4 outColor;

vec3 SrgbToLinear(vec3 color)
{
    vec3 low = color / 12.92;
    vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, step(color, vec3(0.04045)));
}

vec3 TriangularDither(uvec2 pixel)
{
    uint seed = pixel.x + pixel.y * 0x9e3779b9u + video.ptsLow * 0x85ebca6bu + video.ptsHigh * 0xc2b2ae35u;
    uvec3 bits = seed ^ uvec3(0xa511e9b3u, 0x63d83595u, 0xb5297a4du);
    bits ^= bits >> 16u;
    bits *= 0x7feb352du;
    bits ^= bits >> 15u;
    bits *= 0x846ca68bu;
    bits ^= bits >> 16u;

    // 各成分で上位と下位の一様乱数の差を取り、表示の 1 段分の三角分布にする。
    return (vec3(bits >> 16u) - vec3(bits & 0xffffu)) / (65535.0 * 255.0);
}

void main()
{
    vec2 uv = (gl_FragCoord.xy - video.rect.xy) / video.rect.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))))
    {
        outColor = vec4(black.rgb, video.opacity);
        return;
    }

    // 色差は横が左寄せ、縦が中央。奇数の幅や高さでは切り上げた実寸で正規化する。
    vec2 p = uv * vec2(textureSize(planeY, 0));
    vec2 chroma = p * 0.5 + vec2(0.25, 0.0);
    float y = textureLod(planeY, uv, 0.0).r * 65535.0;
    float u = textureLod(planeU, chroma / vec2(textureSize(planeU, 0)), 0.0).r * 65535.0;
    float v = textureLod(planeV, chroma / vec2(textureSize(planeV, 0)), 0.0).r * 65535.0;

    // BT.709 の制限レンジを戻し、sRGB の符号値にディザを加えてから線形に戻す。
    float luma = (y - 64.0) / 876.0;
    float cb = (u - 512.0) / 896.0;
    float cr = (v - 512.0) / 896.0;
    vec3 rgb = vec3(luma + 1.5748 * cr,
                    luma - 0.187324 * cb - 0.468124 * cr,
                    luma + 1.8556 * cb);
    rgb = clamp(rgb, 0.0, 1.0);
    rgb = clamp(rgb + TriangularDither(uvec2(gl_FragCoord.xy)), 0.0, 1.0);
    outColor = vec4(SrgbToLinear(rgb) * video.opacity, video.opacity);
}
