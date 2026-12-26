// MegaGeometry のクラスタを輪郭用のマスクに投影し、描画順の行からタグを渡す。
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

#define MEGA_INSTANCE_BINDING 3
#define MEGA_MESH_BINDING 4
#include "Common/MegaInstanceTable.glsl"
#include "Common/VertexAnimation.glsl"

layout(std430, set = 0, binding = 2) readonly buffer DrawInfoBuffer
{
    uvec2 drawInfos[];
};

layout(std430, set = 0, binding = 5) readonly buffer RowTagBuffer
{
    uint rowTags[];
};

layout(location = 0) flat out float outTagValue;

void main()
{
    uvec2 drawInfo = drawInfos[gl_InstanceIndex];
    mat4 world = LoadMegaInstance(drawInfo.x).world;

    vec4 worldPos = world * vec4(inPosition, 1.0);
    const vec4 params = VertexAnimationParamsForFrame(vec4(-1.0), mask.vertexAnimTime);
    worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, inPosition, params, mask.vertexAnimTime.x);
    gl_Position = mask.projection * mask.view * worldPos;

    // LOD の切り替え中も輪郭が途切れないように、ディザを掛けずに形をそのまま描く。
    const uint row = drawInfo.x;
    const uint tag = (rowTags[row >> 2] >> ((row & 3u) * 8u)) & 0xFFu;
    outTagValue = float(tag) / 255.0;
}
