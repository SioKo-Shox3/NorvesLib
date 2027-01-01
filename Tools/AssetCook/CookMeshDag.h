#pragma once

#include "Asset/CookedMeshFormat.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Rendering/MeshVertexExtra.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    // LOD の階層(クラスタの DAG)の焼き込みの結果の概要。ログと受入れの確認に使う。
    struct CookMeshDagStats
    {
        // 溶接と縮退した三角形の除去のあとの、入力の三角形数と頂点数
        uint32_t SourceTriangles = 0;
        uint32_t WeldedVertices = 0;
        uint32_t LODLevelCount = 0;
        uint32_t ClusterCount = 0;
        uint32_t GroupCount = 0;
        uint32_t RootClusterCount = 0;
        // 属性の継ぎ目をまたぐ統合を許して簡略化したグループの数(0 なら、すべて継ぎ目を保ったまま半分にできた)
        uint32_t PermissiveGroupCount = 0;
        // 簡略化の候補をすべて断り、元の三角形を残したグループの数
        uint32_t RejectedGroupCount = 0;
        // フォールバックの段の三角形数と、その目標(全体の 1/16 か 32K の小さい方。根の段までしか粗くできなければ超える)
        uint32_t FallbackTriangles = 0;
        uint32_t FallbackTargetTriangles = 0;
        // 根が 1 クラスタまで縮んだか(false なら、簡略化が進まなくなった段で打ち切っている)
        bool bReachedSingleRoot = false;
        // 段ごとの三角形数(段 0 から根の段まで)。簡略化がどこで進まなくなったかの確認に使う。
        Core::Container::VariableArray<uint32_t> LevelTriangles;
    };

    struct CookMeshDagResult
    {
        // SerializeCookedMeshV1 へそのまま渡せる中身(材質のテクスチャ参照だけは呼び出し側が埋める)
        Core::Asset::CookedMeshV1WriteInput Output;
        CookMeshDagStats Stats;
    };

    // 三角形リストのメッシュから、NVMESH v1 の LOD の階層を作る。
    //   1. 位置・法線・UV が同じ頂点を溶接し、縮退した三角形を除く。拡張がある場合は拡張の値も一致した頂点を溶接する。
    //   2. 128 三角形・128 頂点以下のクラスタに分ける(段 0。誤差 0)。
    //   3. 約 4 クラスタずつ隣接でグループにし、グループの境界の頂点を固定して、法線・UV を保つ簡略化で
    //      三角形を半分にし、再びクラスタに分ける。これを根まで繰り返す。
    //      グループの誤差 = メンバの誤差の最大と簡略化の誤差の大きい方(単調)、境界球 = メンバの境界球を包む球。
    //      簡略化の誤差は形のずれだけで測る(元の形の頂点から簡略化後の面までの距離。法線・UV は簡略化の選び方にだけ使う)。
    //   4. 誤差のしきい値で切ったクラスタの三角形の集まりを、フォールバックの段として持つ。
    //      三角形数の目標は min(全体 / 16, 32K)。小さなメッシュで根の段までの粗さが影・RT の形を崩すときは、
    //      fallbackMinTriangles（既定 0 = 指定なし）で目標の下限を上げて、より細かい段を選ばせる（128K で頭打ち）。
    //   5. rootMaxClusters（既定 0 = 指定なし）が 1 以上なら、根のクラスタ数がこの数以下になるまで簡略化を続ける
    //      （三角形が減らない段で打ち切る既定の判定を緩める）。遠景で根の段だけが選ばれる大量配置の資産のための指定。
    //   6. rootMinTriangles（既定 0 = 指定なし）が 1 以上なら、三角形数がこの数以下になった段を根にする。
    //      ラスタの段がフォールバックの段(影・RT が使う)より粗くならないので、両者の面のずれによる自己遮蔽が出ない。
    //   7. bLockOpenBoundary（既定 false）が真なら、メッシュの開いた外周の頂点をどの段でも動かさない。区画に分けて
    //      別々に焼いた地形のように、隣のメッシュと外周の頂点を共有するとき、段の違う区画の間に割れ目を作らない。
    //   8. vertexExtras（既定 nullptr）は頂点数（vertexCount）と同じ要素数を持つ。指定した場合は溶接の比較に拡張の頂点も含め、
    //      接線・色・UV1 の違う頂点を一つにしない。Output.VertexExtras に出力の頂点と同じ並びで写す。
    //      簡略化の選び方と誤差には拡張の値を使わない。
    //   9. bRejectTopViewFolds が真なら、真上（Y 軸方向）から見て三角形の向きが反転する簡略化を採らない。
    //      入力は高さ場のメッシュのように、真上から見た全三角形の向きがそろっていることが前提。
    //      bLockOpenBoundary と併用すると、どの段でも、段を混ぜた切り方でも、元の形の外や穴を三角形が覆わない。
    // 結果のクラスタ・インデックスは、クラスタごとに自分の頂点の範囲(最大 128 頂点)を持つ。
    [[nodiscard]] bool BakeMeshLodDag(const Core::Asset::CookedMeshVertex* vertices,
                                      size_t vertexCount,
                                      const uint32_t* indices,
                                      size_t indexCount,
                                      CookMeshDagResult& outResult,
                                      Core::Container::AnsiString& error,
                                      uint32_t fallbackMinTriangles = 0,
                                      uint32_t rootMaxClusters = 0,
                                      uint32_t rootMinTriangles = 0,
                                      bool bLockOpenBoundary = false,
                                      const Core::Rendering::MeshVertexExtra* vertexExtras = nullptr,
                                      bool bRejectTopViewFolds = false);
}
