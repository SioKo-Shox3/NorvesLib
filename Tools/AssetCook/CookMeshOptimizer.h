#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    // meshoptimizer(Library/ThirdParty/meshoptimizer)の簡略化を、クッカーの内側に閉じ込める薄い境界。
    // 頂点バッファは書き換えず、簡略化後の三角形を元の頂点番号で返す(固定した頂点の位置は動かない)。
    struct CookSimplifyParams
    {
        // 残したい索引数の目安(3 の倍数)。誤差の上限に達したらそれより多く残る。
        size_t TargetIndexCount = 0;
        // 許す誤差の上限。既定ではメッシュの大きさに対する相対値(1.0 でメッシュ全体の大きさ)。
        // bErrorAbsolute のときは頂点座標と同じ単位の絶対値として扱う。
        float TargetErrorRelative = 1.0f;
        // true なら誤差の上限と結果の誤差を絶対値で扱う(部分メッシュの簡略化で、外形に左右されないように使う)。
        bool bErrorAbsolute = false;
        // true なら、属性(UV など)の不連続をまたぐ頂点の統合も許す。継ぎ目だらけのメッシュ(UV の島が細かいスキャン資産)は、
        // 許さないと継ぎ目の頂点が動かせず、ほとんど簡略化できない。代わりに属性の食い違いが誤差に入る。
        bool bPermissive = false;
        // true なら、属性の誤差を位置の誤差の尺度に収める(属性のばらつきが大きい所で誤差が極端な値にならないように)。
        bool bClampAttributeError = false;
        // 頂点ごとの固定フラグ(0 でない頂点は消さない)。空なら固定しない。大きさは頂点数と同じ。
        Core::Container::VariableArray<uint8_t> VertexLock;
        // 頂点ごとの属性(法線・UV など)。AttributeCount 個の float を頂点の順にすき間なく並べる。空なら属性を見ない。
        // 重みは位置に対する相対の優先度(AttributeWeights は AttributeCount 個)。meshoptimizer は位置を頂点の外形の大きさで
        // 正規化し、属性には重みをそのまま掛けるので、重みは無次元(座標の単位に左右されない)。bErrorAbsolute でも同じ。
        Core::Container::VariableArray<float> Attributes;
        Core::Container::VariableArray<float> AttributeWeights;
        size_t AttributeCount = 0;
        // bPermissive でも継ぎ目を越えた統合を防ぐ頂点に印を付ける。空なら保護しない。
        Core::Container::VariableArray<uint8_t> VertexProtect;
        // 目標まで減らせないときに、小さなかけらから取り除く。
        bool bPrune = false;
    };

    struct CookSimplifyResult
    {
        Core::Container::VariableArray<uint32_t> Indices;
        // 結果の誤差。相対値はメッシュの大きさに対する比、絶対値は頂点座標と同じ単位。
        float ErrorRelative = 0.0f;
        float ErrorAbsolute = 0.0f;
    };

    // positions は float3 が連なる配列(stride はバイト数。12 以上、4 の倍数)。
    [[nodiscard]] bool SimplifyMeshTriangles(const float* positions,
                                             size_t vertexCount,
                                             size_t positionStrideBytes,
                                             const uint32_t* indices,
                                             size_t indexCount,
                                             const CookSimplifyParams& params,
                                             CookSimplifyResult& outResult,
                                             Core::Container::AnsiString& error);

    // 三角形の集合と各三角形の頂点を変えず、頂点キャッシュに合わせて並べ替える。
    [[nodiscard]] bool OptimizeVertexCacheTriangles(Core::Container::VariableArray<uint32_t>& indices,
                                                    size_t vertexCount,
                                                    Core::Container::AnsiString& error);

    // 索引を読み出し順に振り直し、新しい頂点番号から元の番号を引く表を返す。未使用の頂点は除く。
    [[nodiscard]] bool OptimizeVertexFetchRemap(Core::Container::VariableArray<uint32_t>& indices,
                                                size_t vertexCount,
                                                Core::Container::VariableArray<uint32_t>& vertexSources,
                                                Core::Container::AnsiString& error);

    // 三角形の辺のうち、位置が同じ頂点をひとつに数えたうえで 1 枚の三角形にしか属さないものの両端を 1 にした
    // フラグ(頂点数と同じ大きさ)を返す。開いたメッシュの縁を簡略化で動かさないための固定に使う。
    [[nodiscard]] Core::Container::VariableArray<uint8_t> FindBoundaryVertices(const float* positions,
                                                                               size_t vertexCount,
                                                                               size_t positionStrideBytes,
                                                                               const uint32_t* indices,
                                                                               size_t indexCount);
}
