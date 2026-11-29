// Wide の被写界深度。半解像度の画素中心で色と符号付き CoC を読み、近景と背景を別々に出力する。
// CoC は最寄りの画素から読み、深度の境界で近景と背景が混ざるのを防ぐ。
// 中心まで近景のぼけが届くタイルの最大半径を近景の核に使う。背景の核は中心の CoC で決め、
// 中心が近景なら、その後ろを埋めるため近景と同じ範囲を探す。
// Vogel の円板標本は位相を保ち、半径だけを正 N 角形の境界に合わせて写す。近景は散らした被覆を不透明度とし、
// 背景は中心より奥の広がりを抑えて平均する。近景の後ろでは背景の標本を等しい重みで平均する。
#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outNear;
layout(location = 1) out vec4 outFar;

layout(set = 0, binding = 0) uniform sampler2D halfColor;
layout(set = 0, binding = 1) uniform sampler2D halfCoc;
layout(set = 0, binding = 3) uniform sampler2D tileMax;

layout(std140, set = 0, binding = 2) uniform DepthOfFieldParams
{
    mat4 inverseViewProjection;
    vec4 cameraPositionAndFocusDistance;
    vec4 cameraForwardAndCocScale;
    vec4 imageSizeAndLimits;
    vec4 bokehParams;
    vec4 halfSizeAndTiles;
} params;

const float Pi = 3.14159265358979;
const float GoldenAngle = 2.39996322972865;
const float FocusBand = 1.0;           // 入力画像の画素
const float BehindSpreadSlack = 0.35;  // 半解像度の画素
const int MaxSampleCount = 96;
const int TileSize = 8;

bool IsFinite(vec4 value)
{
    return !any(isnan(value)) && !any(isinf(value));
}

// 位相 φ を保ち、半径 r を r·cos(π/N) / cos(mod(φ − 回転角, 2π/N) − π/N) に写す。
// PathTracingCamera.h の MapApertureSampleToBlades と同じ写像で、円周が各辺に対応する。
void MapToBlades(inout float radius, float phase)
{
    int bladeCount = int(params.bokehParams.x + 0.5);
    if (bladeCount < 3)
    {
        return;
    }

    float sector = 2.0 * Pi / float(bladeCount);
    float halfAngle = 0.5 * sector;
    float local = mod(phase - params.bokehParams.y, sector);
    radius *= cos(halfAngle) / cos(local - halfAngle);
}

float FindNearRadius(vec2 cPos, float maxRadiusHalf)
{
    ivec2 centerTile = ivec2(cPos) / TileSize;
    // 半径の上限と画像の端だけで範囲を決め、半径内にある近景を取りこぼさない。
    maxRadiusHalf = (isnan(maxRadiusHalf) || isinf(maxRadiusHalf)) ? 0.0 : max(maxRadiusHalf, 0.0);
    ivec2 firstTile = ivec2(0);
    ivec2 lastTile = ivec2(params.halfSizeAndTiles.zw) - 1;
    // 画像全体を覆う半径は整数に変換せず、そのまま両端まで探す。
    if (maxRadiusHalf < float(max(lastTile.x, lastTile.y) * TileSize))
    {
        int tileRange = int(ceil(maxRadiusHalf / float(TileSize)));
        firstTile = max(centerTile - tileRange, firstTile);
        lastTile = min(centerTile + tileRange, lastTile);
    }
    float nearMax = 0.0;
    for (int y = firstTile.y; y <= lastTile.y; ++y)
    {
        for (int x = firstTile.x; x <= lastTile.x; ++x)
        {
            ivec2 t = ivec2(x, y);
            float nearT = texelFetch(tileMax, t, 0).r * 0.5;
            vec2 tileMin = vec2(t * TileSize);
            vec2 closest = clamp(cPos, tileMin, tileMin + float(TileSize));
            if (!isnan(nearT) && !isinf(nearT) && distance(cPos, closest) <= nearT + 0.5)
            {
                nearMax = max(nearMax, nearT);
            }
        }
    }
    return min(nearMax, maxRadiusHalf);
}

// 写像前の半径でゲージ距離を求め、標本から中心へ向かう向きに絞りが開くように読む。
bool ReadDiskSample(vec2 cPos, float radius, int i, int n, out float g, out vec3 c, out float coc)
{
    float rho = sqrt((float(i) + 0.5) / float(n));
    float phase = float(i) * GoldenAngle;
    g = radius * rho;
    MapToBlades(rho, phase);
    vec2 offset = -radius * rho * vec2(cos(phase), -sin(phase));
    vec2 q = cPos + offset;
    vec2 uv = q / params.halfSizeAndTiles.xy;
    c = textureLod(halfColor, uv, 0.0).rgb;
    coc = texelFetch(halfCoc, clamp(ivec2(floor(q)), ivec2(0), ivec2(params.halfSizeAndTiles.xy) - 1), 0).r;
    return IsFinite(vec4(c, coc));
}

float ScatterDensity(float rs, float g)
{
    float cov = clamp(rs + 0.5 - g, 0.0, 1.0);
    float r = max(rs, 0.5);
    return cov / (r * r);
}

void main()
{
    vec2 cPos = gl_FragCoord.xy;
    vec2 halfSize = params.halfSizeAndTiles.xy;
    vec4 centerColor = textureLod(halfColor, cPos / halfSize, 0.0);
    float centerCoc = texelFetch(halfCoc, clamp(ivec2(cPos), ivec2(0), ivec2(halfSize) - 1), 0).r;
    bool centerIsNear = centerCoc < -FocusBand;
    float maxRadiusHalf = params.imageSizeAndLimits.z * 0.5;
    float rNear = FindNearRadius(cPos, maxRadiusHalf);
    float rFar = centerIsNear ? rNear : min(max(centerCoc, 0.0) * 0.5, maxRadiusHalf);
    int n = clamp(int(params.bokehParams.z + 0.5), 1, MaxSampleCount);

    vec3 nearSum = vec3(0.0);
    float nearW = 0.0;
    if (rNear >= 0.5)
    {
        float sampleArea = rNear * rNear / float(n);
        for (int i = 0; i < MaxSampleCount; ++i)
        {
            if (i >= n) break;
            float g, coc;
            vec3 c;
            if (!ReadDiskSample(cPos, rNear, i, n, g, c, coc) || coc >= -FocusBand) continue;
            float w = sampleArea * ScatterDensity(-coc * 0.5, g);
            nearSum += w * c;
            nearW += w;
        }
    }
    float a = clamp(nearW, 0.0, 1.0);
    outNear = nearW > 0.0 ? vec4(nearSum / nearW * a, a) : vec4(0.0);

    if (isnan(centerCoc) || isinf(centerCoc))
    {
        outFar = vec4(0.0);
    }
    else if (rFar < 0.5)
    {
        outFar = vec4(centerColor.rgb, 1.0);
    }
    else
    {
        vec3 farSum = vec3(0.0);
        float farW = 0.0;
        for (int i = 0; i < MaxSampleCount; ++i)
        {
            if (i >= n) break;
            float g, coc;
            vec3 c;
            if (!ReadDiskSample(cPos, rFar, i, n, g, c, coc) || coc < -FocusBand) continue;
            float w = 1.0;
            if (!centerIsNear)
            {
                float rs = max(coc, 0.0) * 0.5;
                if (coc > centerCoc)
                {
                    rs = min(rs, max(centerCoc, 0.0) * 0.5 + BehindSpreadSlack);
                }
                w = ScatterDensity(rs, g);
            }
            farSum += w * c;
            farW += w;
        }
        outFar = farW > 0.0 ? vec4(farSum / farW, 1.0) : vec4(0.0);
    }

    if (!IsFinite(outNear)) outNear = vec4(0.0);
    if (!IsFinite(outFar)) outFar = vec4(0.0);
}
