layout(location = 0) in vec3 inPosition;
#ifdef SHADOW_VERTEX_EXTRA
#define NORVES_VERTEX_EXTRA_INPUT_ONLY 1
#include "Common/VertexExtra.glsl"
#undef NORVES_VERTEX_EXTRA_INPUT_ONLY
#endif

layout(set = 0, binding = 0) uniform ShadowMVP
{
    mat4 lightView;
    mat4 lightProjection;
} shadowMVP;

#include "Common/ShadowSkinning.glsl"

void main()
{
#ifdef SHADOW_VERTEX_EXTRA
    VertexExtra extra = ReadVertexExtra();
    extra.tangent = HasVertexTangent(extra.tangent)
        ? vec4(mat3(skinning.world) * ShadowSkinTangent(extra.tangent.xyz), extra.tangent.w)
        : vec4(0.0);
#endif
    vec4 worldPosition = skinning.world * vec4(ShadowSkinPosition(inPosition), 1.0);
    gl_Position = shadowMVP.lightProjection * shadowMVP.lightView * worldPosition;
}
