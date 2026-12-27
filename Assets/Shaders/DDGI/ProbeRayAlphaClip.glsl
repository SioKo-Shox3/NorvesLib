// DDGI の光線が非不透明な三角形に当たったとき、材質のアルファで通過するかを判定する。
#ifdef NORVES_RAY_ALPHA_CLIP
#include "Common/SparseResidencySampling.glsl"

vec4 SampleProbeRayAlphaTexture(uint textureIndex, vec2 uv)
{
    uint index = textureIndex & RAY_ALPHA_TEXTURE_INDEX_MASK;
#ifdef NORVES_SPARSE_RESIDENCY_SHADING
    if ((textureIndex & RAY_ALPHA_TEXTURE_SPARSE_BIT) != 0u)
    {
        NORVES_RETURN_SPARSE_RESIDENT_LOD(rayAlphaTextures[nonuniformEXT(index)], uv, 0.0);
    }
#endif
    return textureLod(rayAlphaTextures[nonuniformEXT(index)], uv, 0.0);
}

vec2 ReadProbeRayVertexUV(ProbeRayVertexData vertices, uint vertexIndex, uint stride)
{
    uint offset = vertexIndex * stride + RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET;
    return vec2(vertices.values[offset], vertices.values[offset + 1u]);
}

bool ProbeRayCandidateAlphaClipped(rayQueryEXT query)
{
    ProbeRayInstanceData instanceData;
    uint customIndex = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(query, false));
    if (!TryGetInstanceData(customIndex, instanceData) || !RayAlphaClipEnabled(instanceData.alphaClip))
    {
        return false;
    }

    uint strideBytes = instanceData.geometry.x;
    uint primitiveIndex = uint(rayQueryGetIntersectionPrimitiveIndexEXT(query, false));
    if (strideBytes < RAY_ALPHA_VERTEX_MIN_STRIDE_BYTES || (strideBytes & 3u) != 0u ||
        primitiveIndex >= instanceData.geometry.z / 3u)
    {
        return false;
    }

    ProbeRayIndexData indices = ProbeRayIndexData(instanceData.indexAddress);
    uint triangleOffset = primitiveIndex * 3u;
    uvec3 vertexIndices = uvec3(indices.values[triangleOffset],
                                indices.values[triangleOffset + 1u],
                                indices.values[triangleOffset + 2u]);
    if (any(greaterThanEqual(vertexIndices, uvec3(instanceData.geometry.y))))
    {
        return false;
    }

    ProbeRayVertexData vertices = ProbeRayVertexData(instanceData.vertexAddress);
    uint stride = strideBytes / 4u;
    vec2 uv0 = ReadProbeRayVertexUV(vertices, vertexIndices.x, stride);
    vec2 uv1 = ReadProbeRayVertexUV(vertices, vertexIndices.y, stride);
    vec2 uv2 = ReadProbeRayVertexUV(vertices, vertexIndices.z, stride);
    vec2 barycentrics = rayQueryGetIntersectionBarycentricsEXT(query, false);
    vec2 uv = uv0 * (1.0 - barycentrics.x - barycentrics.y) + uv1 * barycentrics.x + uv2 * barycentrics.y;
    if (any(isnan(uv)) || any(isinf(uv)))
    {
        return false;
    }

    float albedoAlpha = SampleProbeRayAlphaTexture(instanceData.alphaClip.x, uv).a;
    return RayAlphaClipShouldIgnore(albedoAlpha, instanceData.alphaClip);
}
#endif
