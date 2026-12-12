#version 450

// ========================================
// 撮影の AOV: GBuffer の生の値と照明の結果を浮動小数の 4 枚へ書く（GBufferAovPass。--capture-aov）
//
//   出力 0（表面）: rgb = GBuffer.Albedo（照明が読むのと同じ線形のアルベド）、a = GBuffer.Material の粗さ（g）
//   出力 1（幾何）: xyz = GBuffer.Normal（ワールドの法線。正規化し直さない）、
//                   w = 深度から戻したワールドの位置のカメラの前方向への距離（視線方向の深度 m）。
//                   PFM の深度に使う。AOV の深度の書き出しは Ids.a を使う。
//   出力 2（照明）: r = 太陽の可視率（lighting.frag が Lighting.SpecularReflectance の a に書いた影の結果。n·l は掛けない）。
//                   照明の出力が無い構成（params.lighting.x = 0）は -1
//                   g = RTGI の時間の蓄積の後の出力の a（遮蔽の診断。2 × 符号 + 空の分、符号 = 生の空 + 2 × 読み飛ばしの分類。
//                   RTGI/DiffuseIndirect.comp の StoreTemporalSample）、b = 空間のフィルタの後の空の分。
//                   RTGI が無い構成（params.lighting.y = 0）は g・b とも -1
//                   a = 可視バッファの解決が書いた三角形の面の幾何の法線を八面体の 12 + 12 ビットに詰めた整数 + 1
//                   （1 + u × 4096 + v。float32 で正確に表せる 2^24 以下）。このフレームに解決が書かなかった画素
//                   （|w| が params.lighting.z と違う・ラスタの GBuffer の物）と、幾何の法線の無い構成（lighting.z = 0）は -1
//   出力 3（印）: r = 画素の三角形が地形の面なら 1、ほかの物なら 0（解決が面の法線と同じフレームに w の符号へ書いた値。負 = 地形）。
//                 このフレームに解決が書かなかった画素と、幾何の法線の無い構成は 255。
//                 g = ObjectIdExportPass が書いた物の ID（1 から詰めた 24 ビットまでの整数を浮動小数で記録）。
//                 ID の表が同じフレームに無いときと、物の無い画素では 0。
//                 b = 物の画素は 1、空は 0。
//                 a = 物の画素のデバイス深度（gbufferDepth の値）。AOV の書き出しは撮影のカメラ相対の
//                 逆ビュー射影行列でこの深度を戻し、前方向の深度とカメラからの距離を求める。
//   空の画素（照明と同じ判定: アルベドの a < 0.01）は表面 0・法線 0・深度 +∞・可視率 0・印は全成分 0
// 後処理を通さないので、書いた値がそのまま撮影の読み出しに渡る。
// ========================================

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outSurface;
layout(location = 1) out vec4 outGeometry;
layout(location = 2) out vec4 outLighting;
layout(location = 3) out vec4 outIds;

// 印の値（FrameCaptureHdrWriter の terrain_id と同じ）
const float AOV_ID_OTHER = 0.0;
const float AOV_ID_TERRAIN = 1.0;
const float AOV_ID_UNWRITTEN = 255.0;

layout(set = 0, binding = 0) uniform sampler2D gbufferAlbedo;
layout(set = 0, binding = 1) uniform sampler2D gbufferNormal;
layout(set = 0, binding = 2) uniform sampler2D gbufferMaterial;
layout(set = 0, binding = 3) uniform sampler2D gbufferDepth;

layout(std140, set = 0, binding = 4) uniform AovParams
{
    // lighting.frag の ReconstructWorldPosition と同じ逆ビュー投影
    mat4 invViewProjection;
    // xyz = カメラの位置
    vec4 cameraPosition;
    // xyz = カメラの前方向（単位ベクトル）
    vec4 cameraForward;
    // x = 1 なら lightingReflectance が照明の出力（a = 太陽の可視率）、y = 1 なら rtgiTemporal・rtgiFiltered が同じフレームの RTGI、
    // z = geometricNormal の w の絶対値がこの値の画素だけが、このフレームに解決が書いた面の法線（w が負なら地形の面。0 なら無い）
    // w = 1 なら binding 9 が同じフレームの物の ID（Capture.ObjectId）
    vec4 lighting;
} params;
layout(set = 0, binding = 5) uniform sampler2D lightingReflectance;
layout(set = 0, binding = 6) uniform sampler2D rtgiTemporal;
layout(set = 0, binding = 7) uniform sampler2D rtgiFiltered;
layout(set = 0, binding = 8) uniform sampler2D geometricNormal;
layout(set = 0, binding = 9) uniform sampler2D objectIds;

// 単位ベクトルを八面体の 12 + 12 ビットの整数に詰めて 1 を足す（読めない法線は -1）
float PackGeometricNormal(vec3 n)
{
    const float len = abs(n.x) + abs(n.y) + abs(n.z);
    if (!(len > 0.5))
    {
        return -1.0;
    }
    vec2 p = n.xy / len;
    if (n.z < 0.0)
    {
        p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    }
    const uvec2 q = uvec2(clamp(round((p * 0.5 + 0.5) * 4095.0), vec2(0.0), vec2(4095.0)));
    return float(q.x * 4096u + q.y + 1u);
}

void main()
{
    const ivec2 size = textureSize(gbufferAlbedo, 0);
    const ivec2 pixel = clamp(ivec2(fragUV * vec2(size)), ivec2(0), size - ivec2(1));
    const vec4 albedo = texelFetch(gbufferAlbedo, pixel, 0);
    if (albedo.a < 0.01)
    {
        outSurface = vec4(0.0);
        outGeometry = vec4(0.0, 0.0, 0.0, uintBitsToFloat(0x7F800000u));
        outLighting = vec4(0.0);
        outIds = vec4(AOV_ID_OTHER, 0.0, 0.0, 0.0);
        return;
    }
    const vec3 normal = texelFetch(gbufferNormal, pixel, 0).xyz;
    const float roughness = texelFetch(gbufferMaterial, pixel, 0).g;
    const float depth = texelFetch(gbufferDepth, pixel, 0).r;
    const vec2 uv = (vec2(pixel) + vec2(0.5)) / vec2(size);
    const vec4 world = params.invViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    const vec3 worldPosition = world.xyz / world.w;
    const float viewDepth = dot(worldPosition - params.cameraPosition.xyz, params.cameraForward.xyz);
    outSurface = vec4(albedo.rgb, roughness);
    outGeometry = vec4(normal, viewDepth);
    const float sunVisibility = params.lighting.x > 0.5 ? texelFetch(lightingReflectance, pixel, 0).a : -1.0;
    const bool bRTGI = params.lighting.y > 0.5;
    const float rtgiTemporalCode = bRTGI ? texelFetch(rtgiTemporal, pixel, 0).a : -1.0;
    const float rtgiFilteredSky = bRTGI ? texelFetch(rtgiFiltered, pixel, 0).a : -1.0;
    float packedGeometricNormal = -1.0;
    float terrainId = AOV_ID_UNWRITTEN;
    if (params.lighting.z > 0.5)
    {
        const vec4 geometric = texelFetch(geometricNormal, pixel, 0);
        if (abs(geometric.w) == params.lighting.z)
        {
            packedGeometricNormal = PackGeometricNormal(geometric.xyz);
            terrainId = geometric.w < 0.0 ? AOV_ID_TERRAIN : AOV_ID_OTHER;
        }
    }
    outLighting = vec4(sunVisibility, rtgiTemporalCode, rtgiFilteredSky, packedGeometricNormal);
    const float objectId = params.lighting.w > 0.5 ? texelFetch(objectIds, pixel, 0).r : 0.0;
    outIds = vec4(terrainId, objectId, 1.0, depth);
}
