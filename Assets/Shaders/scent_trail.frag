// トーンマップ後の色に、地面の痕跡をたどる低彩度の破線を描く。
#version 450

#include "Common/DepthConvention.glsl"

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D toneMappedColor;
layout(set = 0, binding = 1) uniform sampler2D sceneDepth;

struct TrailSegment
{
    vec4 start; // xyz はカメラ相対の始点、w は始点での累積弧長（m）。
    vec4 end;   // xyz はカメラ相対の終点、w は終点での累積弧長（m）。
};

layout(std140, set = 0, binding = 2) uniform ScentTrailParams
{
    mat4 cameraRelativeInverseViewProjection; // クリップ座標からカメラ相対の位置へ戻す行列。
    uint segmentCount;     // 配列の先頭から使う線分の数。
    float strengthAlpha;   // 嗅いだ強度と嗅ぎのフェードの積。
    float bandWidth;       // 帯の全幅（m）。
    float contrastDelta;   // 表示用の線形輝度に付ける差。
    vec3 tint;             // 輝度で正規化する前の帯の色。
    float flowSpeed;       // 正なら累積弧長が増す方向に流れる速さ（m/s）。
    float paintHeightMin;  // 痕跡を基準とする塗り範囲の下端（m）。
    float paintHeightMax;  // 同じ範囲の上端（m）。
    float gameTime;        // 破線の模様の周期で折り返したゲーム時刻（秒）。
    float padding;         // 線分配列を 16 バイト境界にそろえる。
    TrailSegment segments[64];
} params;

// 表示用の線形 RGB から Rec.709 の輝度を求める係数。
const vec3 luminanceWeights = vec3(0.2126, 0.7152, 0.0722);

// 区間番号を混ぜ、破線の長さと位置を決める 0 以上 1 未満の値を返す。
float HashUnit(uint value)
{
    uint state = value * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float(((word >> 22u) ^ word) >> 8u) / 16777216.0;
}

// 弧長を 1 m ごとに区切り、区間の両端に隙間を残して破線を流す。
float DashMask(float arcLength)
{
    float along = arcLength - params.flowSpeed * params.gameTime;
    uint cell = uint(mod(floor(along), 256.0));
    float start = mix(0.05, 0.23, HashUnit(cell));
    float end = start + mix(0.38, 0.68, HashUnit(cell ^ 0x68bc21ebu));
    float phase = fract(along);
    return smoothstep(start, start + 0.06, phase) * (1.0 - smoothstep(end - 0.06, end, phase));
}

void main()
{
    outColor = textureLod(toneMappedColor, fragUV, 0.0);
    float depth = textureLod(sceneDepth, fragUV, 0.0).r;
    if (IsBackgroundDepth(depth))
    {
        return;
    }

    vec4 point = params.cameraRelativeInverseViewProjection * vec4(fragUV * 2.0 - 1.0, depth, 1.0);
    if (point.w == 0.0)
    {
        return;
    }
    vec3 position = point.xyz / point.w;
    float radius = 0.5 * params.bandWidth;
    float nearestDistanceSq = radius * radius;
    float nearestArc = 0.0;
    float trailHeight = 0.0;
    bool insideBand = false;
    for (uint i = 0u; i < params.segmentCount; ++i)
    {
        TrailSegment segment = params.segments[i];
        vec2 delta = segment.end.xz - segment.start.xz;
        vec2 fromStart = position.xz - segment.start.xz;
        float lengthSq = dot(delta, delta);
        float t = lengthSq > 0.0 ? clamp(dot(fromStart, delta) / lengthSq, 0.0, 1.0) : 0.0;
        vec2 offset = fromStart - t * delta;
        float distanceSq = dot(offset, offset);
        if (distanceSq < nearestDistanceSq)
        {
            nearestDistanceSq = distanceSq;
            nearestArc = mix(segment.start.w, segment.end.w, t);
            trailHeight = mix(segment.start.y, segment.end.y, t);
            insideBand = true;
        }
    }
    float height = position.y - trailHeight;
    if (!insideBand || height < params.paintHeightMin || height > params.paintHeightMax)
    {
        return;
    }

    float band = 1.0 - smoothstep(radius * 0.55, radius, sqrt(nearestDistanceSq));
    float mask = band * DashMask(nearestArc) * params.strengthAlpha;
    float tintLuminance = dot(params.tint, luminanceWeights);
    if (mask <= 0.0 || tintLuminance <= 0.0)
    {
        return;
    }
    // 背景を指定の輝度差だけ明るくし、上限を超える場合は暗くする。
    float luminance = dot(outColor.rgb, luminanceWeights);
    float delta = luminance + params.contrastDelta <= 1.0 ? params.contrastDelta : -params.contrastDelta;
    float targetLuminance = clamp(luminance + delta, 0.0, 1.0);
    vec3 target = (params.tint / tintLuminance) * targetLuminance;

    // 表示域を超えた色は、同じ輝度の灰色に寄せて最大成分を 1 に収める。
    float maxChannel = max(target.r, max(target.g, target.b));
    if (maxChannel > 1.0)
    {
        float span = maxChannel - targetLuminance;
        float k = span > 0.0 ? (1.0 - targetLuminance) / span : 0.0;
        target = mix(vec3(targetLuminance), target, clamp(k, 0.0, 1.0));
    }

    // 背景から目標色へ補間し、マスクの強さに比例した輝度差を付ける。
    outColor.rgb = mix(outColor.rgb, target, clamp(mask, 0.0, 1.0));
}
