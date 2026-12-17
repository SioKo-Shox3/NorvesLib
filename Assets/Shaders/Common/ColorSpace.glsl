// 表示用の線形 Rec.709 を scRGB または HDR10 に変換する。
// CPU 側の参照式は Rendering/ColorSpaceMath.h にある。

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

// ST 2084 の逆 EOTF。線形値 1.0 は 10000 nit に対応する。
vec3 PqOetf(vec3 linear)
{
    vec3 y = pow(clamp(linear, 0.0, 1.0), vec3(kPqM1));
    return pow((kPqC1 + kPqC2 * y) / (1.0 + kPqC3 * y), vec3(kPqM2));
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
