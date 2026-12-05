// インポスターの板をカメラの右・上へ展開し、GBuffer の描画へ個体とアトラスの情報を渡す。
#version 450
#extension GL_GOOGLE_include_directive : require

layout(std140, set = 0, binding = 0) uniform ImpostorGBufferData
{
    mat4 view;
    mat4 projection;
    mat4 previousView;
    mat4 previousProjection;
    vec4 cameraPosition;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 frameParams;
    vec4 atlasParams;
} impostor;

#include "Common/SceneInstanceData.glsl"

layout(std430, set = 0, binding = 7) readonly buffer InstanceBuffer
{
    InstanceData instances[];
};

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec2 fragQuadUV;
layout(location = 2) flat out mat3 fragObjectRotation;
layout(location = 5) flat out vec3 fragObjectViewDirection;
layout(location = 6) flat out vec3 fragPreviousOriginDelta;
layout(location = 7) flat out vec2 fragSizeWorld;
layout(location = 8) flat out vec4 fragAtlasInfo;
layout(location = 9) flat out float fragCellResolution;
layout(location = 10) flat out vec3 fragTint;
layout(location = 11) flat out float fragLodCrossfade;

// CreateWorldRowVector が作る世界行列は GLSL では S·Q となり、各行に拡縮が掛かる。
// 行の長さが最長行の 1e-6 倍未満または 1e-18 未満なら、拡縮 0 とみなす。
// 拡縮 0 が 1 行なら、残る 2 行の外積で補う。
// 残る片方の拡縮だけが負の場合（例: 回転なしで (0, -1, 1)）、
// 拡縮 0 の軸まわりに 180° 回った行列と区別できないため、外積の向きを採る。
// 2 行なら元の座標軸を残る軸に対して直交化して補い、軸にそろった個体では元の座標軸に戻す。3 行なら単位行列を使う。
// 負の拡縮は正規化後も符号を残し、鏡映した形に合うセルと法線を得る。
mat3 ExtractWorldToObjectRotation(mat3 objectAxes)
{
    mat3 rotation = mat3(
        vec3(objectAxes[0][0], objectAxes[1][0], objectAxes[2][0]),
        vec3(objectAxes[0][1], objectAxes[1][1], objectAxes[2][1]),
        vec3(objectAxes[0][2], objectAxes[1][2], objectAxes[2][2]));
    vec3 rowLengths = vec3(length(rotation[0]), length(rotation[1]), length(rotation[2]));
    float maxLength = max(max(rowLengths.x, rowLengths.y), rowLengths.z);
    float threshold = max(maxLength * 1e-6, 1e-18);

    int validCount = 0;
    int validRow = 0;
    int degenerateRow = 0;
    for (int i = 0; i < 3; ++i)
    {
        if (rowLengths[i] < threshold)
        {
            degenerateRow = i;
        }
        else
        {
            rotation[i] /= rowLengths[i];
            validRow = i;
            ++validCount;
        }
    }

    if (validCount == 0)
    {
        return mat3(1.0);
    }
    if (validCount == 1)
    {
        int a = (validRow + 1) % 3;
        int b = (validRow + 2) % 3;
        vec3 axis = rotation[validRow];
        vec3 ea = vec3(0.0);
        ea[a] = 1.0;
        vec3 first = ea - dot(ea, axis) * axis;
        if (dot(first, first) < 1e-6)
        {
            vec3 eb = vec3(0.0);
            eb[b] = 1.0;
            first = eb - dot(eb, axis) * axis;
        }
        rotation[a] = normalize(first);

        vec3 second = cross(axis, rotation[a]);
        if (second[b] < 0.0)
        {
            second = -second;
        }
        rotation[b] = second;
    }
    else if (validCount == 2)
    {
        rotation[degenerateRow] = cross(rotation[(degenerateRow + 1) % 3],
                                        rotation[(degenerateRow + 2) % 3]);
    }
    return rotation;
}

void main()
{
    vec2 quad[6] = vec2[](
        vec2(0.0, 0.0),
        vec2(1.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 1.0));

    InstanceData instanceData = instances[gl_InstanceIndex];
    vec3 origin = instanceData.world[3].xyz;
    vec2 sizeWorld = instanceData.normalRows[0].xy;
    vec2 pivot = instanceData.normalRows[0].zw;
    vec2 flipFlags = instanceData.normalRows[1].xy;
    vec2 geometryUV = quad[gl_VertexIndex];
    vec2 sampleUV = quad[gl_VertexIndex];

    // 反転は板の形にだけ掛け、アトラスを読む UV は元のまま渡す。
    if (flipFlags.x > 0.5)
    {
        geometryUV.x = 1.0 - geometryUV.x;
    }
    if (flipFlags.y > 0.5)
    {
        geometryUV.y = 1.0 - geometryUV.y;
    }

    vec2 local = geometryUV - pivot;
    vec3 worldPos = origin +
                    impostor.cameraRight.xyz * (local.x * sizeWorld.x) +
                    impostor.cameraUp.xyz * (local.y * sizeWorld.y);

    mat3 worldToObject = ExtractWorldToObjectRotation(mat3(instanceData.world));

    gl_Position = impostor.projection * impostor.view * vec4(worldPos, 1.0);
    fragWorldPos = worldPos;
    fragQuadUV = sampleUV;
    fragObjectRotation = transpose(worldToObject);
    fragObjectViewDirection = worldToObject * (impostor.cameraPosition.xyz - origin);
    fragPreviousOriginDelta = instanceData.previousWorld[3].xyz - origin;
    fragSizeWorld = sizeWorld;
    fragAtlasInfo = vec4(instanceData.normalRows[2].zw, instanceData.customData.yz);
    fragCellResolution = instanceData.customData.x;
    fragTint = instanceData.objectColor.rgb;
    fragLodCrossfade = instanceData.customData.w;
}
