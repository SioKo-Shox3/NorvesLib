// 毛の殻を GBuffer と撮影用 ID の再描画で同じ位置に押し出す。
// 入力 location 0/1/2 は位置・法線・UV。出力は gl_Position と GBuffer 用の location 0〜11。
// set 0 の binding 0 は頂点と毛の定数、8/9/10 は現在のパレット・頂点・前のパレット、12 は風。
// スキン済みの体を同じ頂点・パレットで殻ごとに押し出し、ファーの GBuffer へ渡す。
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inTexCoord;

layout(set = 0, binding = 12) uniform VertexAnimationWindFrame
{
    vec4 windA;
    vec4 windB;
} vertexAnimWind;

#include "Common/FurStrand.glsl"
#include "Common/VertexAnimation.glsl"

#define NORVES_SKINNED_VERTEX_BUFFERS_ONLY
#include "Common/SkinnedVertex.glsl"
#undef NORVES_SKINNED_VERTEX_BUFFERS_ONLY

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragObjectColor;
layout(location = 3) out vec4 fragEmissiveChromaticityAndLuminanceNits;
layout(location = 4) out vec2 fragTexCoord;
layout(location = 5) out vec3 fragViewDir;
layout(location = 6) out vec4 fragCurrentClip;
layout(location = 7) out vec4 fragPreviousClip;
layout(location = 8) flat out vec4 fragInstanceShadingParams;
layout(location = 9) out float fragShellHeight;
layout(location = 10) flat out uint fragShellIndex;
layout(location = 11) flat out uint fragShellCount;

#include "Common/SkinnedVertex.glsl"

// 同じ頂点のすべての殻に、押し出す前の世界位置で求めた風の力を使う。
vec3 FurWindForce(vec3 worldPos)
{
    if (vertexAnimWind.windB.w <= 0.5 || mvp.fur.occlusion.z <= 0.0)
    {
        return vec3(0.0);
    }

    vec4 windA = vertexAnimWind.windA;
    vec4 windB = vertexAnimWind.windB;
    vec3 force = WindVelocity(worldPos, mvp.vertexAnimTime.x, windA.xy, windA.z, windA.w,
                              windB.x, windB.y, windB.z) / VertexAnimationWindReferenceSpeed;
    float strength = length(force);
    if (strength > VertexAnimationMaxWindStrength)
    {
        force *= VertexAnimationMaxWindStrength / strength;
    }
    return force * mvp.fur.occlusion.z;
}

void main()
{
    SkinnedVertex skinned = SkinVertex();
    vec4 params = VertexAnimationParamsForFrame(mvp.vertexAnimInstanceParams, mvp.vertexAnimTime);
    vec4 worldPos = skinning.world * vec4(skinned.position, 1.0);
    worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, skinned.position, params, mvp.vertexAnimTime.x);
    vec3 worldNormal = mat3(skinning.worldNormal) * skinned.normal;
    vec3 baseNormal = dot(worldNormal, worldNormal) > 0.000001 ? normalize(worldNormal) : vec3(0.0);

    uint shellCount = FurShellCount();
    uint shellIndex = uint(gl_InstanceIndex);
    float shellHeight = FurShellHeight(shellIndex, shellCount);
    // 濡れによる垂れを重力の向き（Y が上）に加える。wetGeometry.w は kSag に濡れ度 W を掛けた値。
    vec3 furForce = mvp.furDrawForce.xyz + vec3(0.0, -1.0, 0.0) * mvp.fur.wetGeometry.w;
    furForce += FurWindForce(worldPos.xyz);
    vec3 shellDirection = baseNormal + furForce * shellHeight;
    shellDirection = dot(shellDirection, shellDirection) > 0.000001 ? normalize(shellDirection) : baseNormal;
    vec3 shellOffset = shellDirection * (mvp.fur.growth.x * shellHeight);
    worldPos.xyz += shellOffset;

    fragWorldPos = worldPos.xyz;
    fragNormal = baseNormal;
    fragObjectColor = vec3(1.0);
    fragInstanceShadingParams = vec4(-1.0);
    fragEmissiveChromaticityAndLuminanceNits = mvp.emissiveChromaticityAndLuminanceNits;
    fragTexCoord = inTexCoord;
    fragViewDir = normalize(mvp.cameraPosition.xyz - worldPos.xyz);
    fragCurrentClip = mvp.projection * mvp.view * worldPos;

    // 前フレームの骨と時刻で下地を動かし、現在と同じ殻の変位を足して速度へ渡す。
    vec3 previousLocalPos = SkinPreviousPosition();
    vec4 previousWorldPos = previousSkinning.world * vec4(previousLocalPos, 1.0);
    previousWorldPos.xyz = ApplyVertexAnimation(previousWorldPos.xyz, previousLocalPos, params, mvp.vertexAnimTime.y);
    previousWorldPos.xyz += shellOffset;
    fragPreviousClip = mvp.previousProjection * mvp.previousView * previousWorldPos;

    fragShellHeight = shellHeight;
    fragShellIndex = shellIndex;
    fragShellCount = shellCount;
    gl_Position = fragCurrentClip;
}
