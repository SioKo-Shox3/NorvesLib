// 現在の骨の姿勢と頂点アニメーションを反映し、輪郭用のマスクに投影する。
#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;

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

#include "Common/VertexAnimation.glsl"
#include "Common/SkinnedVertex.glsl"

layout(location = 0) flat out float outTagValue;

void main()
{
    SkinnedVertex skinned = SkinVertex();
    vec4 params = VertexAnimationParamsForFrame(mask.vertexAnimInstanceParams, mask.vertexAnimTime);
    vec4 worldPos = skinning.world * vec4(skinned.position, 1.0);
    worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, skinned.position, params, mask.vertexAnimTime.x);
    gl_Position = mask.projection * mask.view * worldPos;
    outTagValue = mask.tagValue;
}
