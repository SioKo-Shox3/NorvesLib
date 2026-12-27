// 表示用の線形 Rec.709 と Rec.2020 の変換、HDR の輝度圧縮と出力符号化。
// 提示時の符号化の参照式は Rendering/ColorSpaceMath.h にある。

#ifndef NORVES_COLOR_SPACE_GLSL
#define NORVES_COLOR_SPACE_GLSL

// ITU-R BT.2087 の変換行列。各行は出力の R、G、B に対応する。
const vec3 kRec709ToRec2020[3] = vec3[3](
    vec3(0.6274040, 0.3292820, 0.0433136),
    vec3(0.0690970, 0.9195400, 0.0113612),
    vec3(0.0163916, 0.0880132, 0.8955950));

const float kPqM1 = 2610.0 / 16384.0;
const float kPqM2 = 2523.0 / 4096.0 * 128.0;
const float kPqC1 = 3424.0 / 4096.0;
const float kPqC2 = 2413.0 / 4096.0 * 32.0;
const float kPqC3 = 2392.0 / 4096.0 * 32.0;
const float kPqMaxNits = 10000.0;
const float kScRgbWhiteNits = 80.0;

vec3 Rec709ToRec2020(vec3 rgb)
{
    return vec3(dot(kRec709ToRec2020[0], rgb),
                dot(kRec709ToRec2020[1], rgb),
                dot(kRec709ToRec2020[2], rgb));
}

// 上の行列の逆行列。Rec.709 の色域外を表す負の成分を残す。
vec3 Rec2020ToRec709(vec3 rgb)
{
    return vec3(dot(vec3( 1.6604902958, -0.5876391058, -0.0728515982), rgb),
                dot(vec3(-0.1245499701,  1.1328999220, -0.0083479642), rgb),
                dot(vec3(-0.0181511189, -0.1005787239,  1.1187298782), rgb));
}

// ST 2084 の逆 EOTF。線形値 1.0 は 10000 nit に対応する。
vec3 PqOetf(vec3 linear)
{
    vec3 y = pow(clamp(linear, 0.0, 1.0), vec3(kPqM1));
    return pow((kPqC1 + kPqC2 * y) / (1.0 + kPqC3 * y), vec3(kPqM2));
}

// ST 2084 の EOTF。戻り値の 1.0 は 10000 nit。
float PqEotf(float encoded)
{
    float y = pow(clamp(encoded, 0.0, 1.0), 1.0 / kPqM2);
    return pow(max(y - kPqC1, 0.0) / (kPqC2 - kPqC3 * y), 1.0 / kPqM1);
}

// BT.2390 の EETF。Rec.2020 の最大成分で倍率を決め、線形 Rec.709 の全成分に同じ倍率を掛ける。
vec3 ApplyHdrEetf(vec3 rgb, float paperWhiteNits, float peakNits)
{
    vec3 rec2020 = Rec709ToRec2020(rgb);
    float m = max(rec2020.r, max(rec2020.g, rec2020.b)) * paperWhiteNits;
    if (m <= 0.0)
    {
        return rgb;
    }
    // 色補正で元のピークを超えても補間曲線を外挿しない。
    if (m >= 1000.0)
    {
        return rgb * (peakNits / m);
    }

    vec3 pq = PqOetf(vec3(m, peakNits, 1000.0) / kPqMaxNits);
    float e = pq.x / pq.z;
    float l = pq.y / pq.z;
    float ks = 1.5 * l - 0.5;
    if (e <= ks || ks >= 1.0)
    {
        return rgb;
    }

    float t = min((e - ks) / (1.0 - ks), 1.0);
    float t2 = t * t;
    float t3 = t2 * t;
    float compressed = (2.0 * t3 - 3.0 * t2 + 1.0) * ks
                     + (t3 - 2.0 * t2 + t) * (1.0 - ks)
                     + (-2.0 * t3 + 3.0 * t2) * l;
    float mappedNits = min(PqEotf(compressed * pq.z) * kPqMaxNits, peakNits);
    return rgb * (mappedNits / m);
}

// scRGB は Rec.709 の原色を保ち、負の値や 1 を超える値もそのまま出力する。
vec3 EncodeScRgb(vec3 rgb, float paperWhiteNits)
{
    return rgb * (paperWhiteNits / kScRgbWhiteNits);
}

vec3 EncodeHdr10Pq(vec3 rgb, float paperWhiteNits, float peakNits)
{
    vec3 linear = Rec709ToRec2020(rgb) * (paperWhiteNits / kPqMaxNits);
    float peak = max(peakNits / kPqMaxNits, 0.0);
    return PqOetf(clamp(linear, 0.0, peak));
}

#endif // NORVES_COLOR_SPACE_GLSL
