// 名前つきテクスチャのデバッグ表示に使う色の変換。
// debug_overlay.frag と debug_overlay_uint.frag がこのファイルを読み込む。
// 正規化は通常は元の差で割り、範囲の幅が単精度で無限大になるときだけ両端と値を 0.5 倍してから差を取る。

#ifndef NORVES_DEBUG_OVERLAY_COLOR_GLSL
#define NORVES_DEBUG_OVERLAY_COLOR_GLSL

const float kPi = 3.14159265358979;
const vec3 kInvalidColor = vec3(1.0, 0.0, 1.0);

float NormalizeToRange(float value, float rangeMin, float rangeMax)
{
    float den = rangeMax - rangeMin;
    float num = value - rangeMin;
    if (isinf(den))
    {
        // 範囲の幅があふれたときだけ、差を取る前に半分にする。
        const float scaledMin = rangeMin * 0.5;
        den = rangeMax * 0.5 - scaledMin;
        num = value * 0.5 - scaledMin;
    }

    if (!(den > 0.0))
    {
        return value >= rangeMax ? 1.0 : 0.0;
    }

    return clamp(num / den, 0.0, 1.0);
}

bool IsInvalid(float value)
{
    return isnan(value) || isinf(value);
}

// IEC 61966-2-1 の区分の式で sRGB の符号化値を線形へ戻す
vec3 SrgbToLinear(vec3 color)
{
    color = clamp(color, 0.0, 1.0);
    const vec3 low = color / 12.92;
    const vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

// Google の Turbo のカラーマップの多項式の近似（Ruofei Du による 6 次の多項式）。戻り値は sRGB の符号化値
vec3 TurboColormap(float x)
{
    const vec4 kRedVec4 = vec4(0.13572138, 4.61539260, -42.66032258, 132.13108234);
    const vec4 kGreenVec4 = vec4(0.09140261, 2.19418839, 4.84296658, -14.18503333);
    const vec4 kBlueVec4 = vec4(0.10667330, 12.64194608, -60.58204836, 110.36276771);
    const vec2 kRedVec2 = vec2(-152.94239396, 59.28637943);
    const vec2 kGreenVec2 = vec2(4.27729857, 2.82956604);
    const vec2 kBlueVec2 = vec2(-89.90310912, 27.34824973);

    x = clamp(x, 0.0, 1.0);
    const vec4 v4 = vec4(1.0, x, x * x, x * x * x);
    const vec2 v2 = v4.zw * v4.z;
    return clamp(vec3(dot(v4, kRedVec4) + dot(v2, kRedVec2),
                      dot(v4, kGreenVec4) + dot(v2, kGreenVec2),
                      dot(v4, kBlueVec4) + dot(v2, kBlueVec2)),
                 0.0, 1.0);
}

// HSV（色相 0〜1・彩度・明度）を sRGB の符号化値の rgb にする
vec3 HsvToRgb(float hue, float saturation, float value)
{
    const vec3 k = clamp(abs(fract(hue + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0, 0.0, 1.0);
    return value * mix(vec3(1.0), k, saturation);
}

// 標本値 value、形 mode（0 = rgb、1 = heat、2 = vector）、範囲の両端 rangeMin・rangeMax を受け取る。
// 戻り値は表示用の線形の RGB。
vec3 DebugOverlayColor(vec4 value, int mode, float rangeMin, float rangeMax)
{
    if (mode == 1)
    {
        // heat: 1 チャンネル（r）
        if (IsInvalid(value.r))
        {
            return kInvalidColor;
        }
        return SrgbToLinear(TurboColormap(NormalizeToRange(value.r, rangeMin, rangeMax)));
    }

    if (mode == 2)
    {
        // vector: 2 成分（xy）
        if (IsInvalid(value.x) || IsInvalid(value.y))
        {
            return kInvalidColor;
        }

        const float len = length(value.xy);
        if (!(len >= 1e-20))
        {
            return vec3(0.0);
        }

        const float hue = atan(value.y, value.x) / (2.0 * kPi) + 0.5;
        const float brightness = NormalizeToRange(len, rangeMin, rangeMax);
        return SrgbToLinear(HsvToRgb(hue, 1.0, brightness));
    }

    // rgb（範囲外の番号も rgb として扱う）
    if (IsInvalid(value.r) || IsInvalid(value.g) || IsInvalid(value.b))
    {
        return kInvalidColor;
    }
    return vec3(NormalizeToRange(value.r, rangeMin, rangeMax),
                NormalizeToRange(value.g, rangeMin, rangeMax),
                NormalizeToRange(value.b, rangeMin, rangeMax));
}

#endif // NORVES_DEBUG_OVERLAY_COLOR_GLSL
