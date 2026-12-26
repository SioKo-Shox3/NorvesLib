// 通常のメッシュをインスタンスごとの位置に置き、輪郭用のマスクに投影する。
#version 450
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 inPosition;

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

#include "Common/SceneInstanceData.glsl"
#include "Common/VertexAnimation.glsl"

layout(std430, set = 0, binding = 7) readonly buffer InstanceBuffer
{
    InstanceData instances[];
};

layout(location = 0) flat out float outTagValue;

void main()
{
    vec4 params = VertexAnimationParamsForFrame(instances[gl_InstanceIndex].shadingParams, mask.vertexAnimTime);
    VertexAnimationMaterial material = MakeVertexAnimationMaterial(mask.vertexAnimMaterial0, mask.vertexAnimMaterial1);
    VertexAnimationWind wind = MakeVertexAnimationWind(mask.windA, mask.windB);
    vec3 origin = instances[gl_InstanceIndex].world[3].xyz;
    vec4 worldPos = instances[gl_InstanceIndex].world * vec4(inPosition, 1.0);
    worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, inPosition, params, material, wind, origin, mask.vertexAnimTime.x);
    gl_Position = mask.projection * mask.view * worldPos;
    outTagValue = mask.tagValue;
}
