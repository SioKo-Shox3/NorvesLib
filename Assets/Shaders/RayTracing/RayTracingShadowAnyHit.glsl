// 切り抜き材質のアルベドを読み、透明な交差で方向光の影の光線を通す。
#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_nonuniform_qualifier : require
#ifdef NORVES_SPARSE_RESIDENCY_SHADING
#extension GL_ARB_sparse_texture2 : require
#endif

#include "Common/AlphaClip.glsl"
#include "Common/SparseResidencySampling.glsl"

struct RayTracingShadowInstanceData
{
    uint64_t vertexAddress;
    uint64_t indexAddress;
    uvec4 geometry; // 頂点幅、頂点数、索引数、予約の順。
    uvec4 alphaClip;
};

layout(set = 0, binding = 5, std430) readonly buffer RayTracingShadowInstances
{
    RayTracingShadowInstanceData values[];
} instances;

layout(set = 0, binding = 6) uniform sampler2D rayAlphaTextures[RAY_ALPHA_TEXTURE_CAPACITY];

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer VertexData
{
    float values[];
};

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer IndexData
{
    uint values[];
};

hitAttributeEXT vec2 hitBarycentrics;

vec2 ReadVertexUv(VertexData vertices, uint index, uint stride)
{
    uint offset = index * stride + RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET;
    return vec2(vertices.values[offset], vertices.values[offset + 1u]);
}

vec4 SampleAlbedo(uint textureFlags, uint index, vec2 uv)
{
#ifdef NORVES_SPARSE_RESIDENCY_SHADING
    if ((textureFlags & RAY_ALPHA_TEXTURE_SPARSE_BIT) != 0u)
    {
        NORVES_RETURN_SPARSE_RESIDENT_LOD(rayAlphaTextures[nonuniformEXT(index)], uv, 0.0);
    }
#endif
    return textureLod(rayAlphaTextures[nonuniformEXT(index)], uv, 0.0);
}

void main()
{
    uint instanceIndex = uint(gl_InstanceCustomIndexEXT);
    if (instanceIndex >= uint(instances.values.length()))
    {
        return;
    }

    RayTracingShadowInstanceData instance = instances.values[instanceIndex];
    uint primitive = uint(gl_PrimitiveID);
    uint vertexStride = instance.geometry.x;
    uint textureIndex = instance.alphaClip.x & RAY_ALPHA_TEXTURE_INDEX_MASK;
    if (!RayAlphaClipEnabled(instance.alphaClip) ||
        instance.vertexAddress == 0ul || instance.indexAddress == 0ul ||
        vertexStride < RAY_ALPHA_VERTEX_MIN_STRIDE_BYTES || vertexStride % 4u != 0u ||
        primitive >= instance.geometry.z / 3u ||
        textureIndex >= uint(rayAlphaTextures.length()))
    {
        return;
    }

    IndexData indices = IndexData(instance.indexAddress);
    uint firstIndex = primitive * 3u;
    uvec3 triangle = uvec3(indices.values[firstIndex], indices.values[firstIndex + 1u],
                           indices.values[firstIndex + 2u]);
    if (any(greaterThanEqual(triangle, uvec3(instance.geometry.y))))
    {
        return;
    }

    VertexData vertices = VertexData(instance.vertexAddress);
    uint stride = vertexStride / 4u;
    vec2 uv = ReadVertexUv(vertices, triangle.x, stride) * (1.0 - hitBarycentrics.x - hitBarycentrics.y) +
              ReadVertexUv(vertices, triangle.y, stride) * hitBarycentrics.x +
              ReadVertexUv(vertices, triangle.z, stride) * hitBarycentrics.y;
    float albedoAlpha = SampleAlbedo(instance.alphaClip.x, textureIndex, uv).a;
    if (RayAlphaClipShouldIgnore(albedoAlpha, instance.alphaClip))
    {
        ignoreIntersectionEXT;
    }
}
