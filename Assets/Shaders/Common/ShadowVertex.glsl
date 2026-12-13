layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal; // 頂点レイアウト一致のため（未使用）
#ifdef SHADOW_VERTEX_EXTRA
#define NORVES_VERTEX_EXTRA_INPUT_ONLY 1
#include "Common/VertexExtra.glsl"
#undef NORVES_VERTEX_EXTRA_INPUT_ONLY
#endif

// 1カスケードぶんの行列（ShadowMapPassのShadowPerObjectUBOに対応）。
// worldSource.x=1の描画（MegaGeometry）はインスタンスではなくworldの行列で置く。
layout(set = 0, binding = 0) uniform ShadowMVP
{
    mat4 lightView;
    mat4 lightProjection;
    mat4 world;
    vec4 worldSource;
    vec4 vertexAnimTime;
    vec4 reservedAlphaClip;
    vec4 vertexAnimMaterial0;
    vec4 vertexAnimMaterial1;
    vec4 windA;
    vec4 windB;
} shadowMVP;

#include "Common/SceneInstanceData.glsl"
#include "Common/VertexAnimation.glsl"

layout(std430, set = 0, binding = 7) readonly buffer InstanceBuffer
{
    InstanceData instances[];
};

void main()
{
    mat4 world = shadowMVP.worldSource.x > 0.5 ? shadowMVP.world
                                               : instances[gl_InstanceIndex].world;
    const vec4 instanceParams = shadowMVP.worldSource.x > 0.5 ? vec4(-1.0)
                                                              : instances[gl_InstanceIndex].shadingParams;
    const vec4 animParams = VertexAnimationParamsForFrame(instanceParams, shadowMVP.vertexAnimTime);
    const VertexAnimationMaterial material = MakeVertexAnimationMaterial(shadowMVP.vertexAnimMaterial0, shadowMVP.vertexAnimMaterial1);
    const VertexAnimationWind wind = MakeVertexAnimationWind(shadowMVP.windA, shadowMVP.windB);
    const vec3 origin = world[3].xyz;
    if (VertexAnimationIsIdentity(animParams, material, wind))
    {
        gl_Position = shadowMVP.lightProjection * shadowMVP.lightView * world * vec4(inPosition, 1.0);
    }
    else
    {
        vec4 worldPos = world * vec4(inPosition, 1.0);
#ifdef SHADOW_VERTEX_EXTRA
        VertexExtra extra = ReadVertexExtra();
        extra.tangent = HasVertexTangent(extra.tangent)
            ? vec4(mat3(world) * extra.tangent.xyz, extra.tangent.w)
            : vec4(0.0);
#endif
        worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, inPosition, animParams, material, wind, origin, shadowMVP.vertexAnimTime.x);
        gl_Position = shadowMVP.lightProjection * shadowMVP.lightView * worldPos;
    }
}
