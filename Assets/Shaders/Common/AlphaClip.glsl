// ラスタ描画と光線で使う切り抜き材質の被覆率の判定を定義する。
#ifndef NORVES_ALPHA_CLIP_GLSL
#define NORVES_ALPHA_CLIP_GLSL

// 定数は C++ の GBufferAlphaClip と同じ値に保つ。
const uint ALPHA_CLIP_MODE_NONE = 0u;
const uint ALPHA_CLIP_MODE_TEST = 1u;
const uint ALPHA_CLIP_MODE_HASH = 2u;

// C++ の GBufferAlphaHashPhaseCount と同じ値。TAA のジッタの周期。
const uint ALPHA_CLIP_HASH_PHASE_COUNT = 8u;

float AlphaClipInterleavedGradientNoise(vec2 pixel)
{
    return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// fragCoord には整数の画素位置を渡す。Hash では cutoff を使わない。
// 位相には TAA のジッタの番号を使い、同じ画素の閾値を 8 フレームで 1/8 の等間隔に並べる。
bool AlphaClipShouldDiscard(float coverage, float cutoff, uint mode, vec2 fragCoord, uint phase)
{
    if (mode == ALPHA_CLIP_MODE_NONE)
    {
        return false;
    }
    if (mode == ALPHA_CLIP_MODE_TEST)
    {
        return coverage < cutoff;
    }
    if (mode == ALPHA_CLIP_MODE_HASH)
    {
        float n = AlphaClipInterleavedGradientNoise(fragCoord);
        float threshold = fract(n + float(phase % ALPHA_CLIP_HASH_PHASE_COUNT) / float(ALPHA_CLIP_HASH_PHASE_COUNT));
        // 閾値が一様なら残存率は coverage になる。等号を含めると 0 は必ず破棄され、1 は残る。
        return coverage <= threshold;
    }
    return false;
}

// C++ の RayTracingAlphaClipTable.h と同じ値に保つ。
const uint RAY_ALPHA_CLIP_FLAG_ENABLED = 1u;
const uint RAY_ALPHA_TEXTURE_SPARSE_BIT = 0x40000000u;
const uint RAY_ALPHA_TEXTURE_INDEX_MASK = 0x3FFFFFFFu;
// 印付きの入口では include の前に NORVES_RAY_ALPHA_TEXTURE_UPDATE_AFTER_BIND を定義する。
// C++ の RayTracingAlphaTextureUpdateAfterBindCapacity と RayTracingAlphaTextureFallbackCapacity にそれぞれ一致させる。
#ifdef NORVES_RAY_ALPHA_TEXTURE_UPDATE_AFTER_BIND
const uint RAY_ALPHA_TEXTURE_CAPACITY = 16384u;
#else
const uint RAY_ALPHA_TEXTURE_CAPACITY = 1024u;
#endif
const uint RAY_ALPHA_VERTEX_MIN_STRIDE_BYTES = 32u; // 位置3・法線3・UV2
const uint RAY_ALPHA_VERTEX_UV_FLOAT_OFFSET = 6u;   // UV の float の位置

// alphaClip はテクスチャ番号と sparse の印、閾値のビット列、被覆率の乗数のビット列、有効フラグの順。
bool RayAlphaClipEnabled(uvec4 alphaClip)
{
    return (alphaClip.w & RAY_ALPHA_CLIP_FLAG_ENABLED) != 0u;
}

// 被覆率が閾値を下回る当たりを捨てて、光線を通す。
bool RayAlphaClipShouldIgnore(float albedoAlpha, uvec4 alphaClip)
{
    return RayAlphaClipEnabled(alphaClip) &&
           AlphaClipShouldDiscard(albedoAlpha * uintBitsToFloat(alphaClip.z),
                                  uintBitsToFloat(alphaClip.y), ALPHA_CLIP_MODE_TEST, vec2(0.0), 0u);
}

#endif
