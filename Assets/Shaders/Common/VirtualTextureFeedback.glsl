// VT（sparse の仮想テクスチャ）のフィードバック。材質のサンプルの箇所が、欲しいタイルの要求を GPU のバッファへ書く。
// 材質のシェーダー（gbuffer.frag・megageometry.frag・forward_transparent.frag）と、ビジビリティバッファの解決、
// パストレーシングの closest-hit と any-hit が共有する。
//
// 計算シェーダーとレイトレーシングの各段で取り込むときは、先に NORVES_VT_FEEDBACK_COMPUTE を定義する。フラグメント専用の宣言（early_fragment_tests）と
// gl_FragCoord を使う関数を除き、画素の位置を引数で渡す。
// discard で深度の書き込みを止めるフラグメントシェーダー（切り抜きなど）は、取り込み前に
// NORVES_VT_FEEDBACK_LATE_DEPTH_TESTS を定義して早期の深度テストを外す。隠れた画素も要求を書くことがある。
//
// NORVES_VT_FEEDBACK が定義されているとき（デバイスが fragmentStoresAndAtomics・shaderResourceResidency・sparse の 2D 部分常駐を有効にしたとき。
// シェーダーコンパイラが定義する）だけ、要求のバッファ（storage buffer）へ書く。定義されていないときは何もしない。
// 取り込む側のシェーダーが、この文書より前に VT_FEEDBACK_BINDING（バッファの binding）を定義する
// （VT_FEEDBACK_SET を定義しなければ set 0）。
//
// バッファの並び（C++ の VirtualTextureFeedback と同じ）:
//   [0]                             書き込もうとした件数（atomicAdd。capacity を超えた分も数える）
//   [1-3]                           予約
//   [4 .. 4 + capacity)             要求 1 件 = 1 語: テクスチャの番号 + 1（12bit）・ミップ（4bit）・y（8bit）・x（8bit）
//   [4 + capacity .. + HASH_WORDS)  重複を減らすハッシュの表（VT_FEEDBACK_HASH_WORDS 語。atomicCompSwap。フレームの先頭で 0）
//   [.. + HASH_WORDS 語 .. 末尾)    ハッシュの表の各枠の「2 件目以降の要求の件数」（同じ枠の語が既にあったときに atomicAdd。フレームの先頭で 0）。
//                                   最初の 1 件は要求の列に 1 語で残るので、タイルごとの要求した画素の数 = 要求の列の件数 + この枠の件数。
// capacity はバッファの語数からヘッダとハッシュの表と件数の表を引いて求める。
//
// 要求を書く画素は、4×4 の画素のうち、フレームごとに巡回する 1 画素（param の位相）。
// ただし、非常駐で粗いミップへ逃げた画素（bEscaped）は巡回によらず書く。

#ifdef NORVES_VT_FEEDBACK

#ifndef VT_FEEDBACK_SET
#define VT_FEEDBACK_SET 0
#endif

layout(std430, set = VT_FEEDBACK_SET, binding = VT_FEEDBACK_BINDING) buffer VirtualTextureFeedbackBuffer
{
    uint vtFeedbackWords[];
};

// フラグメントシェーダーが storage buffer へ書くと、実装によっては深度テストが後ろへ回る（早期 Z が効かなくなる）。
// NORVES_VT_FEEDBACK_LATE_DEPTH_TESTS を定義しない場合、深度テストを先に行う。
// この場合は深度を明示的に書かず、discard も深度テストの結果を変えないことを前提とし、隠れた画素は要求を書かない。
// discard で深度の書き込みを止める切り抜きなどは、この印を取り込み前に定義して早期テストを外す。
// その場合は隠れた画素も要求を書くことがある。
#if !defined(NORVES_VT_FEEDBACK_COMPUTE) && !defined(NORVES_VT_FEEDBACK_LATE_DEPTH_TESTS)
layout(early_fragment_tests) in;
#endif

const uint VT_FEEDBACK_HEADER_WORDS = 4u;
const uint VT_FEEDBACK_HASH_WORDS = 4096u;
const uint VT_FEEDBACK_HASH_PROBE_LIMIT = 8u;

#endif

// 材質の UBO のパラメータ（C++ の VirtualTextureFeedback::PackMaterialParam）を、float の UBO 要素から取り出す。
// 24bit 以下の整数は float に正確に載るので、切り捨ての変換でそのまま戻る（0.5 を足すと 2^23 以上で丸めが狂う）。
uint DecodeVirtualTextureFeedbackParam(float value)
{
    return uint(value);
}

#ifdef NORVES_VT_FEEDBACK
// この画素から要求を書けるときだけ、要求の列の容量を返す。粗いミップへ逃げた画素は巡回を待たない。
uint VirtualTextureFeedbackCapacity(uint param, bool bEscaped, uvec2 pixel)
{
    uvec2 phasePixel = pixel & uvec2(3u);
    bool bPhasePixel = (phasePixel.y * 4u + phasePixel.x) == ((param >> 8u) & 15u);
    if (!bPhasePixel && !bEscaped)
    {
        return 0u;
    }

    uint totalWords = uint(vtFeedbackWords.length());
    if (totalWords <= VT_FEEDBACK_HEADER_WORDS + 2u * VT_FEEDBACK_HASH_WORDS)
    {
        return 0u;
    }
    return totalWords - VT_FEEDBACK_HEADER_WORDS - 2u * VT_FEEDBACK_HASH_WORDS;
}

// 一様でない配列の添字は画像を参照する命令に必要なので、呼び出し側で求めたミップの大きさを使う。
void WriteVirtualTextureFeedbackTile(vec2 uv, uint param, int mip, ivec2 mipSize, uint capacity)
{
    vec2 wrappedUv = uv - floor(uv);
    uvec2 texel = min(uvec2(wrappedUv * vec2(mipSize)), uvec2(max(mipSize, ivec2(1)) - ivec2(1)));
    uvec2 tile = min(texel >> uvec2(param & 15u, (param >> 4u) & 15u), uvec2(255u));
    uint word = ((param >> 12u) << 20u) | (uint(mip) << 16u) | (tile.y << 8u) | tile.x;

    // 同じ要求は、ハッシュの表で要求の列の 1 語に減らし、2 件目以降は枠の件数へ足す（要求した画素の数を残す）。
    // 表が埋まっていて見つからないときは、重複を許して要求の列へ書く（読み戻しが重複を除く）。
    uint hashBase = VT_FEEDBACK_HEADER_WORDS + capacity;
    uint countBase = hashBase + VT_FEEDBACK_HASH_WORDS;
    uint slot = (word * 2654435761u) >> 20u;
    for (uint probe = 0u; probe < VT_FEEDBACK_HASH_PROBE_LIMIT; ++probe)
    {
        uint slotIndex = (slot + probe) & (VT_FEEDBACK_HASH_WORDS - 1u);
        uint previous = atomicCompSwap(vtFeedbackWords[hashBase + slotIndex], 0u, word);
        if (previous == word)
        {
            atomicAdd(vtFeedbackWords[countBase + slotIndex], 1u);
            return;
        }
        if (previous == 0u)
        {
            break;
        }
    }

    uint index = atomicAdd(vtFeedbackWords[0], 1u);
    if (index < capacity)
    {
        vtFeedbackWords[VT_FEEDBACK_HEADER_WORDS + index] = word;
    }
}
#endif

// 材質のテクスチャ 1 枚（tex。VT の表の番号が param に入っているテクスチャ）の uv（POM の後）から、
// 欲しいミップのタイルの要求を書く。
// param: 0 なら何もしない。描画（UBO）ごとに一様な値。
// lod: tex の欲しいミップ（uv の textureQueryLOD(tex, uv).y）。画面微分は一様でない制御フローの中では未定義で、
//      この関数の前には画素ごとに分かれる分岐・ループ・早期 return がありうるので、呼び出し側が main の一様な位置で
//      先に取って渡す（この関数の中では画面微分を使わない）。
//        下位から: タイル幅の log2（4bit）・タイル高さの log2（4bit）・フレームの巡回位相（4bit）・テクスチャの番号 + 1（12bit）
// bEscaped: このテクスチャの標本が非常駐で粗いミップへ逃げたか
// pixel: 画素の整数の位置（巡回の位相を決める。フラグメントシェーダーは uvec2(gl_FragCoord.xy)、解決は画面の画素）
// 法線・ORM・高さも、それぞれ自分の VT の表の番号を持つ param で同じ関数を呼ぶ（材質の UBO が 1 枚ごとに持つ）。
// 画面微分を使わないので、分岐・ループの後でも呼べる。
void WriteVirtualTextureFeedbackAtPixel(sampler2D tex, vec2 uv, uint param, bool bEscaped, float lod, uvec2 pixel)
{
#ifdef NORVES_VT_FEEDBACK
    if (param == 0u)
    {
        return;
    }

    uint capacity = VirtualTextureFeedbackCapacity(param, bEscaped, pixel);
    if (capacity == 0u)
    {
        return;
    }

    int mip = clamp(int(floor(lod)), 0, min(textureQueryLevels(tex) - 1, 15));
    ivec2 mipSize = textureSize(tex, mip);
    WriteVirtualTextureFeedbackTile(uv, param, mip, mipSize, capacity);
#endif
}

#ifndef NORVES_VT_FEEDBACK_COMPUTE
// フラグメントシェーダー用: 画素の位置は gl_FragCoord
void WriteVirtualTextureFeedback(sampler2D tex, vec2 uv, uint param, bool bEscaped, float lod)
{
    WriteVirtualTextureFeedbackAtPixel(tex, uv, param, bEscaped, lod, uvec2(gl_FragCoord.xy));
}
#endif

// 視差（POM）の高さのテクスチャ（heightTex。VT の表の番号が param に入っているテクスチャ）の要求を書く。
// uv は POM の前の元の uv（マーチは元の uv の近くを引くので、そのミップ・タイルを求める）。
// 高さは標本が POM のループの中にあって逃げた印を残せないので、ここで元の uv を引いて常駐を調べ、巡回の画素でなくても要求を書くか決める。
// lod は uv の textureQueryLOD(heightTex, uv).y（呼び出し側が main の先頭の一様な位置で取る。WriteVirtualTextureFeedback の lod と同じ）。
// param が 0 のときは何もしない（描画ごとに一様）。画面微分を使わないので、分岐・ループの後でも呼べる。
// pixel は WriteVirtualTextureFeedbackAtPixel と同じ。
void WriteVirtualTextureHeightFeedbackAtPixel(sampler2D heightTex, vec2 uv, uint param, float lod, uvec2 pixel)
{
#if defined(NORVES_VT_FEEDBACK) && defined(NORVES_SPARSE_RESIDENCY_SHADING)
    if (param == 0u)
    {
        return;
    }
    // 常駐は、実際に標本されるミップ（lod）の段で調べる（暗黙の勾配の sparseTextureARB は一様でない制御フローで未定義）。
    vec4 unusedColor;
    float maxLod = float(textureQueryLevels(heightTex) - 1);
    float level = clamp(floor(max(lod, 0.0)), 0.0, maxLod);
    bool bEscaped = !sparseTexelsResidentARB(sparseTextureLodARB(heightTex, uv, level, unusedColor));
    WriteVirtualTextureFeedbackAtPixel(heightTex, uv, param, bEscaped, lod, pixel);
#else
    WriteVirtualTextureFeedbackAtPixel(heightTex, uv, param, false, lod, pixel);
#endif
}

#ifndef NORVES_VT_FEEDBACK_COMPUTE
// フラグメントシェーダー用: 画素の位置は gl_FragCoord
void WriteVirtualTextureHeightFeedback(sampler2D heightTex, vec2 uv, uint param, float lod)
{
    WriteVirtualTextureHeightFeedbackAtPixel(heightTex, uv, param, lod, uvec2(gl_FragCoord.xy));
}
#endif
