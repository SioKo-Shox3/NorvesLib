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
    float tagValue;
} mask;

#include "Common/SceneInstanceData.glsl"

layout(std430, set = 0, binding = 7) readonly buffer InstanceBuffer
{
    InstanceData instances[];
};

void main()
{
    gl_Position = mask.projection * mask.view * instances[gl_InstanceIndex].world * vec4(inPosition, 1.0);
}
