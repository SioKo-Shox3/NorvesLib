// 輪郭で強調する物のタグを 255 で割った値を R8 のマスクに書く。
#version 450

layout(std140, set = 0, binding = 0) uniform HighlightMaskData
{
    mat4 view;
    mat4 projection;
    vec4 vertexAnimInstanceParams;
    vec4 vertexAnimTime;
    float tagValue;
} mask;

layout(location = 0) out vec4 outMask;

void main()
{
    outMask = vec4(mask.tagValue, 0.0, 0.0, 0.0);
}
