// ========================================
// Mega Geometry クラスタカリングの共通部分（cluster_cull.comp・cluster_bvh_cull.comp が取り込む）
//
// 取り込む側が先に、#version・#extension（buffer_reference）・layout(local_size_x = 64) を書く。
// ここには、GPU構造体・バインディング・視錐台/法線のコーン/Hi-Z/LODの判定・描画コマンドの積み方と、
// 1つのクラスタを判定して描画コマンドを積む ProcessCluster を置く。
//
// 遮蔽の判定は2パスで行う（cullPass）:
//   1パス目: 視錐台・法線のコーン・LODの判定を通ったクラスタを、前のフレームの HZB（binding 26。契約が合うフレームだけ。
//            bPrevHiZEnabled）で判定し、隠れていなければ描く。隠れたものは描かずに2パス目へ回す。
//            前の HZB を使えないフレームは遮蔽の判定をせず、判定を通ったクラスタを全部描く（2パス目へは何も回さない）。
//   2パス目: 1パス目の深度から作ったHi-Zで、1パス目が回したものだけを遮蔽の判定にかけ、隠れていないものを描く。
//   0: 従来の1回の判定（遮蔽の判定なし。--mega-occlusion=off）。
//
// クラスタごとの「見えた」印は持たない。2パス目が1パス目と同じクラスタを判定するとき（平らな判定は2パス目も全クラスタを見る。
// BVH の経路は回した列が溢れて全部の根を見直すとき）は、1パス目が描いたかを判定し直す: 1パス目がそのクラスタまでたどり
// （bPass1Reached）、判定を通り、前の HZB に隠れていなければ1パス目が描いている。視錐台・LOD・ページの表・前の HZB は
// 1フレームの間は変わらないので、判定し直した結果は1パス目と食い違わない。
//
// LODの段の選び方は2通り（クラスタの bakedInfo.x のビットで決まる）:
//   焼き込み済みの階層（NVMESH v1）: 自分の誤差を自分の球から画面へ投影した値がしきい値以下で、
//            親のグループの誤差を親の球から投影した値がしきい値を超えるクラスタを描く。
//            同じグループのクラスタは球と誤差が同じなので同じ判断になり、どの切り方も閉じたメッシュになる。
//   それ以外（v0・実行時に構築した階層・手続きの球）: 従来の段の選び方（ShouldDrawCluster）。
// どちらも、cullData.orthoLod = 1（VSM の影。vsm_mega_cull.comp）のときは影の選び方になる: 誤差のワールドの長さを
// texel の一辺で割った大きさを lodBias（texel）と比べる。主のカメラの透視の投影は使わない。
// texel の一辺は、太陽の段（正射影）では g_OrthoTexelMeters（その段の定数）、点光源の面（g_ShadowPerspective）では
// 面の軸の向きの距離 z での 2z ÷ 段の解像度（球の最も近い点の z。ProjectBakedError が最も近い点までの距離を使うのと同じ向きで、
// 自分の球・親の球・メッシュ共通の球のそれぞれで求める。親の球は子の球を包むので、親の値は子以上のまま切り口が閉じる）。
//
// ページの常駐（焼き込み済みの階層だけ）:
//   頂点・インデックスの中身はページ（128 KiB）ごとに常駐し、ページの表（binding 11）が常駐を持つ。クラスタの記録と
//   BVH の節は常駐したままなので、非常駐のページのクラスタも判定には読める（ただし描かない）。
//   クラスタのページが非常駐なら描かない。自分の誤差では粗すぎる（もっと細かい子が欲しい）のに、子（このクラスタを
//   作ったグループ）のページが非常駐なら、穴を作らず自分を描き、子のページを要求の列（binding 12）へ積む。
//   子は1つのページに収まるので、子と親が重なって描かれることは無い。親のページが先に常駐している並びが前提。
//   ページの表は1フレームの間は変わらない（ホストが記録の前に書く）ので、2パスの間で判定が食い違わない。
//
// クラスタ配列・グループのBVHの節の配列はジオメトリの共有プールの塊の中にあり、塊が複数あっても1回の dispatch で
// 読めるよう、インスタンスごとのデバイスアドレス（buffer_reference）で引く。
//
// 可視クラスタの全体の列（binning）:
//   描くと決めたクラスタは、全パス通しの 1 本の固定容量の列（binding 23）へ積む。
//   要素は (席, クラスタの番号, 区画, 区画の中の位置)。区画は「パスの区間 × ハード/ソフト」（(sectionBase + 区間) × 2 + ソフトなら 1）で、
//   区画の数（binding 24）を積むときに数え、区画の中の位置はその数の atomicAdd の戻り値。各パスの判定の後に
//   mega_bin_prefix.comp が数えの接頭和を作るので、区画の先頭 + 区画の中の位置で、区画ごとに詰めた並びの位置が決まる。
//   列の容量を超えた要素は積まず、数え（binding 24 の先頭の語）だけ進める（溢れ）。
//   詰めた経路（既定。binCounters[BIN_RECORD_CAPACITY_WORD] が 0 でない）: 判定は列へ積むだけで、区間ごとのコマンドを書かない。
//   接頭和の後に mega_bin_scatter.comp が、詰めた並びの位置 P（記録の番号は 1 + P）で描画情報・記録用のコマンドを書き、
//   ハードの区画の要素は区間のコマンドの範囲の先頭から詰めて、ソフトの区画の要素はソフトの一覧へ P を積む。
//   1 パス目の区画は 2 パス目の区画より前に並ぶので、2 パス目の後に接頭和を作り直しても 1 パス目の P は変わらない。
//   旧の経路（--mega-binning=off）: 判定が区間ごとのコマンドを書き、列へも積む（開発ビルドは新旧を照合する）。
// ========================================

#ifndef NORVES_MEGA_GEOMETRY_CULL_GLSL
#define NORVES_MEGA_GEOMETRY_CULL_GLSL

#include "Common/HiZOcclusion.glsl"

// ========================================
// GPU構造体（MegaGeometryTypes.h・MegaGeometryPass.h と一致）
// ========================================

struct GPUClusterData
{
    vec4 boundsSphere;    // center.xyz + radius
    vec4 normalCone;      // axis.xyz + cos(halfAngle)
    uvec4 indexInfo;      // indexOffset, indexCount, vertexOffset, materialIndex
    uvec4 lodInfo;        // lodLevel, lodError(asfloat), parentStart, parentCount
    vec4 parentSphere;    // 焼き込み済みの階層: 親のグループの境界球 center.xyz + radius
    uvec4 bakedInfo;      // flags, parentError(asfloat), groupId, pageId
    uvec4 pageInfo;       // x = このクラスタを作ったグループ（もっと細かい子）のページ。最も細かい段は INVALID_PAGE_ID
                          // y = ExtraVertexBias（int として読む。MEGA_EXTRA_VERTEX_BIAS_NONE は拡張なし）
};

const uint CLUSTER_FLAG_BAKED_LOD = 1u;
const uint INVALID_GROUP_ID = 0xFFFFFFFFu;
const uint INVALID_PAGE_ID = 0xFFFFFFFFu;
const uint MEGA_EXTRA_VERTEX_BIAS_NONE = 0x80000000u;
const uint MEGA_DRAW_EXTRA_NONE = 0xFFFFFFFFu;
// ページの表の区画の値: 常駐していない（GeometryPageTable.h の PAGE_NON_RESIDENT と同じ）
const uint PAGE_NON_RESIDENT = 0xFFFFFFFFu;

// このメッシュのクラスタ配列（インスタンスの表の clusterInfo.xy のデバイスアドレスから引く）
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer ClusterArray
{
    GPUClusterData clusters[];
};

// グループの BVH の節（GPUGroupBVHNode と一致）
struct BvhNode
{
    vec4 sphere;  // 境界球 center.xyz + radius（下のクラスタの球と親の球を包む）
    uvec4 info;   // x = 親の誤差の最大(asfloat), y = 子の節の先頭 / 葉ではクラスタの先頭, z = 子の数 / クラスタの数, w = flags
};

const uint BVH_NODE_FLAG_LEAF = 1u;
// 葉の First・Count が、節の配列の直後に置いたクラスタの並べ替えの表の位置（実行時に作った BVH。
// MegaGeometryTypes.h の GPU_GROUP_BVH_NODE_FLAG_CLUSTER_ORDER と同じ）
const uint BVH_NODE_FLAG_CLUSTER_ORDER = 2u;

// このメッシュの BVH の節の配列（インスタンスの表の bvhInfo.xy のデバイスアドレスから引く）
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer BvhNodeArray
{
    BvhNode nodes[];
};

// 実行時に作った BVH のクラスタの並べ替えの表（位置 → クラスタの番号）。節の配列（bvhInfo.z 個）の直後に置く
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer BvhClusterOrderArray
{
    uint clusters[];
};

struct DrawIndexedIndirectCommand
{
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

// ========================================
// バインディング
// ========================================

// set 0, binding 0: カメラ・カリング用ユニフォーム
layout(set = 0, binding = 0) uniform CullUniforms
{
    mat4 viewMatrix;
    mat4 projectionMatrix;
    vec4 cameraPosition;     // xyz = pos, w = unused
    vec4 frustumPlanes[6];   // 6つの視錐台平面 (ax+by+cz+d=0, normal pointing inward)
    uint instanceCount;      // インスタンスの表の要素数
    uint totalGroupCount;    // 平らな判定（cluster_cull.comp）の全インスタンスのワークグループの数
    float lodBias;           // LOD選択バイアス（ピクセル単位の許容誤差）
    float screenHeight;      // スクリーン高さ（ピクセル）
    float projectionFactor;  // screenHeight / (2 * tan(fov/2))
    uint hiZWidth;           // Hi-Zの元になった深度の幅（Hi-Zのミップ0はその半分）
    uint hiZHeight;          // Hi-Zの元になった深度の高さ（Hi-Zのミップ0はその半分）
    uint hiZMipCount;        // Hi-Zミップレベル数
    uint bHiZEnabled;        // Hi-Z有効フラグ
    uint debugPayloadMode;   // 0=none, 1=clusterIndex, 2=lodLevel
    uint cullPass;           // 0=従来（遮蔽の判定なし）, 1=1パス目, 2=2パス目
    uint bStatsEnabled;      // 1なら統計（binding 6）へ数える
    uint sectionBase;        // 区間の表・カウンタのうち、このパスの先頭（1パス目は0、2パス目は区間の数）
    uint bvhDeferClusterCapacity; // 2パス目へ回したクラスタの列の容量（要素。cluster_bvh_cull.comp だけが読む）
    uint pageRequestStamp;   // この記録の印（ページの要求の重複を省く。0 にはならず、記録ごとに変わる）
    uint bvhStage;           // BVH のたどり: 節の判定の段の番号（BVH_STAGE_CLUSTERS なら葉のクラスタの判定）
    uint bvhInputBase;       // この段の入力の列の先頭（要素。段0は使わない）
    uint bvhNextBase;        // 次の段の列の先頭
    uint bvhLeafBase;        // 葉の列の先頭
    uint bvhRootCount;       // BVH を持つインスタンスの数（段0の入力の数。インスタンスの表の先頭からその数）
    uint pageRequestCapacity; // ページの要求の列の容量（0 ならこのフレームは要求を書かない）
    uint swRasterEnabled;    // 1 なら、画面上の小さいクラスタをソフトウェアラスタの一覧へ積む（ハードも描く）。2 なら積めたクラスタのハードのコマンドを空振りにする。0 なら触らない
    uint swRasterCapacity;   // パスごとのソフトの一覧の容量（クラスタ数）
    float swRasterMaxPixels; // 振り分ける画面上の半径（画素）のしきい値（以下ならソフト）
    float swRasterNearPlane; // 近平面までの距離（視点から視線方向に測る）。これと交わるクラスタは振り分けない
    uint orthoLod;           // 1 なら LOD を正射影で選ぶ（VSM の影。誤差 ÷ g_OrthoTexelMeters を lodBias（texel）と比べ、透視の投影を使わない）。0 なら透視（主の経路）
    uint bvhNodeCapacity;    // BVH のたどりの節の列 1 本の容量（要素。cluster_bvh_cull.comp だけが読む）
    uint bvhLeafCapacity;    // BVH のたどりの葉の列の容量（要素）
    uint bvhDeferNodeCapacity; // 2パス目へ回した節の列の容量（要素。cluster_bvh_cull.comp だけが読む）
    uint bvhRangeCount;      // 範囲（BVH のインスタンスを描く順に 64 席ずつ区切ったもの）の数（cluster_bvh_cull.comp だけが読む）
    uint bvhSeatsFromRanges; // 1 なら席の段（段0）は範囲の段が積んだ範囲の一覧から席を引く
    float instanceCullDistance; // 0 より大きければ、締まった球（範囲は AABB）の最も近い点がこれより遠い席・範囲を落とす（m）
    float pixelCullWidth;    // 0 より大きければ、席の締まった球を包む矩形が画素の中心を含まないとき落とす（描く範囲の幅。画素）
    float pixelCullHeight;   // 同じ判定の描く範囲の高さ（画素）
    uint prevHiZMipCount;    // 前のフレームの HZB のミップの数（寸法は hiZWidth・hiZHeight と同じことを契約で確かめてある）
    uint bPrevHiZEnabled;    // 1 なら前のフレームの HZB（binding 26）を使う: 1パス目は範囲・席・節・クラスタを判定して隠れたものを
                             // 2パス目へ回し、2パス目は1パス目が描いたかを判定し直す
    mat4 prevViewProjection; // 前のフレームの HZB の深度を描いた VP（射影 * ビュー、TAA のジッタ込み）
    uint bvhDeferCapacity;   // 2パス目へ回した範囲の列の容量（要素。cluster_bvh_cull.comp だけが読む）
} cullData;

const uint CULL_PASS_SINGLE = 0u;
const uint CULL_PASS_FIRST = 1u;
const uint CULL_PASS_SECOND = 2u;

const uint STAT_PASS1_DRAWN = 0u;
const uint STAT_PASS2_TESTED = 1u;
const uint STAT_PASS2_DRAWN = 2u;
const uint STAT_OCCLUDED = 3u;
// ソフトウェアラスタの振り分け（swRasterEnabled=1 かつ bStatsEnabled=1 のときだけ数える）
const uint STAT_SW_PASS1 = 4u;     // 1パス目で一覧へ積んだクラスタ
const uint STAT_SW_PASS2 = 5u;     // 2パス目で一覧へ積んだクラスタ
const uint STAT_SW_HARDWARE = 6u;  // 一覧へ積まず、ハードのラスタだけが描くクラスタ（両パスの合計。STAT_SW_OVERFLOW を含む）
const uint STAT_SW_OVERFLOW = 7u;  // 小さいが一覧が満杯で積めなかったクラスタ（両パスの合計）
const uint STAT_SW_ZEROED = 8u;    // ハードのコマンドを空振り（instanceCount = 0）にしたクラスタ（両パスの合計。swRasterEnabled=2 のときだけ）
// 9・10 は visbuffer_sw_raster.comp が数える（9 = 矩形の上限を超えて描かなかった三角形、10 = 走ったワークグループ）
const uint STAT_DRAW_DROPPED = 11u; // 区間の描画コマンドの上限（section.y）を超えて積めなかった可視クラスタ（両パスの合計）
// BVH のたどり（cluster_bvh_cull.comp。bStatsEnabled によらず、溢れたときだけ数える）
const uint STAT_BVH_OVERFLOW = 12u;       // 節・葉の列の容量を超えて積めず、判定から落ちた要素（両パスの合計）
const uint STAT_BVH_PASS2_FALLBACK = 13u; // 2 パス目へ回した列（範囲・節・クラスタ）のどれかが溢れた（1 なら 2 パス目は全部の根を見直す）
const uint STAT_BVH_NODE_PEAK = 14u;      // 節の列の 1 段へ積もうとした数の最大（両パス。容量を超えた分も含む。64 要素の粒度）
const uint STAT_BVH_LEAF_PEAK = 15u;      // 葉の列へ積もうとした数の最大（両パス。容量を超えた分も含む。8 要素の粒度）
// 前のフレームの HZB による1パス目の判定（統計の 31〜41。38〜41 の節は cluster_bvh_cull.comp、クラスタは両方の判定が数える）
const uint STAT_TWOPASS_PASS1_SEATS = 31u;      // 1パス目でたどった席
const uint STAT_TWOPASS_DEFER_RANGES = 32u;     // 1パス目で範囲ごと隠れたとして2パス目へ回した範囲
const uint STAT_TWOPASS_DEFER_SEATS = 33u;      // 1パス目で席が隠れたとして2パス目へ回した席（範囲ごと回した席を含まない）
const uint STAT_TWOPASS_DEFER_ENTRIES = 34u;    // 2パス目へ回した範囲の列へ積もうとした要素
const uint STAT_TWOPASS_DEFER_OVERFLOW = 35u;   // その列の容量を超えて積めなかった要素（2パス目は全部の席を遮蔽なしで見直す）
const uint STAT_TWOPASS_PASS2_TESTED = 36u;     // 2パス目で、回された範囲から判定した席
const uint STAT_TWOPASS_PASS2_PASSED = 37u;     // そのうち今のフレームの HZB でも隠れず、たどった席
const uint STAT_TWOPASS_DEFER_NODES = 38u;      // 1パス目で節が隠れたとして2パス目へ回そうとした節
const uint STAT_TWOPASS_DEFER_CLUSTERS = 39u;   // 1パス目でクラスタが隠れたとして描かずに2パス目へ回したクラスタ（平らな判定は2パス目が判定し直す）
const uint STAT_TWOPASS_NODE_OVERFLOW = 40u;    // 回した節の列の容量を超えて積めなかった節（2パス目は全部の根を見直す）
const uint STAT_TWOPASS_CLUSTER_OVERFLOW = 41u; // 回したクラスタの列の容量を超えて積めなかったクラスタ（同じく全部の根を見直す）

const uint DEBUG_PAYLOAD_MODE_NONE = 0u;
const uint DEBUG_PAYLOAD_MODE_CLUSTER_INDEX = 1u;
const uint DEBUG_PAYLOAD_MODE_LOD_LEVEL = 2u;

// set 0, binding 1: インスタンスの表、binding 22: メッシュの表（読み取り専用。LoadMegaInstance で読む）
#define MEGA_INSTANCE_BINDING 1
#define MEGA_MESH_BINDING 22
#include "Common/MegaInstanceTable.glsl"

// 描画コマンド・描画情報（binding 2・8）の修飾子。判定は書くだけ。新旧の照合（mega_bin_check.comp）は空に定めて読む
#ifndef MEGA_DRAW_OUTPUT_ACCESS
#define MEGA_DRAW_OUTPUT_ACCESS writeonly
#endif

// set 0, binding 2: IndirectDrawコマンド出力（区間ごとに連続した範囲）
layout(std430, set = 0, binding = 2) MEGA_DRAW_OUTPUT_ACCESS buffer IndirectDrawBuffer
{
    DrawIndexedIndirectCommand drawCommands[];
};

// set 0, binding 3: 区間ごとの可視クラスタ数カウンタ（atomicAdd用。添え字は sectionBase + 区間の番号）
layout(std430, set = 0, binding = 3) buffer DrawCountBuffer
{
    uint sectionCounts[];
};

// set 0, binding 4: Hi-Z深度ピラミッド（オクルージョンカリング用）
layout(set = 0, binding = 4) uniform sampler2D u_HiZTexture;

// set 0, binding 26: 前のフレームの HZB（bPrevHiZEnabled = 1 のときだけ読む。全ミップが ShaderResource）
layout(set = 0, binding = 26) uniform sampler2D u_PrevHiZTexture;

// set 0, binding 6: 統計（STAT_*。1フレームの全インスタンスの合計）。bStatsEnabled=0 では使わない。
// 16 語目からは binning の数えと新旧の照合（mega_bin_prefix.comp・mega_bin_check.comp。STAT_BIN_*）。
// 結ぶ大きさは使う側で違う（VSM の判定は 16 語より短くてよい）ので、長さを決めない
layout(std430, set = 0, binding = 6) buffer StatsBuffer
{
    uint stats[];
};

// set 0, binding 7: 材質の区間の表（x = コマンドの先頭の位置（全パス通しの添え字）, y = 区間のコマンドの最大数）。
// 添え字は sectionBase + 区間の番号。
layout(std430, set = 0, binding = 7) readonly buffer SectionBuffer
{
    uvec2 sections[];
};

// set 0, binding 8: コマンドごとの描画情報（x = インスタンスの番号, y = デバッグ表示・LODの段の payload）。
// コマンドの firstInstance がこの添え字（コマンドの通しの位置）なので、頂点シェーダーが gl_InstanceIndex で引く。
layout(std430, set = 0, binding = 8) MEGA_DRAW_OUTPUT_ACCESS buffer DrawInfoBuffer
{
    uvec2 drawInfos[];
};

// drawInfos と同じ添字 c で引く。塊の頂点番号 n の拡張は、塊の先頭から 16 × (n + drawExtras[c]) バイト。
// MEGA_DRAW_EXTRA_NONE は拡張なし。
layout(std430, set = 0, binding = 27) MEGA_DRAW_OUTPUT_ACCESS buffer DrawExtraBuffer
{
    uint drawExtras[];
};

// set 0, binding 9: BVH のたどりの列（x = インスタンスの番号, y = 節の番号）。容量は固定で、節の列 2 本（段ごとに
// 入力と出力を入れ替える。各 bvhNodeCapacity 要素）と葉の列（bvhLeafCapacity 要素）を並べる。
layout(std430, set = 0, binding = 9) buffer BvhQueueBuffer
{
    uvec2 bvhQueue[];
};

// set 0, binding 10: BVH のたどりのカウンタ（各パスの頭で 0 にする）。添え字 s は段 s の入力の列へ積もうとした数（0 は範囲の段が積んだ範囲の数）、
// BVH_LEAF_COUNTER は葉の列へ積もうとした数（容量を超えた分も数えるので、読む側は容量で頭打ちにする）。
// BVH_ARGS_BASE からは段 s と葉の段の間接 dispatch の引数（VkDispatchIndirectCommand。BVH_ARGS_STRIDE 語ずつ）。
layout(std430, set = 0, binding = 10) buffer BvhCounterBuffer
{
    uint bvhCounters[];
};

// set 0, binding 11: ページの表（全メッシュ共通。添字は instance.bvhInfo.w + メッシュの中のページの番号）。
// region: ページの中身を置いたプールの区画（PAGE_NON_RESIDENT なら常駐していない）。ホストがフレームの前に書く。
// requestStamp: このページを要求した最後の記録の印（cullData.pageRequestStamp）。GPU が書き、同じ記録の重複を省く。
struct PageEntry
{
    uint region;
    uint requestStamp;
};
layout(std430, set = 0, binding = 11) buffer PageTableBuffer
{
    PageEntry pageTable[];
};

// set 0, binding 12: ページの要求の列（ホストが数フレーム遅れて読み戻す）。
// [0] = 要求の数, [1] = 容量を超えて捨てた数, [2] = 容量, [3] = 予約, [PAGE_REQUEST_HEADER_WORDS..] = ページの表の位置
layout(std430, set = 0, binding = 12) buffer PageRequestBuffer
{
    uint pageRequests[];
};
const uint PAGE_REQUEST_HEADER_WORDS = 4u;

// set 0, binding 13: ソフトウェアラスタの一覧（swRasterEnabled=0 では使わない）。
// [パス p の頭 = p * 4] x = min(積めた数, 65535), y = ceil(積めた数 / 65535), z = 1（計算シェーダーの間接 dispatch の引数。
//                       1 ワークグループ = 1 クラスタ。積めた数がなければ 0, 0, 0）,
//                       w = 一覧へ積もうとした数（容量を超えた分も数える）
// [SW_RASTER_HEADER_WORDS + p * swRasterCapacity + n] = n 番目のクラスタのコマンドの位置（commandIndex。
//   記録の番号は 1 + commandIndex でハードと共有する）
layout(std430, set = 0, binding = 13) buffer SwRasterBuffer
{
    uint swRaster[];
};
const uint SW_RASTER_HEADER_WORDS = 8u;
const uint SW_RASTER_HEADER_STRIDE = 4u;
// 間接 dispatch の x の上限（Vulkan の保証する最小値。visbuffer_sw_raster.comp の SW_MAX_GROUPS_X と一致。超える分は y へ折り返す）
const uint SW_RASTER_MAX_GROUPS_X = 65535u;

const uint BVH_LEAF_COUNTER = 16u;
// 間接 dispatch の引数の位置（語）: 段 s は BVH_ARGS_BASE + s * BVH_ARGS_STRIDE、葉の段は BVH_ARGS_BASE + BVH_LEAF_COUNTER * BVH_ARGS_STRIDE
// （MegaGeometryPass.cpp の BvhArgsBaseWords・BvhArgsStrideWords と一致）
const uint BVH_ARGS_BASE = 32u;
const uint BVH_ARGS_STRIDE = 4u;

// set 0, binding 23: 可視クラスタの全体の列（全パス通し。容量は結んだ大きさ）。
// x = 席（インスタンスの表の番号）, y = クラスタの番号, z = 区画（(sectionBase + 区間) × 2 + ソフトなら 1）, w = 区画の中の位置
layout(std430, set = 0, binding = 23) buffer VisibleClusterListBuffer
{
    uvec4 visibleClusters[];
};

// set 0, binding 24: binning の数え（フレームの頭でホストが 0 にし、頭の語を書く）。並びは MegaGeometryPass.cpp の Bin*Word と一致:
//   [BIN_LIST_COUNTER] = 全体の列へ積もうとした数（容量を超えた分も数える）
//   [BIN_CHECK_ARGS..+2] = 新旧の照合（mega_bin_check.comp）の間接 dispatch の引数（mega_bin_prefix.comp が書く）
//   [BIN_COUNT_WORD] = 区画の数 B、[BIN_SLOT_WORD] = 区間の表の要素の数（パスの数 × 区間の数）、
//   [BIN_SW_CAPACITY_WORD] = ソフトの一覧のパスごとの容量（0 なら一覧が無い）、[BIN_CHECK_STAMP_WORD] = 照合の印
//   [BIN_SCATTER_ARGS..+2] = 詰めた経路の書き出し（mega_bin_scatter.comp）の間接 dispatch の引数（mega_bin_prefix.comp が書く）
//   [BIN_SECTION_COUNT_WORD] = 区間の数（パスによらない）、[BIN_RECORD_CAPACITY_WORD] = 記録の枠の数（0 なら旧の経路）、
//   [BIN_RECORD_COMMAND_BASE_WORD] = 記録用のコマンド（P 番）の、コマンドのバッファ（binding 2）の中の先頭、
//   [BIN_RECORD_TABLE_WORD] = 記録の区間の表（uvec2: P の先頭・数。区間の表の要素ごと）の、区間のカウンタ（binding 3）の中の先頭の語、
//   [BIN_PASS_BEGIN_WORD]・[BIN_PASS_END_WORD] = 今のパスが列へ積んだ要素の範囲（接頭和が書く。end は次のパスの begin になる）
//   [BIN_HEADER_WORDS + b] = 区画 b の数、[BIN_HEADER_WORDS + B + b] = 区画 b の先頭（接頭和。全パス通し）、
//   [BIN_HEADER_WORDS + 2B + s] = 旧の経路の区間 s までのコマンドの数の和（照合用。s = 0..区間の表の要素の数）
layout(std430, set = 0, binding = 24) buffer BinCounterBuffer
{
    uint binCounters[];
};
const uint BIN_LIST_COUNTER = 0u;
const uint BIN_CHECK_ARGS = 4u;
const uint BIN_COUNT_WORD = 8u;
const uint BIN_SLOT_WORD = 9u;
const uint BIN_SW_CAPACITY_WORD = 10u;
const uint BIN_CHECK_STAMP_WORD = 11u;
const uint BIN_SCATTER_ARGS = 12u;
const uint BIN_SECTION_COUNT_WORD = 16u;
const uint BIN_RECORD_CAPACITY_WORD = 17u;
const uint BIN_RECORD_COMMAND_BASE_WORD = 18u;
const uint BIN_RECORD_TABLE_WORD = 19u;
const uint BIN_PASS_BEGIN_WORD = 20u;
const uint BIN_PASS_END_WORD = 21u;
const uint BIN_HEADER_WORDS = 32u;

// 統計（binding 6）の binning の語（MegaGeometryPass.cpp の OnFrameReadback が読む）
const uint STAT_BIN_LIST_ATTEMPTED = 16u; // 全体の列へ積もうとした数（統計を読み戻すフレームごとに、照合とは別にホストが数えの BIN_LIST_COUNTER から写す）
const uint STAT_BIN_OLD_COUNT = 17u;      // 旧の経路のコマンドの数（両パス）
const uint STAT_BIN_NEW_SW = 18u;         // 全体の列のうちソフトの区画の要素の数
const uint STAT_BIN_OLD_SW = 19u;         // 旧の経路のソフトの一覧の要素の数（両パス）
const uint STAT_BIN_INVALID = 20u;        // 区画・位置・席・クラスタの番号が範囲の外の要素の数
const uint STAT_BIN_DUPLICATE = 21u;      // 区画の先頭 + 区画の中の位置が他の要素と重なった数
const uint STAT_BIN_SECTION_MISMATCH = 22u; // 区画の数の和が旧の経路の区間のコマンドの数と違う区間の数
const uint STAT_BIN_NEW_HASH = 23u;       // 23・24 = 新の集合の要素の鍵の 2 通りの hash の和、25・26 = 旧の集合の同じ和
const uint STAT_BIN_OLD_HASH = 25u;
const uint STAT_BIN_NEW_SW_HASH = 27u;    // 27・28 = 新のソフトの集合、29・30 = 旧のソフトの一覧の同じ和
const uint STAT_BIN_OLD_SW_HASH = 29u;

/**
 * @brief 描くと決めたクラスタを可視クラスタの全体の列へ積み、区画の数を数える
 *
 * 列の位置を先に取り、容量に入ったものだけ区画の数を数える（区画の数の和 = 列に入った要素の数のまま保つ）。
 * 容量を超えて積めなければ false。
 */
bool AppendVisibleCluster(uint instanceIndex, uint clusterIndex, uint sectionSlot, bool bSoftware)
{
    uint entry = atomicAdd(binCounters[BIN_LIST_COUNTER], 1u);
    if (entry >= uint(visibleClusters.length()))
    {
        return false; // 溢れ（数えだけ進める。MEGA_CAPACITY の visible_list_overflow）
    }
    uint bin = sectionSlot * 2u + (bSoftware ? 1u : 0u);
    uint local = atomicAdd(binCounters[BIN_HEADER_WORDS + bin], 1u);
    visibleClusters[entry] = uvec4(instanceIndex, clusterIndex, bin, local);
    return true;
}
const uint BVH_STAGE_CLUSTERS = 0xFFFFFFFFu;
// 葉が持つクラスタの最大数（GROUP_BVH_MAX_LEAF_CLUSTERS）。葉の列の1要素を、この数のスレッドが1クラスタずつ受け持つ
const uint BVH_LEAF_SLOTS = 8u;
// 節の LOD の判定の余裕（MegaGeometryBvhSelection.h の BVH_LOD_PRUNE_MARGIN と同じ）
const float BVH_LOD_PRUNE_MARGIN = 1.001;

// このワークグループが受け持つインスタンスの変換・LODの球・クラスタ配列（main の最初に決める）
mat4 g_WorldMatrix;
vec4 g_LODSphere;
ClusterArray g_Clusters;
// このインスタンスの主のカメラの LOD の許容の下限（画素。MegaInstance::mainLodFloor）。主の判定がインスタンスを決めるときに入れ、
// 影の判定は入れない（0 のまま cullData.lodBias を使う）
float g_InstanceLodFloor = 0.0;

// LOD の判定に使う許容: 全体の許容と、インスタンスの下限の大きい方
float EffectiveLodBias()
{
    return max(cullData.lodBias, g_InstanceLodFloor);
}
// 正射影の LOD（cullData.orthoLod = 1）で、誤差を texel へ直すための texel の一辺（m）。影の段ごとに、段を決める側が main の最初に入れる
float g_OrthoTexelMeters = 1.0;
// 点光源の面（透視のスライス）の LOD。g_ShadowPerspective が真のとき、texel の一辺は面の軸の向きの距離から求める。
// g_ShadowAxisZ = スライスの axisZ（xyz = 面の軸の向き、w = 光源の位置のずれ。dot(xyz, 位置) + w が軸の距離）、
// g_ShadowTexelNdc = texel の NDC の幅（2 / 段の解像度）、g_ShadowNearPlane = 近い平面の距離（m）。影の段ごとに main の最初に入れる
bool g_ShadowPerspective = false;
vec4 g_ShadowAxisZ = vec4(0.0);
float g_ShadowTexelNdc = 0.0;
float g_ShadowNearPlane = 0.0;

// ========================================
// カリング関数
// ========================================

/**
 * @brief 球 vs 視錐台平面カリング
 * @return true = カリング（不可視）
 */
bool FrustumCullSphere(vec3 center, float radius)
{
    for (int i = 0; i < 6; ++i)
    {
        float distance = dot(cullData.frustumPlanes[i].xyz, center)
                       + cullData.frustumPlanes[i].w;
        if (distance < -radius)
        {
            return true; // 完全に外側
        }
    }
    return false; // 可視
}

/**
 * @brief 法線コーン バックフェースカリング
 *
 * クラスタの全三角形が裏向きかを、メッシュのローカル空間で判定します。
 * 非一様スケールやせん断では法線の向きの広がり（コーンの半角）がワールドで変わるため、
 * コーンをワールドへ移さず、カメラ位置をローカルへ戻して比べる。
 * 三角形の表裏（法線と視線の内積の符号）はアフィン変換で保たれ、鏡映（行列式が負）でだけ反転する。
 * coneCutoff は cos(コーンの半角)。半角が90°以上（coneCutoff <= 0）ならカリングしない。
 * @return true = カリング（全三角形が裏向き）
 */
bool NormalConeCull(vec3 localConeAxis, float coneCutoff, vec3 localCenter, float localRadius)
{
    if (coneCutoff <= 0.0)
    {
        return false; // どこから見ても表向きの三角形を含みうる
    }

    mat3 linearPart = mat3(g_WorldMatrix);
    float det = determinant(linearPart);
    if (abs(det) <= 1e-12)
    {
        return false; // 潰れた変換ではローカルへ戻せない
    }

    vec3 cameraLocal = inverse(linearPart) * (cullData.cameraPosition.xyz - g_WorldMatrix[3].xyz);
    vec3 coneAxis = det < 0.0 ? -localConeAxis : localConeAxis;

    // 法線は全てコーン軸から半角以内にあるので、視線とコーン軸のなす角が 90°−半角 未満なら
    // 全ての三角形が裏向きになる（cos(90°−半角) = sin(半角) と比べる）。
    // 視線はカメラから境界球内のどの点へ向かうものでも成り立つよう、半径の分だけ余裕を取る
    float sinHalfAngle = sqrt(max(1.0 - coneCutoff * coneCutoff, 0.0));
    vec3 toCenter = localCenter - cameraLocal;
    return dot(toCenter, coneAxis) >= sinHalfAngle * length(toCenter) + localRadius;
}

vec3 TransformClusterCenterToWorld(vec3 localCenter)
{
    return (g_WorldMatrix * vec4(localCenter, 1.0)).xyz;
}

float ComputeWorldRadiusScale()
{
    float scaleX = length(g_WorldMatrix[0].xyz);
    float scaleY = length(g_WorldMatrix[1].xyz);
    float scaleZ = length(g_WorldMatrix[2].xyz);
    return max(scaleX, max(scaleY, scaleZ));
}

/**
 * @brief Hi-Z深度ピラミッドによるオクルージョンカリング
 *
 * クラスタの境界の球を包む AABB の8点を画面へ投影した矩形と最も手前の深度を、
 * Hi-Zの該当範囲の最も遠い深度と比べて、完全に遮蔽されているかを保守的に判定する。
 * 判定の本体は Common/HiZOcclusion.glsl（GPUのテストが同じ関数を確かめる）。
 * @return true = カリング（完全に遮蔽）
 */
bool OcclusionCullSphere(vec3 center, float radius)
{
    if (cullData.bHiZEnabled == 0)
    {
        return false;
    }

    return HiZIsSphereOccluded(u_HiZTexture,
                               ivec2(int(cullData.hiZWidth), int(cullData.hiZHeight)),
                               int(cullData.hiZMipCount),
                               cullData.projectionMatrix * cullData.viewMatrix,
                               center,
                               radius);
}

/**
 * @brief 前のフレームの HZB で、球が完全に隠れているか（1パス目の範囲・席・節・クラスタの判定と、2パス目の判定し直し）
 *
 * 前の HZB の深度を描いた VP（ジッタ込み）で今のワールドの球を投影する。前の HZB は前のフレームの1パス目の深度
 * （ソフトの合流の後）から作ったもので、契約（寸法・カメラ・シーンの世代など）が合うフレームだけ使う。
 * 誤って隠れたとしても2パス目が今のフレームの HZB で判定し直すので、取りこぼさない。
 * @return true = 隠れている（1パス目は描かずに2パス目へ回す）
 */
bool PrevOcclusionCullSphere(vec3 center, float radius)
{
    if (cullData.bPrevHiZEnabled == 0u)
    {
        return false;
    }
    return HiZIsSphereOccluded(u_PrevHiZTexture,
                               ivec2(int(cullData.hiZWidth), int(cullData.hiZHeight)),
                               int(cullData.prevHiZMipCount),
                               cullData.prevViewProjection,
                               center,
                               radius);
}

/**
 * @brief 視線から外れた点で透視投影が横のずれを伸ばす倍率 1/cos²α の、球の描かれる点での上限
 *
 * 描かれる点は視錐台の中なので tan²α ≤ tan²(fovX/2) + tan²(fovY/2)。球が前方にあれば、
 * α ≤ 中心の方向の角 β + 見かけの半径 asin(R/D) でもあるので、小さい方を使う
 * （MegaGeometryLODSelection.h の ComputeLODSpherePerspectiveStretch と同じ式）。
 */
float ComputePerspectiveStretch(vec3 sphereCenter, float centerDistance, float sphereRadius)
{
    float tanHalfFovX = 1.0 / max(abs(cullData.projectionMatrix[0][0]), 1e-6);
    float tanHalfFovY = 1.0 / max(abs(cullData.projectionMatrix[1][1]), 1e-6);
    float stretch = 1.0 + tanHalfFovX * tanHalfFovX + tanHalfFovY * tanHalfFovY;
    float depthScale = abs(cullData.projectionMatrix[2][3]);
    float centerDepth = depthScale > 1e-6
        ? (cullData.projectionMatrix * cullData.viewMatrix * vec4(sphereCenter, 1.0)).w / depthScale
        : 0.0;
    if (centerDistance > sphereRadius && centerDepth > 0.0)
    {
        float cosBeta = min(centerDepth / centerDistance, 1.0);
        float sinBeta = sqrt(max(1.0 - cosBeta * cosBeta, 0.0));
        float sinGamma = sphereRadius / centerDistance;
        float cosGamma = sqrt(max(1.0 - sinGamma * sinGamma, 0.0));
        float cosAlpha = cosBeta * cosGamma - sinBeta * sinGamma;
        if (cosAlpha > 0.0)
        {
            stretch = min(stretch, 1.0 / (cosAlpha * cosAlpha));
        }
    }
    return stretch;
}

/**
 * @brief 焼き込み済みの階層で、球の中の誤差（ローカルの長さ）を画面へ投影した大きさ（画素）の上限
 *
 * 形のずれは球のどの点でも最も近い点までの距離 D−R より遠くで起きるので、画面で
 * projectionFactor·e·stretch/(D−R) を超えない（親の球が子の球を包み、親の誤差が子以上なら、
 * 親の値は子の値以上）。MegaGeometryLODSelection.h の ComputeBakedSphereErrorPixels と同じ式。
 */
float ProjectBakedError(vec3 localCenter, float localRadius, float localError)
{
    float worldScale = ComputeWorldRadiusScale();
    vec3 center = TransformClusterCenterToWorld(localCenter);
    float radius = localRadius * worldScale;
    float centerDistance = distance(center, cullData.cameraPosition.xyz);
    float nearest = max(centerDistance - radius, 1e-4);
    float stretch = ComputePerspectiveStretch(center, centerDistance, radius);
    return localError * worldScale * cullData.projectionFactor * stretch / nearest;
}

/**
 * @brief ワールドの球の位置での、影の texel の一辺（m）
 *
 * 太陽の段（正射影）は距離で伸びないので g_OrthoTexelMeters のまま。点光源の面（g_ShadowPerspective）は、球の最も近い点の
 * 面の軸の向きの距離 z（中心の z − 半径。近い平面より手前にはしない）での 2z ÷ 段の解像度。
 */
float ShadowTexelMetersAtSphere(vec3 worldCenter, float worldRadius)
{
    if (!g_ShadowPerspective)
    {
        return g_OrthoTexelMeters;
    }
    const float axial = dot(g_ShadowAxisZ.xyz, worldCenter) + g_ShadowAxisZ.w;
    return g_ShadowTexelNdc * max(axial - worldRadius, g_ShadowNearPlane);
}

/**
 * @brief 影（VSM）で、メッシュの中の誤差（ローカルの長さ）を texel へ直した大きさ
 *
 * 主のカメラの透視の ProjectBakedError・ComputePerspectiveStretch は使わない。誤差のワールドの長さ
 * （ローカルの長さ × ワールドの最大の拡大率）を、その球の位置での texel の一辺で割る。
 * 太陽の段では球・視点に依らず一定。点光源の面では、球が光源から遠いほど texel が大きく、同じ誤差でも小さな値になる。
 */
float ProjectBakedErrorOrtho(vec3 localCenter, float localRadius, float localError)
{
    const float worldScale = ComputeWorldRadiusScale();
    float texel = g_OrthoTexelMeters;
    if (g_ShadowPerspective)
    {
        texel = ShadowTexelMetersAtSphere(TransformClusterCenterToWorld(localCenter), localRadius * worldScale);
    }
    return localError * worldScale / max(texel, 1e-9);
}

/**
 * @brief ページが常駐しているか（ページの表を引く。ページの番号が無い INVALID_PAGE_ID は常駐とみなす）
 */
bool IsPageResident(uint pageTableBase, uint pageId)
{
    if (pageId == INVALID_PAGE_ID)
    {
        return true;
    }
    return pageTable[pageTableBase + pageId].region != PAGE_NON_RESIDENT;
}

/**
 * @brief ページを要求する（同じフレームの同じページは1回だけ列へ積む）
 *
 * 常駐していない子のページの要求と、カットが使う常駐ページ（描いた・遮蔽で落ちたクラスタと、子に任せた子のページ）の使用の印の両方に使う。
 * どちらもページの表の位置を積むだけで、ホストが自分の記録から区別する（使用の印はホストの LRU を使われた順にする）。
 *
 * 印の交換で重複を省く: ページの表の requestStamp を今のフレームの印に替え、前の値が同じ印なら先に誰かが積んだ。
 * 列が容量を超えたら積まず、捨てた数だけ数える（ホストが溢れを見る）。
 */
void RequestPage(uint pageTableBase, uint pageId)
{
    if (cullData.pageRequestCapacity == 0u || pageId == INVALID_PAGE_ID)
    {
        return;
    }
    uint tableIndex = pageTableBase + pageId;
    if (atomicExchange(pageTable[tableIndex].requestStamp, cullData.pageRequestStamp) == cullData.pageRequestStamp)
    {
        return;
    }
    uint slot = atomicAdd(pageRequests[0], 1u);
    if (slot < cullData.pageRequestCapacity)
    {
        pageRequests[PAGE_REQUEST_HEADER_WORDS + slot] = tableIndex;
    }
    else
    {
        atomicAdd(pageRequests[1], 1u);
    }
}

/**
 * @brief 焼き込み済みの階層（NVMESH v1）のLOD DAGカット判定（ページの常駐を含む）
 *
 * 自分の誤差の投影が許容以下で、親のグループの誤差の投影が許容を超えるときだけ描く。
 * 根（親のグループが無い）は自分の誤差だけで決まる。
 *
 * ページの常駐:
 *   - 自分のページが常駐していなければ描かない（親が代わりに描く）。
 *   - 自分の誤差が許容を超える（もっと細かい子が欲しい）ときは、子のページが常駐していなければ穴を作らないよう自分を描き、
 *     outRequestPage に子のページを返す（呼び出し側が、実際に描かれたときだけ要求する）。子のページが常駐していれば、
 *     子が描くので自分は描かない。同じグループの子は同じページなので、子と親が重なって描かれることは無い。
 *     このとき outUsedChildPage に子のページを返す（子のクラスタが遮蔽で描かれなくても、カットが使うページとして印を出す）。
 *   - どちらも、親のグループの誤差が許容を超える（親では粗すぎる）ときだけ描く。
 *
 * @param outRequestPage 子のページが常駐していないために自分を描くとき、その子のページ。それ以外は INVALID_PAGE_ID
 * @param outUsedChildPage 子のページが常駐していて子に任せるとき、その子のページ。それ以外は INVALID_PAGE_ID
 * @return true = このクラスタを描画すべき
 */
bool ShouldDrawBakedCluster(GPUClusterData cluster, uint pageTableBase, out uint outRequestPage, out uint outUsedChildPage)
{
    outRequestPage = INVALID_PAGE_ID;
    outUsedChildPage = INVALID_PAGE_ID;
    if (!IsPageResident(pageTableBase, cluster.bakedInfo.w))
    {
        return false; // 自分のページが無い → 親が代わりに描く
    }
    // 正射影（orthoLod = 1。VSM の影）は、誤差を texel へ直した大きさで比べる。透視の投影（ProjectBakedError）は使わない
    const bool bOrtho = cullData.orthoLod != 0u;
    float selfError;
    if (bOrtho)
    {
        selfError = ProjectBakedErrorOrtho(cluster.boundsSphere.xyz, cluster.boundsSphere.w, uintBitsToFloat(cluster.lodInfo.y));
    }
    else
    {
        selfError = ProjectBakedError(cluster.boundsSphere.xyz, cluster.boundsSphere.w,
                                      uintBitsToFloat(cluster.lodInfo.y));
    }
    if (selfError > EffectiveLodBias())
    {
        // 自分の誤差が大きすぎる → より詳細な段を使う。ただし子のページが無いなら、穴を作らず自分を描く
        uint childPage = cluster.pageInfo.x;
        if (IsPageResident(pageTableBase, childPage))
        {
            outUsedChildPage = childPage;
            return false;
        }
        outRequestPage = childPage;
    }
    if (cluster.bakedInfo.z == INVALID_GROUP_ID)
    {
        return true; // 根
    }
    float parentError;
    if (bOrtho)
    {
        parentError = ProjectBakedErrorOrtho(cluster.parentSphere.xyz, cluster.parentSphere.w, uintBitsToFloat(cluster.bakedInfo.y));
    }
    else
    {
        parentError = ProjectBakedError(cluster.parentSphere.xyz, cluster.parentSphere.w,
                                        uintBitsToFloat(cluster.bakedInfo.y));
    }
    // 親が粗すぎるときだけ自分を描く。NaN なら自分を描く側へ倒す
    return !(parentError <= EffectiveLodBias());
}

/**
 * @brief LOD DAGカット判定
 *
 * このクラスタを描画すべきかを判定します。
 * - LOD 0（最詳細）: 親が存在しないか、スクリーン誤差が許容範囲内なら描画
 * - LOD N > 0: 自身の投影誤差が許容範囲内 かつ 親の投影誤差が範囲外なら描画
 *
 * @return true = このクラスタを描画すべき
 */
bool ShouldDrawCluster(GPUClusterData cluster, vec3 center)
{
    uint lodLevel = cluster.lodInfo.x;
    float lodError = uintBitsToFloat(cluster.lodInfo.y);
    uint parentStart = cluster.lodInfo.z;
    uint parentCount = cluster.lodInfo.w;

    // 誤差1を画面の画素へ直す倍率。メッシュ共通のLOD球があれば、全クラスタが同じ倍率で選ぶ
    // （どの段も閉じたメッシュなら、メッシュ全体で同じ段が選ばれて段の境目に割れ目ができない）。
    // 誤差は球の法線方向のずれなので、見える面での角度の変化の最大 projectionFactor·D/(D²−R²) に、
    // 視線から外れた点で透視投影が横のずれを伸ばす倍率 1/cos²α の上限を掛けた値を使う
    // （MegaGeometryLODSelection.h の ComputeLODSphereErrorPixelsPerMeter と同じ式）。
    float errorScale;
    if (cullData.orthoLod != 0u)
    {
        // VSM の影: 誤差 1（ローカルの長さ）= ワールドの最大の拡大率の長さ = texel の何個か。
        // 太陽の段は視点からの距離に依らない。点光源の面は、メッシュ共通の球（無ければクラスタの中心）の最も近い点での texel
        float texel = g_OrthoTexelMeters;
        if (g_ShadowPerspective)
        {
            texel = g_LODSphere.w > 0.0
                        ? ShadowTexelMetersAtSphere(TransformClusterCenterToWorld(g_LODSphere.xyz), g_LODSphere.w * ComputeWorldRadiusScale())
                        : ShadowTexelMetersAtSphere(center, 0.0);
        }
        errorScale = ComputeWorldRadiusScale() / max(texel, 1e-9);
    }
    else if (g_LODSphere.w > 0.0)
    {
        float worldScale = ComputeWorldRadiusScale();
        vec3 lodCenter = TransformClusterCenterToWorld(g_LODSphere.xyz);
        float lodRadius = g_LODSphere.w * worldScale;
        float centerDistance = distance(lodCenter, cullData.cameraPosition.xyz);
        float denominator = max(centerDistance * centerDistance - lodRadius * lodRadius, 1e-6);
        float angularScale = cullData.projectionFactor * centerDistance / denominator;

        float stretch = ComputePerspectiveStretch(lodCenter, centerDistance, lodRadius);
        errorScale = angularScale * stretch * worldScale;
    }
    else
    {
        float dist = max(distance(center, cullData.cameraPosition.xyz), 0.001); // 0除算防止
        errorScale = cullData.projectionFactor / dist;
    }

    // このクラスタのスクリーン投影誤差（ピクセル単位）
    float projectedError = lodError * errorScale;

    // LOD 0: 最詳細レベル → 常に描画候補（ただし親が十分なら親に任せる）
    if (lodLevel == 0)
    {
        // 親がない場合は常に描画
        if (parentCount == 0)
        {
            return true;
        }

        // 親の投影誤差をチェック: 親がlodBias以下なら親で十分 → 描画しない
        for (uint i = 0; i < parentCount; ++i)
        {
            GPUClusterData parent = g_Clusters.clusters[parentStart + i];
            float parentError = uintBitsToFloat(parent.lodInfo.y);
            float parentProjectedError = parentError * errorScale;
            if (parentProjectedError <= EffectiveLodBias())
            {
                return false; // 親で十分
            }
        }

        return true;
    }

    // LOD N > 0: 自身の投影誤差が許容範囲内のとき描画候補
    if (projectedError > EffectiveLodBias())
    {
        return false; // 自身の誤差が大きすぎる → より詳細なレベルを使う
    }

    // 親がない場合（最粗レベル）は描画
    if (parentCount == 0)
    {
        return true;
    }

    // 親の投影誤差が許容範囲外なら、このレベルを描画
    for (uint i = 0; i < parentCount; ++i)
    {
        GPUClusterData parent = g_Clusters.clusters[parentStart + i];
        float parentError = uintBitsToFloat(parent.lodInfo.y);
        float parentProjectedError = parentError * errorScale;
        if (parentProjectedError > EffectiveLodBias())
        {
            return true; // 親が粗すぎるので自身を描画
        }
    }

    // 親の誤差も許容範囲内 → 親に任せる
    return false;
}

/**
 * @brief 影（VSM）の1クラスタの LOD の判定（呼び出し側が cullData.orthoLod = 1・g_OrthoTexelMeters を設定済みのとき）
 *
 * 描くのは、自分の誤差（texel）が lodBias 以下で、親の誤差が lodBias を超えるクラスタ。ページの常駐は主の経路と同じで、
 * 自分のページが非常駐なら描かず、子のページが非常駐で自分が粗すぎるなら自分を描く（常駐している物で描く）。
 * 主の経路と違い、子のページの要求・使用の印は出さない（影のためにページを読み込まない）。法線の円錐・遮蔽の判定・
 * ソフトウェアラスタの振り分けも使わない。
 *
 * @return true = このクラスタを影へ描く
 */
bool ShouldDrawShadowCluster(GPUClusterData cluster, vec3 center, uint pageTableBase)
{
    if ((cluster.bakedInfo.x & CLUSTER_FLAG_BAKED_LOD) != 0u)
    {
        uint requestPage;
        uint usedChildPage;
        return ShouldDrawBakedCluster(cluster, pageTableBase, requestPage, usedChildPage);
    }
    return ShouldDrawCluster(cluster, center);
}

uint ComputeDebugPayload(uint clusterIndex, GPUClusterData cluster)
{
    if (cullData.debugPayloadMode == DEBUG_PAYLOAD_MODE_CLUSTER_INDEX)
    {
        return clusterIndex;
    }

    if (cullData.debugPayloadMode == DEBUG_PAYLOAD_MODE_LOD_LEVEL)
    {
        return cluster.lodInfo.x;
    }

    return 0u;
}

// ========================================
// 描画コマンドの積み方と、1クラスタの判定
// ========================================

/**
 * @brief クラスタがソフトウェアラスタの対象（画面上で小さく、近平面と交わらない）か
 *
 * 画面上の半径（画素）は、境界球のワールドの半径 R を、球の最も近い点の視線方向の深さ（中心の深さ − R）で割って
 * projectionFactor を掛けた値に、視線から外れた点で透視投影が横の長さを伸ばす倍率（ComputePerspectiveStretch）を
 * 掛けた上限を使う（実際の大きさ以上の値になるので、大きいクラスタがソフトに回ることは無い）。
 * 中心の深さは ComputePerspectiveStretch と同じく、射影した w をその行列の奥行きの係数で割って求める
 * （右手系・左手系のどちらでも、前方が正になる）。
 */
bool IsSwRasterSmallCluster(GPUClusterData cluster)
{
    float depthScale = abs(cullData.projectionMatrix[2][3]);
    if (depthScale <= 1e-6)
    {
        return false; // 透視投影ではない（深さが測れない）
    }

    float worldRadius = cluster.boundsSphere.w * ComputeWorldRadiusScale();
    vec3 center = TransformClusterCenterToWorld(cluster.boundsSphere.xyz);
    float centerDepth = (cullData.projectionMatrix * cullData.viewMatrix * vec4(center, 1.0)).w / depthScale;
    float nearestDepth = centerDepth - worldRadius;
    if (!(nearestDepth > cullData.swRasterNearPlane))
    {
        return false; // 近平面と交わる（NaN もここで外す）
    }

    float centerDistance = distance(center, cullData.cameraPosition.xyz);
    float stretch = ComputePerspectiveStretch(center, centerDistance, worldRadius);
    float radiusPixels = worldRadius * cullData.projectionFactor * stretch / nearestDepth;
    return radiusPixels <= cullData.swRasterMaxPixels;
}

/**
 * @brief コマンドをこのパスのソフトの一覧へ積む。一覧が満杯なら積まず false（ハードのラスタだけが描く）
 *
 * 間接 dispatch の引数は 2 次元（1 ワークグループ = 1 クラスタ）: 積めた数 n に対し、x = min(n, 65535)、y = ceil(n / 65535)、z = 1。
 * 積めた数は slot + 1 の最大値なので、atomicMax で書けば、スレッドの順序によらず最後は n に対する値になる。
 */
bool AppendSwRasterList(uint commandIndex)
{
    uint passIndex = cullData.cullPass == CULL_PASS_SECOND ? 1u : 0u;
    uint header = passIndex * SW_RASTER_HEADER_STRIDE;
    uint slot = atomicAdd(swRaster[header + 3u], 1u);
    if (slot >= cullData.swRasterCapacity)
    {
        return false;
    }
    swRaster[SW_RASTER_HEADER_WORDS + passIndex * cullData.swRasterCapacity + slot] = commandIndex;
    uint count = slot + 1u;
    atomicMax(swRaster[header], min(count, SW_RASTER_MAX_GROUPS_X));
    atomicMax(swRaster[header + 1u], (count + SW_RASTER_MAX_GROUPS_X - 1u) / SW_RASTER_MAX_GROUPS_X);
    // z は 1 で固定。同じ番地へ複数のスレッドが非アトミックに書くと（同じ値でも）競合になるので、最初に積んだスレッドだけが書く
    if (slot == 0u)
    {
        swRaster[header + 2u] = 1u;
    }
    return true;
}

uint ComputeDrawExtraWord(MegaInstance instance, GPUClusterData cluster)
{
    if (cluster.pageInfo.y == MEGA_EXTRA_VERTEX_BIAS_NONE)
    {
        return MEGA_DRAW_EXTRA_NONE;
    }
    return uint(int(instance.drawInfo.y) + int(cluster.pageInfo.y));
}

/**
 * @brief 描画するクラスタのIndirectDrawコマンドを、そのインスタンスの材質の区間へ1つ積む
 *
 * swRasterEnabled=1 なら、画面上で小さいクラスタをパスごとのソフトウェアラスタの一覧へも積む。
 * コマンドはハードのラスタのために必ず積む（一覧への振り分けは描画を減らさない）。
 * swRasterEnabled=2 は、ソフトウェアラスタが実際に走るフレーム: 一覧へ積めたクラスタは、ハードのコマンドの
 * instanceCount を 0 にして描かない（ソフトが代わりに描く）。一覧が満杯で積めなかったクラスタは、ハードが描く。
 * 区間の最大数によらず、可視クラスタの全体の列へも積む（区画のハード/ソフトは画面上の大きさの判断で決める）。
 *
 * 詰めた経路では列へ積むだけで、コマンド・描画情報・ソフトの一覧は mega_bin_scatter.comp が詰めた並びで書く。
 * ソフトの区画へ回すのはソフトのラスタが走るフレーム（swRasterEnabled=2）だけ（走らなければハードがすべて描く）。
 */
void EmitDrawCommand(uint instanceIndex, MegaInstance instance, uint clusterIndex, GPUClusterData cluster)
{
    uint sectionSlot = cullData.sectionBase + instance.drawInfo.x;
    if (binCounters[BIN_RECORD_CAPACITY_WORD] != 0u)
    {
        bool bSoftware = cullData.swRasterEnabled == 2u && IsSwRasterSmallCluster(cluster);
        if (!AppendVisibleCluster(instanceIndex, clusterIndex, sectionSlot, bSoftware) && cullData.bStatsEnabled != 0u)
        {
            // 列の容量を超えて描かれないクラスタ（MEGA_CAPACITY の visible_list_overflow にも出る）
            atomicAdd(stats[STAT_DRAW_DROPPED], 1u);
        }
        return;
    }

    uvec2 section = sections[sectionSlot];
    // ソフトへ振り分ける大きさか（区間ごとのコマンドの経路と全体の列で同じ判断を使う）
    bool bSmall = cullData.swRasterEnabled != 0u && IsSwRasterSmallCluster(cluster);
    AppendVisibleCluster(instanceIndex, clusterIndex, sectionSlot, bSmall);
    uint slot = atomicAdd(sectionCounts[sectionSlot], 1u);

    // 区間の最大数を超えた分は積まない（描画の数も区間の最大数で頭打ちになる）
    if (slot < section.y)
    {
        uint commandIndex = section.x + slot;
        drawCommands[commandIndex].indexCount = cluster.indexInfo.y;                       // IndexCount
        drawCommands[commandIndex].instanceCount = 1;
        drawCommands[commandIndex].firstIndex = instance.drawInfo.z + cluster.indexInfo.x; // IndexOffset（塊の先頭から）
        drawCommands[commandIndex].vertexOffset = int(instance.drawInfo.y) + int(cluster.indexInfo.z); // VertexOffset（塊の先頭から）
        drawCommands[commandIndex].firstInstance = commandIndex;
        drawInfos[commandIndex] = uvec2(instanceIndex, ComputeDebugPayload(clusterIndex, cluster));
        drawExtras[commandIndex] = ComputeDrawExtraWord(instance, cluster);

        if (cullData.swRasterEnabled != 0u)
        {
            bool bBinned = bSmall && AppendSwRasterList(commandIndex);
            if (bBinned && cullData.swRasterEnabled == 2u)
            {
                // ソフトが描くので、ハードのコマンドは空振りにする（コマンドの位置と記録は残る。ソフトが記録を引く）
                drawCommands[commandIndex].instanceCount = 0;
                if (cullData.bStatsEnabled != 0u)
                {
                    atomicAdd(stats[STAT_SW_ZEROED], 1u);
                }
            }
            if (cullData.bStatsEnabled != 0u)
            {
                if (bBinned)
                {
                    atomicAdd(stats[cullData.cullPass == CULL_PASS_SECOND ? STAT_SW_PASS2 : STAT_SW_PASS1], 1u);
                }
                else
                {
                    atomicAdd(stats[STAT_SW_HARDWARE], 1u);
                    if (bSmall)
                    {
                        atomicAdd(stats[STAT_SW_OVERFLOW], 1u);
                    }
                }
            }
        }
    }
    else if (cullData.bStatsEnabled != 0u)
    {
        // 上限を超えて描かれないクラスタの数（0 でなければ MaxDrawCount を上げる）
        atomicAdd(stats[STAT_DRAW_DROPPED], 1u);
    }
}

void CountStat(uint statIndex)
{
    if (cullData.bStatsEnabled != 0u)
    {
        atomicAdd(stats[statIndex], 1u);
    }
}

#ifdef MEGA_CULL_DEFER_CLUSTERS
// 1パス目で前のフレームの HZB に隠れたクラスタを、2パス目へ回したクラスタの列へ積む（cluster_bvh_cull.comp が定める）
void AppendDeferredCluster(uint instanceIndex, uint clusterIndex);
#endif

/**
 * @brief 1つのクラスタを判定し、描くなら描画コマンドを積む（インスタンスの変換・LODの球・クラスタ配列は設定済み）
 *
 * 平らな判定（cluster_cull.comp）も、BVH の葉のクラスタ・2パス目へ回したクラスタ（cluster_bvh_cull.comp）も、同じ判定を通る。
 * 1パス目は前のフレームの HZB に隠れていないものを描き、隠れたものは BVH の経路なら回したクラスタの列へ積む
 * （平らな判定は列を持たず、2パス目が全クラスタを判定し直す）。2パス目は、1パス目が描いたものを判定し直して除き、
 * 残りを今のフレームの HZB で判定して描く。
 *
 * @param bPass1Reached 1パス目がこのクラスタまでたどったか。平らな判定は1パス目が全クラスタを見るので常に true。
 *        BVH の2パス目は、回された範囲・節・クラスタから来たものは false、回した列が溢れて全部の根を見直すときは
 *        1パス目と同じく前の HZB に隠れなかった道をたどった葉のクラスタだけ true。1パス目では使わない
 */
void ProcessCluster(uint instanceIndex, MegaInstance instance, uint clusterIndex, bool bPass1Reached)
{
    GPUClusterData cluster = g_Clusters.clusters[clusterIndex];

    vec3 localCenter = cluster.boundsSphere.xyz;
    float localRadius = cluster.boundsSphere.w;
    vec3 center = TransformClusterCenterToWorld(localCenter);
    float radius = localRadius * ComputeWorldRadiusScale();

    // 視錐台・法線のコーン・LODの判定（遮蔽の判定の前。1パス目と2パス目で同じ式なので、2パス目が1パス目の判定を
    // 判定し直せる。ページの表はフレームの間は変わらないので、ページの常駐の判定もパスの間で食い違わない）
    uint requestPage = INVALID_PAGE_ID;
    // 視錐台と法線のコーンを通り、子のページが常駐していて子に任せるときの子のページ。子のクラスタが遮蔽で描かれなくても
    // カットが使うので使用の印を出す（出さないと、遮蔽で描かれない子のページが LRU の最古に見えて外され、親が描かれて
    // 要求し直す読み直しが続く）
    uint usedChildPage = INVALID_PAGE_ID;
    // 描いたとき・LOD で選ばれたが遮蔽で落ちたときに使用の印を出す、このクラスタ自身のページ（焼き込みの階層を持たないクラスタはページを持たない）
    uint ownPage = ((cluster.bakedInfo.x & CLUSTER_FLAG_BAKED_LOD) != 0u) ? cluster.bakedInfo.w : INVALID_PAGE_ID;
    // 両面の材質は裏からも見えるので、法線のコーンで捨てない。
    bool bPassesBasicTests =
        !FrustumCullSphere(center, radius) &&
        (((instance.drawInfo.w & MEGA_MESH_FLAG_TWO_SIDED) != 0u) ||
         !NormalConeCull(cluster.normalCone.xyz, cluster.normalCone.w, localCenter, localRadius)) &&
        (((cluster.bakedInfo.x & CLUSTER_FLAG_BAKED_LOD) != 0u)
             ? ShouldDrawBakedCluster(cluster, instance.bvhInfo.w, requestPage, usedChildPage)
             : ShouldDrawCluster(cluster, center));

    if (cullData.cullPass == CULL_PASS_FIRST)
    {
        if (!bPassesBasicTests)
        {
            RequestPage(instance.bvhInfo.w, usedChildPage);
            return;
        }
        // 前のフレームの HZB に隠れていれば描かない（この描画の深度から2パス目の HZB を作る）
        if (PrevOcclusionCullSphere(center, radius))
        {
            CountStat(STAT_TWOPASS_DEFER_CLUSTERS);
#ifdef MEGA_CULL_DEFER_CLUSTERS
            AppendDeferredCluster(instanceIndex, clusterIndex);
#endif
            return;
        }
        EmitDrawCommand(instanceIndex, instance, clusterIndex, cluster);
        CountStat(STAT_PASS1_DRAWN);
        // 描いたクラスタの子のページの要求と、自分のページの使用の印（常駐ページの最後に使われたフレームを、ホストの LRU へ渡す）。
        // 2パス目はこのクラスタを判定しないので、ここで出す
        RequestPage(instance.bvhInfo.w, requestPage);
        RequestPage(instance.bvhInfo.w, ownPage);
        return;
    }

    if (cullData.cullPass == CULL_PASS_SECOND)
    {
        if (!bPassesBasicTests)
        {
            // 2パス目へ回された範囲・節から初めてたどり着いたクラスタの分（1パス目に見たものは同じ記録の印で省かれる）
            RequestPage(instance.bvhInfo.w, usedChildPage);
            return;
        }
        // 1パス目が描いたもの（たどり着き、前の HZB に隠れなかった）は描き済み
        if (bPass1Reached && !PrevOcclusionCullSphere(center, radius))
        {
            return;
        }
        // 1パス目が回したものを、1パス目の深度から作った HZB で判定する
        CountStat(STAT_PASS2_TESTED);
        if (OcclusionCullSphere(center, radius))
        {
            CountStat(STAT_OCCLUDED);
            // LOD で選ばれたが遮蔽で落ちた: 子のページは要求しないが、自分のページは使用の印を出す（隠れている間に外されると、
            // 見えたときに粗い段が出る。予算が足りないときは隠れた物から外すより、親が描かれて読み直す入れ替えの方が重い）
            RequestPage(instance.bvhInfo.w, ownPage);
            return;
        }
        EmitDrawCommand(instanceIndex, instance, clusterIndex, cluster);
        CountStat(STAT_PASS2_DRAWN);
        RequestPage(instance.bvhInfo.w, requestPage);
        RequestPage(instance.bvhInfo.w, ownPage);
        return;
    }

    // 従来の経路: 遮蔽の判定なしの1回の判定（bHiZEnabled=0）
    if (!bPassesBasicTests)
    {
        RequestPage(instance.bvhInfo.w, usedChildPage);
        return;
    }
    if (!OcclusionCullSphere(center, radius))
    {
        EmitDrawCommand(instanceIndex, instance, clusterIndex, cluster);
        RequestPage(instance.bvhInfo.w, requestPage);
    }
    RequestPage(instance.bvhInfo.w, ownPage);
}

#endif // NORVES_MEGA_GEOMETRY_CULL_GLSL
