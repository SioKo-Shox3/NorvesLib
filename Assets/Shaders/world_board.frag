#version 450
#extension GL_GOOGLE_include_directive : require

#include "Common/HeightFog.glsl"
#include "Common/ParticleFlipbook.glsl"

layout(set = 0, binding = 0) uniform WorldBoardForwardData
{
    mat4 view;
    mat4 projection;
    vec4 cameraPosition;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 sceneColorParams; // x はプリエクスポージャ、y は反応マスクを出す印
    HeightFogParams heightFog; // 高さフォグ（C++ の GPUHeightFogParams。offset 192）
    LocalFogParams localFog; // 局所霧（C++ の GPULocalFogParams。offset 288）
} worldBoard;

layout(set = 0, binding = 1) uniform sampler2D boardTexture;
layout(set = 0, binding = 2) uniform sampler2D heightFogSkyRadiance; // 空の放射輝度 LUT（無ければ黒の 1×1）

layout(set = 0, binding = 3) uniform sampler2D flipbookMotionTexture;
layout(std140, set = 0, binding = 4) uniform WorldBoardFlipbookData
{
    ParticleFlipbookParams params;
} flipbook;
layout(set = 0, binding = 5) uniform sampler2D diffuseIrradianceTexture;

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragUV;
layout(location = 2) in vec3 fragWorldPos;
layout(location = 3) flat in vec4 fragShadingParams;
layout(location = 0) out vec4 outColor;

void main()
{
    // 頂点では V が増すと cameraUp 側へ進むので、上端の V=1 をコマの先頭行の V=0 にする。
    vec2 cellUV = vec2(fragUV.x, 1.0 - fragUV.y);
    vec2 cellDx = dFdx(cellUV);
    vec2 cellDy = dFdy(cellUV);
    vec4 color;
    if (ParticleFlipbookEnabled(flipbook.params))
    {
        vec4 sampled = ParticleFlipbookSample(boardTexture, flipbookMotionTexture, flipbook.params,
                                             cellUV, cellDx, cellDy, fragShadingParams.x, fragShadingParams.y);
        bool densityTemperature = flipbook.params.mode.x != kParticleFlipbookColorOpacity;
        if (worldBoard.sceneColorParams.y > 0.5)
        {
            // 密度から被覆率だけを求め、照明と霧は評価しない。
            float coverage = densityTemperature ? 1.0 - exp(-sampled.r * flipbook.params.playback.y) : sampled.a;
            outColor = vec4(1.0, 0.0, 0.0, coverage * fragColor.a);
            return;
        }
        if (densityTemperature)
        {
            vec3 toCamera = normalize(worldBoard.cameraPosition.xyz - fragWorldPos);
            vec3 ambient = ParticleFlipbookAmbientRadiance(flipbook.params, diffuseIrradianceTexture, toCamera);
            sampled = ParticleFlipbookShade(flipbook.params, sampled, toCamera, ambient);
        }
        color = sampled * fragColor;
    }
    else
    {
        color = texture(boardTexture, fragUV) * fragColor;
    }
    vec4 premultipliedColor = vec4(color.rgb * color.a * worldBoard.sceneColorParams.x, color.a);
    // One・InvSrcAlpha の事前乗算の合成なので、霧の光にも被覆率を掛ける。
    outColor = ApplyHeightFogPremultiplied(premultipliedColor,
                                           EvaluateHeightFogForward(worldBoard.heightFog, heightFogSkyRadiance, fragWorldPos));
    outColor = ApplyLocalFogPremultiplied(outColor, EvaluateLocalFogForward(worldBoard.localFog, worldBoard.heightFog, heightFogSkyRadiance, fragWorldPos));
}
