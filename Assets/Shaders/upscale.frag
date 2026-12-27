#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D inputTexture;

layout(std140, set = 0, binding = 1) uniform UpscaleParams
{
    uint bHdr;
} params;

vec4 SampleCatmullRom(sampler2D tex, vec2 uv)
{
    vec2 textureSizeF = vec2(textureSize(tex, 0));
    vec2 samplePos = uv * textureSizeF;
    vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
    vec2 f = samplePos - texPos1;

    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);

    vec2 w12 = w1 + w2;
    vec2 offset12 = w2 / max(w12, vec2(1e-5));

    vec2 texPos0 = (texPos1 - 1.0) / textureSizeF;
    vec2 texPos3 = (texPos1 + 2.0) / textureSizeF;
    vec2 texPos12 = (texPos1 + offset12) / textureSizeF;

    vec4 result = vec4(0.0);
    result += texture(tex, vec2(texPos0.x, texPos0.y)) * w0.x * w0.y;
    result += texture(tex, vec2(texPos12.x, texPos0.y)) * w12.x * w0.y;
    result += texture(tex, vec2(texPos3.x, texPos0.y)) * w3.x * w0.y;

    result += texture(tex, vec2(texPos0.x, texPos12.y)) * w0.x * w12.y;
    result += texture(tex, vec2(texPos12.x, texPos12.y)) * w12.x * w12.y;
    result += texture(tex, vec2(texPos3.x, texPos12.y)) * w3.x * w12.y;

    result += texture(tex, vec2(texPos0.x, texPos3.y)) * w0.x * w3.y;
    result += texture(tex, vec2(texPos12.x, texPos3.y)) * w12.x * w3.y;
    result += texture(tex, vec2(texPos3.x, texPos3.y)) * w3.x * w3.y;

    if (params.bHdr != 0u)
    {
        // 外側の負の重みで、中心の 4 画素にない明暗が生じるのを防ぐ。
        ivec2 base = ivec2(texPos1 - 0.5);
        ivec2 last = ivec2(textureSizeF) - 1;
        ivec2 p0 = clamp(base, ivec2(0), last);
        ivec2 p1 = clamp(base + 1, ivec2(0), last);
        vec4 c00 = texelFetch(tex, p0, 0);
        vec4 c10 = texelFetch(tex, ivec2(p1.x, p0.y), 0);
        vec4 c01 = texelFetch(tex, ivec2(p0.x, p1.y), 0);
        vec4 c11 = texelFetch(tex, p1, 0);
        vec4 lower = min(min(c00, c10), min(c01, c11));
        vec4 upper = max(max(c00, c10), max(c01, c11));
        result = clamp(result, lower, upper);
    }
    return result;
}

void main()
{
    outColor = SampleCatmullRom(inputTexture, fragUV);
}
