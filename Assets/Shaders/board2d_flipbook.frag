// 画面用の板に連番画像を描く。fragParams.xy は経過時間と寿命（秒）。
#version 450
#extension GL_GOOGLE_include_directive : require

#include "Common/ParticleFlipbook.glsl"

layout(set = 0, binding = 0) uniform sampler2D boardTexture;
layout(set = 0, binding = 1) uniform sampler2D motionTexture;
layout(std140, set = 0, binding = 2) uniform GpuParticleFlipbookParams
{
    ParticleFlipbookParams params;
};

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragUV;
layout(location = 2) flat in vec4 fragParams;
layout(location = 0) out vec4 outColor;

void main()
{
    // board2d.vert では反転のない板の上端が UV の y = 1 なので、コマの先頭行（y = 0）に合わせる。
    vec2 cellUV = vec2(fragUV.x, 1.0 - fragUV.y);
    vec4 sampled = ParticleFlipbookSample(boardTexture, motionTexture, params, cellUV,
                                          dFdx(cellUV), dFdy(cellUV), fragParams.x, fragParams.y);
    vec4 color = ParticleFlipbookShade(params, sampled, vec3(0.0, 0.0, 1.0), params.ambientRadianceIbl.rgb) * fragColor;
    outColor = vec4(color.rgb * color.a, color.a);
}
