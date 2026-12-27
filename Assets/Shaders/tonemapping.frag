#version 450

#extension GL_GOOGLE_include_directive : require
#include "Common/ColorSpace.glsl"

layout(location = 0) in vec2 fragUV;

// シーンカラー（HDR）
layout(set = 0, binding = 0) uniform sampler2D sceneColor;

// トーンマッピングパラメータ
layout(std140, set = 0, binding = 1) uniform ToneMappingParams
{
    uint operatorType;  // 0:Reinhard, 1:ACES, 2:Uncharted2, 3:Exposure, 4:ACES 2.0 SDR LUT, 5:NeutralLinear, 6:ACES 2.0 HDR LUT
    uint bBypass;
    uint filmGrainSeed;       // フィルムグレインのフレームごとのseed
    // Vignette パラメータ
    float vignetteIntensity;  // 0.0 = off, ~0.3 = subtle
    float vignetteRadius;     // 内側半径 ~0.8
    float vignetteSoftness;   // フォールオフの柔らかさ ~0.5
    float filmGrainStrength;  // フィルムグレインの強さ（sRGBの符号化値での標準偏差。0でオフ）
    uint gradingMode;         // 0: View の設定の式、1: カメラの差し替えの式（知覚的なS字コントラスト・輝度を保つ色温度）、2: カメラのポストプロセスのプロファイル（Grade・Look 2 枚・ディザ）
    // Color Grading パラメータ
    vec4 colorFilter;         // カラーフィルター (rgb * intensity in w)
    float contrast;           // コントラスト (1.0 = default)
    float saturation;         // 彩度 (1.0 = default)
    float brightness;         // 明度オフセット (0.0 = default)
    float temperature;        // 色温度シフト (-1..+1, 0=neutral)
    float contrastPivot;      // カメラの差し替えの式のコントラストの軸（表示のリニア値）
    float lookLutIntensity;   // 見た目の3D LUTの混ぜ具合（0で掛けない）
    float paperWhiteNits;                 // 出力の 1.0 と UI の白に対応する表示の基準白（nit）
    float outputPeakNits;                 // 表示のピーク以下の出力上限（nit）。HDR LUT では 1000 nit も超えない
    float gradeExposureScale;             // 露出倍率（2^ExposureBias）
    float gradeContrast;                  // log2 空間のコントラスト（1 で変えない）
    float gradeContrastPivot;             // 露出後のシーンリニアの支点（既定 0.18）
    float gradeSaturation;                // 彩度（1 で変えない）
    vec4 gradeWhiteBalanceGain;           // rgb は CPU が求めたホワイトバランスの倍率。w は未使用
    vec4 gradeShadowTint;                 // rgb は暗部に掛ける色。w は未使用
    vec4 gradeHighlightTint;              // rgb は明部に掛ける色。w は未使用
    float gradeShadowLiftFloor;           // 黒の持ち上げ先（CPU が Amount · Pivot · 2^-RangeEV を入れる。0 で無効）
    float gradeHighlightRolloffStart;     // ハイライトの肩が始まるシーンリニアの輝度
    float gradeHighlightRolloffStrength;  // ハイライトの肩の強さ（0 で無効）
    float gradeProtectedHueKeep;          // 色相の保護率（無効のときは CPU が 0 を入れる）
    float gradeProtectedHueCenterDeg;     // 保護する色相の中心角（0 度以上 360 度未満）
    float gradeProtectedHueHalfWidthDeg;  // 保護する色相の半幅（度。0 以下で無効）
    float lookLutWeightA;                 // binding 3 の LUT の重み
    float lookLutWeightB;                 // binding 4 の LUT の重み
    float ditherStrength;                 // sRGB の符号化値でのディザの振幅（0 で無効）
    uint ditherSeed;                      // フレームごとのディザのシード
    float hdrLutExposure;                 // 3D 映像の基準白に合わせて HDR LUT の入力に掛ける露出倍率
    uint bHdr;
    float filmGrainScale;                 // フィルムグレインの強さに掛ける利用者の倍率
    float contrastGain;                   // コントラストに掛ける利用者の倍率
    float colorVisionEnabled;             // 色覚の補正を掛けるとき 1.0、ほかは 0.0
    uint patternRectCount;
    // 色覚の補正行列。各行の xyz は入力 RGB に掛ける係数、w は 0。
    vec4 colorVisionRow0;
    vec4 colorVisionRow1;
    vec4 colorVisionRow2;
    vec4 patternRects[4];
    vec4 patternNits;
} params;

// ACES 2.0 の 3D LUT（SDR は線形 Rec.709、HDR は線形 Rec.2020。x=R, y=G, z=B）
layout(set = 0, binding = 2) uniform sampler3D colorLut;

// グレーディング用の見た目の3D LUT（sRGBの符号化値で引き、格子点の座標からの符号化値の差分を返す。x=R, y=G, z=B）
layout(set = 0, binding = 3) uniform sampler3D lookLut;

// プロファイルの見た目を混ぜる 2 枚目の差分 LUT（binding 3 が 1 枚目）
layout(set = 0, binding = 4) uniform sampler3D lookLutB;

layout(location = 0) out vec4 outColor;

// LUTの shaper（Scripts/BakeAcesOutputLut.py と同じ固定値）
// 入力の上限は SDR が 256、HDR が 1024。
const uint ACES20_LUT_OPERATOR = 4u;
const uint NEUTRAL_LINEAR_OPERATOR = 5u;
const uint ACES20_HDR_LUT_OPERATOR = 6u;
const uint GRADING_MODE_PROFILE = 2u;
const float GRADE_INPUT_MAX = 65504.0;
const float GRADE_COUPLED_MAX = 1e30;
const float GRADE_DISPLAY_INPUT_MAX = 1e18;
const float ACES20_LUT_SHAPER_OFFSET = 0.00390625;
const float ACES20_LUT_SHAPER_MAX = 256.0;
const float ACES20_HDR_LUT_SHAPER_MAX = 1024.0;
const float ACES20_HDR_LUT_SHAPER_SPAN = log2(ACES20_HDR_LUT_SHAPER_MAX / ACES20_LUT_SHAPER_OFFSET + 1.0);
const float ACES20_LUT_SHAPER_SPAN = log2(ACES20_LUT_SHAPER_MAX / ACES20_LUT_SHAPER_OFFSET + 1.0);

// ========================================
// トーンマッピングアルゴリズム
// ========================================

// Reinhard（シンプル版）
vec3 TonemapReinhard(vec3 color)
{
    return color / (1.0 + color);
}

// ACES Filmic（映画品質）
vec3 TonemapACES(vec3 color)
{
    float a = 2.51;
    float b = 0.03;
    float c = 2.43;
    float d = 0.59;
    float e = 0.14;
    return clamp((color * (a * color + b)) / (color * (c * color + d) + e), 0.0, 1.0);
}

// Uncharted2 ヘルパー
vec3 Uncharted2Helper(vec3 x)
{
    float A = 0.15;
    float B = 0.50;
    float C = 0.10;
    float D = 0.20;
    float E = 0.02;
    float F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

// Uncharted2（ゲームで広く使用）
vec3 TonemapUncharted2(vec3 color)
{
    float W = 11.2; // White point
    vec3 curr = Uncharted2Helper(color);
    vec3 whiteScale = 1.0 / Uncharted2Helper(vec3(W));
    return curr * whiteScale;
}

// 露出ベース（単純なクランプ）
vec3 TonemapExposure(vec3 color)
{
    return vec3(1.0) - exp(-color);
}

// 中間調まで線形で、明部だけを Khronos PBR Neutral（https://github.com/KhronosGroup/ToneMapping）と
// 同じ式で圧縮する。参照実装の足元（最も暗い成分に応じて最大 0.04 を差し引く2次の曲線）は、空の光だけの
// 影の中（日向の約2割）を日向の1割以下まで縮めるので使わず、暗部は入力の比のまま返す。最大の成分が
// 0.8 未満ならそのまま返し、それより明るい色は最大の成分を1へ漸近させ（色相を保つ）、圧縮した分だけ白へ寄せる。
vec3 TonemapNeutralLinear(vec3 color)
{
    const float startCompression = 0.8;
    const float desaturation = 0.15;
    color = max(color, vec3(0.0));
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
    {
        return color;
    }
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return mix(color, vec3(newPeak), g);
}

// ACES 2.0 SDR（ベイク3D LUTを log2 shaper の座標で三線形補間）
vec3 TonemapAces20Lut(vec3 color)
{
    vec3 clamped = clamp(color, vec3(0.0), vec3(ACES20_LUT_SHAPER_MAX));
    vec3 shaped = clamp(log2(clamped / ACES20_LUT_SHAPER_OFFSET + 1.0) / ACES20_LUT_SHAPER_SPAN, 0.0, 1.0);
    // 格子点 0 と N-1 がテクセル中心に来るよう、[0,1] を半テクセル内側へ写す
    float lutSize = float(textureSize(colorLut, 0).x);
    vec3 lutCoord = (shaped * (lutSize - 1.0) + 0.5) / lutSize;
    return textureLod(colorLut, lutCoord, 0.0).rgb;
}

// LUT の 1.0 は 100 nit。出力は表示の基準白を 1.0 とする線形 Rec.709。
vec3 TonemapAces20HdrLut(vec3 color)
{
    vec3 clamped = clamp(color * params.hdrLutExposure, vec3(0.0), vec3(ACES20_HDR_LUT_SHAPER_MAX));
    vec3 shaped = clamp(log2(clamped / ACES20_LUT_SHAPER_OFFSET + 1.0) / ACES20_HDR_LUT_SHAPER_SPAN, 0.0, 1.0);
    float lutSize = float(textureSize(colorLut, 0).x);
    vec3 lutCoord = (shaped * (lutSize - 1.0) + 0.5) / lutSize;
    vec3 rec2020 = textureLod(colorLut, lutCoord, 0.0).rgb;
    return Rec2020ToRec709(rec2020 * (100.0 / params.paperWhiteNits));
}

// ========================================
// Vignette（周辺減光）
// ========================================
float ComputeVignette(vec2 uv, float intensity, float radius, float softness)
{
    vec2 centered = uv - 0.5;
    float dist = length(centered);
    float vignette = smoothstep(radius - softness, radius, dist);
    return mix(1.0, 1.0 - vignette, intensity);
}

// ========================================
// Color Grading
// ========================================

// 色温度補正（簡易版）
vec3 ApplyTemperature(vec3 color, float temp)
{
    // temp: -1 (cool/blue) to +1 (warm/orange)
    color.r += temp * 0.1;
    color.b -= temp * 0.1;
    return clamp(color, 0.0, 1.0);
}

// コントラスト調整
vec3 ApplyContrast(vec3 color, float contrast)
{
    return clamp((color - 0.5) * contrast + 0.5, 0.0, 1.0);
}

// 彩度調整
vec3 ApplySaturation(vec3 color, float saturation)
{
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    return clamp(mix(vec3(luma), color, saturation), 0.0, 1.0);
}

// 表示の知覚的な値（2.2乗の逆）の上で、軸（表示のリニア値で指定）と0・1を動かさずに軸の周りを立てる
// S字のコントラスト。軸より下は軸へ向かう冪、上は1へ向かう冪で、0.5中心の線形のコントラストと違い、
// 暗部を黒へ切らず、明部を白へ飛ばさない。
vec3 ApplyContrastPerceptual(vec3 color, float contrast, float pivotLinear)
{
    float pivot = clamp(pow(clamp(pivotLinear, 0.0, 1.0), 1.0 / 2.2), 0.01, 0.99);
    vec3 x = pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2));
    vec3 lower = pivot * pow(x / pivot, vec3(contrast));
    vec3 upper = 1.0 - (1.0 - pivot) * pow(max(1.0 - x, 0.0) / (1.0 - pivot), vec3(contrast));
    vec3 y = mix(lower, upper, step(vec3(pivot), x));
    return pow(clamp(y, 0.0, 1.0), vec3(2.2));
}

// 輝度を保ってR・Bの倍率を変える色温度（正で暖色。1あたりR・Bを±10%）。黒は黒のまま。
vec3 ApplyWhiteBalance(vec3 color, float temp)
{
    vec3 gain = vec3(1.0 + temp * 0.1, 1.0, 1.0 - temp * 0.1);
    gain /= dot(gain, vec3(0.2126, 0.7152, 0.0722));
    return clamp(color * gain, 0.0, 1.0);
}

// HSV の色相と中心角の円周上の距離で、彩度の補正を弱める。
float ProtectedHueWeight(vec3 color)
{
    float peak = max(color.r, max(color.g, color.b));
    float chroma = peak - min(color.r, min(color.g, color.b));
    if (peak <= 0.0 || chroma <= peak * 1e-6)
    {
        return 0.0;
    }

    float hue;
    if (peak == color.r)
    {
        hue = (color.g - color.b) / chroma;
    }
    else if (peak == color.g)
    {
        hue = (color.b - color.r) / chroma + 2.0;
    }
    else
    {
        hue = (color.r - color.g) / chroma + 4.0;
    }
    float distanceDeg = abs(mod(hue * 60.0 - params.gradeProtectedHueCenterDeg + 180.0, 360.0) - 180.0);
    return params.gradeProtectedHueKeep * clamp(1.0 - distanceDeg / params.gradeProtectedHueHalfWidthDeg, 0.0, 1.0);
}

// 底が 0 の成分はべき乗を評価せず、黒のままにする。
float GradeContrastChannel(float value, float pivot, float contrast)
{
    float base = max(value, 0.0) / pivot;
    return base > 0.0 ? pivot * pow(base, contrast) : 0.0;
}

// 輝度で成分が結びつく段の前で、最大成分が 1e30 を超えるときだけ RGB の比を保って縮める。
vec3 LimitGradeColor(vec3 c)
{
    bvec3 infinite = isinf(c);
    if (any(infinite))
    {
        // 無限大の成分を符号付きの上限に写すと、有限成分の比は 0 に収束する。
        return mix(vec3(0.0), sign(c) * GRADE_COUPLED_MAX, infinite);
    }
    float m = max(max(c.r, c.g), c.b);
    if (m > GRADE_COUPLED_MAX)
    {
        c *= GRADE_COUPLED_MAX / m;
    }
    return c;
}

// 表示変換より前のシーンリニア値に、カメラの色補正を掛ける。
vec3 ApplyGrade(vec3 c)
{
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    // 入力の無限大だけを同符号の半精度最大値に置き換え、暗部の持ち上げで無限大同士を引くのを防ぐ。
    c = mix(c, sign(c) * GRADE_INPUT_MAX, isinf(c));
    c *= params.gradeExposureScale;
    c *= params.gradeWhiteBalanceGain.rgb;

    float floorValue = params.gradeShadowLiftFloor;
    if (floorValue > 0.0)
    {
        float y = dot(max(c, vec3(0.0)), luma);
        c += vec3(sqrt(y * y + floorValue * floorValue) - y);
    }

    float pivot = max(params.gradeContrastPivot, 1e-4);
    float contrast = params.gradeContrast * params.contrastGain;
    if (contrast != 1.0)
    {
        c = vec3(GradeContrastChannel(c.r, pivot, contrast),
                 GradeContrastChannel(c.g, pivot, contrast),
                 GradeContrastChannel(c.b, pivot, contrast));
    }

    float saturation = params.gradeSaturation;
    if (saturation != 1.0)
    {
        c = LimitGradeColor(c);
        if (params.gradeProtectedHueKeep > 0.0 && params.gradeProtectedHueHalfWidthDeg > 0.0)
        {
            // 保護率 0 では設定した彩度を、1 では彩度 1 を厳密に保つ。
            float w = ProtectedHueWeight(max(c, vec3(0.0)));
            saturation = saturation * (1.0 - w) + w;
        }
        float y = dot(c, luma);
        // 彩度 1 で輝度との差を取らず、暗い成分の桁落ちを防ぐ。
        c = max(vec3(y) * (1.0 - saturation) + c * saturation, vec3(0.0));
    }

    float strength = params.gradeHighlightRolloffStrength;
    if (strength > 0.0)
    {
        c = LimitGradeColor(c);
        float y = dot(c, luma);
        float start = max(params.gradeHighlightRolloffStart, 1e-4);
        if (y > start)
        {
            float excess = y - start;
            float compressed = start + excess / (1.0 + strength * excess / start);
            c *= compressed / y;
        }
    }

    float y = dot(max(c, vec3(0.0)), luma);
    float t = smoothstep(-2.0, 2.0, log2(max(y, 1e-6) / pivot));
    // 両端で色倍率をそのまま使い、小さな明部の倍率も保つ。
    vec3 tint = params.gradeShadowTint.rgb * (1.0 - t) + params.gradeHighlightTint.rgb * t;
    // 無限大だけを有限値に置き換え、色の倍率が 0 のときに NaN が生じるのを防ぐ。
    c = mix(c, sign(c) * GRADE_COUPLED_MAX, isinf(c));
    // 小さい色倍率を先に反映し、表示変換が飽和する範囲で各成分を切って二次式のあふれを防ぐ。
    return clamp(c * tint, vec3(-GRADE_DISPLAY_INPUT_MAX), vec3(GRADE_DISPLAY_INPUT_MAX));
}

// フィルムグレイン: 画素・フレームごとのseedから決まる、平均0・分散1の三角分布の雑音（PCGのhash）。
uint FilmGrainHash(uint value)
{
    uint state = value * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float FilmGrainNoise(uvec2 pixel, uint frameSeed)
{
    uint first = FilmGrainHash(pixel.x ^ FilmGrainHash(pixel.y ^ frameSeed));
    uint second = FilmGrainHash(first);
    float u0 = float(first >> 8u) * (1.0 / 16777216.0);
    float u1 = float(second >> 8u) * (1.0 / 16777216.0);
    // 2つの一様乱数の和から1を引くと平均0・分散1/6の三角分布になる
    return (u0 + u1 - 1.0) * sqrt(6.0);
}

vec3 EncodeSrgb(vec3 linearColor)
{
    vec3 low = linearColor * 12.92;
    vec3 high = 1.055 * pow(linearColor, vec3(1.0 / 2.4)) - 0.055;
    return mix(high, low, lessThanEqual(linearColor, vec3(0.0031308)));
}

vec3 DecodeSrgb(vec3 encodedColor)
{
    vec3 low = encodedColor / 12.92;
    vec3 high = pow((encodedColor + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(encodedColor, vec3(0.04045)));
}

// sRGBの符号化値へ強さ（標準偏差）の雑音を足してdisplay-linearへ戻す。表示の符号化の上で平均を変えない。
vec3 ApplyFilmGrain(vec3 displayLinear, uvec2 pixel, uint frameSeed, float strength)
{
    float noise = FilmGrainNoise(pixel, frameSeed) * strength;
    vec3 encoded = EncodeSrgb(clamp(displayLinear, vec3(0.0), vec3(1.0)));
    return DecodeSrgb(clamp(encoded + vec3(noise), vec3(0.0), vec3(1.0)));
}

// 見た目の3D LUT: 表示のリニア値をsRGBの符号化値へ写し、格子点 0 と N-1 がテクセル中心に来るよう
// 半テクセル内側の座標で三線形補間する。LUTは格子点の座標からの差分（符号化値）を持つので、
// 補間した差分を足した符号化値と元の符号化値をそれぞれリニアへ戻し、その差を入力へ足す。
// 恒等のLUTは差分がすべて0なので、補間の精度に関わらず入力をビット単位でそのまま返す。
// precise は2つの DecodeSrgb の演算の融合を揃え、差分0のときの差を厳密に0にするため。
vec3 ApplyLookLut(vec3 displayLinear, float intensity)
{
    vec3 encoded = clamp(EncodeSrgb(clamp(displayLinear, vec3(0.0), vec3(1.0))), vec3(0.0), vec3(1.0));
    float lutSize = float(textureSize(lookLut, 0).x);
    vec3 lutCoord = (encoded * (lutSize - 1.0) + 0.5) / lutSize;
    vec3 offset = textureLod(lookLut, lutCoord, 0.0).rgb;
    precise vec3 looked = DecodeSrgb(clamp(encoded + offset, vec3(0.0), vec3(1.0)));
    precise vec3 original = DecodeSrgb(encoded);
    precise vec3 delta = looked - original;
    return displayLinear + intensity * delta;
}

// nullptr の側は CPU が重み 0 を入れ、恒等の LUT として扱う。
vec3 ApplyLookLutBlend(vec3 displayLinear, float intensity, float weightA, float weightB)
{
    vec3 encoded = clamp(EncodeSrgb(clamp(displayLinear, vec3(0.0), vec3(1.0))), vec3(0.0), vec3(1.0));
    float sizeA = float(textureSize(lookLut, 0).x);
    float sizeB = float(textureSize(lookLutB, 0).x);
    vec3 coordA = (encoded * (sizeA - 1.0) + 0.5) / sizeA;
    vec3 coordB = (encoded * (sizeB - 1.0) + 0.5) / sizeB;
    vec3 offset = textureLod(lookLut, coordA, 0.0).rgb * weightA + textureLod(lookLutB, coordB, 0.0).rgb * weightB;
    precise vec3 looked = DecodeSrgb(clamp(encoded + offset, vec3(0.0), vec3(1.0)));
    precise vec3 original = DecodeSrgb(encoded);
    precise vec3 delta = looked - original;
    return displayLinear + intensity * delta;
}

float DitherNoise(uvec2 pixel, uint seed)
{
    uint first = FilmGrainHash(pixel.x ^ FilmGrainHash(pixel.y ^ seed));
    uint second = FilmGrainHash(first);
    float u0 = float(first >> 8u) * (1.0 / 16777216.0);
    float u1 = float(second >> 8u) * (1.0 / 16777216.0);
    return u0 + u1 - 1.0;
}

// 量子化の段を崩すための雑音。表示の符号化の上で平均を変えない。
vec3 ApplyDither(vec3 displayLinear, uvec2 pixel, uint seed, float strength)
{
    vec3 noise = vec3(DitherNoise(pixel, seed ^ 0x9e3779b9u),
                      DitherNoise(pixel, seed ^ 0x85ebca6bu),
                      DitherNoise(pixel, seed ^ 0xc2b2ae35u)) * strength;
    vec3 encoded = EncodeSrgb(clamp(displayLinear, vec3(0.0), vec3(1.0)));
    return DecodeSrgb(clamp(encoded + noise, vec3(0.0), vec3(1.0)));
}

void main()
{
    if (params.patternRectCount != 0u)
    {
        float nits = 0.0;
        for (uint i = 0u; i < params.patternRectCount; ++i)
        {
            vec4 rect = params.patternRects[i];
            if (all(greaterThanEqual(fragUV, rect.xy)) && all(lessThan(fragUV, rect.zw)))
            {
                nits = params.patternNits[i];
            }
        }
        outColor = vec4(vec3(nits / params.paperWhiteNits), 1.0);
        return;
    }

    if (params.bBypass != 0u)
    {
        outColor = texture(sceneColor, fragUV);
        return;
    }

    // HDRシーンカラーをサンプリング
    vec3 hdrColor = texture(sceneColor, fragUV).rgb;
    if (params.gradingMode == GRADING_MODE_PROFILE)
    {
        hdrColor = ApplyGrade(hdrColor);
    }

    // トーンマッピング適用
    vec3 mapped;
    if (params.operatorType == 0u)
    {
        mapped = TonemapReinhard(hdrColor);
    }
    else if (params.operatorType == 1u)
    {
        mapped = TonemapACES(hdrColor);
    }
    else if (params.operatorType == 2u)
    {
        mapped = TonemapUncharted2(hdrColor);
    }
    else if (params.operatorType == ACES20_LUT_OPERATOR)
    {
        mapped = TonemapAces20Lut(hdrColor);
    }
    else if (params.operatorType == ACES20_HDR_LUT_OPERATOR)
    {
        mapped = TonemapAces20HdrLut(hdrColor);
    }
    else if (params.operatorType == NEUTRAL_LINEAR_OPERATOR)
    {
        mapped = TonemapNeutralLinear(hdrColor);
    }
    else
    {
        mapped = TonemapExposure(hdrColor);
    }

    // ToneMappedColor は display-linear のまま presentation へ渡す
    vec3 result = mapped;

    // ========================================
    // カラーグレーディング（表示リニアの Rec.709 空間で適用）
    // gradingMode 2 の Look LUT A・B は ACES 2.0 の両 LUT を含む全演算子の出力に適用できる。
    // gradingMode 0・1 の従来のグレーディングは ACES 2.0 の両 LUT で省く。
    // ========================================
    if (params.gradingMode == GRADING_MODE_PROFILE)
    {
        if (params.lookLutIntensity > 0.0 && (params.lookLutWeightA + params.lookLutWeightB) > 0.0)
        {
            result = ApplyLookLutBlend(result, params.lookLutIntensity, params.lookLutWeightA, params.lookLutWeightB);
        }
    }
    else if (params.operatorType != ACES20_LUT_OPERATOR && params.operatorType != ACES20_HDR_LUT_OPERATOR)
    {
        // カラーフィルター
        result *= params.colorFilter.rgb * params.colorFilter.w;

        // 明度
        result += vec3(params.brightness);

        if (params.gradingMode == 1u)
        {
            // カメラの差し替え: 知覚的なS字のコントラスト、彩度、輝度を保つ色温度
            result = ApplyContrastPerceptual(result, params.contrast * params.contrastGain, params.contrastPivot);
            result = ApplySaturation(result, params.saturation);
            result = ApplyWhiteBalance(result, params.temperature);
        }
        else
        {
            // コントラスト
            result = ApplyContrast(result, params.contrast * params.contrastGain);

            // 彩度
            result = ApplySaturation(result, params.saturation);

            // 色温度
            result = ApplyTemperature(result, params.temperature);
        }

        // 見た目の3D LUT（グレーディングの後、ビネットの前）
        if (params.lookLutIntensity > 0.0)
        {
            result = ApplyLookLut(result, params.lookLutIntensity);
        }
    }

    // ========================================
    // Vignette（最終段で適用）
    // ========================================
    float vignette = ComputeVignette(fragUV, params.vignetteIntensity, params.vignetteRadius, params.vignetteSoftness);
    result *= vignette;

    // ========================================
    // フィルムグレイン（出力変換の後、display空間。既定はオフ）
    // ========================================
    vec3 beforeNoise = result;
    float grainStrength = params.filmGrainStrength * params.filmGrainScale;
    if (grainStrength > 0.0)
    {
        result = ApplyFilmGrain(result, uvec2(gl_FragCoord.xy), params.filmGrainSeed, grainStrength);
    }

    if (params.ditherStrength > 0.0)
    {
        result = ApplyDither(result, uvec2(gl_FragCoord.xy), params.ditherSeed, params.ditherStrength);
    }

    // sRGB の雑音処理で切り落とされた成分だけ、両方の雑音を掛ける前の値に戻す。
    if (params.bHdr != 0u && (grainStrength > 0.0 || params.ditherStrength > 0.0))
    {
        result = mix(result, beforeNoise, lessThan(beforeNoise, vec3(0.0)));
        result = mix(result, beforeNoise, greaterThan(beforeNoise, vec3(1.0)));
    }

    // 色覚の補正後も HDR では Rec.709 の色域外を表す負の成分を保つ。
    if (params.colorVisionEnabled != 0.0 && params.bHdr != 0u)
    {
        result = vec3(dot(params.colorVisionRow0.xyz, result),
                      dot(params.colorVisionRow1.xyz, result),
                      dot(params.colorVisionRow2.xyz, result));
    }
    else if (params.colorVisionEnabled != 0.0)
    {
        result = max(vec3(dot(params.colorVisionRow0.xyz, result),
                          dot(params.colorVisionRow1.xyz, result),
                          dot(params.colorVisionRow2.xyz, result)), vec3(0.0));
    }

    // 見た目の LUT や色覚の補正で HDR LUT のピークを超えることがある。
    if (params.operatorType == ACES20_HDR_LUT_OPERATOR)
    {
        result = ApplyHdrEetf(result, params.paperWhiteNits, min(params.outputPeakNits, 1000.0));
    }
    outColor = vec4(result, 1.0);
}
