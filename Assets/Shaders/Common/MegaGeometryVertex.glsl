// MegaGeometry の GBuffer 描画と撮影用 ID 描画で、頂点位置の計算を共有する。
// 入力は location 0〜2 の位置・法線・UV。出力は GBuffer 用の location 0〜9 または撮影用の行番号（location 0）。
// set 0 の binding 0 は描画定数、8 はインスタンス表、9 は描画情報、22 はメッシュ表。

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inTexCoord;

// 材質の区間ごとの定数（変換はインスタンスの表から引く。インスタンスごとに変わる値はここに置かない）
layout(set = 0, binding = 0) uniform MVPData
{
    mat4 view;
    mat4 projection;
    vec4 cameraPosition;
    vec4 objectColor;
    vec4 emissiveColor;  // rgb=エミッシブカラー, a=エミッシブ強度
    vec4 pomParams;      // x=heightScale, y=hasHeightMap, z=debugMode, w=debugPayloadSupported
    mat4 previousView;
    mat4 previousProjection;
    vec4 frameParams;    // x=前のカメラがあるか（1/0）, y=発光に掛けるプリエクスポージャ, z=変位の頂点の間隔（UV）, w=描画の番号がLODの段か（1/0）
    vec4 materialParams;
    vec4 vtFeedbackParams;
    vec4 terrainParams[10];
    vec4 shadingParams;
    vec4 vertexAnimTime;
} mvp;

#include "Common/VertexAnimation.glsl"

// インスタンスの表（binding 8）とメッシュの表（binding 22）。描画は変換と色味を読む。
#define MEGA_INSTANCE_BINDING 8
#define MEGA_MESH_BINDING 22
#include "Common/MegaInstanceTable.glsl"
#include "Common/LodCrossfade.glsl"

// コマンドごとの描画情報（x = インスタンスの番号, y = デバッグ表示・LODの段の payload）。
// コマンドの firstInstance が添え字（カリングが書いたコマンドの通しの位置）なので gl_InstanceIndex で引く。
layout(std430, set = 0, binding = 9) readonly buffer DrawInfoBuffer
{
    uvec2 drawInfos[];
};

#ifdef OBJECT_ID_PASS
layout(location = 0) flat out uint fragMegaSceneRow;
#else
layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragObjectColor;
layout(location = 3) out vec4 fragEmissiveColor;
layout(location = 4) out vec2 fragTexCoord;
layout(location = 5) out vec3 fragViewDir;  // ワールド空間でのカメラ方向
layout(location = 6) flat out uint fragDebugPayload;
layout(location = 7) out vec4 fragCurrentClip;
layout(location = 8) out vec4 fragPreviousClip;
layout(location = 9) flat out float fragLodCrossfade;
#endif

void main()
{
    uvec2 drawInfo = drawInfos[gl_InstanceIndex];
    const MegaInstance instance = LoadMegaInstance(drawInfo.x);
#ifndef OBJECT_ID_PASS
    fragLodCrossfade = LodCrossfadeFromTint(instance.tint);
#endif
    mat4 world = instance.world;
#ifndef OBJECT_ID_PASS
    mat4 previousWorld = instance.previousWorld;
#endif

    vec4 params = VertexAnimationParamsForFrame(vec4(-1.0), mvp.vertexAnimTime);
    vec4 worldPos = world * vec4(inPosition, 1.0);
    worldPos.xyz = ApplyVertexAnimation(worldPos.xyz, inPosition, params, mvp.vertexAnimTime.x);
#ifndef OBJECT_ID_PASS
    fragWorldPos = worldPos.xyz;

    mat3 normalMatrix = mat3(world);
    fragNormal = normalize(normalMatrix * inNormal);

    fragObjectColor = MegaTintIsWhite(instance.tint) ? mvp.objectColor.rgb : mvp.objectColor.rgb * MegaTintRgb(instance.tint);
    fragEmissiveColor = mvp.emissiveColor;
    fragTexCoord = inTexCoord;
    fragViewDir = normalize(mvp.cameraPosition.xyz - worldPos.xyz);
    fragDebugPayload = drawInfo.y;

#endif
    gl_Position = mvp.projection * mvp.view * worldPos;
#ifdef OBJECT_ID_PASS
    fragMegaSceneRow = drawInfo.x;
#else
    fragCurrentClip = gl_Position;
    vec4 previousWorldPos = previousWorld * vec4(inPosition, 1.0);
    previousWorldPos.xyz = ApplyVertexAnimation(previousWorldPos.xyz, inPosition, params, mvp.vertexAnimTime.y);
    if (VertexAnimationKind(params) == VERTEX_ANIMATION_KIND_NONE)
    {
        // 恒等のときは従来の行列の乗算順を保ち、丸めの差を出さない。
        fragPreviousClip = mvp.previousProjection * mvp.previousView * previousWorld * vec4(inPosition, 1.0);
    }
    else
    {
        fragPreviousClip = mvp.previousProjection * mvp.previousView * previousWorldPos;
    }
#endif
}
