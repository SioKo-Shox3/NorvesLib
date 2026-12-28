// アルベドのアルファで切り抜いた交差を捨て、パストレーサーの光線を通す。
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_nonuniform_qualifier : require
#ifdef NORVES_SPARSE_RESIDENCY_SHADING
#extension GL_ARB_sparse_texture2 : require
#endif

#include "PathTracing/PathTracingCommon.glsl"
#define NORVES_PATH_HIT 1
#include "PathTracing/PathTracingScene.glsl"
#include "Common/AlphaClip.glsl"

hitAttributeEXT vec2 hitBarycentrics;

void main()
{
    uint instanceIndex = gl_InstanceCustomIndexEXT;
    if (instanceIndex >= parameters.imageState.w)
    {
        return;
    }
    PathInstance instance = instances.values[instanceIndex];
    if (!RayAlphaClipEnabled(instance.alphaClip) ||
        instance.geometry.x < RAY_ALPHA_VERTEX_MIN_STRIDE_BYTES ||
        instance.geometry.x % 4u != 0u ||
        instance.vertexAddress == uint64_t(0) || instance.indexAddress == uint64_t(0))
    {
        return;
    }

    uint textureIndex = instance.alphaClip.x & RAY_ALPHA_TEXTURE_INDEX_MASK;
    if (textureIndex >= uint(materialTextures.length()))
    {
        return;
    }

    uvec3 triangleIndices;
    if (!ReadTriangleIndices(instance, uint(gl_PrimitiveID), triangleIndices))
    {
        return;
    }
    VertexData vertices = VertexData(instance.vertexAddress);
    uint stride = instance.geometry.x / 4u;
    vec3 weights = vec3(1.0 - hitBarycentrics.x - hitBarycentrics.y,
                        hitBarycentrics.x, hitBarycentrics.y);
    vec2 uv = ReadFloat2(vertices, triangleIndices.x, stride, RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET) * weights.x +
              ReadFloat2(vertices, triangleIndices.y, stride, RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET) * weights.y +
              ReadFloat2(vertices, triangleIndices.z, stride, RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET) * weights.z;

    float alpha = NORVES_SAMPLE_PATH_TEXTURE(instance.alphaClip.x, uv, instance.virtualTextureFeedback.x).a;
    if (RayAlphaClipShouldIgnore(alpha, instance.alphaClip))
    {
        ignoreIntersectionEXT;
    }
}
