#version 450

// ========================================
// 名前つきテクスチャのデバッグ表示: 描画のグラフに公開されたテクスチャ 1 枚を全画面に色にして出す
//
// DebugOverlayPass（SceneView の後段の束の Upscale の後・DebugDraw の前）が fullscreen.vert と組み、
// 最後の出力の表示用の線形の色（PresentationColor。この後に表示の OETF（sRGB の符号化）が掛かる）へ上書きで描く。
//   binding 0: 選んだテクスチャ（浮動小数で標本にできる 2D）。画面の UV で最も近い texel を texelFetch で読むので、
//              線形の絞り込みができない形式（R32F 等）も読め、解像度が画面と違っても全画面に伸びる
//   binding 1: params.x = 形（0 = rgb、1 = heat、2 = vector。範囲外は rgb）、y = 範囲の最小、z = 範囲の最大
//              （最小 < 最大は C++ 側が保証する）、w = 予備
// 形（t(x) = clamp((x − 最小) / (最大 − 最小), 0, 1)）:
//   rgb    : (t(r), t(g), t(b)) をそのまま表示用の線形の色として出す（符号化の変換はしない）
//   heat   : t(r) を Turbo のヒートマップ（0 = 濃い青 → 0.5 = 緑 → 1 = 暗い赤）の色にする。Turbo は sRGB で
//            定義された色なので、sRGB → 線形の変換を掛けて出す（画面に出る色が Turbo の色そのものになる）
//   vector : xy の向き atan(y, x) を色相、長さの t を明度（彩度 1）にした HSV を sRGB の色として作り、
//            sRGB → 線形の変換を掛けて出す。長さ 0 は黒
// 形が使う成分（rgb は rgb、heat は r、vector は xy）に NaN・±Inf がある画素はマゼンタにする（値の破綻を見つけるため）。
// ========================================

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;

layout(std140, set = 0, binding = 1) uniform DebugOverlayParams
{
    // x: 形（0 = rgb、1 = heat、2 = vector）、y: 範囲の最小、z: 範囲の最大、w: 予備（0）
    vec4 params;
} overlayParams;

const float kPi = 3.14159265358979;
const vec3 kInvalidColor = vec3(1.0, 0.0, 1.0);

float NormalizeToRange(float value, float rangeMin, float rangeMax)
{
    return clamp((value - rangeMin) / (rangeMax - rangeMin), 0.0, 1.0);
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

void main()
{
    const ivec2 size = textureSize(sourceTexture, 0);
    const ivec2 pixel = clamp(ivec2(fragUV * vec2(size)), ivec2(0), max(size - ivec2(1), ivec2(0)));
    const vec4 value = texelFetch(sourceTexture, pixel, 0);

    const int mode = int(overlayParams.params.x + 0.5);
    const float rangeMin = overlayParams.params.y;
    const float rangeMax = overlayParams.params.z;

    vec3 color;
    if (mode == 1)
    {
        // heat: 1 チャンネル（r）
        if (IsInvalid(value.r))
        {
            color = kInvalidColor;
        }
        else
        {
            color = SrgbToLinear(TurboColormap(NormalizeToRange(value.r, rangeMin, rangeMax)));
        }
    }
    else if (mode == 2)
    {
        // vector: 2 成分（xy）
        if (IsInvalid(value.x) || IsInvalid(value.y))
        {
            color = kInvalidColor;
        }
        else
        {
            const float len = length(value.xy);
            if (!(len >= 1e-20))
            {
                color = vec3(0.0);
            }
            else
            {
                const float hue = atan(value.y, value.x) / (2.0 * kPi) + 0.5;
                const float brightness = NormalizeToRange(len, rangeMin, rangeMax);
                color = SrgbToLinear(HsvToRgb(hue, 1.0, brightness));
            }
        }
    }
    else
    {
        // rgb（範囲外の番号も rgb として扱う）
        if (IsInvalid(value.r) || IsInvalid(value.g) || IsInvalid(value.b))
        {
            color = kInvalidColor;
        }
        else
        {
            color = vec3(NormalizeToRange(value.r, rangeMin, rangeMax),
                         NormalizeToRange(value.g, rangeMin, rangeMax),
                         NormalizeToRange(value.b, rangeMin, rangeMax));
        }
    }

    outColor = vec4(color, 1.0);
}
