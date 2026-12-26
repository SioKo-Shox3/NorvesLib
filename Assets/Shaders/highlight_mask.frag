// 必要に応じてシーンの深度で遮蔽を判定し、対象のタグを R8 のマスクに書く。
#version 450
#extension GL_GOOGLE_include_directive : require

#include "Common/DepthConvention.glsl"

layout(std140, set = 0, binding = 0) uniform HighlightMaskData
{
    mat4 view;
    mat4 projection;
    vec4 vertexAnimInstanceParams;
    vec4 vertexAnimTime;
    vec4 vertexAnimMaterial0;
    vec4 vertexAnimMaterial1;
    vec4 windA;
    vec4 windB;
    float tagValue;
    float compareSceneDepth;
    vec2 jitterDirection;
} mask;

layout(set = 0, binding = 1) uniform sampler2D sceneDepth;
layout(location = 0) out vec4 outMask;

void main()
{
    float z = gl_FragCoord.z;
    float slope = fwidth(z);
    if (mask.compareSceneDepth == 1.0)
    {
        // ジッタでシーンの深度は最大半画素ずれる。ずれを挟む画素の最も奥と比べると、
        // 斜面や同じ物の中の段差でも自分の面に隠れにくい。
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        ivec2 neighbor = clamp(pixel + ivec2(mask.jitterDirection), ivec2(0), textureSize(sceneDepth, 0) - 1);
        float farthest = FarthestDepth(texelFetch(sceneDepth, pixel, 0).r,
                                       texelFetch(sceneDepth, ivec2(neighbor.x, pixel.y), 0).r);
        farthest = FarthestDepth(farthest, texelFetch(sceneDepth, ivec2(pixel.x, neighbor.y), 0).r);
        farthest = FarthestDepth(farthest, texelFetch(sceneDepth, neighbor, 0).r);
        float nearDepth = DepthTowardNear(z, slope + (1.0 - DepthAsStandard(z)) * 1e-4);
        if (IsCloserDepth(farthest, nearDepth))
        {
            discard;
        }
    }

    outMask = vec4(mask.tagValue, 0.0, 0.0, 0.0);
}
