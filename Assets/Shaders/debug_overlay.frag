#version 450

#include "Common/DebugOverlayColor.glsl"

// ========================================
// 名前つきテクスチャのデバッグ表示: 描画のグラフに公開されたテクスチャ 1 枚を全画面に色にして出す
//
// DebugOverlayPass（遅延描画では Upscale の後・DebugDraw の前、パストレースでは ToneMapping の後）が fullscreen.vert と組み、
// 最後の出力の表示用の線形の色（PresentationColor。この後に表示の OETF（sRGB の符号化）が掛かる）へ上書きで描く。
//   binding 0: 選んだテクスチャ（浮動小数で標本にできる 2D）。画面の UV で最も近い texel を texelFetch で読むので、
//              線形の絞り込みができない形式（R32F 等）も読め、解像度が画面と違っても全画面に伸びる
//              符号なし整数の形式は debug_overlay_uint.frag が受け持つ
//   binding 1: params.x = 形（0 = rgb、1 = heat、2 = vector。範囲外は rgb）、y = 範囲の最小、z = 範囲の最大
//              （最小 < 最大は C++ 側が保証する）、w = 予備
// 形（t(x) = clamp((x − 最小) / (最大 − 最小), 0, 1)）:
//   NormalizeToRange は通常、最大値と最小値の差で割る。
//   この差が単精度で無限大になるときだけ、値と両端を 0.5 倍してから差を取り、割る。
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

void main()
{
    const ivec2 size = textureSize(sourceTexture, 0);
    const ivec2 pixel = clamp(ivec2(fragUV * vec2(size)), ivec2(0), max(size - ivec2(1), ivec2(0)));
    const vec4 value = texelFetch(sourceTexture, pixel, 0);

    const int mode = int(overlayParams.params.x + 0.5);
    const float rangeMin = overlayParams.params.y;
    const float rangeMax = overlayParams.params.z;

    outColor = vec4(DebugOverlayColor(value, mode, rangeMin, rangeMax), 1.0);
}
