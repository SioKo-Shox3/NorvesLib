#version 450

// 板ごとの ShaderParams をチャンネル変換行列の 1 行として使う。
// 全成分が 0 なら、従来どおりテクスチャの色とアルファを使う。
layout(set = 0, binding = 0) uniform sampler2D boardTexture;

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragUV;
layout(location = 2) flat in vec4 fragParams;
layout(location = 0) out vec4 outColor;

void main()
{
    vec4 texel = texture(boardTexture, fragUV);
    vec4 color;
    if (any(notEqual(fragParams, vec4(0.0))))
    {
        float v = dot(texel, fragParams);
        color = vec4(v, v, v, 1.0) * fragColor;
    }
    else
    {
        color = texel * fragColor;
    }
    outColor = vec4(color.rgb * color.a, color.a);
}
