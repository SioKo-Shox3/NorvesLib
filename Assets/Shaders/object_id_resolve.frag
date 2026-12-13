// 可視バッファの記録から撮影用のオブジェクト ID を引き、location 0 の RGBA32F に ID と書き込み済みの印を出す。
// set 0 の binding 0 は VisBuffer.Id、binding 1 は描画の記録、binding 2 は種類別の連番表、binding 3 は保存した深度。
// gl_FragDepth に保存した深度を書き、最終の GBuffer 深度と一致する画素だけを通す。
#version 450
#extension GL_GOOGLE_include_directive : require

#define VIS_RECORD_TABLE_SET 0
#define VIS_RECORD_TABLE_BINDING 1
#include "Common/VisibilityBuffer.glsl"

layout(set = 0, binding = 0) uniform usampler2D visibilityIds;
layout(std430, set = 0, binding = 2) readonly buffer ObjectIdLookup
{
    uint lookup[];
};
layout(set = 0, binding = 3) uniform sampler2D visDepthSnapshot;

layout(location = 0) out vec4 outObjectId;

uint ResolveObjectId(uint visibilityId)
{
    VisibilityDrawRecord record;
    uint triangleIndex;
    if (!VisLoadRecord(visibilityId, record, triangleIndex))
    {
        return 0u;
    }

    const uint kind = VisRecordKind(record);
    if (kind < VIS_KIND_MEGA_CLUSTER || kind > VIS_KIND_SKINNED_CHUNK)
    {
        return 0u;
    }

    const uint wordCount = uint(lookup.length());
    const uint range = (kind - VIS_KIND_MEGA_CLUSTER) * 2u;
    if (range + 1u >= wordCount)
    {
        return 0u;
    }

    const uint base = lookup[range];
    const uint count = lookup[range + 1u];
    const uint index = VisRecordInstanceIndex(record);
    if (index >= count || base >= wordCount || index >= wordCount - base)
    {
        return 0u;
    }
    return lookup[base + index];
}

void main()
{
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
    gl_FragDepth = texelFetch(visDepthSnapshot, pixel, 0).r;
    const uint visibilityId = texelFetch(visibilityIds, pixel, 0).r;
    const uint id = ResolveObjectId(visibilityId);
    if (id == 0u)
    {
        discard;
    }
    outObjectId = vec4(float(id), 0.0, 0.0, 1.0);
}
