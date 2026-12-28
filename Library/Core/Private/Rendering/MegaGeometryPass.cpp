#include "Rendering/MegaGeometryPass.h"
#include "Container/UnorderedSet.h"
#include "Debug/DebugConfig.h"
#include "Debug/Stats.h"
#include "RHI/FrameResourceWriteTracker.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "RHI/DeviceCapabilities.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/IGPUResourceAllocator.h"
#include "RHI/IRenderPass.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/ConstantMaterialTextureCache.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/EnvironmentGpuParams.h"
#include "Rendering/FrameCommand.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/MegaGeometry/MegaGeometryLODSelection.h"
#include "Rendering/MegaGeometryMirror.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "PuddleSurfaceParams.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/SceneView.h"
#include "Rendering/ScopedGpuTimestamp.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SharedResourceRegistry.h"
#include "Rendering/SparseResidencyShading.h"
#include "Rendering/SpecularAntiAliasing.h"
#include "Rendering/TerrainBlendShading.h"
#include "Rendering/TemporalAAParamOverride.h"
#include "Rendering/TerrainSamplerOverride.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Rendering/ViewClearance.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/VirtualTextureFeedbackMaterial.h"
#include "Rendering/VisibilityMerge.h"
#include "Rendering/VisibilityRasterPass.h"
#include "Rendering/VisibilityResolvePass.h"
#include "Text/IdentityPool.h"
#if NORVES_ENABLE_STATS
#include "ObjectIdExportPass.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <iterator>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using namespace MegaGeometry::BvhCullLayout;

        // VT の要求のバッファの binding（megageometry.frag の VT_FEEDBACK_BINDING と同じ。材質のテクスチャ 1-6 の次）
        constexpr uint32_t VirtualTextureFeedbackBindingIndex = 7;
        // 地形の 2・3 層目のテクスチャの binding（megageometry.frag の terrain*Texture。土のアルベド・法線・ORM、岩肌の同じ 3 枚）
        constexpr uint32_t TerrainLayerTextureBindingFirst = 10;
        // 地形の混ぜ合わせの材質のサンプラーの異方性の上限
        constexpr uint32_t TerrainSamplerMaxAnisotropy = 16;
        constexpr uint32_t TerrainLayerTextureCount = 6;
        // 地形の地表の分類の地図の binding（megageometry.frag の terrainSurfaceMaskTexture。2・3 層目の 6 枚の次）
        constexpr uint32_t TerrainSurfaceMaskBindingIndex = 16;
        // 地形の遠景の地図の binding（megageometry.frag の terrainFarMapTexture。地表の分類の地図の次）
        constexpr uint32_t TerrainFarMapBindingIndex = 17;
        // megageometry.frag の環境 UBO。頂点の表と地形の枠に重ならない。
        constexpr uint32_t EnvironmentBindingIndex = 24;
        // 区間の発光テクスチャ（断片シェーダーだけが読む）
        constexpr uint32_t EmissiveTextureBindingIndex = 25;
        // MegaGeometryFragment.glsl の水たまり UBO と雨の遮蔽・水たまりの地図
        constexpr uint32_t PuddleSurfaceBindingIndex = 26;
        constexpr uint32_t OverheadHeightMapBindingIndex = 27;
        constexpr uint32_t PuddleFieldBindingIndex = 28;
        // MegaGeometryVertex.glsl のコマンドごとの拡張位置
        constexpr uint32_t DrawExtraBindingIndex = 29;
        // スプラットの配列 4 枚（18〜21）は TerrainBlendShading.h の TERRAIN_SPLAT_MEGA_*_BINDING を使う
        // スプラットの並びの UBO（23）は同じヘッダの TERRAIN_SPLAT_MEGA_PARAMS_BINDING を使う

        // 値を持たない起動引数（flag）があるか。起動引数は ApplicationProcessor の外（描画の層）でも読めるよう、
        // プロセスのコマンドラインを直接見る（VirtualShadowMapPass の --vsm-cache と同じ）
        bool HasProcessCommandLineFlag(const wchar_t *flag)
        {
#if defined(_WIN32)
            const wchar_t *commandLine = GetCommandLineW();
            if (commandLine == nullptr)
            {
                return false;
            }
            const size_t flagLength = std::wcslen(flag);
            for (const wchar_t *found = std::wcsstr(commandLine, flag); found != nullptr;
                 found = std::wcsstr(found + 1, flag))
            {
                // 引数の先頭から末尾までが flag と一致するものだけ（--mega-flat-path-x などを取り違えない）
                const bool bStartsArgument = found == commandLine || found[-1] == L' ' || found[-1] == L'"';
                const wchar_t next = found[flagLength];
                if (bStartsArgument && (next == L'\0' || next == L' ' || next == L'"'))
                {
                    return true;
                }
            }
#else
            (void)flag;
#endif
            return false;
        }
    } // namespace

    using namespace Container;

    namespace
    {
        constexpr uint32_t DEBUG_PAYLOAD_MODE_NONE = 0u;
        constexpr uint32_t DEBUG_PAYLOAD_MODE_CLUSTER_INDEX = 1u;
        constexpr uint32_t DEBUG_PAYLOAD_MODE_LOD_LEVEL = 2u;

        // ソフトウェアラスタの一覧（cluster_cull.comp の SwRasterBuffer）。先頭はパスごとの間接 dispatch の引数（x・y・z）と
        // 積もうとした数の 4 語ずつ（SW_RASTER_HEADER_WORDS = 8 語）で、その後にパスごとのコマンドの位置の列が続く。
        // 一覧の容量はパスごとのコマンド数まで（間接 dispatch の引数は 2 次元なので、x の上限 65535 を超えても y へ折り返す）
        constexpr uint32_t SwRasterHeaderWords = 8u;

        // 葉の列の1要素を受け持つスレッドの数（葉が持つクラスタの最大数）
        constexpr uint32_t BvhLeafSlots = MegaGeometry::GROUP_BVH_MAX_LEAF_CLUSTERS;
        static_assert(MegaGeometry::GROUP_BVH_MAX_LEVELS <= BvhLeafCounter,
                      "BVH の段のカウンタが葉の列のカウンタと重なります");

        // BVH のたどりの列の容量（要素。1 要素 = uvec2）。本数やメッシュによらず固定で、節の列 2 本（段ごとに入力と出力を
        // 入れ替える）と葉の列を並べる。超えた要素は積まずに数える（MEGA_CAPACITY の bvh_overflow）。
        // 大きさの目安: mega-stress 5 万個の既定の視点で、節の列の 1 段へ積もうとした数の最大が約 349 万、葉の列が約 115 万
        // （MEGA_CAPACITY の bvh_node_peak・bvh_leaf_peak）
        constexpr uint32_t BvhNodeQueueCapacity = 1u << 22;
        constexpr uint32_t BvhLeafQueueCapacity = 1u << 22;
        constexpr uint64_t BvhQueueEntries = 2ull * BvhNodeQueueCapacity + BvhLeafQueueCapacity;
        static_assert(BvhQueueEntries <= 0x3FFFFFFFull, "BVH の列の位置が uint32 に収まりません");
        static_assert(static_cast<uint64_t>(BvhLeafQueueCapacity) * BvhLeafSlots <= 0xFFFFFFFFull,
                      "葉の段のスレッドの番号が uint32 に収まりません");

        // 回した範囲の列の容量（範囲。1 範囲 = 64 席なので 400 万席まで溢れない）
        constexpr uint32_t BvhDeferCapacity = 1u << 16;
        // 回した節の列・クラスタの列の容量（要素。溢れたら 2 パス目は全部の根を見直す）
        constexpr uint32_t BvhDeferNodeCapacity = 1u << 21;
        constexpr uint32_t BvhDeferClusterCapacity = 1u << 22;
        constexpr uint64_t BvhPass2Words = BvhPass2BufferWords(BvhDeferCapacity, BvhDeferNodeCapacity, BvhDeferClusterCapacity);
        static_assert(BvhPass2Words <= 0x3FFFFFFFull, "2 パス目へ回す列の位置が uint32 に収まりません");

        // 記録の回数（1 から数える）から、ページの要求の重複を省く印を作る。0 は使わない（ページの表の初めの値）
        uint32_t PageRequestStampOf(uint64_t frameCount)
        {
            return static_cast<uint32_t>(frameCount % 0xFFFFFFFFull) + 1u;
        }

        // 可視クラスタの全体の列（Common/MegaGeometryCull.glsl の binding 23）。要素は uvec4（席・クラスタの番号・区画・区画の中の位置）で、
        // 全パス通しの固定容量（本数・区間の数によらない）。超えた要素は積まずに数える（MEGA_CAPACITY の visible_list_overflow）。
        // バナナ 100 万本と mega-stress 5 万個を 1920×1080 で 1% 移動・64 m 区画ストリーミングしたとき、
        // 列へ積もうとした数は最大約 482 万。既定の容量は約 3 割の余裕を持ち、1 要素につき列 16 バイトと照合の印 4 バイトを取る。
        // 大きさの目安: バナナ 1 万本 overview の 1 パス目で約 36 万クラスタ
        constexpr uint32_t DefaultVisibleListCapacity = 6u << 20;
        // 列の容量。比較の撮影（Game の --wasteland-finest-lod）は見える地形を全部最も細かい段で描き、1 視点で 600 万クラスタを
        // 超えるので、環境変数 NORVES_MEGA_VISIBLE_LIST_CAPACITY（既定の容量〜1 << 25）で広げる（開発ビルドだけ。
        // 最初に呼ばれたときに 1 回だけ読む。シェーダーは結んだバッファの長さで溢れを判定する）
        uint32_t ResolveVisibleListCapacity()
        {
#if NORVES_BUILD_DEVELOPMENT
            static const uint32_t capacity = []()
            {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
                const char *text = std::getenv("NORVES_MEGA_VISIBLE_LIST_CAPACITY");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
                if (text != nullptr && text[0] != '\0')
                {
                    char *end = nullptr;
                    const unsigned long value = std::strtoul(text, &end, 10);
                    if (end != text && *end == '\0' && value >= DefaultVisibleListCapacity && value <= (1ul << 25))
                    {
                        NORVES_LOG_INFO("MegaGeometryPass", "MEGA_VISIBLE_LIST_CAPACITY capacity=%lu source=env", value);
                        return static_cast<uint32_t>(value);
                    }
                }
                return DefaultVisibleListCapacity;
            }();
            return capacity;
#else
            return DefaultVisibleListCapacity;
#endif
        }
        uint64_t VisibleListBytesOf(uint32_t capacity)
        {
            return static_cast<uint64_t>(capacity) * 4u * sizeof(uint32_t);
        }
        // binning の数え（binding 24）。頭の語の位置は Common/MegaGeometryCull.glsl の BIN_* と一致（[0] = 列へ積もうとした数、
        // [BinCheckArgsWord..+2] = 照合の間接 dispatch の引数、[BinCountWord] = 区画の数、[BinSlotWord] = 区間の表の要素の数、
        // [BinSwCapacityWord] = ソフトの一覧の容量、[BinCheckStampWord] = 照合の印、[BinScatterArgsWord..+2] = 詰めた経路の書き出しの
        // 間接 dispatch の引数、[BinSectionCountWord] = 区間の数、[BinRecordCapacityWord] = 記録の枠の数（0 なら旧の経路）、
        // [BinRecordCommandBaseWord] = 記録用のコマンドの先頭、[BinRecordTableWord] = 記録の区間の表の区間のカウンタの中の先頭の語。
        // 20・21 はパスが列へ積んだ要素の範囲で GPU が書く）。頭の後ろに区画の数・区画の先頭（各 2 × 要素の数）と、
        // 旧の区間の接頭和（要素の数 + 1）が続く
        constexpr uint32_t BinListCounterWord = 0; // 全体の列へ積もうとした数（BIN_LIST_COUNTER）
        constexpr uint32_t BinCheckArgsWord = 4;
        constexpr uint32_t BinCountWord = 8;
        constexpr uint32_t BinSlotWord = 9;
        constexpr uint32_t BinSwCapacityWord = 10;
        constexpr uint32_t BinCheckStampWord = 11;
        constexpr uint32_t BinScatterArgsWord = 12;
        constexpr uint32_t BinSectionCountWord = 16;
        constexpr uint32_t BinRecordCapacityWord = 17;
        constexpr uint32_t BinRecordCommandBaseWord = 18;
        constexpr uint32_t BinRecordTableWord = 19;
        constexpr uint32_t BinHeaderWords = 32;
        // 区間の表の要素の数 slotCount に要る数えの語数
        constexpr uint64_t BinCounterWords(uint32_t slotCount)
        {
            return static_cast<uint64_t>(BinHeaderWords) + 5ull * slotCount + 1u;
        }
        // 詰めた経路の記録の区間の表（uvec2: P の先頭・数）の、区間のカウンタのバッファの中の先頭の語。
        // 記録を書く計算がバッファの途中から結ぶので、storage buffer の範囲のオフセットの整列（上限 256 バイト）にそろえる
        constexpr uint32_t BinRecordTableAlignWords = 64;
        constexpr uint32_t BinRecordTableWordBase(uint32_t slotCount)
        {
            return (slotCount + BinRecordTableAlignWords - 1u) / BinRecordTableAlignWords * BinRecordTableAlignWords;
        }
        // 統計の binning の語（Common/MegaGeometryCull.glsl の STAT_BIN_*）
        constexpr uint32_t StatBinListAttempted = 16;
        constexpr uint32_t StatBinOldCount = 17;
        constexpr uint32_t StatBinNewSw = 18;
        constexpr uint32_t StatBinOldSw = 19;
        constexpr uint32_t StatBinInvalid = 20;
        constexpr uint32_t StatBinDuplicate = 21;
        constexpr uint32_t StatBinSectionMismatch = 22;
        constexpr uint32_t StatBinNewHash = 23;
        constexpr uint32_t StatBinOldHash = 25;
        constexpr uint32_t StatBinNewSwHash = 27;
        constexpr uint32_t StatBinOldSwHash = 29;
        static_assert(StatBinOldSwHash + 2u <= StatsBufferWords, "binning の統計が統計のバッファに収まりません");
        // 統計の 2 パスの語（Common/MegaGeometryCull.glsl の STAT_TWOPASS_*。MEGA_TWOPASS）
        constexpr uint32_t StatTwoPassPass1Seats = 31;
        constexpr uint32_t StatTwoPassDeferRanges = 32;
        constexpr uint32_t StatTwoPassDeferSeats = 33;
        constexpr uint32_t StatTwoPassDeferEntries = 34;
        constexpr uint32_t StatTwoPassDeferOverflow = 35;
        constexpr uint32_t StatTwoPassPass2Tested = 36;
        constexpr uint32_t StatTwoPassPass2Passed = 37;
        constexpr uint32_t StatTwoPassDeferNodes = 38;
        constexpr uint32_t StatTwoPassDeferClusters = 39;
        constexpr uint32_t StatTwoPassNodeOverflow = 40;
        constexpr uint32_t StatTwoPassClusterOverflow = 41;
        static_assert(StatBinOldSwHash + 2u <= StatTwoPassPass1Seats && StatTwoPassClusterOverflow < StatsBufferWords,
                      "2 パスの統計が統計のバッファに収まりません");

        // 画素の大きさの判定（席の段）を使える描く範囲か: 描く範囲が描画先の全体（上下の反転は可）のときだけ判定する
        // （画素の中心の位置を、カリングと描画で同じに数えられるときだけ）
        bool IsPixelCullViewport(const RHI::Viewport &viewport, uint32_t width, uint32_t height)
        {
            const float fullWidth = static_cast<float>(width);
            const float fullHeight = static_cast<float>(height);
            const bool bUpright = viewport.y == 0.0f && viewport.height == fullHeight;
            const bool bFlipped = viewport.y == fullHeight && viewport.height == -fullHeight;
            return width > 0 && height > 0 && viewport.x == 0.0f && viewport.width == fullWidth && (bUpright || bFlipped);
        }

        // 手放したバッファ（作り直した IndirectDraw のバッファなど）を、パスが持ち続けるフレーム数。
        // 手放したフレームの記録（古い中身のコピーを含む）が終わった次のフレームで参照を落とす。GPU の完了までの保持は
        // RHI の遅延破棄（参照を落とした後の提出の完了で破棄する）が受け持つ。立ち上がりで列を倍々に伸ばすと古い物が
        // 数 GB になるので、フレーム数で長く持つと VRAM の山が上がる
        constexpr uint64_t RetiredBufferFrames = 0;

        bool IsFiniteSphere(const BoundingSphere &sphere)
        {
            return sphere.Radius > 0.0f && std::isfinite(sphere.Radius) && std::isfinite(sphere.CenterX) &&
                   std::isfinite(sphere.CenterY) && std::isfinite(sphere.CenterZ);
        }

        /**
         * @brief 影の判定に使うインスタンスの境界（ワールドの球）を求める
         *
         * プロキシの WorldBounds と、メッシュ全体のローカルの境界をワールド行列（行ベクトル規約の列優先の並びのまま = GLSL の mat4 と
         * 同じ読み方）で移した球の、両方を含む球。プロキシの WorldBounds は、メッシュの読み込みが済む前に決まった値のまま残ることが
         * あり（既定の小さな球）、それだけを信じると、実際の大きさより小さい境界で影のページの無効化・カリングが抜ける。
         * どちらか片方だけが使えるならそれ。どちらも無ければ false。
         */
        bool ResolveShadowBounds(const float *worldMatrix,
                                 const BoundingSphere &proxyBounds,
                                 const BoundingSphere &meshBounds,
                                 float (&outSphere)[4])
        {
            const bool bHasProxy = IsFiniteSphere(proxyBounds);
            float meshSphere[4] = {};
            bool bHasMesh = false;
            if (IsFiniteSphere(meshBounds))
            {
                const float local[3] = {meshBounds.CenterX, meshBounds.CenterY, meshBounds.CenterZ};
                float scale = 0.0f;
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    // GLSL の world[axis].xyz（列）。拡大率はその長さの最大
                    const float *column = worldMatrix + axis * 4;
                    scale = std::max(scale, std::sqrt(column[0] * column[0] + column[1] * column[1] + column[2] * column[2]));
                    meshSphere[axis] = worldMatrix[12 + axis] + local[0] * worldMatrix[0 + axis] + local[1] * worldMatrix[4 + axis] +
                                       local[2] * worldMatrix[8 + axis];
                }
                meshSphere[3] = meshBounds.Radius * scale;
                bHasMesh = std::isfinite(meshSphere[0]) && std::isfinite(meshSphere[1]) && std::isfinite(meshSphere[2]) &&
                           std::isfinite(meshSphere[3]) && meshSphere[3] > 0.0f;
            }
            if (bHasProxy && !bHasMesh)
            {
                outSphere[0] = proxyBounds.CenterX;
                outSphere[1] = proxyBounds.CenterY;
                outSphere[2] = proxyBounds.CenterZ;
                outSphere[3] = proxyBounds.Radius;
                return true;
            }
            if (!bHasMesh)
            {
                return false;
            }
            if (!bHasProxy)
            {
                std::memcpy(outSphere, meshSphere, sizeof(meshSphere));
                return true;
            }
            // 2 つの球を含む最小の球（片方がもう片方を含むならその大きいほう）
            const float proxy[4] = {proxyBounds.CenterX, proxyBounds.CenterY, proxyBounds.CenterZ, proxyBounds.Radius};
            const float delta[3] = {meshSphere[0] - proxy[0], meshSphere[1] - proxy[1], meshSphere[2] - proxy[2]};
            const float distance = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
            if (distance + meshSphere[3] <= proxy[3])
            {
                std::memcpy(outSphere, proxy, sizeof(proxy));
            }
            else if (distance + proxy[3] <= meshSphere[3])
            {
                std::memcpy(outSphere, meshSphere, sizeof(meshSphere));
            }
            else
            {
                const float radius = 0.5f * (distance + proxy[3] + meshSphere[3]);
                const float along = (radius - proxy[3]) / distance;
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    outSphere[axis] = proxy[axis] + delta[axis] * along;
                }
                outSphere[3] = radius;
            }
            return true;
        }

        // 影を落とすインスタンスの鍵（FNV-1a。値が違えば違う、というだけを期待する）。作り直した後の最初の表で、
        // 前に表を作ったときの並びを引くのにだけ使う
        uint64_t MixShadowInstanceKey(uint64_t key, uint64_t componentId)
        {
            constexpr uint64_t Prime = 1099511628211ull;
            uint64_t hash = 14695981039346656037ull;
            for (const uint64_t value : {key, componentId})
            {
                for (uint32_t shift = 0; shift < 64u; shift += 8u)
                {
                    hash = (hash ^ ((value >> shift) & 0xFFull)) * Prime;
                }
            }
            return hash;
        }

        // ページの範囲の常駐の区画の署名（ページを読み込むメッシュの常駐が変わったかを見分ける）
        uint64_t HashPageResidency(const Container::VariableArray<MegaGeometry::GeometryPageTable::Entry> &entries,
                                   uint32_t base, uint32_t count)
        {
            constexpr uint64_t Prime = 1099511628211ull;
            uint64_t hash = 14695981039346656037ull ^ count;
            const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(base) + count, entries.size());
            for (uint64_t index = base; index < end; ++index)
            {
                hash = (hash ^ entries[index].Region) * Prime;
            }
            return hash;
        }

        // VSM の無効化へ積む箱の上限（超えたら全ページを描き直す。VSM は矩形が 256 を超えると全ページにする）
        constexpr size_t ShadowInvalidationMaxBoxes = 4096;
        // MEGA_SHADOW_DIRTY を出す間隔（表を作った回数）
        constexpr uint32_t ShadowDirtyLogInterval = 120;

        bool IsMegaGeometryDebugPayloadMode(DebugViewMode mode)
        {
            return mode == DebugViewMode::MegaGeometryClusters ||
                   mode == DebugViewMode::LODLevel;
        }

        uint32_t GetMegaGeometryDebugPayloadMode(DebugViewMode mode, bool bSupported)
        {
            if (!bSupported)
            {
                return DEBUG_PAYLOAD_MODE_NONE;
            }

            if (mode == DebugViewMode::MegaGeometryClusters)
            {
                return DEBUG_PAYLOAD_MODE_CLUSTER_INDEX;
            }

            if (mode == DebugViewMode::LODLevel)
            {
                return DEBUG_PAYLOAD_MODE_LOD_LEVEL;
            }

            return DEBUG_PAYLOAD_MODE_NONE;
        }
    } // namespace

    // ========================================
    // コンストラクタ / デストラクタ
    // ========================================

    MegaGeometryPass::MegaGeometryPass(const MegaGeometryPassSettings &settings)
        : m_Settings(settings)
    {
        // 撮り比べ用に環境変数で指定した LOD の誤差の閾値（画素）は、品質ティアを切り替えても維持する。
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *value = std::getenv("NORVES_MEGA_LOD_ERROR_PX");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (value != nullptr && value[0] != '\0')
        {
            char *end = nullptr;
            const float threshold = std::strtof(value, &end);
            if (end != value && *end == '\0' && std::isfinite(threshold) && threshold > 0.0f)
            {
                m_Settings.LODBias = threshold;
                m_bLODBiasFromEnvironment = true;
                // 撮影の照合が差し替えの効きを確かめる行
                NORVES_LOG_INFO("MegaGeometryPass", "MEGA_LOD_ERROR_PX threshold=%.3f source=env",
                                static_cast<double>(threshold));
            }
        }

        // グループの BVH のたどりを切って、平らなクラスタの列だけで判定する（撮り比べ用。既定はたどる）
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *bvhValue = std::getenv("NORVES_MEGA_BVH");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (bvhValue != nullptr && (std::strcmp(bvhValue, "0") == 0 || std::strcmp(bvhValue, "off") == 0))
        {
            m_Settings.bUseGroupBVH = false;
        }
        // 既定は全インスタンスを BVH の経路でたどる。--mega-flat-path で平らな経路（cluster_cull.comp・FirstGroup の接頭和）へ戻す
        // 既定は描画・記録・ソフトの一覧を binning の結果で詰めて書く。--mega-binning=off で区間ごとのコマンドの経路へ戻す
        if (HasProcessCommandLineFlag(L"--mega-binning=off"))
        {
            m_Settings.bUseBinning = false;
        }
        if (HasProcessCommandLineFlag(L"--mega-flat-path"))
        {
            m_Settings.bUseGroupBVH = false;
        }

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *statsEveryFrameValue = std::getenv("NORVES_MEGA_STATS_EVERY_FRAME");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (statsEveryFrameValue != nullptr && std::strcmp(statsEveryFrameValue, "1") == 0)
        {
            m_Settings.bStatsEveryFrame = true;
        }

        // インスタンスの判定の距離（m）を環境変数で替えられるようにする（既定は距離で落とさない）
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *cullDistanceValue = std::getenv("NORVES_MEGA_INSTANCE_CULL_DISTANCE");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (cullDistanceValue != nullptr && cullDistanceValue[0] != '\0')
        {
            char *end = nullptr;
            const float distance = std::strtof(cullDistanceValue, &end);
            if (end != cullDistanceValue && *end == '\0' && std::isfinite(distance) && distance > 0.0f)
            {
                m_Settings.InstanceCullDistance = distance;
            }
        }
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *pixelCullValue = std::getenv("NORVES_MEGA_INSTANCE_PIXEL_CULL");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (pixelCullValue != nullptr && (std::strcmp(pixelCullValue, "0") == 0 || std::strcmp(pixelCullValue, "off") == 0))
        {
            m_Settings.bInstancePixelCull = false;
        }

        // 区間のコマンドの最大数を環境変数で替えられるようにする（本数を増やした測定で、描かれないクラスタを出さないため）
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        const char *maxDrawValue = std::getenv("NORVES_MEGA_MAX_DRAW_COUNT");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (maxDrawValue != nullptr && maxDrawValue[0] != '\0')
        {
            char *end = nullptr;
            const unsigned long long maxDraw = std::strtoull(maxDrawValue, &end, 10);
            // コマンドは 2 パス分が 1 本のバッファに並び、バイト位置が 31 ビットに収まる範囲に限る
            if (end != maxDrawValue && *end == '\0' && maxDraw > 0 && maxDraw <= (0x7FFFFFFFull / sizeof(MegaGeometry::DrawIndexedIndirectCommand)) / 2u)
            {
                m_Settings.MaxDrawCount = static_cast<uint32_t>(maxDraw);
            }
        }
    }

    MegaGeometryPass::~MegaGeometryPass()
    {
        if (IsInitialized())
        {
            Shutdown();
        }
    }

    void MegaGeometryPass::SetLODBias(float bias)
    {
        if (!std::isfinite(bias) || bias <= 0.0f)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "LOD の誤差の閾値には正の有限値を指定してください。現在の値を維持します（指定値=%g）",
                               static_cast<double>(bias));
            return;
        }
        if (!m_bLODBiasFromEnvironment)
        {
            m_Settings.LODBias = bias;
        }
    }

    // ========================================
    // Initialize
    // ========================================

    bool MegaGeometryPass::Initialize(ViewRenderContext &context)
    {
        m_Device = context.Device;
        if (!m_Device)
        {
            return false;
        }

        // まとめたカリング・描画は、メッシュのクラスタ配列をデバイスアドレスで引き、コマンドの firstInstance で
        // 描画情報を引く。どちらかが無いデバイスではパスを無効にする
        {
            const auto &initCaps = m_Device->GetCapabilities();
            if (!initCaps.bBufferDeviceAddress || !initCaps.bDrawIndirectFirstInstance)
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_BATCH_UNSUPPORTED buffer_device_address=%d "
                                 "draw_indirect_first_instance=%d "
                                 "まとめたカリング・描画に対応しないため、パスは無効化されます",
                                 initCaps.bBufferDeviceAddress ? 1 : 0,
                                 initCaps.bDrawIndirectFirstInstance ? 1 : 0);
                m_bInitialized = true;
                return true;
            }
        }

        // カリングコンピュートシェーダーの読み込み
        if (context.ShaderMgr)
        {
            m_CullShader = context.ShaderMgr->LoadShader(
                "cluster_cull.comp", RHI::ShaderStage::Compute);
        }
        if (!m_CullShader)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "カリングシェーダーの読み込みに失敗。パスは無効化されます");
            m_bInitialized = true;
            return true;
        }

        // カリング用GPUリソース作成
        if (!CreateCullResources(m_Device))
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "カリング用GPUリソースの作成に失敗");
            return false;
        }

        // カリングコンピュートパイプライン作成
        RHI::ComputePipelineDesc cullPipelineDesc;
        cullPipelineDesc.computeShader = m_CullShader;
        cullPipelineDesc.descriptorSetLayouts.push_back(BuildCullDescriptorSetDesc());
        m_CullPipeline = m_Device->CreateComputePipeline(cullPipelineDesc);
        if (!m_CullPipeline)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "カリングパイプラインの作成に失敗");
            return false;
        }

        // 常駐の表へ差分を散在書き込みするパイプライン。作れなければ表を書けないので、パスを無効にする
        if (context.ShaderMgr)
        {
            m_SceneScatterShader = context.ShaderMgr->LoadShader("mega_scene_scatter.comp", RHI::ShaderStage::Compute);
        }
        if (m_SceneScatterShader)
        {
            RHI::ComputePipelineDesc scatterPipelineDesc;
            scatterPipelineDesc.computeShader = m_SceneScatterShader;
            scatterPipelineDesc.descriptorSetLayouts.push_back(BuildSceneScatterDescriptorSetDesc());
            m_SceneScatterPipeline = m_Device->CreateComputePipeline(scatterPipelineDesc);
        }
        if (!m_SceneScatterPipeline)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "常駐の表の散在書き込みのパイプラインを作れません。パスは無効化されます");
            m_CullPipeline.reset();
            m_bInitialized = true;
            return true;
        }

        // グループの BVH をたどるカリング（BVH を持つメッシュ用）。作れなければ BVH は使わず、平らなクラスタの列で判定する
        if (context.ShaderMgr)
        {
            m_BvhCullShader = context.ShaderMgr->LoadShader(
                "cluster_bvh_cull.comp", RHI::ShaderStage::Compute);
        }
        if (m_BvhCullShader)
        {
            RHI::ComputePipelineDesc bvhPipelineDesc;
            bvhPipelineDesc.computeShader = m_BvhCullShader;
            bvhPipelineDesc.descriptorSetLayouts.push_back(BuildCullDescriptorSetDesc());
            m_BvhCullPipeline = m_Device->CreateComputePipeline(bvhPipelineDesc);
        }
        if (!m_BvhCullPipeline)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "MEGA_BVH_UNAVAILABLE BVH "
                                                   "をたどるカリングを作れないため、平らなクラスタの列で判定します");
        }

        // 可視クラスタの binning の接頭和と、開発ビルドの新旧の照合（どちらもカリングと同じディスクリプタセットの形）。
        // 作れなくても描画は区間ごとのコマンドで続ける
        const auto createBinPipeline = [&](const char *path, RHI::ShaderPtr &shader, RHI::PipelinePtr &pipeline) -> void
        {
            if (context.ShaderMgr)
            {
                shader = context.ShaderMgr->LoadShader(path, RHI::ShaderStage::Compute);
            }
            if (shader)
            {
                RHI::ComputePipelineDesc binPipelineDesc;
                binPipelineDesc.computeShader = shader;
                binPipelineDesc.descriptorSetLayouts.push_back(BuildCullDescriptorSetDesc());
                pipeline = m_Device->CreateComputePipeline(binPipelineDesc);
            }
            if (!pipeline)
            {
                NORVES_LOG_WARNING("MegaGeometryPass", "MEGA_BIN_UNAVAILABLE shader=%s", path);
            }
        };
        createBinPipeline("mega_bin_prefix.comp", m_BinPrefixShader, m_BinPrefixPipeline);
        if (m_Settings.bUseBinning)
        {
            createBinPipeline("mega_bin_scatter.comp", m_BinScatterShader, m_BinScatterPipeline);
        }
#if NORVES_BUILD_DEVELOPMENT
        createBinPipeline("mega_bin_check.comp", m_BinCheckShader, m_BinCheckPipeline);
#endif

        // 遮蔽カリング（2パス）の HZB。作れなければ従来の1回の判定で描く
        // 前のフレームの HZB を残すため 2 枚を交互に作る
        m_bHiZReady = m_HiZ[0].Initialize(m_Device, context.ShaderMgr) && m_HiZ[1].Initialize(m_Device, context.ShaderMgr);

        // GBuffer描画用シェーダーの読み込み（MegaGeometry専用GBuffer互換シェーダー）
        if (context.ShaderMgr)
        {
            m_DrawVertexShader = context.ShaderMgr->LoadShader(
                "megageometry.vert", RHI::ShaderStage::Vertex);
            m_DrawFragmentShader = context.ShaderMgr->LoadShader(
                "megageometry.frag", RHI::ShaderStage::Pixel);
            const auto loadOptionalShader = [&context](const char *path, RHI::ShaderStage stage) -> RHI::ShaderPtr
            {
                try
                {
                    return context.ShaderMgr->LoadShader(path, stage);
                }
                catch (...)
                {
                    // 読めない変種だけ通常の描画へ戻す。
                    return {};
                }
            };
            m_DrawClearanceFragmentShader = loadOptionalShader("megageometry_clearance.frag", RHI::ShaderStage::Pixel);
            m_DrawCrossfadeFragmentShader = loadOptionalShader("megageometry_crossfade.frag", RHI::ShaderStage::Pixel);
            m_DrawExtVertexShader = loadOptionalShader("megageometry_ext.vert", RHI::ShaderStage::Vertex);
            m_DrawExtFragmentShader = loadOptionalShader("megageometry_ext.frag", RHI::ShaderStage::Pixel);
            m_DrawCrossfadeExtFragmentShader = loadOptionalShader("megageometry_crossfade_ext.frag", RHI::ShaderStage::Pixel);
        }
        if (!m_DrawVertexShader || !m_DrawFragmentShader)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "GBuffer描画シェーダーの読み込みに失敗");
            return false;
        }

        // フレームの環境を借りられないときは、変更しない既定値を使う。
        RHI::BufferDesc defaultEnvironmentDesc(sizeof(GPUEnvironmentParams),
                                               RHI::ResourceUsage::ConstantBuffer,
                                               true,
                                               "MegaGeometry_DefaultEnvironmentUBO");
        m_DefaultEnvironmentBuffer = m_Device->CreateBuffer(defaultEnvironmentDesc);
        if (!m_DefaultEnvironmentBuffer)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "既定の環境 UBO の作成に失敗しました");
            return false;
        }
        const GPUEnvironmentParams defaultEnvironment = MakeDefaultEnvironmentGpuParams();
        m_DefaultEnvironmentBuffer->Update(&defaultEnvironment, sizeof(defaultEnvironment));

        // フレームの定数を借りられないときは両方の地図を無効にする。
        RHI::BufferDesc defaultPuddleDesc(sizeof(PuddleSurfaceGpuParams),
                                          RHI::ResourceUsage::ConstantBuffer,
                                          true,
                                          "MegaGeometry_DefaultPuddleSurfaceUBO");
        m_DefaultPuddleSurfaceBuffer = m_Device->CreateBuffer(defaultPuddleDesc);
        if (!m_DefaultPuddleSurfaceBuffer)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "既定の水たまり UBO の作成に失敗しました");
            return false;
        }
        const PuddleSurfaceGpuParams defaultPuddle{};
        m_DefaultPuddleSurfaceBuffer->Update(&defaultPuddle, sizeof(defaultPuddle));

        // デフォルトPBRテクスチャの作成
        auto createDefault1x1 = [this](const char *debugName, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> RHI::TexturePtr
        {
            RHI::TextureDesc texDesc;
            texDesc.Width = 1;
            texDesc.Height = 1;
            texDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
            texDesc.Usage = RHI::ResourceUsage::ShaderRead;
            texDesc.DebugName = debugName;

            auto tex = m_Device->CreateTexture(texDesc);
            if (tex)
            {
                uint8_t pixel[4] = {r, g, b, a};
                tex->Update(pixel, 4, 4);
            }
            return tex;
        };

        m_DefaultWhiteTexture = createDefault1x1("MegaGeometry_DefaultWhite", 255, 255, 255, 255);
        m_DefaultFlatNormalTexture = createDefault1x1("MegaGeometry_DefaultFlatNormal", 128, 128, 255, 255);
        m_DefaultBlackTexture = createDefault1x1("MegaGeometry_DefaultBlack", 0, 0, 0, 255);

        if (!m_DefaultWhiteTexture || !m_DefaultFlatNormalTexture || !m_DefaultBlackTexture)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "デフォルトPBRテクスチャの作成に失敗");
            return false;
        }

        // デフォルトLinearサンプラーの作成
        RHI::SamplerDesc sampDesc;
        sampDesc.filterMin = RHI::FilterMode::Linear;
        sampDesc.filterMag = RHI::FilterMode::Linear;
        sampDesc.filterMip = RHI::FilterMode::Linear;
        sampDesc.addressU = RHI::TextureAddressMode::Wrap;
        sampDesc.addressV = RHI::TextureAddressMode::Wrap;
        sampDesc.addressW = RHI::TextureAddressMode::Wrap;
        m_DefaultLinearSampler = m_Device->CreateSampler(sampDesc);
        if (!m_DefaultLinearSampler)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "デフォルトサンプラーの作成に失敗");
            return false;
        }

        // 地形の混ぜ合わせの材質のサンプラー。地面は目の高さから浅い角度で見るので、等方のフィルタでは画面の縦の縮みに
        // 合わせて横もぼける。異方性 16（Vulkan が samplerAnisotropy の装置に保証する上限の最小値）で標本する
        RHI::SamplerDesc terrainSampDesc = sampDesc;
        terrainSampDesc.filterMin = RHI::FilterMode::Anisotropic;
        terrainSampDesc.filterMag = RHI::FilterMode::Anisotropic;
        terrainSampDesc.filterMip = RHI::FilterMode::Anisotropic;
        terrainSampDesc.maxAnisotropy = TerrainSamplerMaxAnisotropy;
        ApplyTerrainSamplerOverride(terrainSampDesc, "MegaGeometry");
        m_TerrainSampler = m_Device->CreateSampler(terrainSampDesc);
        if (!m_TerrainSampler)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "地形のサンプラーの作成に失敗");
            return false;
        }

        // 未使用の枠も 2D 配列のビューで埋める。両方の層を透明な黒にする
        RHI::TextureDesc splatFallbackDesc;
        splatFallbackDesc.Width = 1u;
        splatFallbackDesc.Height = 1u;
        splatFallbackDesc.ArraySize = 2u;
        splatFallbackDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
        splatFallbackDesc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
        splatFallbackDesc.DebugName = "MegaGeometry_DefaultTerrainSplatArray";
        m_DefaultTerrainSplatArray = m_Device->CreateTexture(splatFallbackDesc);
        if (!m_DefaultTerrainSplatArray)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "スプラットの代替配列テクスチャの作成に失敗");
            return false;
        }
        const uint8_t splatFallbackPixel[4] = {0u, 0u, 0u, 0u};
        for (uint32_t layer = 0; layer < splatFallbackDesc.ArraySize; ++layer)
        {
            m_DefaultTerrainSplatArray->Update(splatFallbackPixel, sizeof(splatFallbackPixel),
                                                sizeof(splatFallbackPixel), 0u, layer);
        }

        // 重みの地図の端で反対側が混ざらないよう、線形の標本を端に固定する
        RHI::SamplerDesc splatSamplerDesc = sampDesc;
        splatSamplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        splatSamplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        splatSamplerDesc.addressW = RHI::TextureAddressMode::Clamp;
        m_TerrainSplatSampler = m_Device->CreateSampler(splatSamplerDesc);
        if (!m_TerrainSplatSampler)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "スプラットのサンプラーの作成に失敗");
            return false;
        }

        m_bInitialized = true;
        NORVES_LOG_INFO("MegaGeometryPass", "初期化完了 (MaxDrawCount: %u)", m_Settings.MaxDrawCount);
        return true;
    }

    // ========================================
    // Shutdown
    // ========================================

    void MegaGeometryPass::Shutdown()
    {
        SetHighlightPlanEnabled(false);
#if NORVES_ENABLE_STATS
        m_ObjectIdRedrawRecord = {};
        m_ObjectIdRedrawPipelines = {};
        m_ObjectIdRedrawDepthFormat = RHI::Format::UNKNOWN;
#endif
        m_CullPipeline.reset();
        m_CullShader.reset();
        m_BvhCullPipeline.reset();
        m_BvhCullShader.reset();
        m_BvhQueueBuffer.reset();
        m_BvhCounterBuffer.reset();
        m_BvhPass2Buffer.reset();
        m_bBvhQueueAllocFailedLogged = false;
        m_LoggedBvhInstances = 0xFFFFFFFFu;
        m_LoggedBvhLevels = 0xFFFFFFFFu;
        m_LoggedFlatInstances = 0xFFFFFFFFu;
        m_BinPrefixPipeline.reset();
        m_BinPrefixShader.reset();
        m_BinScatterPipeline.reset();
        m_BinScatterShader.reset();
        m_BinCheckPipeline.reset();
        m_BinCheckShader.reset();
        m_VisibleListBuffer.reset();
        m_BinCounterBuffer.reset();
        m_BinCounterCapacity = 0;
        m_BinCheckMarkBuffer.reset();
        m_bBinCheckMarksCleared = false;
        m_bVisibleListAllocFailedLogged = false;
        m_VisibleListPeak = 0;
        m_bBinCheckLoggedOnce = false;
        m_bBinMismatchLogged = false;
        m_VisibilityPlan = VisibilityDrawPlan{};
        ReleaseVisibilityDrawBuffers(nullptr);
        m_IndirectDrawBuffer.reset();
        m_DrawCountBuffer.reset();
        m_DrawInfoBuffer.reset();
        m_DrawExtraBuffer.reset();
        m_SwRasterBuffer.reset();
        m_SwRasterBufferCapacity = 0;
        m_SwRasterCapacity = 0;
        m_bSwRasterBinned = false;
        m_CommandCapacity = 0;
        m_CounterCapacity = 0;
        m_IndirectDrawBufferHandle = {};
        m_DrawCountBufferHandle = {};
        m_MegaGeometryCompleteHandle = {};
        m_FrameSlots.Clear();
        m_bFrameSlotMeshOwnersHeld = false;
        m_PreparedSceneTables = PreparedSceneTables{};
        m_SceneScatterPipeline.reset();
        m_SceneScatterShader.reset();
        m_SlotTableBuffer.reset();
        m_SlotTableCapacity = 0;
        m_InstanceTableBuffer.reset();
        m_ShadowTableBuffer.reset();
        m_InstanceTableCapacity = 0;
        m_MeshTableBuffer.reset();
        m_MeshTableCapacity = 0;
        m_RangeBoundsBuffer.reset();
        m_RangeBoundsCapacity = 0;
        m_RangeBoundsRowCount = 0;
        m_SlotRowCopies.clear();
        m_SlotRowStates.clear();
        m_SlotRowChangedStamps.clear();
        m_SceneUpdateStamp = 0;
        m_EntryCopies.clear();
        m_EntryCopyCount = 0;
        m_ShadowRowCopies.clear();
        m_ShadowRowCopyCount = 0;
        m_SceneUploadRows.clear();
        m_bSceneUploadAllRows = true;
        m_bSceneUploadCopiesAreSceneTables = false;
        m_MeshCopies.clear();
        m_bMeshCopiesValid = false;
        m_bSceneRowsAllDirty = true;
        m_SceneDirtyPositions.clear();
        m_bSceneSlotsDirty = true;
        m_SceneUploadStats = SceneUploadStats{};
        m_ShadowRecords.clear();
        m_ShadowDirtyMarks.clear();
        m_ShadowDirtyPositions.clear();
        m_bShadowRebuildPending = false;
        m_ShadowPreviousInstances.clear();
        m_ShadowPreviousRecords.clear();
        m_ShadowMeshes.clear();
        m_ShadowPageTableVersion = ~0ull;
        m_ShadowPageEntries.clear();
        m_ShadowInvalidation = MegaGeometryShadowInvalidation{};
        m_ShadowDirtyStats = ShadowDirtyStats{};
        m_SceneTables = SceneTables{};
        m_bSceneTablesValid = false;
        m_bSceneTablesBvhAvailable = false;
        m_SceneInstanceRows.clear();
        m_SceneInstanceHandles.clear();
        m_SceneMeshSources.clear();
        m_SceneSkippedMeshes.clear();
        m_SceneMeshLiveCounts.clear();
        m_SceneFlatHoles.clear();
        m_SceneFlatHoleCount = 0;
        m_SceneTableDirtyMarks.clear();
        m_SceneTableDirtyPositions.clear();
        m_SceneTablesCheck = SceneTables{};
        m_SceneTablesCheckRecords.clear();
        m_SceneTablesCheckRows.clear();
        m_SceneTablesStats = SceneTablesStats{};
        m_RenderFrameCount = 0;
        m_LastRenderFrameSerial = 0;
        m_bUnsetFrameSerialWarned = false;
        m_DummyStatsBuffer.reset();
        m_RetiredBuffers.clear();
#if NORVES_BUILD_DEVELOPMENT
        {
            Thread::ScopedLock lock(m_GpuSceneVramMutex);
            m_GpuSceneBuffers.clear();
            m_GpuSceneVramStats = GpuSceneVramStats{};
            m_GpuSceneDevicePeakBuffers.clear();
            m_LastLoggedGpuSceneDevicePeakBytes = 0;
        }
#endif
        m_OcclusionFrameCount = 0;
        // まだ渡っていない統計は受け取らない（読み戻し先は GPU の完了の後にフレームの持ち主へ戻る）
        m_StatsReadback.CancelPending();
        m_PendingStats.clear();
        m_bStatsLoggedOnce = false;
        m_bStatsEpochActive = false;
        m_bDropOcclusionContinuity = false;
        m_bOcclusionFallbackLogged = false;
        m_bBatchUnsupportedLogged = false;
        m_HiZ[0].Shutdown();
        m_HiZ[1].Shutdown();
        m_HiZContracts[0] = MegaHiZContract{};
        m_HiZContracts[1] = MegaHiZContract{};
        m_HiZIndex = 0;
        m_bHiZReady = false;
        m_PrevHiZStatus = MegaPrevHiZStatus::Missing;
        m_bPrevHiZLogged = false;
        m_PrevHiZReadyCount = 0;
        m_PrevHiZNotReadyCount = 0;

        ResetDrawPipelines();
        m_ProgramRegistry = nullptr;
        m_ProgramRegistryRevision = 0;
        m_bProgramRasterFrame = false;
#if NORVES_ENABLE_LOGGING
        m_WarnedPrograms.clear();
#endif
        m_DrawVertexShader.reset();
        m_DrawFragmentShader.reset();
        m_DrawClearanceFragmentShader.reset();
        m_DrawCrossfadeFragmentShader.reset();
        m_DrawExtVertexShader.reset();
        m_DrawExtFragmentShader.reset();
        m_DrawCrossfadeExtFragmentShader.reset();

        m_GBufferRenderPass.reset();
        m_GBufferFramebuffer.reset();
        m_SecondGBufferRenderPass.reset();
        m_SecondGBufferFramebuffer.reset();
        m_AlbedoTexture.reset();
        m_NormalTexture.reset();
        m_MaterialTexture.reset();
        m_EmissiveTexture.reset();
        m_DepthTexture.reset();
        m_VelocityTexture.reset();
        m_GBufferAlbedoHandle = {};
        m_GBufferNormalHandle = {};
        m_GBufferMaterialHandle = {};
        m_GBufferEmissiveHandle = {};
        m_GBufferDepthHandle = {};
        m_GBufferVelocityHandle = {};
        m_PuddleFieldHandle = {};

        m_DefaultEnvironmentBuffer.reset();
        m_DefaultPuddleSurfaceBuffer.reset();
        m_DefaultWhiteTexture.reset();
        m_DefaultFlatNormalTexture.reset();
        m_DefaultBlackTexture.reset();
        m_ConstantMaterialTextures.reset();
        m_DefaultLinearSampler.reset();
        m_TerrainSampler.reset();
        m_TerrainSplatSampler.reset();
        m_DefaultTerrainSplatArray.reset();

        m_Instances.clear();
        m_LodCrossfadePositions.clear();
        m_HighlightPositions.clear();
        m_SectionLodCrossfadeStamps.clear();
        m_LodCrossfadeStamp = 0;
        m_SceneInstanceDeltas.clear();
#if NORVES_BUILD_DEVELOPMENT
        m_SceneInstanceDeltaStats = SceneInstanceDeltaStats{};
#endif
        m_InstanceSourceRevision = 0;
        m_InstanceSourceProxies = nullptr;
        m_bPreferRenderGraphGBufferResources = false;
        m_bGBufferRenderPassUsesRenderGraphAttachmentStates = false;
        m_bMegaGeometryDebugPayloadUnsupportedWarned = false;

        m_bInitialized = false;
    }

    // ========================================
    // Setup
    // ========================================

    MegaGeometryPass::MegaMeshInstance MegaGeometryPass::MakeMegaMeshInstance(const MegaGeometryProxy &proxy)
    {
        MegaMeshInstance instance;
        instance.ObjectId = proxy.ObjectId;
        instance.ComponentId = proxy.ComponentId;
        instance.Handle = proxy.MegaMeshHandle;
        std::memcpy(instance.WorldMatrix, &proxy.WorldTransform, sizeof(float) * 16);
        std::memcpy(instance.PreviousWorldMatrix, &proxy.PreviousWorldTransform, sizeof(float) * 16);
        instance.Tint = PackLODCrossfadeIntoTint(proxy.Tint, proxy.LODCrossfadeValue);
        instance.bLodCrossfade = proxy.LODCrossfadeValue != 0.0f;
        instance.Highlight = SanitizeHighlightTag(proxy.Highlight);
        instance.VariationSeed = proxy.VariationSeed;
        instance.bCastShadow = proxy.bCastShadow;
        instance.WorldBounds = proxy.WorldBounds;
        instance.SceneSlot = proxy.SceneSlot;
        return instance;
    }

    void MegaGeometryPass::UpdateInstancePositions(size_t position)
    {
        if (m_Instances[position].bLodCrossfade)
        {
            m_LodCrossfadePositions.insert(position);
        }
        else if (!m_LodCrossfadePositions.empty())
        {
            m_LodCrossfadePositions.erase(position);
        }
        if (m_Instances[position].Highlight != HighlightTag::None)
        {
            m_HighlightPositions.insert(position);
        }
        else if (!m_HighlightPositions.empty())
        {
            m_HighlightPositions.erase(position);
        }
    }

    bool MegaGeometryPass::PatchInstancesFromChangedSlots(const ViewRenderContext &context)
    {
        const MegaGeometryMirror &mirror = *context.SnapshotMegaMirror;
        const auto &proxies = *context.SnapshotMegaGeometryProxies;
        const size_t oldSize = m_Instances.size();
        const size_t newSize = proxies.size();
        constexpr uint32_t NoPosition = 0xFFFFFFFFu;

        // 外れた席は位置へ引けない。残った席と、写しが知らせた位置の両方を確かめてから書く
        bool bMissingSlot = false;
        Container::VariableArray<uint32_t> positions;
        positions.reserve(context.SnapshotMegaChangedSlots->size());
        for (const uint32_t slot : *context.SnapshotMegaChangedSlots)
        {
            uint32_t position = 0;
            if (!mirror.TryGetPositionBySlot(slot, position))
            {
                bMissingSlot = true;
                continue;
            }
            if (position >= newSize || slot == 0 || proxies[position].SceneSlot != slot || !proxies[position].IsValid())
            {
                return false;
            }
            positions.push_back(position);
        }
        std::sort(positions.begin(), positions.end());
        positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
        size_t appended = 0;
        bool bStructureChanged = oldSize != newSize;
        for (const uint32_t position : positions)
        {
            if (position >= oldSize)
            {
                ++appended;
                continue;
            }
            const MegaMeshInstance &before = m_Instances[position];
            const MegaGeometryProxy &proxy = proxies[position];
            bStructureChanged |= before.ObjectId != proxy.ObjectId || before.ComponentId != proxy.ComponentId ||
                                 before.SceneSlot != proxy.SceneSlot;
        }
        // 並びの変わらない差分では、引けない席は従来どおり作り直す
        if (!bStructureChanged && bMissingSlot)
        {
            return false;
        }
        if (newSize > oldSize && appended != newSize - oldSize)
        {
            return false;
        }

        uint32_t moved = 0;
        uint32_t removed = 0;
        uint32_t added = 0;
        bool bResync = false;
        if (bStructureChanged)
        {
            NORVES_PROFILE_SCOPE("MegaGeometryPass.PatchStructuralInstances");
            for (const uint32_t position : mirror.GetChangedPositions())
            {
                if (position < newSize && !std::binary_search(positions.begin(), positions.end(), position))
                {
                    return false;
                }
            }
            // 並びを運ぶには、席の割り当てと影の記録が確定している必要がある
            if (m_bSceneSlotsDirty || !m_bSceneSlotsPatchable || m_bShadowRebuildPending || newSize >= NoPosition ||
                oldSize >= NoPosition)
            {
                return false;
            }
            // 表を作ったときの位置ごとの記録が揃っていなければ、安全に運べない
            if (m_ShadowRecords.size() != oldSize || m_ShadowDirtyMarks.size() != oldSize ||
                m_SceneTableDirtyMarks.size() != oldSize || m_SceneInstanceRows.size() != oldSize ||
                m_SceneInstanceHandles.size() != oldSize || m_SceneComposeRecords.size() != oldSize)
            {
                return false;
            }

            struct InstanceKey
            {
                uint64_t ObjectId;
                uint64_t ComponentId;
                bool operator==(const InstanceKey &other) const
                {
                    return ObjectId == other.ObjectId && ComponentId == other.ComponentId;
                }
            };
            struct InstanceKeyHash
            {
                size_t operator()(const InstanceKey &key) const
                {
                    return static_cast<size_t>(MixShadowInstanceKey(key.ObjectId, key.ComponentId));
                }
            };
            struct PreviousEntry
            {
                uint32_t Position = 0;
                uint32_t NewPosition = NoPosition;
                MegaMeshInstance Instance;
                ShadowInstanceRecord Shadow;
                ShadowInstanceRecord Compose;
                uint32_t Row = NoPosition;
                uint64_t Handle = 0;
                uint8_t ShadowDirty = 0;
                uint8_t TableDirty = 0;
            };
            struct PositionPlan
            {
                uint32_t Position = 0;
                uint32_t Previous = NoPosition;
                bool bStructural = false;
            };

            Container::VariableArray<PreviousEntry> previous;
            Container::VariableArray<PositionPlan> plans;
            Container::UnorderedMap<InstanceKey, uint32_t, InstanceKeyHash> byKey;
            Container::UnorderedMap<uint32_t, uint32_t> byPosition;
            Container::UnorderedMap<uint32_t, uint32_t> bySlot;
            const size_t candidateCount = positions.size() + (oldSize > newSize ? oldSize - newSize : 0u);
            previous.reserve(candidateCount);
            plans.reserve(positions.size());
            byKey.reserve(candidateCount);
            byPosition.reserve(candidateCount);
            bySlot.reserve(candidateCount);
            const auto savePrevious = [&](uint32_t position) -> bool
            {
                const MegaMeshInstance &instance = m_Instances[position];
                if (instance.ObjectId == 0 || instance.SceneSlot == 0 || instance.TableSlot != instance.SceneSlot ||
                    instance.TableSlot >= m_SceneSlotSeen.size() || m_SceneSlotSeen[instance.TableSlot] == 0u)
                {
                    return false;
                }
                const uint32_t index = static_cast<uint32_t>(previous.size());
                if (!byKey.emplace(InstanceKey{instance.ObjectId, instance.ComponentId}, index).second ||
                    !byPosition.emplace(position, index).second || !bySlot.emplace(instance.SceneSlot, index).second)
                {
                    return false;
                }
                PreviousEntry entry;
                entry.Position = position;
                entry.Instance = instance;
                entry.Shadow = m_ShadowRecords[position];
                entry.Compose = m_SceneComposeRecords[position];
                entry.Row = m_SceneInstanceRows[position];
                entry.Handle = m_SceneInstanceHandles[position];
                entry.ShadowDirty = m_ShadowDirtyMarks[position];
                entry.TableDirty = m_SceneTableDirtyMarks[position];
                previous.push_back(entry);
                return true;
            };

            for (const uint32_t position : positions)
            {
                PositionPlan plan;
                plan.Position = position;
                if (position >= oldSize)
                {
                    plan.bStructural = true;
                }
                else
                {
                    const MegaMeshInstance &before = m_Instances[position];
                    const MegaGeometryProxy &proxy = proxies[position];
                    plan.bStructural = before.ObjectId != proxy.ObjectId || before.ComponentId != proxy.ComponentId ||
                                       before.SceneSlot != proxy.SceneSlot;
                    if (plan.bStructural && !savePrevious(position))
                    {
                        return false;
                    }
                }
                plans.push_back(plan);
            }
            for (size_t position = newSize; position < oldSize; ++position)
            {
                if (!savePrevious(static_cast<uint32_t>(position)))
                {
                    return false;
                }
            }

            // 前の候補と ObjectId・ComponentId の組で対応させる。移動した物は席も変わらない
            for (PositionPlan &plan : plans)
            {
                if (!plan.bStructural)
                {
                    continue;
                }
                const MegaGeometryProxy &proxy = proxies[plan.Position];
                if (proxy.ObjectId == 0)
                {
                    return false;
                }
                const auto found = byKey.find(InstanceKey{proxy.ObjectId, proxy.ComponentId});
                if (found != byKey.end())
                {
                    PreviousEntry &entry = previous[found->second];
                    if (entry.NewPosition != NoPosition || entry.Instance.SceneSlot != proxy.SceneSlot)
                    {
                        return false;
                    }
                    entry.NewPosition = plan.Position;
                    plan.Previous = found->second;
                }
            }
            for (const PositionPlan &plan : plans)
            {
                if (!plan.bStructural || plan.Previous != NoPosition)
                {
                    continue;
                }
                const MegaGeometryProxy &proxy = proxies[plan.Position];
                // 0 番は空行の席なので、席を持たない物は全量の同期で足す。
                if (proxy.SceneSlot == 0u)
                {
                    return false;
                }
                const uint32_t tableSlot = proxy.SceneSlot;
                if (tableSlot < m_SceneSlotSeen.size() && m_SceneSlotSeen[tableSlot] != 0u)
                {
                    const auto occupied = bySlot.find(proxy.SceneSlot);
                    if (occupied == bySlot.end() || previous[occupied->second].NewPosition != NoPosition)
                    {
                        return false;
                    }
                }
                // 再利用した席の前の変換が別の物のままなら、前の HZB を使わせない
                const bool bReused = (tableSlot < m_SceneSlotSeen.size() && m_SceneSlotSeen[tableSlot] != 0u) ||
                                     (tableSlot < m_SlotRowStates.size() && m_SlotRowStates[tableSlot] != 0u);
                if (bReused && std::memcmp(&proxy.PreviousWorldTransform, &proxy.WorldTransform,
                                           sizeof(proxy.WorldTransform)) != 0)
                {
                    bResync = true;
                }
            }

            // 印の一覧は古い位置を新しい位置に直し、解放した物と切った末尾を外す
            const auto remapPositions = [&](Container::VariableArray<uint32_t> &list) -> void
            {
                size_t out = 0;
                for (const uint32_t position : list)
                {
                    const auto found = byPosition.find(position);
                    const uint32_t mapped = found != byPosition.end() ? previous[found->second].NewPosition : position;
                    if (mapped != NoPosition && mapped < newSize)
                    {
                        list[out++] = mapped;
                    }
                }
                list.resize(out);
            };
            remapPositions(m_ShadowDirtyPositions);
            remapPositions(m_SceneTableDirtyPositions);
            remapPositions(m_SceneDirtyPositions);

            for (const PreviousEntry &entry : previous)
            {
                // 書き換わる位置と切った末尾を外し、新しい位置は書いた後に登録する。
                if (entry.Instance.bLodCrossfade)
                {
                    m_LodCrossfadePositions.erase(entry.Position);
                }
                if (entry.Instance.Highlight != HighlightTag::None)
                {
                    m_HighlightPositions.erase(entry.Position);
                }
                if (entry.NewPosition != NoPosition)
                {
                    continue;
                }
                m_SceneSlotSeen[entry.Instance.TableSlot] = 0u;
                PushShadowInvalidation(entry.Shadow, ShadowInstanceRecord{});
                SceneInstanceDelta delta;
                delta.Kind = SceneInstanceDeltaKind::Removed;
                delta.PreviousPosition = entry.Position;
                delta.PreviousRow = entry.Row;
                m_SceneInstanceDeltas.push_back(delta);
                ++removed;
            }

            m_Instances.resize(newSize);
            m_ShadowRecords.resize(newSize);
            m_ShadowDirtyMarks.resize(newSize, 0u);
            m_SceneTableDirtyMarks.resize(newSize, 0u);
            m_SceneInstanceRows.resize(newSize, NoPosition);
            m_SceneInstanceHandles.resize(newSize, 0u);
            m_SceneComposeRecords.resize(newSize);
            for (const PositionPlan &plan : plans)
            {
                const uint32_t position = plan.Position;
                MegaMeshInstance before;
                if (plan.bStructural && plan.Previous != NoPosition)
                {
                    const PreviousEntry &entry = previous[plan.Previous];
                    before = entry.Instance;
                    m_ShadowRecords[position] = entry.Shadow;
                    m_ShadowDirtyMarks[position] = entry.ShadowDirty;
                    m_SceneTableDirtyMarks[position] = entry.TableDirty;
                    m_SceneInstanceRows[position] = entry.Row;
                    m_SceneInstanceHandles[position] = entry.Handle;
                    m_SceneComposeRecords[position] = entry.Compose;
                    if (entry.Position != position)
                    {
                        SceneInstanceDelta delta;
                        delta.Kind = SceneInstanceDeltaKind::Moved;
                        delta.PreviousPosition = entry.Position;
                        delta.PreviousRow = entry.Row;
                        delta.Position = position;
                        m_SceneInstanceDeltas.push_back(delta);
                        ++moved;
                    }
                }
                else if (plan.bStructural)
                {
                    m_ShadowRecords[position] = ShadowInstanceRecord{};
                    m_ShadowDirtyMarks[position] = 0u;
                    m_SceneTableDirtyMarks[position] = 0u;
                    m_SceneInstanceRows[position] = NoPosition;
                    m_SceneInstanceHandles[position] = 0u;
                    m_SceneComposeRecords[position] = ShadowInstanceRecord{};
                    SceneInstanceDelta delta;
                    delta.Kind = SceneInstanceDeltaKind::Added;
                    delta.Position = position;
                    m_SceneInstanceDeltas.push_back(delta);
                    ++added;
                }
                else
                {
                    before = m_Instances[position];
                }

                m_Instances[position] = MakeMegaMeshInstance(proxies[position]);
                UpdateInstancePositions(position);
                if (plan.bStructural && plan.Previous == NoPosition)
                {
                    const uint32_t tableSlot = proxies[position].SceneSlot;
                    if (tableSlot >= m_SceneSlotSeen.size())
                    {
                        m_SceneSlotSeen.resize(static_cast<size_t>(tableSlot) + 1u, 0u);
                    }
                    m_SceneSlotSeen[tableSlot] = 1u;
                    m_Instances[position].TableSlot = tableSlot;
                    m_ShadowDirtyMarks[position] = 1u;
                    m_ShadowDirtyPositions.push_back(position);
                }
                else
                {
                    m_Instances[position].TableSlot = before.TableSlot;
                    NoteShadowPatched(position, before, m_Instances[position]);
                }
                MarkSceneTableDirty(position);
                if (!m_bSceneRowsAllDirty)
                {
                    m_SceneDirtyPositions.push_back(position);
                }
            }
            if (bResync)
            {
                ++m_SceneResyncCount;
            }
#if NORVES_BUILD_DEVELOPMENT
            ++m_SceneInstanceDeltaStats.Frames;
            m_SceneInstanceDeltaStats.Patched += positions.size();
            m_SceneInstanceDeltaStats.Moved += moved;
            m_SceneInstanceDeltaStats.Removed += removed;
            m_SceneInstanceDeltaStats.Added += added;
            m_SceneInstanceDeltaStats.Resync += bResync ? 1u : 0u;
#endif
        }
        else
        {
            for (const uint32_t position : positions)
            {
                const MegaMeshInstance before = m_Instances[position];
                m_Instances[position] = MakeMegaMeshInstance(proxies[position]);
                UpdateInstancePositions(position);
                m_Instances[position].TableSlot = before.TableSlot;
                NoteShadowPatched(position, before, m_Instances[position]);
                MarkSceneTableDirty(position);
                if (!m_bSceneRowsAllDirty)
                {
                    m_SceneDirtyPositions.push_back(position);
                }
            }
        }

        // 検査 MEGA_SCENE_DELTA: 直した結果が、全部を作り直した結果と同じこと
        if (context.bSnapshotMegaVerify)
        {
            bool bSame = m_Instances.size() == proxies.size();
            for (size_t index = 0; bSame && index < proxies.size(); ++index)
            {
                const MegaMeshInstance expected = MakeMegaMeshInstance(proxies[index]);
                const MegaMeshInstance &actual = m_Instances[index];
                bSame = actual.ObjectId == expected.ObjectId && actual.ComponentId == expected.ComponentId &&
                        actual.SceneSlot == expected.SceneSlot &&
                        (m_bSceneSlotsDirty || !m_bSceneSlotsPatchable ||
                         (actual.SceneSlot != 0 && actual.TableSlot == actual.SceneSlot)) &&
                        actual.Handle.Id == expected.Handle.Id &&
                        actual.bCastShadow == expected.bCastShadow && actual.Tint == expected.Tint &&
                        actual.bLodCrossfade == expected.bLodCrossfade &&
                        actual.Highlight == expected.Highlight &&
                        actual.VariationSeed == expected.VariationSeed &&
                        std::memcmp(actual.WorldMatrix, expected.WorldMatrix, sizeof(expected.WorldMatrix)) == 0 &&
                        std::memcmp(actual.PreviousWorldMatrix, expected.PreviousWorldMatrix,
                                    sizeof(expected.PreviousWorldMatrix)) == 0 &&
                        std::memcmp(&actual.WorldBounds, &expected.WorldBounds, sizeof(expected.WorldBounds)) == 0;
            }
            if (!bSame)
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "変わった席だけ直したインスタンスが、作り直した結果と一致しません");
            }
            mirror.NoteConsumerCheck(bSame);
        }
        return true;
    }

    void MegaGeometryPass::Setup(ViewRenderContext &context)
    {
        NORVES_PROFILE_SCOPE("MegaGeometryPass.Setup");
        // VSM の投影物のカリングの入力は、今フレームの記録が書けたときだけ有効にする（前のフレームのものを残さない）
        m_ShadowCasterInputs = MegaGeometryShadowCasterInputs{};

        // 差分の同期では、RenderThread の写しが前回から変わっていない（版が同じ）フレームは、インスタンスを作り直さない。
        // 前に見た版から変わった席を写しが数えているフレーム（描画を見送った差分の席も含む）は、変わった席のインスタンスだけを直す。
        // 写しの版は、基準・差分を当てたときだけ進む。手で足したインスタンス（AddMegaMeshInstance）は版を 0 に戻す
        const bool bFromMirror = context.SnapshotMegaChangedSlots != nullptr && context.SnapshotMegaRevision != 0 &&
                                 context.SnapshotMegaGeometryProxies != nullptr;
        const bool bSameSource = bFromMirror && context.SnapshotMegaGeometryProxies == m_InstanceSourceProxies;
        const bool bReuseInstances = bSameSource && context.SnapshotMegaRevision == m_InstanceSourceRevision;
        bool bPatchedInstances = false;
        // 前のフレームの HZB の契約に載せるシーンの世代（差分の同期の写しの世代。全量の同期では世代が来ないので 0）
        m_SceneGeneration = context.SnapshotMegaMirror != nullptr ? context.SnapshotMegaMirror->GetGeneration() : 0;
        if (!bReuseInstances && bSameSource && context.SnapshotMegaMirror != nullptr &&
            context.SnapshotMegaMirror->CanPatchFrom(m_InstanceSourceRevision))
        {
            bPatchedInstances = PatchInstancesFromChangedSlots(context);
            if (bPatchedInstances)
            {
                m_InstanceSourceRevision = context.SnapshotMegaRevision;
            }
        }
        if (!bReuseInstances && !bPatchedInstances)
        {
            // 作り直したインスタンスは、席の表の番号を決め直し、全部の席の行を確かめる。前のフレームの HZB の契約では
            // 全量の再同期として数える（描いた番号が前のフレームと同じ席を指す保証が無い）
            ++m_SceneResyncCount;
#if NORVES_BUILD_DEVELOPMENT
            ++m_SceneInstanceDeltaStats.Frames;
            ++m_SceneInstanceDeltaStats.Resync;
            ++m_SceneInstanceDeltaStats.Full;
#endif
            m_SceneInstanceDeltas.clear();
            m_bSceneUploadAllRows = true;
            m_bSceneRowsAllDirty = true;
            m_bSceneSlotsDirty = true;
            m_SceneDirtyPositions.clear();
            m_bSceneTablesValid = false;
            // VSM のキャッシュ: 並びが変わるので、次に表を作るときに前の並びと鍵で引いて比べる
            BeginShadowRebuild(false);
            m_Instances.clear();
            m_LodCrossfadePositions.clear();
            m_HighlightPositions.clear();
            m_InstanceSourceRevision = bFromMirror ? context.SnapshotMegaRevision : 0;
            m_InstanceSourceProxies = bFromMirror ? static_cast<const void *>(context.SnapshotMegaGeometryProxies) : nullptr;

            if (context.SnapshotMegaGeometryProxies)
            {
                const auto &megaGeometryProxies = *context.SnapshotMegaGeometryProxies;
                m_Instances.reserve(megaGeometryProxies.size());

                for (const auto &proxy : megaGeometryProxies)
                {
                    if (!proxy.IsValid())
                    {
                        continue;
                    }

                    m_Instances.push_back(MakeMegaMeshInstance(proxy));
                    if (m_Instances.back().bLodCrossfade)
                    {
                        m_LodCrossfadePositions.insert(m_Instances.size() - 1u);
                    }
                    if (m_Instances.back().Highlight != HighlightTag::None)
                    {
                        m_HighlightPositions.insert(m_Instances.size() - 1u);
                    }
                }
                // 無効な proxy を除いた並びは写しの位置と対応しない。揃うまで差分の起点にしない
                if (m_Instances.size() != megaGeometryProxies.size())
                {
                    m_InstanceSourceRevision = 0;
                    m_InstanceSourceProxies = nullptr;
                }
            }

            // インスタンスが無くなったフレームは表を作らないので、前に載せた投影物の境界をここで無効化へ積む
            FlushShadowRebuildWithoutInstances();
        }

        const bool bNeedsDrawPipeline = !m_Instances.empty() && m_CullPipeline;
        const bool bNeedsAttachmentTransitionPass = m_bPreferRenderGraphGBufferResources;
        if (!bNeedsDrawPipeline && !bNeedsAttachmentTransitionPass)
        {
            return;
        }

        if (!m_bPreferRenderGraphGBufferResources)
        {
            m_AlbedoTexture.reset();
            m_NormalTexture.reset();
            m_MaterialTexture.reset();
            m_EmissiveTexture.reset();
            m_DepthTexture.reset();
            m_VelocityTexture.reset();
        }

        // Legacy bridge fallback: named resource が不足している場合だけSharedResourcesから補完する。
        if (context.SharedResources)
        {
            if (!m_AlbedoTexture)
            {
                m_AlbedoTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Albedo"));
            }
            if (!m_NormalTexture)
            {
                m_NormalTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Normal"));
            }
            if (!m_MaterialTexture)
            {
                m_MaterialTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Material"));
            }
            if (!m_EmissiveTexture)
            {
                m_EmissiveTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Emissive"));
            }
            if (!m_DepthTexture)
            {
                m_DepthTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Depth"));
            }
            if (!m_VelocityTexture)
            {
                m_VelocityTexture = context.SharedResources->GetTexturePtr(Identity("GBuffer_Velocity"));
            }
        }

        // GBufferテクスチャが利用可能か確認
        if (!m_AlbedoTexture ||
            !m_NormalTexture ||
            !m_MaterialTexture ||
            !m_EmissiveTexture ||
            !m_DepthTexture ||
            !m_VelocityTexture)
        {
            return;
        }

        // 画面サイズ変更に対応
        uint32_t width = context.GetActiveRenderWidth();
        uint32_t height = context.GetActiveRenderHeight();
        const bool bUseRenderGraphAttachmentStates = m_bPreferRenderGraphGBufferResources;

        bool bFramebufferTargetsChanged = true;
        if (m_GBufferFramebuffer)
        {
            bFramebufferTargetsChanged =
                m_GBufferFramebuffer->GetColorAttachment(0).get() != m_AlbedoTexture.get() ||
                m_GBufferFramebuffer->GetColorAttachment(1).get() != m_NormalTexture.get() ||
                m_GBufferFramebuffer->GetColorAttachment(2).get() != m_MaterialTexture.get() ||
                m_GBufferFramebuffer->GetColorAttachment(3).get() != m_EmissiveTexture.get() ||
                m_GBufferFramebuffer->GetColorAttachment(4).get() != m_VelocityTexture.get() ||
                m_GBufferFramebuffer->GetDepthStencilAttachment().get() != m_DepthTexture.get();
        }

        bool bDrawPipelinesReady = m_DrawPipeline != nullptr;
#if NORVES_BUILD_DEVELOPMENT
        bDrawPipelinesReady = bDrawPipelinesReady && m_DrawWireframePipeline != nullptr;
#endif

        if (width != m_CurrentWidth ||
            height != m_CurrentHeight ||
            bFramebufferTargetsChanged ||
            m_bGBufferRenderPassUsesRenderGraphAttachmentStates != bUseRenderGraphAttachmentStates ||
            !m_GBufferRenderPass ||
            !m_GBufferFramebuffer ||
            (bNeedsDrawPipeline && !bDrawPipelinesReady))
        {
            m_CurrentWidth = width;
            m_CurrentHeight = height;

            // GBuffer互換レンダーパス作成（Load既存内容）
            if (!CreateDrawPipeline(context,
                                    bNeedsDrawPipeline,
                                    bUseRenderGraphAttachmentStates))
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "描画パイプラインの作成に失敗");
                return;
            }
        }
    }

    void MegaGeometryPass::Declare(RenderGraphBuilder &builder)
    {
        // 前のフレームで準備したまま積まなかった結果は使わない
        m_bFramePrepared = false;
        const ViewRenderContext *context = builder.GetContext();
        m_DeclaredDebugMode = context ? context->GetActiveDebugMode() : DebugViewMode::Normal;
        // 今回の区間を準備する前に、独自プログラムを指定した登録中のメッシュ数で記録先を決める。
        // 未使用のメッシュも含むため、実際に描くメッシュ数より多くなることはあっても少なくはならない。
        const MegaGeometryResources *megaGeometry = context ? context->Resources.MegaGeometry : nullptr;
        const uint32_t programMeshCount = megaGeometry ? megaGeometry->GetGBufferProgramMeshCount() : 0;
        const bool bProgramRasterFrame = m_DeclaredDebugMode == DebugViewMode::Normal && programMeshCount > 0;
#if NORVES_ENABLE_LOGGING
        if (bProgramRasterFrame != m_bProgramRasterFrame)
        {
            NORVES_LOG_INFO("MegaGeometryPass", "MEGA_PROGRAM_RASTER active=%u meshes=%u",
                            static_cast<uint32_t>(bProgramRasterFrame), programMeshCount);
        }
#endif
        m_bProgramRasterFrame = bProgramRasterFrame;

        m_IndirectDrawBufferHandle = {};
        m_DrawCountBufferHandle = {};
        m_GBufferAlbedoHandle = {};
        m_GBufferNormalHandle = {};
        m_GBufferMaterialHandle = {};
        m_GBufferEmissiveHandle = {};
        m_GBufferDepthHandle = {};
        m_GBufferVelocityHandle = {};
        m_PuddleFieldHandle = {};

        // 地図が無いフレームも描けるよう、公開されているものだけ読み取りを宣言する。
        RGTextureHandle overheadHeightMap;
        builder.TryReadTexture(RenderGraphResourceNames::OverheadHeightMap, overheadHeightMap,
                               RHI::ResourceState::ShaderResource);
        builder.TryReadTexture(RenderGraphResourceNames::WorldFieldPuddleNear, m_PuddleFieldHandle,
                               RHI::ResourceState::ShaderResource);

        if (m_IndirectDrawBuffer)
        {
            m_IndirectDrawBufferHandle = builder.ImportBuffer(m_IndirectDrawBuffer,
                                                              RHI::ResourceState::Common,
                                                              "MegaGeometry_IndirectDraw");
            if (m_IndirectDrawBufferHandle.IsValid())
            {
                builder.Write(m_IndirectDrawBufferHandle,
                              RHI::ResourceState::Common,
                              RHI::ResourceState::Common);
            }
        }

        if (m_DrawCountBuffer)
        {
            m_DrawCountBufferHandle = builder.ImportBuffer(m_DrawCountBuffer,
                                                           RHI::ResourceState::Common,
                                                           "MegaGeometry_DrawCount");
            if (m_DrawCountBufferHandle.IsValid())
            {
                builder.Write(m_DrawCountBufferHandle,
                              RHI::ResourceState::Common,
                              RHI::ResourceState::Common);
            }
        }

        RGTextureHandle albedoProbe;
        RGTextureHandle normalProbe;
        RGTextureHandle materialProbe;
        RGTextureHandle emissiveProbe;
        RGTextureHandle depthProbe;
        RGTextureHandle velocityProbe;
        const bool bHasAllNamedGBufferAttachments =
            builder.TryGetTexture(RenderGraphResourceNames::GBufferAlbedo, albedoProbe) &&
            builder.TryGetTexture(RenderGraphResourceNames::GBufferNormal, normalProbe) &&
            builder.TryGetTexture(RenderGraphResourceNames::GBufferMaterial, materialProbe) &&
            builder.TryGetTexture(RenderGraphResourceNames::GBufferEmissive, emissiveProbe) &&
            builder.TryGetTexture(RenderGraphResourceNames::GBufferDepth, depthProbe) &&
            builder.TryGetTexture(RenderGraphResourceNames::GBufferVelocity, velocityProbe);

        if (bHasAllNamedGBufferAttachments)
        {
            RGTextureHandle albedoHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::GBufferAlbedo,
                                                    albedoHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource))
            {
                m_GBufferAlbedoHandle = albedoHandle.ToResourceHandle();
            }

            RGTextureHandle normalHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::GBufferNormal,
                                                    normalHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource))
            {
                m_GBufferNormalHandle = normalHandle.ToResourceHandle();
            }

            RGTextureHandle materialHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::GBufferMaterial,
                                                    materialHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource))
            {
                m_GBufferMaterialHandle = materialHandle.ToResourceHandle();
            }

            RGTextureHandle emissiveHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::GBufferEmissive,
                                                    emissiveHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource))
            {
                m_GBufferEmissiveHandle = emissiveHandle.ToResourceHandle();
            }

            // velocity: MegaGeometry の画素の動き（GBufferPass と同じ currentUV - previousUV）を書く。
            RGTextureHandle velocityHandle;
            if (builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::GBufferVelocity,
                                                    velocityHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource))
            {
                m_GBufferVelocityHandle = velocityHandle.ToResourceHandle();
            }

            RGTextureHandle depthHandle;
            if (builder.TryUseAttachment(RenderGraphResourceNames::GBufferDepth,
                                         depthHandle,
                                         RGAttachmentKind::DepthStencil,
                                         RGAttachmentMutability::Write,
                                         RHI::AttachmentLoadOp::Load,
                                         RHI::AttachmentStoreOp::Store,
                                         RHI::ResourceState::DepthWrite,
                                         RHI::ResourceState::ShaderResource))
            {
                m_GBufferDepthHandle = depthHandle.ToResourceHandle();
            }
        }

        m_MegaGeometryCompleteHandle = builder.CreateLogical("MegaGeometryComplete");
        builder.Write(m_MegaGeometryCompleteHandle,
                      RHI::ResourceState::Common,
                      RHI::ResourceState::Common);
        builder.PreserveInsertionOrder();
    }

    void MegaGeometryPass::Execute(RenderGraphResources &resources, ViewRenderContext &context)
    {
        // 準備段（並列の記録）を経たフレームは、添付の解決・Setup・表の準備が済んでいる。同じ並びで ID のラスタが
        // 記録を進めるので、ここではパスの状態を書き換えず、決めてあるものを積むだけにする
        const bool bPrepared = m_bFramePrepared;
        if (!bPrepared)
        {
            ResolveGraphGBufferTextures(resources);
            Setup(context);
            m_PreparedAction = PrepareFrame(context, &resources);
            m_bFramePrepared = true;
        }
        Execute(context);
        if (!bPrepared)
        {
            m_bPreferRenderGraphGBufferResources = false;
        }
    }

    void MegaGeometryPass::ResolveGraphGBufferTextures(RenderGraphResources &resources)
    {
        RHI::TexturePtr graphAlbedoTexture = m_GBufferAlbedoHandle.IsValid()
                                                 ? resources.GetTexture(m_GBufferAlbedoHandle)
                                                 : nullptr;
        RHI::TexturePtr graphNormalTexture = m_GBufferNormalHandle.IsValid()
                                                 ? resources.GetTexture(m_GBufferNormalHandle)
                                                 : nullptr;
        RHI::TexturePtr graphMaterialTexture = m_GBufferMaterialHandle.IsValid()
                                                   ? resources.GetTexture(m_GBufferMaterialHandle)
                                                   : nullptr;
        RHI::TexturePtr graphEmissiveTexture = m_GBufferEmissiveHandle.IsValid()
                                                   ? resources.GetTexture(m_GBufferEmissiveHandle)
                                                   : nullptr;
        RHI::TexturePtr graphDepthTexture = m_GBufferDepthHandle.IsValid()
                                                ? resources.GetTexture(m_GBufferDepthHandle)
                                                : nullptr;
        RHI::TexturePtr graphVelocityTexture = m_GBufferVelocityHandle.IsValid()
                                                   ? resources.GetTexture(m_GBufferVelocityHandle)
                                                   : nullptr;

        const bool bHasAllRenderGraphGBufferResources =
            graphAlbedoTexture &&
            graphNormalTexture &&
            graphMaterialTexture &&
            graphEmissiveTexture &&
            graphDepthTexture &&
            graphVelocityTexture;

        m_bPreferRenderGraphGBufferResources = bHasAllRenderGraphGBufferResources;
        if (m_bPreferRenderGraphGBufferResources)
        {
            m_AlbedoTexture = graphAlbedoTexture;
            m_NormalTexture = graphNormalTexture;
            m_MaterialTexture = graphMaterialTexture;
            m_EmissiveTexture = graphEmissiveTexture;
            m_DepthTexture = graphDepthTexture;
            m_VelocityTexture = graphVelocityTexture;
        }
        else
        {
            m_AlbedoTexture.reset();
            m_NormalTexture.reset();
            m_MaterialTexture.reset();
            m_EmissiveTexture.reset();
            m_DepthTexture.reset();
            m_VelocityTexture.reset();
        }
    }

    bool MegaGeometryPass::DeclaresAllLayoutChanges() const
    {
        // グラフの Texture は GBuffer の添付だけで、添付の状態遷移の render pass の finalState が宣言（ShaderResource）と一致する。
        // 間接描画の引数・数のバッファは layout を持たない
        return m_bInitialized;
    }

    RGRecordPolicy MegaGeometryPass::GetRecordPolicy() const
    {
        // 記録を ID のラスタへ移すフレームだけ。表の準備と移すかの判定は準備段（RenderThread）で済ませ、Execute は
        // 添付の状態遷移を積むだけになる。移さないフレームは MegaGeometry の記録（中で自分でバリアを張る）を積むので直列
        const bool bDeferredRecord = m_bVisibilityPlanEnabled && m_VisibilityRaster &&
                                     m_VisibilityRaster->IsExecutionPlanned() &&
                                     ShouldSkipGBufferDraw(m_DeclaredDebugMode);
        return DeclaresAllLayoutChanges() && bDeferredRecord ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

    void MegaGeometryPass::PrepareParallelRecord(RenderGraphResources &resources, ViewRenderContext &context)
    {
        ResolveGraphGBufferTextures(resources);
        Setup(context);
        m_PreparedAction = PrepareFrame(context, &resources);
        m_bFramePrepared = true;
        // 記録（ID のラスタの Execute）と同時に読まれないよう、ここで戻す（Execute の添付の状態遷移は決めた結果で積む）
        m_bPreferRenderGraphGBufferResources = false;
        if (m_bFrameRecordDeferred)
        {
            PrepareConstantMaterialTextures();
        }
    }

    void MegaGeometryPass::PrepareConstantMaterialTextures()
    {
        if (!m_Device)
        {
            return;
        }
        if (!m_ConstantMaterialTextures)
        {
            m_ConstantMaterialTextures = Container::MakeUnique<ConstantMaterialTextureCache>();
        }
        // 記録の区間ごとの材質と同じ条件で引く（ORM を張る材質の分も作るが、1x1 で 8bit の値ごとに 1 枚だけ）
        for (const SceneSection &section : m_SceneTables.Sections)
        {
            if (!section.Representative)
            {
                continue;
            }
            const auto &mat = section.Representative->Material;
            if (!std::isfinite(mat.Metallic) || !std::isfinite(mat.Roughness) || !std::isfinite(mat.OcclusionStrength))
            {
                continue;
            }
            if (mat.Metallic >= 0)
            {
                (void)m_ConstantMaterialTextures->GetOrCreate(m_Device, mat.Metallic);
            }
            if (mat.Roughness >= 0)
            {
                (void)m_ConstantMaterialTextures->GetOrCreate(m_Device, mat.Roughness);
            }
            if (mat.OcclusionStrength != 1)
            {
                (void)m_ConstantMaterialTextures->GetOrCreate(m_Device, mat.OcclusionStrength);
            }
        }
    }

    // ========================================
    // Execute
    // ========================================

    bool MegaGeometryPass::ShouldSkipGBufferDraw(DebugViewMode mode) const
    {
        return !m_bProgramRasterFrame && IsResolveFrame(mode);
    }

    bool MegaGeometryPass::IsResolveFrame(DebugViewMode mode) const
    {
        // 解決のパスが分かるときは、パイプラインの準備まで含めて判定する（使えないのに止めると画面が空になる）
        return m_bSkipGBufferDraw && m_Device &&
               (m_ResolvePass ? m_ResolvePass->CanResolve(m_Device, mode)
                              : VisibilityResolveGeometry::IsSupported(m_Device->GetCapabilities()));
    }

    void MegaGeometryPass::Execute(ViewRenderContext &context)
    {
        // 準備段が決めたフレームはその結果で積む（1 本の記録ではここで決める）
        const PreparedFrameAction action = m_bFramePrepared ? m_PreparedAction : PrepareFrame(context, nullptr);
        m_bFramePrepared = false;
        if (action == PreparedFrameAction::EmptyTransition)
        {
            context.EnqueueFullscreenPass(m_GBufferRenderPass,
                                          m_GBufferFramebuffer,
                                          context.GetActiveLocalViewport(),
                                          context.GetActiveLocalScissor(),
                                          RHI::PipelinePtr{},
                                          RHI::DescriptorSetPtr{},
                                          0,
                                          0);
        }
        else if (action == PreparedFrameAction::Record)
        {
            context.EnqueueMegaGeometryPass(this);
        }
    }

    MegaGeometryPass::PreparedFrameAction MegaGeometryPass::PrepareFrame(ViewRenderContext &context, RenderGraphResources *resources)
    {
        if (m_HighlightPlan.Draw.bValid)
        {
            m_HighlightPlan = HighlightDrawPlan{};
        }
#if NORVES_ENABLE_STATS
        // 空の描画やビジビリティバッファの経路でも、前のビューの間接描画は使わない。
        if (m_bObjectIdRedrawRecordEnabled)
        {
            m_ObjectIdRedrawRecord.Clear();
        }
#endif
        MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                         m_VertexAnimTime);
        m_bFrameRecordDeferred = false;
        m_PreparedSceneTables.EnvironmentConstants = {};
        m_PreparedSceneTables.PuddleSurfaceConstants = {};
        m_PreparedSceneTables.OverheadHeightMap.reset();
        m_PreparedSceneTables.OverheadHeightMapSampler.reset();
        m_PreparedSceneTables.PuddleField.reset();

        const bool bCanEnqueueEmptyTransitionPass =
            m_bPreferRenderGraphGBufferResources &&
            m_GBufferRenderPass &&
            m_GBufferFramebuffer;
        const PreparedFrameAction emptyTransition =
            bCanEnqueueEmptyTransitionPass ? PreparedFrameAction::EmptyTransition : PreparedFrameAction::None;

        if (m_Instances.empty() || !m_CullPipeline || !context.Resources.MegaGeometry)
        {
            if (m_Instances.empty())
            {
                ReleaseIdleMeshRegionOwners(context.FrameIndex, context.ResolveRenderFrameSerial());
            }
            return emptyTransition;
        }

        bool bDrawPipelinesReady = m_DrawPipeline != nullptr;
#if NORVES_BUILD_DEVELOPMENT
        bDrawPipelinesReady = bDrawPipelinesReady && m_DrawWireframePipeline != nullptr;
#endif

        if (!m_GBufferRenderPass || !m_GBufferFramebuffer || !bDrawPipelinesReady)
        {
            return emptyTransition;
        }

        if (!context.GetActiveCamera())
        {
            return emptyTransition;
        }

        // 表を書く共通の前段: インスタンスの表・メッシュの表・影の表を、読み手のどのパス（主のカリングと描画、
        // ID のラスタと解決、VSM の影）よりも前にここで書く。記録がどこで行われても（キューのコマンド・ID のラスタ）同じ表を使う。
        // 常駐の表への散在書き込みは、ここで直接コマンドリストへ記録する（RenderGraph はこのパスの前後でキューを流すので、
        // 読み手のパスの記録より前に並ぶ）
        const FrameCommand drawCommand = context.BuildMegaGeometryPassCommand(this);
        PrepareSceneTables(drawCommand.MegaGeometry, context.CommandList);

        // ID のラスタが並列で記録する前に、今回の表にある独自プログラムをすべて準備する。
        RefreshGBufferPrograms();
        if (context.ShaderMgr && m_PreparedSceneTables.bSectionsReady)
        {
            for (const SceneSection &section : m_SceneTables.Sections)
            {
                const GBufferProgramId id = section.Representative->Material.Program;
                if (id != kStandardGBufferProgramId && PrepareProgramShaders(context, id))
                {
                    ResolveProgramPipeline(section, true);
                }
            }
        }

        // 記録の間だけ、フレームの持ち主から借りた環境の定数を渡す。
        m_PreparedSceneTables.EnvironmentConstants = AcquireEnvironmentConstants(context);
        m_PreparedSceneTables.PuddleSurfaceConstants = AcquirePuddleSurfaceConstants(context);
        const bool bOverheadUsable = IsOverheadHeightMapUsable(context);
        m_PreparedSceneTables.OverheadHeightMap = bOverheadUsable
            ? context.OverheadHeightMap.Texture : m_DefaultWhiteTexture;
        m_PreparedSceneTables.OverheadHeightMapSampler = bOverheadUsable && context.OverheadHeightMap.Sampler
            ? context.OverheadHeightMap.Sampler : m_TerrainSplatSampler;
        m_PreparedSceneTables.PuddleField = resources && m_PuddleFieldHandle.IsValid()
            ? resources->GetTexture(m_PuddleFieldHandle) : RHI::TexturePtr{};
        if (!m_PreparedSceneTables.PuddleField)
        {
            m_PreparedSceneTables.PuddleField = m_DefaultBlackTexture;
        }
        // 記録のコマンドには描画コンテキストがないため、同じフレームの準備結果へ濡れ度を写す
        const auto *wetness = context.FindExtension(Terrain::kTerrainWetnessRenderKey);
        m_PreparedSceneTables.TerrainWetness = wetness ? wetness->Wetness : 0.0f;
        m_PreparedSceneTables.FrameSerial = drawCommand.MegaGeometry.RenderFrameSerial;
        m_PreparedSceneTables.InFlightIndex = drawCommand.MegaGeometry.InFlightIndex;

        // GBuffer の描画を止めると、2パスの遮蔽の HZB の元になる深度が GBuffer に入らない。
        // ID のラスタがその Execute の中で記録を駆動して（ID・深度の1パス目 → HZB → 2パス目）、HZB を ID の深度から作る。
        // GBuffer の添付の状態遷移（render pass の開始と終了）は、ここで済ませる
        if (m_bVisibilityPlanEnabled && m_VisibilityRaster && m_VisibilityRaster->IsExecutionPlanned() &&
            ShouldSkipGBufferDraw(context.GetActiveDebugMode()))
        {
            m_bFrameRecordDeferred = true;
            return emptyTransition;
        }

        return PreparedFrameAction::Record;
    }

    namespace
    {
        // 材質の区間にまとめられるか（同じ材質値・同じテクスチャのハンドルか）
        bool IsSameMaterial(const MegaGeometry::MegaMeshMaterial &a, const MegaGeometry::MegaMeshMaterial &b)
        {
            for (uint32_t index = 0; index < 4; ++index)
            {
                if (a.BaseColor[index] != b.BaseColor[index])
                {
                    return false;
                }
            }
            for (uint32_t index = 0; index < 3; ++index)
            {
                if (a.EmissiveColor[index] != b.EmissiveColor[index])
                {
                    return false;
                }
            }
            for (uint32_t index = 0; index < ShadingParamCount; ++index)
            {
                if (a.ShadingParams[index] != b.ShadingParams[index])
                {
                    return false;
                }
            }
            // アルファの切り抜きは行わないため AlphaCutoff は比較しない。両面と視界確保の印は区間ごとにパイプラインを選ぶ。
            return a.Metallic == b.Metallic && a.Roughness == b.Roughness &&
                   a.OcclusionStrength == b.OcclusionStrength && a.EmissiveLuminanceNits == b.EmissiveLuminanceNits &&
                   a.AlbedoTexture == b.AlbedoTexture && a.NormalTexture == b.NormalTexture &&
                   a.MetallicTexture == b.MetallicTexture && a.RoughnessTexture == b.RoughnessTexture &&
                   a.AOTexture == b.AOTexture && a.ORMTexture == b.ORMTexture && a.HeightTexture == b.HeightTexture &&
                   a.EmissiveTexture == b.EmissiveTexture && a.NormalScale == b.NormalScale &&
                   a.bNormalTwoChannel == b.bNormalTwoChannel && a.HeightScale == b.HeightScale &&
                   a.bHasHeightMap == b.bHasHeightMap && a.DisplacementUVSpacing == b.DisplacementUVSpacing &&
                   a.TerrainBlend == b.TerrainBlend && a.Shading == b.Shading && a.Blend == b.Blend &&
                   a.Program == b.Program && a.bTwoSided == b.bTwoSided &&
                   a.bViewClearanceOccluder == b.bViewClearanceOccluder;
        }

        // 材質の区間ごとの定数（megageometry.vert/frag の MVPData と一致。ワールド変換はインスタンスの表にある）
        struct SectionUniformData
        {
            float View[16];
            float Projection[16];
            float CameraPosition[4];
            float ObjectColor[4];
            float EmissiveChromaticityAndLuminanceNits[4];
            float PomParams[4];
            float PreviousView[16];
            float PreviousProjection[16];
            float FrameParams[4]; // x=前のカメラがあるか（1/0）, y=発光に掛けるプリエクスポージャ, z=変位の頂点の間隔（UV）, w=描画の番号がLODの段か（1/0）
            float MaterialParams[4]; // x=ORMの1枚を metallic の枠に張ったか（1/0）, y=法線が2チャンネル（BC5）か（1/0）, z=材質のテクスチャが sparse（VT）か（1/0）, w=VT のフィードバックのパラメータ（アルベド。0 は書かない）
            float VtFeedbackParams[4]; // VT のフィードバックのパラメータ: x=法線, y=ORM（metallic の枠）, z=高さ（0 は書かない）, w=GBuffer のシェーディングモデル ID
            float TerrainParams[TERRAIN_BLEND_PARAM_FLOATS]; // 地形の 3 層の混ぜ合わせ（TerrainBlendShading.h の並び。layers.x が 0 なら 1 層）
            float ShadingParams[4]; // x=P0, y=P1, z=albedo.a を 1 にするか（1/0）, w=被覆率の乗数（負は未指定）
            float VertexAnimTime[4];
            float SpecularAAParams[4]; // x=鏡面の AA の強さ、y=NormalScale、z=材質のテクスチャの印（1=発光テクスチャ、2=NormalScale、4=発光が VT）、w=発光の VT 要求パラメータ（0 は要求なし）
            ViewClearanceGpuData ViewClearance; // 印の付いた区間だけ値が入り、ほかは全 0
            uint32_t ExtraParams[4]; // xy は塊の先頭アドレスの下位・上位。拡張の無い区間では全 0
        };
        static_assert(offsetof(SectionUniformData, VertexAnimTime) == 544u);
        static_assert(offsetof(SectionUniformData, SpecularAAParams) == 560u);
        static_assert(offsetof(SectionUniformData, ViewClearance) == 576u);
        static_assert(offsetof(SectionUniformData, ExtraParams) == 640u);
        static_assert(sizeof(SectionUniformData) == 656u);
        static_assert(sizeof(SectionUniformData) <= 768u);

        constexpr uint32_t SectionUniformBufferBytes = 768;
        constexpr uint32_t IndirectCommandBytes = static_cast<uint32_t>(sizeof(MegaGeometry::DrawIndexedIndirectCommand));
    } // namespace

    namespace
    {
        // 表の差分更新: m_Instances の位置が表へ載っていない印
        constexpr uint32_t NoSceneRow = 0xFFFFFFFFu;
        // MEGA_TABLES の照合の間隔（表を作った回数）
        constexpr uint32_t SceneTablesCheckInterval = 120;

        // メッシュの区画をまとめた描画で引くためのアドレスと基点
        struct SceneMeshAddressing
        {
            uint64_t ClusterAddress = 0;
            uint64_t VertexBase = 0;
            uint64_t IndexBase = 0;
            bool bAddressable = false;
            bool bAligned = false;

            bool IsUsable() const
            {
                return bAddressable && bAligned && VertexBase <= 0x7FFFFFFFull && IndexBase <= 0xFFFFFFFFull;
            }
        };

        SceneMeshAddressing ResolveSceneMeshAddressing(const MegaGeometry::MegaMeshGPUData &gpuData)
        {
            // クラスタ配列はデバイスアドレスで、頂点・インデックスはプールの塊の先頭からの基点で引く。
            // 基点は頂点・インデックスの単位で表すので、領域の先頭が頂点・インデックスの大きさの倍数であること
            // （プールの区画は 256 バイト整列）
            SceneMeshAddressing addressing;
            addressing.ClusterAddress = gpuData.ClusterBuffer ? gpuData.ClusterBuffer->GetDeviceAddress() : 0ull;
            addressing.bAddressable = addressing.ClusterAddress != 0 && gpuData.VertexBuffer && gpuData.IndexBuffer;
            addressing.bAligned = gpuData.VertexBufferOffsetBytes % sizeof(Mesh3DVertex) == 0 &&
                                  gpuData.IndexBufferOffsetBytes % sizeof(uint32_t) == 0;
            addressing.VertexBase = gpuData.VertexBufferOffsetBytes / sizeof(Mesh3DVertex);
            addressing.IndexBase = gpuData.IndexBufferOffsetBytes / sizeof(uint32_t);
            return addressing;
        }

        bool IsSameSphere(const float (&a)[4], const BoundingSphere &b)
        {
            return a[0] == b.CenterX && a[1] == b.CenterY && a[2] == b.CenterZ && a[3] == b.Radius;
        }
    } // namespace

    bool MegaGeometryPass::IsSceneBvhAvailable() const
    {
        // 列（m_BvhQueueBuffer）は BVH のインスタンスが初めて現れた記録で作る。作れなければその記録は描画を見送る
        return m_Settings.bUseGroupBVH && m_BvhCullPipeline && m_BvhCounterBuffer;
    }

    bool MegaGeometryPass::CanTraverseSceneBvh(const MegaGeometry::MegaMeshGPUData *data) const
    {
        // グループの BVH を持つメッシュ（NVMESH v1.1 の焼き込み、または読み込み時に実行時に作ったもの）は BVH をたどって判定し、
        // BVH を作れなかったメッシュだけが平らなクラスタの列で判定する
        return IsSceneBvhAvailable() && data && data->GroupBVHNodeCount > 0 && data->GroupBVHBufferBytes > 0 &&
               !data->GroupBVHLevelNodeCounts.empty() &&
               data->GroupBVHLevelNodeCounts.size() <= MegaGeometry::GROUP_BVH_MAX_LEVELS;
    }

    MegaGeometryPass::GPUMegaMesh MegaGeometryPass::MakeSceneMeshRow(const MegaGeometry::MegaMeshGPUData &gpuData,
                                                                     uint64_t clusterAddress, uint64_t vertexBase,
                                                                     uint64_t indexBase, uint32_t sectionIndex,
                                                                     bool bTraverseBvh)
    {
        const uint64_t clusterAddressWithOffset = clusterAddress + gpuData.ClusterBufferOffsetBytes;
        GPUMegaMesh mesh{};
        if (gpuData.LODBounds.IsValid())
        {
            mesh.LODSphere[0] = gpuData.LODBounds.CenterX;
            mesh.LODSphere[1] = gpuData.LODBounds.CenterY;
            mesh.LODSphere[2] = gpuData.LODBounds.CenterZ;
            mesh.LODSphere[3] = gpuData.LODBounds.Radius;
        }
        mesh.ClusterAddressLow = static_cast<uint32_t>(clusterAddressWithOffset & 0xFFFFFFFFull);
        mesh.ClusterAddressHigh = static_cast<uint32_t>(clusterAddressWithOffset >> 32);
        mesh.ClusterCount = gpuData.ClusterCount;
        // 主のカメラの LOD の許容の下限（崖錐の岩を地形の最も細かい段の撮り比べで通常の段に保つ。0 なら無い）
        mesh.MainLodFloorPixels =
            std::isfinite(gpuData.Material.MainLodFloorPixels) ? std::max(gpuData.Material.MainLodFloorPixels, 0.0f) : 0.0f;
        mesh.SectionIndex = sectionIndex;
        mesh.VertexBase = static_cast<uint32_t>(vertexBase);
        mesh.IndexBase = static_cast<uint32_t>(indexBase);
        mesh.Flags = gpuData.Material.bTwoSided ? MegaMeshFlagTwoSided : 0u;
        mesh.PageTableBase = gpuData.PageTableBase;
        // 締まった境界球。有限で半径が正のときだけ載せ、無ければ判定は根の節の球を使う。実行時の LOD の TotalBounds は最も細かい段
        // だけから作るので、表へ写した後に mega_scene_scatter.comp の段 3 が、半径を全段のクラスタの球を包むまで広げる
        const BoundingSphere &bounds = gpuData.TotalBounds;
        if (std::isfinite(bounds.CenterX) && std::isfinite(bounds.CenterY) && std::isfinite(bounds.CenterZ) &&
            std::isfinite(bounds.Radius) && bounds.Radius > 0.0f)
        {
            mesh.BoundsSphere[0] = bounds.CenterX;
            mesh.BoundsSphere[1] = bounds.CenterY;
            mesh.BoundsSphere[2] = bounds.CenterZ;
            mesh.BoundsSphere[3] = bounds.Radius;
        }
        if (bTraverseBvh)
        {
            const uint64_t bvhAddress = clusterAddress + gpuData.GroupBVHBufferOffsetBytes;
            mesh.BvhAddressLow = static_cast<uint32_t>(bvhAddress & 0xFFFFFFFFull);
            mesh.BvhAddressHigh = static_cast<uint32_t>(bvhAddress >> 32);
            mesh.BvhNodeCount = gpuData.GroupBVHNodeCount;
        }
        return mesh;
    }

    void MegaGeometryPass::FillSceneShadowRow(const MegaMeshInstance &instance, const MegaGeometry::MegaMeshGPUData &gpuData,
                                              MegaGeometryShadowInstance &ioEntry, ShadowInstanceRecord &outRecord) const
    {
        // 頂点・インデックスの塊のバッファのアドレス（表へ載るメッシュは、両方のバッファがあることを確かめてある）
        const uint64_t vertexAddress = gpuData.VertexBuffer->GetDeviceAddress();
        const uint64_t indexAddress = gpuData.IndexBuffer->GetDeviceAddress();
        ioEntry.VertexAddress[0] = static_cast<uint32_t>(vertexAddress & 0xFFFFFFFFull);
        ioEntry.VertexAddress[1] = static_cast<uint32_t>(vertexAddress >> 32);
        ioEntry.IndexAddress[0] = static_cast<uint32_t>(indexAddress & 0xFFFFFFFFull);
        ioEntry.IndexAddress[1] = static_cast<uint32_t>(indexAddress >> 32);
        ioEntry.Flags = 0u;
        std::memset(ioEntry.BoundsSphere, 0, sizeof(ioEntry.BoundsSphere));
        outRecord = ShadowInstanceRecord{};
        // 影を落とすインスタンスだけが、影の判定のワークグループ（64クラスタ）を持つ
        if (instance.bCastShadow)
        {
            ioEntry.Flags |= MegaGeometryShadowFlagCaster;
            const bool bHasShadowBounds =
                ResolveShadowBounds(instance.WorldMatrix, instance.WorldBounds, gpuData.TotalBounds, ioEntry.BoundsSphere);
            if (bHasShadowBounds)
            {
                ioEntry.Flags |= MegaGeometryShadowFlagBounds;
                std::memcpy(outRecord.Sphere, ioEntry.BoundsSphere, sizeof(outRecord.Sphere));
            }
            outRecord.bCaster = true;
            outRecord.bHasBounds = bHasShadowBounds;
            // 影を詰める地形（荒野）と細かな起伏の岩は影の LOD を細かく選ぶ（MegaGeometryShadowFlagFineLod の理由を参照）
            if (gpuData.Material.TerrainBlend.IsTightSunShadowSurface() || gpuData.Material.bFineShadowLod)
            {
                ioEntry.Flags |= MegaGeometryShadowFlagFineLod;
            }
        }
    }

    void MegaGeometryPass::ComposeSceneTables(const MegaGeometryPassCommand &command, SceneTables &tables, bool bCommit,
                                              VariableArray<ShadowInstanceRecord> &outRecords,
                                              VariableArray<uint32_t> &outRows)
    {
        if (bCommit && &tables == &m_SceneTables)
        {
            m_bSceneUploadAllRows = true;
        }
        tables.Sections.clear();
        tables.Drawables.clear();
        tables.Entries.clear();
        tables.Meshes.clear();
        tables.MeshOwners.clear();
        tables.ShadowInstances.clear();
        tables.ShadowTotalGroups = 0;
        tables.ShadowCasterCount = 0;
        tables.TotalGroups = 0;
        tables.BvhInstanceCount = 0;
        tables.BvhLevelCapacity.clear();
        tables.BvhLeafCapacity = 0;
        tables.Drawables.reserve(m_Instances.size());
        tables.Entries.reserve(m_Instances.size());
        tables.ShadowInstances.reserve(m_Instances.size());
        outRecords.assign(m_Instances.size(), ShadowInstanceRecord{});
        outRows.assign(m_Instances.size(), NoSceneRow);
        if (bCommit)
        {
            m_SceneInstanceHandles.resize(m_Instances.size());
            m_SceneMeshSources.clear();
            m_SceneSkippedMeshes.clear();
            m_SceneMeshLiveCounts.clear();
            m_SceneFlatHoles.clear();
            m_SceneFlatHoleCount = 0;
            m_bSceneTablesBvhAvailable = IsSceneBvhAvailable();
        }

        // BVH のインスタンスをインスタンスの表の先頭に並べる（平らな判定のワークグループは、後ろのインスタンスだけが持つ）
        VariableArray<size_t> &instanceOrder = m_SceneInstanceOrder;
        instanceOrder.clear();
        instanceOrder.reserve(m_Instances.size());
        {
            VariableArray<size_t> flatInstances;
            for (size_t instanceIndex = 0; instanceIndex < m_Instances.size(); ++instanceIndex)
            {
                const auto *orderData = command.MegaGeometry->GetReadyMegaMeshGPUData(m_Instances[instanceIndex].Handle);
                (CanTraverseSceneBvh(orderData) ? instanceOrder : flatInstances).push_back(instanceIndex);
            }
            instanceOrder.insert(instanceOrder.end(), flatInstances.begin(), flatInstances.end());
        }

        // メッシュの表の番号（ロード済みのメッシュごとに 1 行。同じメッシュのインスタンスは同じ行を指す）
        Container::UnorderedMap<const MegaGeometry::MegaMeshGPUData *, uint32_t> meshIndices;
        // 表へ載らなかったメッシュ（ハンドルごとに 1 つ覚える）
        Container::UnorderedSet<uint64_t> skippedHandles;
        for (const size_t instanceIndex : instanceOrder)
        {
            const auto &instance = m_Instances[instanceIndex];
            // 区画へのコピーが GPU で完了したメッシュだけを描く（書き込み中の区画は読まない）
            const auto *gpuData = command.MegaGeometry->GetReadyMegaMeshGPUData(instance.Handle);
            const auto noteSkipped = [&]() -> void
            {
                if (bCommit && skippedHandles.insert(instance.Handle.Id).second)
                {
                    SceneSkippedMesh skipped;
                    skipped.Handle = instance.Handle;
                    skipped.GpuData = gpuData;
                    skipped.ClusterCount = gpuData ? gpuData->ClusterCount : 0u;
                    m_SceneSkippedMeshes.push_back(skipped);
                }
            };
            if (bCommit)
            {
                m_SceneInstanceHandles[instanceIndex] = instance.Handle.Id;
            }
            if (!gpuData || gpuData->ClusterCount == 0)
            {
                noteSkipped();
                continue;
            }

            const SceneMeshAddressing addressing = ResolveSceneMeshAddressing(*gpuData);
            if (!addressing.IsUsable())
            {
                if (bCommit && !m_bBatchUnsupportedLogged)
                {
                    NORVES_LOG_ERROR("MegaGeometryPass",
                                     "MEGA_BATCH_INSTANCE_SKIPPED mesh=\"%s\" addressable=%d "
                                     "aligned=%d "
                                     "メッシュの区画をまとめた描画で引けないため、このメッシュは描き"
                                     "ません",
                                     gpuData->DebugName.empty() ? "" : gpuData->DebugName.c_str(),
                                     addressing.bAddressable ? 1 : 0, addressing.bAligned ? 1 : 0);
                    m_bBatchUnsupportedLogged = true;
                }
                noteSkipped();
                continue;
            }

            // 区間を探す（無ければ作る）
            VariableArray<SceneSection> &sections = tables.Sections;
            uint32_t sectionIndex = 0;
            for (; sectionIndex < sections.size(); ++sectionIndex)
            {
                const auto *representative = sections[sectionIndex].Representative;
                if (representative->VertexBuffer.get() == gpuData->VertexBuffer.get() &&
                    representative->IndexBuffer.get() == gpuData->IndexBuffer.get() &&
                    IsSameMaterial(representative->Material, gpuData->Material))
                {
                    break;
                }
            }
            if (sectionIndex == sections.size())
            {
                SceneSection section;
                section.Representative = gpuData;
                sections.push_back(section);
            }
            sections[sectionIndex].ClusterTotal += gpuData->ClusterCount;
            const bool bVertexExtra = gpuData->ExtraVertexBufferBytes > 0;
            sections[sectionIndex].bVertexExtra |= bVertexExtra;

            // メッシュの表の行（このフレームで初めて出たメッシュなら足す）
            const bool bTraverseBvh = CanTraverseSceneBvh(gpuData);
            uint32_t meshIndex = 0;
            const auto foundMesh = meshIndices.find(gpuData);
            if (foundMesh != meshIndices.end())
            {
                meshIndex = foundMesh->second;
            }
            else
            {
                const GPUMegaMesh mesh = MakeSceneMeshRow(*gpuData, addressing.ClusterAddress, addressing.VertexBase,
                                                          addressing.IndexBase, sectionIndex, bTraverseBvh);
                meshIndex = static_cast<uint32_t>(tables.Meshes.size());
                tables.Meshes.push_back(mesh);
                tables.MeshOwners.push_back(gpuData->RegionOwner);
                meshIndices.emplace(gpuData, meshIndex);
                if (bCommit)
                {
                    // 差分更新は、次のフレームもこのメッシュが同じ中身のまま準備できていることを確かめてから行を使い続ける
                    SceneMeshSource source;
                    source.Handle = instance.Handle;
                    source.GpuData = gpuData;
                    source.VertexBuffer = gpuData->VertexBuffer.get();
                    source.IndexBuffer = gpuData->IndexBuffer.get();
                    source.ClusterBuffer = gpuData->ClusterBuffer.get();
                    source.RegionOwner = gpuData->RegionOwner.get();
                    source.Row = mesh;
                    source.TotalBounds[0] = gpuData->TotalBounds.CenterX;
                    source.TotalBounds[1] = gpuData->TotalBounds.CenterY;
                    source.TotalBounds[2] = gpuData->TotalBounds.CenterZ;
                    source.TotalBounds[3] = gpuData->TotalBounds.Radius;
                    source.bTraverseBvh = bTraverseBvh;
                    source.bVertexExtra = bVertexExtra;
                    source.BvhLeafCount = gpuData->GroupBVHLeafCount;
                    source.BvhLevelNodeCounts = gpuData->GroupBVHLevelNodeCounts;
                    m_SceneMeshSources.push_back(std::move(source));
                    m_SceneMeshLiveCounts.push_back(0u);
                }
            }
            if (bCommit)
            {
                ++m_SceneMeshLiveCounts[meshIndex];
            }

            // 変換は席の表にあり、GPU が描く順の表の行を組むときに席から引く
            GPUMegaEntry entry;
            entry.Slot = instance.TableSlot;
            entry.MeshIndex = meshIndex;
            entry.FirstGroup = static_cast<uint32_t>(tables.TotalGroups);
            if (bTraverseBvh)
            {
                // BVH をたどるインスタンスは、平らな判定のワークグループを持たない
                ++tables.BvhInstanceCount;
                if (tables.BvhLevelCapacity.size() < gpuData->GroupBVHLevelNodeCounts.size())
                {
                    tables.BvhLevelCapacity.resize(gpuData->GroupBVHLevelNodeCounts.size(), 0ull);
                }
                for (size_t level = 0; level < gpuData->GroupBVHLevelNodeCounts.size(); ++level)
                {
                    tables.BvhLevelCapacity[level] += gpuData->GroupBVHLevelNodeCounts[level];
                }
                tables.BvhLeafCapacity += gpuData->GroupBVHLeafCount;
            }
            else
            {
                tables.TotalGroups += (static_cast<uint64_t>(gpuData->ClusterCount) + 63u) / 64u;
            }

            outRows[instanceIndex] = static_cast<uint32_t>(tables.Entries.size());
            SceneDrawable drawable;
            drawable.InstanceIndex = instanceIndex;
            drawable.GpuData = gpuData;
            tables.Drawables.push_back(drawable);
            tables.Entries.push_back(entry);

            // 影の表の境界と投影物の印を作る。割り当ては予備行を置いた後で決める
            MegaGeometryShadowInstance shadowEntry{};
            shadowEntry.FirstGroup = static_cast<uint32_t>(tables.ShadowTotalGroups);
            ShadowInstanceRecord &shadowRecord = outRecords[instanceIndex];
            FillSceneShadowRow(instance, *gpuData, shadowEntry, shadowRecord);
            if (shadowRecord.bCaster)
            {
                tables.ShadowTotalGroups += (static_cast<uint64_t>(gpuData->ClusterCount) + 63u) / 64u;
                ++tables.ShadowCasterCount;
            }
            tables.ShadowInstances.push_back(shadowEntry);
        }

        // 空のメッシュは実メッシュの後ろに置き、差分更新のメッシュの出所の番号を保つ。
        tables.BvhSpareCount = tables.Entries.empty() ? 0u : std::max(4096u, tables.BvhInstanceCount / 16u);
        tables.BvhShadowGroups = 0;
        for (uint32_t row = 0; row < tables.BvhInstanceCount; ++row)
        {
            const uint32_t groups = static_cast<uint32_t>(
                (static_cast<uint64_t>(tables.Meshes[tables.Entries[row].MeshIndex].ClusterCount) + 63u) / 64u);
            tables.BvhShadowGroups = std::max(tables.BvhShadowGroups, groups);
        }
        uint64_t flatShadowGroups = 0;
        for (size_t row = tables.BvhInstanceCount; row < tables.ShadowInstances.size(); ++row)
        {
            if ((tables.ShadowInstances[row].Flags & MegaGeometryShadowFlagCaster) != 0u)
            {
                flatShadowGroups += (static_cast<uint64_t>(tables.Meshes[tables.Entries[row].MeshIndex].ClusterCount) + 63u) / 64u;
            }
        }
        const uint64_t reservedShadowGroups =
            (static_cast<uint64_t>(tables.BvhInstanceCount) + tables.BvhSpareCount) * tables.BvhShadowGroups + flatShadowGroups;
        tables.bUniformBvhShadow = reservedShadowGroups <= 0xFFFFFFFFull;
        if (!tables.bUniformBvhShadow)
        {
            tables.BvhSpareCount = 0;
            tables.BvhShadowGroups = 0;
        }
        tables.EmptySlot = 0;
        tables.bHasEmptyMesh = tables.BvhSpareCount > 0;
        if (tables.bHasEmptyMesh)
        {
            GPUMegaEntry emptyEntry;
            emptyEntry.Slot = tables.EmptySlot;
            emptyEntry.MeshIndex = static_cast<uint32_t>(tables.Meshes.size());
            tables.Meshes.push_back(GPUMegaMesh{});
            tables.MeshOwners.push_back({});
            SceneDrawable emptyDrawable;
            emptyDrawable.InstanceIndex = NoSceneRow;
            const uint32_t firstSpare = tables.BvhInstanceCount;
            tables.Entries.insert(tables.Entries.begin() + firstSpare, tables.BvhSpareCount, emptyEntry);
            tables.Drawables.insert(tables.Drawables.begin() + firstSpare, tables.BvhSpareCount, emptyDrawable);
            tables.ShadowInstances.insert(tables.ShadowInstances.begin() + firstSpare, tables.BvhSpareCount,
                                          MegaGeometryShadowInstance{});
            for (uint32_t &row : outRows)
            {
                if (row != NoSceneRow && row >= firstSpare)
                {
                    row += tables.BvhSpareCount;
                }
            }
        }
        // BVH の領域は投影物の印によらず一律に確保し、その後ろの平らな投影物だけを詰める。
        tables.ShadowTotalGroups = 0;
        const uint32_t flatBegin = tables.BvhInstanceCount + tables.BvhSpareCount;
        for (size_t row = 0; row < tables.ShadowInstances.size(); ++row)
        {
            MegaGeometryShadowInstance &shadow = tables.ShadowInstances[row];
            shadow.FirstGroup = static_cast<uint32_t>(tables.ShadowTotalGroups);
            if (tables.bUniformBvhShadow && row < flatBegin)
            {
                tables.ShadowTotalGroups += tables.BvhShadowGroups;
            }
            else if ((shadow.Flags & MegaGeometryShadowFlagCaster) != 0u)
            {
                tables.ShadowTotalGroups +=
                    (static_cast<uint64_t>(tables.Meshes[tables.Entries[row].MeshIndex].ClusterCount) + 63u) / 64u;
            }
        }
    }

    void MegaGeometryPass::MarkSceneTableDirty(size_t position)
    {
        // 表が無ければ次の表は全部を作るので、覚えなくてよい
        if (!m_bSceneTablesValid)
        {
            return;
        }
        if (m_SceneTableDirtyMarks.size() < m_Instances.size())
        {
            m_SceneTableDirtyMarks.resize(m_Instances.size(), 0u);
        }
        if (position < m_SceneTableDirtyMarks.size() && m_SceneTableDirtyMarks[position] == 0u)
        {
            m_SceneTableDirtyMarks[position] = 1u;
            m_SceneTableDirtyPositions.push_back(static_cast<uint32_t>(position));
        }
    }

    bool MegaGeometryPass::PatchSceneTables(const MegaGeometryPassCommand &command, SceneTables &tables, bool bResidencyFresh)
    {
        const auto fail = [this](SceneFullReason reason) -> bool
        {
#if NORVES_BUILD_DEVELOPMENT
            m_SceneFullReason = reason;
#else
            (void)reason;
#endif
            return false;
        };
        if (!m_bSceneTablesValid || &tables != &m_SceneTables || m_SceneInstanceRows.size() != m_Instances.size() ||
            m_SceneInstanceHandles.size() != m_Instances.size() ||
            m_SceneMeshSources.size() + (tables.bHasEmptyMesh ? 1u : 0u) != tables.Meshes.size() ||
            m_SceneMeshLiveCounts.size() != m_SceneMeshSources.size() ||
            m_ShadowRecords.size() != m_Instances.size() || IsSceneBvhAvailable() != m_bSceneTablesBvhAvailable)
        {
            return fail(SceneFullReason::State);
        }

        // メッシュの行と区間が前の表と同じであることを、書き換える前に確かめる。
        for (const SceneMeshSource &source : m_SceneMeshSources)
        {
            const auto *gpuData = command.MegaGeometry->GetReadyMegaMeshGPUData(source.Handle);
            if (gpuData != source.GpuData || gpuData->ClusterCount == 0 || gpuData->VertexBuffer.get() != source.VertexBuffer ||
                gpuData->IndexBuffer.get() != source.IndexBuffer || gpuData->ClusterBuffer.get() != source.ClusterBuffer ||
                gpuData->RegionOwner.get() != source.RegionOwner || !IsSameSphere(source.TotalBounds, gpuData->TotalBounds) ||
                (gpuData->ExtraVertexBufferBytes > 0) != source.bVertexExtra ||
                gpuData->GroupBVHLeafCount != source.BvhLeafCount ||
                gpuData->GroupBVHLevelNodeCounts.size() != source.BvhLevelNodeCounts.size() ||
                !std::equal(source.BvhLevelNodeCounts.begin(), source.BvhLevelNodeCounts.end(),
                            gpuData->GroupBVHLevelNodeCounts.begin()))
            {
                return fail(SceneFullReason::MeshChanged);
            }
            const SceneMeshAddressing addressing = ResolveSceneMeshAddressing(*gpuData);
            const bool bTraverseBvh = CanTraverseSceneBvh(gpuData);
            if (!addressing.IsUsable() || bTraverseBvh != source.bTraverseBvh)
            {
                return fail(SceneFullReason::MeshChanged);
            }
            const GPUMegaMesh row = MakeSceneMeshRow(*gpuData, addressing.ClusterAddress, addressing.VertexBase,
                                                     addressing.IndexBase, source.Row.SectionIndex, bTraverseBvh);
            if (std::memcmp(&row, &source.Row, sizeof(row)) != 0)
            {
                return fail(SceneFullReason::MeshChanged);
            }
        }
        for (const SceneSkippedMesh &skipped : m_SceneSkippedMeshes)
        {
            const auto *gpuData = command.MegaGeometry->GetReadyMegaMeshGPUData(skipped.Handle);
            if (gpuData != skipped.GpuData || (gpuData && gpuData->ClusterCount != skipped.ClusterCount))
            {
                return fail(SceneFullReason::MeshChanged);
            }
        }
        const uint32_t flatBegin = tables.BvhInstanceCount + tables.BvhSpareCount;
        for (const uint32_t position : m_SceneTableDirtyPositions)
        {
            if (position >= m_Instances.size())
            {
                return fail(SceneFullReason::State);
            }
            const uint32_t row = m_SceneInstanceRows[position];
            if (row == NoSceneRow && m_SceneInstanceHandles[position] == 0u)
            {
                continue; // 追加は下でメッシュを確かめる
            }
            if (m_Instances[position].Handle.Id != m_SceneInstanceHandles[position])
            {
                return fail(SceneFullReason::MeshChanged);
            }
            if (row != NoSceneRow)
            {
                if (row >= tables.Entries.size() || !tables.Drawables[row].GpuData)
                {
                    return fail(SceneFullReason::State);
                }
                const MegaGeometryShadowInstance &shadow = tables.ShadowInstances[row];
                if (m_Instances[position].bCastShadow && (shadow.Flags & MegaGeometryShadowFlagCaster) == 0u &&
                    (row >= flatBegin || !tables.bUniformBvhShadow))
                {
                    const uint64_t end = row + 1u < tables.ShadowInstances.size()
                                             ? tables.ShadowInstances[row + 1u].FirstGroup : tables.ShadowTotalGroups;
                    const uint64_t groups = (static_cast<uint64_t>(tables.Drawables[row].GpuData->ClusterCount) + 63u) / 64u;
                    if (end < shadow.FirstGroup || end - shadow.FirstGroup < groups)
                    {
                        return fail(SceneFullReason::FlatCapacity);
                    }
                }
            }
        }

        struct Addition
        {
            uint32_t Position = 0;
            uint32_t MeshIndex = 0;
            uint32_t Row = NoSceneRow;
        };
        Container::VariableArray<Addition> additions;
        Container::UnorderedMap<uint32_t, uint32_t> removedRows;
        Container::Map<uint32_t, Container::VariableArray<SceneFlatHole>> plannedHoles;
        Container::VariableArray<uint32_t> plannedCounts;
        uint32_t plannedHoleCount = m_SceneFlatHoleCount;
        uint64_t plannedTotalGroups = tables.TotalGroups;
        uint64_t plannedShadowGroups = tables.ShadowTotalGroups;
        uint32_t plannedFlatRows = static_cast<uint32_t>(tables.Entries.size()) - flatBegin;
        uint32_t availableBvh = tables.BvhSpareCount;
        const bool bStructural = !m_SceneInstanceDeltas.empty();
        if (bStructural)
        {
            if (!tables.bUniformBvhShadow || tables.ShadowTotalGroups > 0xFFFFFFFFull)
            {
                return fail(SceneFullReason::Overflow);
            }
            if (!tables.bHasEmptyMesh)
            {
                return fail(SceneFullReason::Spare);
            }
            for (const SceneInstanceDelta &delta : m_SceneInstanceDeltas)
            {
                if (delta.Kind == SceneInstanceDeltaKind::Moved &&
                    (delta.Position >= m_Instances.size() || m_SceneInstanceRows[delta.Position] != delta.PreviousRow ||
                     (delta.PreviousRow != NoSceneRow && delta.PreviousRow >= tables.Entries.size())))
                {
                    return fail(SceneFullReason::State);
                }
            }
            plannedHoles = m_SceneFlatHoles;
            plannedCounts = m_SceneMeshLiveCounts;
            removedRows.reserve(m_SceneInstanceDeltas.size());
            additions.reserve(m_SceneInstanceDeltas.size());
            for (uint32_t index = 0; index < m_SceneInstanceDeltas.size(); ++index)
            {
                const SceneInstanceDelta &delta = m_SceneInstanceDeltas[index];
                if (delta.Kind != SceneInstanceDeltaKind::Removed || delta.PreviousRow == NoSceneRow)
                {
                    continue;
                }
                const uint32_t row = delta.PreviousRow;
                if (row >= tables.Entries.size() || !tables.Drawables[row].GpuData ||
                    !removedRows.emplace(row, index).second)
                {
                    return fail(SceneFullReason::State);
                }
                const uint32_t meshIndex = tables.Entries[row].MeshIndex;
                if (meshIndex >= plannedCounts.size() || plannedCounts[meshIndex] == 0u)
                {
                    return fail(SceneFullReason::State);
                }
                --plannedCounts[meshIndex];
                if (row < tables.BvhInstanceCount)
                {
                    ++availableBvh;
                }
                else if (row >= flatBegin)
                {
                    const uint64_t end = row + 1u < tables.Entries.size() ? tables.Entries[row + 1u].FirstGroup : tables.TotalGroups;
                    const uint64_t shadowEnd = row + 1u < tables.ShadowInstances.size()
                                                   ? tables.ShadowInstances[row + 1u].FirstGroup : tables.ShadowTotalGroups;
                    if (end < tables.Entries[row].FirstGroup || shadowEnd < tables.ShadowInstances[row].FirstGroup)
                    {
                        return fail(SceneFullReason::State);
                    }
                    const uint32_t groups = static_cast<uint32_t>(end - tables.Entries[row].FirstGroup);
                    const uint32_t shadowGroups = static_cast<uint32_t>(shadowEnd - tables.ShadowInstances[row].FirstGroup);
                    plannedHoles[groups].push_back(SceneFlatHole{row, shadowGroups});
                    ++plannedHoleCount;
                }
                else
                {
                    return fail(SceneFullReason::State);
                }
            }
            for (const SceneInstanceDelta &delta : m_SceneInstanceDeltas)
            {
                if (delta.Kind != SceneInstanceDeltaKind::Added)
                {
                    continue;
                }
                if (delta.Position >= m_Instances.size() || m_SceneInstanceRows[delta.Position] != NoSceneRow)
                {
                    return fail(SceneFullReason::State);
                }
                const MegaMeshInstance &instance = m_Instances[delta.Position];
                const auto *gpuData = command.MegaGeometry->GetReadyMegaMeshGPUData(instance.Handle);
                uint32_t meshIndex = 0;
                for (; meshIndex < m_SceneMeshSources.size(); ++meshIndex)
                {
                    if (m_SceneMeshSources[meshIndex].GpuData == gpuData && gpuData != nullptr)
                    {
                        break;
                    }
                }
                if (meshIndex == m_SceneMeshSources.size())
                {
                    return fail(SceneFullReason::MissingMesh);
                }
                ++plannedCounts[meshIndex];
                const uint32_t groups = static_cast<uint32_t>((static_cast<uint64_t>(gpuData->ClusterCount) + 63u) / 64u);
                Addition addition{delta.Position, meshIndex, NoSceneRow};
                if (m_SceneMeshSources[meshIndex].bTraverseBvh)
                {
                    if (groups > tables.BvhShadowGroups)
                    {
                        return fail(SceneFullReason::BvhGroups);
                    }
                    if (availableBvh == 0u)
                    {
                        return fail(SceneFullReason::Spare);
                    }
                    --availableBvh;
                    if ((static_cast<uint64_t>(flatBegin) * tables.BvhShadowGroups) > 0xFFFFFFFFull)
                    {
                        return fail(SceneFullReason::Overflow);
                    }
                }
                else
                {
                    for (auto it = plannedHoles.lower_bound(groups); it != plannedHoles.end(); ++it)
                    {
                        auto &holes = it->second;
                        for (size_t index = 0; index < holes.size(); ++index)
                        {
                            if (!instance.bCastShadow || holes[index].ShadowGroups >= groups)
                            {
                                addition.Row = holes[index].Row;
                                holes[index] = holes.back();
                                holes.pop_back();
                                --plannedHoleCount;
                                break;
                            }
                        }
                        if (addition.Row != NoSceneRow)
                        {
                            if (holes.empty())
                            {
                                plannedHoles.erase(it);
                            }
                            break;
                        }
                    }
                    if (addition.Row == NoSceneRow)
                    {
                        plannedTotalGroups += groups;
                        plannedShadowGroups += instance.bCastShadow ? groups : 0u;
                        ++plannedFlatRows;
                        if (plannedTotalGroups > 0xFFFFFFFFull || plannedShadowGroups > 0xFFFFFFFFull)
                        {
                            return fail(SceneFullReason::Overflow);
                        }
                    }
                }
                additions.push_back(addition);
            }
            if (plannedHoleCount > plannedFlatRows / 8u)
            {
                return fail(SceneFullReason::Holes);
            }
            for (const uint32_t count : plannedCounts)
            {
                if (count == 0u)
                {
                    return fail(SceneFullReason::MeshUnused);
                }
            }
        }

        // 位置の移動を先に直す。解放で末尾の BVH 行を動かすとき、新しい位置の帳簿へ戻せる。
        for (const SceneInstanceDelta &delta : m_SceneInstanceDeltas)
        {
            if (delta.Kind == SceneInstanceDeltaKind::Moved && delta.PreviousRow != NoSceneRow)
            {
                tables.Drawables[delta.PreviousRow].InstanceIndex = delta.Position;
                tables.Entries[delta.PreviousRow].Slot = m_Instances[delta.Position].TableSlot;
                m_SceneUploadRows.push_back(delta.PreviousRow);
            }
        }
        const uint32_t emptyMesh = static_cast<uint32_t>(m_SceneMeshSources.size());
        for (SceneInstanceDelta &delta : m_SceneInstanceDeltas)
        {
            if (delta.Kind != SceneInstanceDeltaKind::Removed || delta.PreviousRow == NoSceneRow)
            {
                continue;
            }
            const uint32_t row = delta.PreviousRow;
            const uint32_t meshIndex = tables.Entries[row].MeshIndex;
            const SceneMeshSource &source = m_SceneMeshSources[meshIndex];
            tables.Sections[source.Row.SectionIndex].ClusterTotal -= source.GpuData->ClusterCount;
            if ((tables.ShadowInstances[row].Flags & MegaGeometryShadowFlagCaster) != 0u)
            {
                --tables.ShadowCasterCount;
            }
            removedRows.erase(row);
            uint32_t emptyRow = row;
            if (row < tables.BvhInstanceCount)
            {
                const uint32_t last = tables.BvhInstanceCount - 1u;
                if (row != last)
                {
                    const auto found = removedRows.find(last);
                    if (found != removedRows.end())
                    {
                        m_SceneInstanceDeltas[found->second].PreviousRow = row;
                        const uint32_t removedIndex = found->second;
                        removedRows.erase(found);
                        removedRows.emplace(row, removedIndex);
                    }
                    else
                    {
                        m_SceneInstanceRows[tables.Drawables[last].InstanceIndex] = row;
                    }
                    const uint32_t shadowFirst = tables.ShadowInstances[row].FirstGroup;
                    tables.Drawables[row] = tables.Drawables[last];
                    tables.Entries[row] = tables.Entries[last];
                    tables.Entries[row].FirstGroup = 0u;
                    tables.ShadowInstances[row] = tables.ShadowInstances[last];
                    tables.ShadowInstances[row].FirstGroup = shadowFirst;
                    m_SceneUploadRows.push_back(row);
                }
                emptyRow = last;
                --tables.BvhInstanceCount;
                ++tables.BvhSpareCount;
                for (size_t level = 0; level < source.BvhLevelNodeCounts.size(); ++level)
                {
                    tables.BvhLevelCapacity[level] -= source.BvhLevelNodeCounts[level];
                }
                tables.BvhLeafCapacity -= source.BvhLeafCount;
            }
            const uint32_t firstGroup = tables.Entries[emptyRow].FirstGroup;
            const uint32_t shadowFirst = tables.ShadowInstances[emptyRow].FirstGroup;
            tables.Entries[emptyRow] = GPUMegaEntry{tables.EmptySlot, emptyMesh, firstGroup};
            tables.Drawables[emptyRow] = SceneDrawable{NoSceneRow, nullptr};
            tables.ShadowInstances[emptyRow] = MegaGeometryShadowInstance{};
            tables.ShadowInstances[emptyRow].FirstGroup = shadowFirst;
            m_SceneUploadRows.push_back(emptyRow);
        }
        for (const Addition &addition : additions)
        {
            const MegaMeshInstance &instance = m_Instances[addition.Position];
            const SceneMeshSource &source = m_SceneMeshSources[addition.MeshIndex];
            const uint32_t groups = static_cast<uint32_t>((static_cast<uint64_t>(source.GpuData->ClusterCount) + 63u) / 64u);
            uint32_t row = addition.Row;
            if (source.bTraverseBvh)
            {
                row = tables.BvhInstanceCount++;
                --tables.BvhSpareCount;
                for (size_t level = 0; level < source.BvhLevelNodeCounts.size(); ++level)
                {
                    tables.BvhLevelCapacity[level] += source.BvhLevelNodeCounts[level];
                }
                tables.BvhLeafCapacity += source.BvhLeafCount;
            }
            else if (row == NoSceneRow)
            {
                row = static_cast<uint32_t>(tables.Entries.size());
                tables.Drawables.push_back(SceneDrawable{});
                tables.Entries.push_back(GPUMegaEntry{tables.EmptySlot, emptyMesh, static_cast<uint32_t>(tables.TotalGroups)});
                MegaGeometryShadowInstance shadow{};
                shadow.FirstGroup = static_cast<uint32_t>(tables.ShadowTotalGroups);
                tables.ShadowInstances.push_back(shadow);
                tables.TotalGroups += groups;
                tables.ShadowTotalGroups += instance.bCastShadow ? groups : 0u;
            }
            tables.Drawables[row] = SceneDrawable{addition.Position, source.GpuData};
            tables.Entries[row].Slot = instance.TableSlot;
            tables.Entries[row].MeshIndex = addition.MeshIndex;
            tables.Sections[source.Row.SectionIndex].ClusterTotal += source.GpuData->ClusterCount;
            m_SceneInstanceRows[addition.Position] = row;
            m_SceneInstanceHandles[addition.Position] = instance.Handle.Id;
            m_SceneUploadRows.push_back(row);
        }
        if (bStructural)
        {
            m_SceneFlatHoles = std::move(plannedHoles);
            m_SceneFlatHoleCount = plannedHoleCount;
            m_SceneMeshLiveCounts = std::move(plannedCounts);
#if NORVES_BUILD_DEVELOPMENT
            for (const SceneInstanceDelta &delta : m_SceneInstanceDeltas)
            {
                m_SceneTablesStats.Moved += delta.Kind == SceneInstanceDeltaKind::Moved ? 1u : 0u;
                m_SceneTablesStats.Removed += delta.Kind == SceneInstanceDeltaKind::Removed ? 1u : 0u;
                m_SceneTablesStats.Added += delta.Kind == SceneInstanceDeltaKind::Added ? 1u : 0u;
            }
#endif
        }

        // VSM のキャッシュは実際に中身が変わった位置と、常駐が変わったメッシュだけを無効にする。
        m_SceneMeshShadowChanged.assign(tables.Meshes.size(), 0u);
        bool bAnyMeshShadowChanged = false;
        for (size_t meshIndex = 0; meshIndex < m_SceneMeshSources.size(); ++meshIndex)
        {
            const SceneMeshSource &source = m_SceneMeshSources[meshIndex];
            const bool bMeshChanged = UpdateShadowMeshState(source.Handle, *source.GpuData, bResidencyFresh);
            m_SceneMeshShadowChanged[meshIndex] = bMeshChanged ? 1u : 0u;
            bAnyMeshShadowChanged = bAnyMeshShadowChanged || bMeshChanged;
            m_ShadowDirtyStats.MeshChanges += bMeshChanged ? 1u : 0u;
        }
        for (const uint32_t position : m_SceneTableDirtyPositions)
        {
            const MegaMeshInstance &instance = m_Instances[position];
            const uint32_t row = m_SceneInstanceRows[position];
            if (row == NoSceneRow)
            {
                NoteShadowRecord(position, ShadowInstanceRecord{}, false);
                continue;
            }
            m_SceneUploadRows.push_back(row);
            const MegaGeometry::MegaMeshGPUData &gpuData = *tables.Drawables[row].GpuData;
            GPUMegaEntry &entry = tables.Entries[row];
            entry.Slot = instance.TableSlot;
            MegaGeometryShadowInstance &shadowEntry = tables.ShadowInstances[row];
            const bool bWasCaster = (shadowEntry.Flags & MegaGeometryShadowFlagCaster) != 0u;
            ShadowInstanceRecord record;
            FillSceneShadowRow(instance, gpuData, shadowEntry, record);
            if (bWasCaster != record.bCaster)
            {
                if (record.bCaster)
                {
                    ++tables.ShadowCasterCount;
                }
                else
                {
                    --tables.ShadowCasterCount;
                }
            }
            NoteShadowRecord(position, record, m_SceneMeshShadowChanged[entry.MeshIndex] != 0u);
        }
        if (bAnyMeshShadowChanged)
        {
            for (size_t row = 0; row < tables.Entries.size(); ++row)
            {
                const size_t instanceIndex = tables.Drawables[row].InstanceIndex;
                if (instanceIndex < m_Instances.size() && m_SceneMeshShadowChanged[tables.Entries[row].MeshIndex] != 0u &&
                    (instanceIndex >= m_SceneTableDirtyMarks.size() || m_SceneTableDirtyMarks[instanceIndex] == 0u))
                {
                    const ShadowInstanceRecord record = m_ShadowRecords[instanceIndex];
                    NoteShadowRecord(instanceIndex, record, true);
                }
            }
        }
        m_SceneTablesStats.DeltaRows += m_SceneTableDirtyPositions.size();
        for (const uint32_t position : m_SceneTableDirtyPositions)
        {
            m_SceneTableDirtyMarks[position] = 0u;
        }
        m_SceneTableDirtyPositions.clear();
        return true;
    }

    void MegaGeometryPass::NoteShadowRecord(size_t instanceIndex, const ShadowInstanceRecord &now, bool bMeshChanged)
    {
        ShadowInstanceRecord &record = m_ShadowRecords[instanceIndex];
        if (bMeshChanged || m_ShadowDirtyMarks[instanceIndex] != 0u || record.bCaster != now.bCaster)
        {
            PushShadowInvalidation(record, now);
        }
        record = now;
    }

    void MegaGeometryPass::BuildSceneTables(const MegaGeometryPassCommand &command, SceneTables &tables)
    {
        {
            NORVES_PROFILE_SCOPE("MegaGeometryPass.BuildSceneTables");
            if (!command.MegaGeometry)
            {
                tables.Sections.clear();
                tables.Drawables.clear();
                tables.Entries.clear();
                tables.Meshes.clear();
                tables.MeshOwners.clear();
                tables.ShadowInstances.clear();
                tables.ShadowTotalGroups = 0;
                tables.ShadowCasterCount = 0;
                tables.TotalGroups = 0;
                tables.BvhInstanceCount = 0;
                tables.BvhSpareCount = 0;
                tables.BvhShadowGroups = 0;
                tables.EmptySlot = 0;
                tables.bUniformBvhShadow = true;
                tables.bHasEmptyMesh = false;
                tables.BvhLevelCapacity.clear();
                tables.BvhLeafCapacity = 0;
                m_bSceneTablesValid = false;
                return;
            }

            // ----- VSM のキャッシュの無効化の準備 -----
            // ページの表が変わったときだけ写しを取り、表へ載せるメッシュの常駐の署名を作り直す
            const bool bResidencyFresh =
                command.MegaGeometry->CopyPageTableIfChanged(m_ShadowPageTableVersion, m_ShadowPageEntries);
            ++m_ShadowMeshStamp;
            // 作り直した後の最初の表は、前に表を作ったときの並びを鍵で引いて全部を比べる。それ以外は、影に効く中身が変わった位置
            // （NoteShadowPatched）・メッシュの中身が変わったインスタンス・投影物かどうかが変わったインスタンスだけを見る
            const bool bShadowRebuild = m_bShadowRebuildPending;
            Container::UnorderedMap<uint64_t, uint32_t> previousShadowPositions;
            VariableArray<uint8_t> previousShadowSeen;
            if (bShadowRebuild)
            {
                previousShadowPositions.reserve(m_ShadowPreviousInstances.size());
                for (size_t index = 0; index < m_ShadowPreviousInstances.size(); ++index)
                {
                    const MegaMeshInstance &previous = m_ShadowPreviousInstances[index];
                    const uint64_t objectKey = previous.ObjectId != 0 ? previous.ObjectId : (0x8000000000000000ull | index);
                    previousShadowPositions.emplace(MixShadowInstanceKey(objectKey, previous.ComponentId),
                                                    static_cast<uint32_t>(index));
                }
                previousShadowSeen.assign(m_ShadowPreviousInstances.size(), 0u);
                m_ShadowRecords.assign(m_Instances.size(), ShadowInstanceRecord{});
                m_ShadowDirtyMarks.assign(m_Instances.size(), 0u);
                m_ShadowDirtyPositions.clear();
                ++m_ShadowDirtyStats.Rebuilds;
            }
            else if (m_ShadowRecords.size() != m_Instances.size() || m_ShadowDirtyMarks.size() != m_Instances.size())
            {
                // 並びの数は作り直しでしか変わらない（念のため、足りない位置は投影物でないものとして扱う）
                m_ShadowRecords.resize(m_Instances.size());
                m_ShadowDirtyMarks.resize(m_Instances.size(), 0u);
            }
            m_ShadowDirtyStats.DirtySlots += m_ShadowDirtyPositions.size();
            ++m_ShadowDirtyStats.Builds;

            // 出し入れと中身の変化を前の表へ当て、条件が揃わないときは全部を作る。
#if NORVES_BUILD_DEVELOPMENT
            if (bShadowRebuild)
            {
                m_SceneFullReason = SceneFullReason::ShadowRebuild;
            }
#endif
            if (!bShadowRebuild && PatchSceneTables(command, tables, bResidencyFresh))
            {
                ++m_SceneTablesStats.DeltaBuilds;
            }
            else
            {
                ComposeSceneTables(command, tables, true, m_SceneComposeRecords, m_SceneInstanceRows);
                m_bSceneTablesValid = &tables == &m_SceneTables;
                m_SceneTableDirtyMarks.assign(m_Instances.size(), 0u);
                m_SceneTableDirtyPositions.clear();
                ++m_SceneTablesStats.FullBuilds;
#if NORVES_BUILD_DEVELOPMENT
                ++m_SceneTablesStats.FullReasons[static_cast<size_t>(m_SceneFullReason)];
#endif

                // VSM のキャッシュ: 区画・境界・ページの常駐が前に載せたときから変わったメッシュは、使う席を描き直す
                m_SceneMeshShadowChanged.assign(tables.Meshes.size(), 0u);
                for (size_t meshIndex = 0; meshIndex < m_SceneMeshSources.size(); ++meshIndex)
                {
                    const SceneMeshSource &source = m_SceneMeshSources[meshIndex];
                    const bool bMeshChanged = UpdateShadowMeshState(source.Handle, *source.GpuData, bResidencyFresh);
                    m_SceneMeshShadowChanged[meshIndex] = bMeshChanged ? 1u : 0u;
                    m_ShadowDirtyStats.MeshChanges += bMeshChanged ? 1u : 0u;
                }
                for (const size_t instanceIndex : m_SceneInstanceOrder)
                {
                    const uint32_t row = m_SceneInstanceRows[instanceIndex];
                    const bool bMeshChanged =
                        row != NoSceneRow && m_SceneMeshShadowChanged[tables.Entries[row].MeshIndex] != 0u;
                    const ShadowInstanceRecord &now = m_SceneComposeRecords[instanceIndex];
                    if (!bShadowRebuild)
                    {
                        NoteShadowRecord(instanceIndex, now, bMeshChanged);
                        continue;
                    }
                    const MegaMeshInstance &instance = m_Instances[instanceIndex];
                    const uint64_t objectKey =
                        instance.ObjectId != 0 ? instance.ObjectId : (0x8000000000000000ull | instanceIndex);
                    const auto found = previousShadowPositions.find(MixShadowInstanceKey(objectKey, instance.ComponentId));
                    // 前の並びに無かった物は、投影物でなかったものとして比べる
                    ShadowInstanceRecord before;
                    bool bSame = !now.bCaster;
                    if (found != previousShadowPositions.end())
                    {
                        const uint32_t previousIndex = found->second;
                        previousShadowSeen[previousIndex] = 1u;
                        before = m_ShadowPreviousRecords[previousIndex];
                        const MegaMeshInstance &previous = m_ShadowPreviousInstances[previousIndex];
                        bSame = !bMeshChanged && before.bCaster == now.bCaster &&
                                (!now.bCaster ||
                                 (before.bHasBounds == now.bHasBounds &&
                                  std::memcmp(before.Sphere, now.Sphere, sizeof(now.Sphere)) == 0 &&
                                  previous.Handle.Id == instance.Handle.Id &&
                                  std::memcmp(previous.WorldMatrix, instance.WorldMatrix, sizeof(instance.WorldMatrix)) == 0));
                    }
                    if (!bSame)
                    {
                        PushShadowInvalidation(before, now);
                    }
                    m_ShadowRecords[instanceIndex] = now;
                }
            }

            // ----- VSM のキャッシュの無効化の後始末 -----
            if (bShadowRebuild)
            {
                // 前の並びにあって今の並びに無い投影物は、前の境界を描き直す
                for (size_t index = 0; index < m_ShadowPreviousRecords.size(); ++index)
                {
                    if (index >= previousShadowSeen.size() || previousShadowSeen[index] == 0u)
                    {
                        PushShadowInvalidation(m_ShadowPreviousRecords[index], ShadowInstanceRecord{});
                    }
                }
                m_ShadowPreviousInstances.clear();
                m_ShadowPreviousRecords.clear();
                m_bShadowRebuildPending = false;
            }
            else
            {
                for (const uint32_t position : m_ShadowDirtyPositions)
                {
                    if (position < m_ShadowDirtyMarks.size())
                    {
                        m_ShadowDirtyMarks[position] = 0u;
                    }
                }
            }
            m_ShadowDirtyPositions.clear();
            m_SceneInstanceDeltas.clear();
            // このフレームに載らなかったメッシュは記録から外す（次に載ったときに変わったものとして扱う）
            for (auto iterator = m_ShadowMeshes.begin(); iterator != m_ShadowMeshes.end();)
            {
                iterator = iterator->second.Stamp != m_ShadowMeshStamp ? m_ShadowMeshes.erase(iterator) : std::next(iterator);
            }
            // 120 回ごとに、積んだ無効化の内訳を出す
            ShadowDirtyStats &stats = m_ShadowDirtyStats;
            if (!stats.bLoggedOnce || stats.Builds >= ShadowDirtyLogInterval)
            {
                NORVES_LOG_INFO("MegaGeometryPass",
                                "MEGA_SHADOW_DIRTY builds=%u rebuilds=%u dirty_slots=%llu mesh_changes=%llu residency_changes=%llu "
                                "boxes=%llu invalidate_all=%u instances=%u",
                                stats.Builds, stats.Rebuilds, static_cast<unsigned long long>(stats.DirtySlots),
                                static_cast<unsigned long long>(stats.MeshChanges),
                                static_cast<unsigned long long>(stats.ResidencyChanges), static_cast<unsigned long long>(stats.Boxes),
                                stats.InvalidateAll, static_cast<uint32_t>(m_Instances.size()));
#if NORVES_BUILD_DEVELOPMENT
                const SceneInstanceDeltaStats &delta = m_SceneInstanceDeltaStats;
                NORVES_LOG_INFO("MegaGeometryPass",
                                "MEGA_INSTANCES_DELTA frames=%llu patched=%llu moved=%llu removed=%llu added=%llu "
                                "resync=%llu full=%llu",
                                static_cast<unsigned long long>(delta.Frames), static_cast<unsigned long long>(delta.Patched),
                                static_cast<unsigned long long>(delta.Moved), static_cast<unsigned long long>(delta.Removed),
                                static_cast<unsigned long long>(delta.Added), static_cast<unsigned long long>(delta.Resync),
                                static_cast<unsigned long long>(delta.Full));
                m_SceneInstanceDeltaStats = SceneInstanceDeltaStats{};
#endif
                stats = ShadowDirtyStats{};
                stats.bLoggedOnce = true;
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        CheckSceneTables(command, tables);
#endif
    }

    void MegaGeometryPass::CheckSceneTables(const MegaGeometryPassCommand &command, const SceneTables &tables)
    {
        SceneTablesStats &stats = m_SceneTablesStats;
        if (++stats.SinceCheck < SceneTablesCheckInterval || &tables != &m_SceneTables)
        {
            return;
        }
        NORVES_PROFILE_SCOPE("MegaGeometryPass.CheckSceneTables");
        stats.SinceCheck = 0;
        // インスタンスの位置で行を引き、表の並びや割り当ての余裕によらず中身と必要な容量を照合する。
        ComposeSceneTables(command, m_SceneTablesCheck, false, m_SceneTablesCheckRecords, m_SceneTablesCheckRows);
        const SceneTables &expected = m_SceneTablesCheck;
        uint32_t mismatchedRows = 0;
        uint32_t holes = 0;
        const char *firstTable = nullptr;
        size_t firstRow = 0;
        const auto note = [&](const char *table, size_t row) -> void
        {
            if (mismatchedRows++ == 0)
            {
                firstTable = table;
                firstRow = row;
            }
        };
        if (tables.TotalGroups < expected.TotalGroups || tables.ShadowCasterCount != expected.ShadowCasterCount ||
            tables.BvhInstanceCount != expected.BvhInstanceCount || tables.BvhLeafCapacity < expected.BvhLeafCapacity ||
            tables.BvhLevelCapacity.size() < expected.BvhLevelCapacity.size() ||
            tables.TotalGroups > 0xFFFFFFFFull || tables.ShadowTotalGroups > 0xFFFFFFFFull)
        {
            note("Totals", 0);
        }
        for (size_t level = 0; level < expected.BvhLevelCapacity.size(); ++level)
        {
            if (level >= tables.BvhLevelCapacity.size() || tables.BvhLevelCapacity[level] < expected.BvhLevelCapacity[level])
            {
                note("BvhLevelCapacity", level);
            }
        }

        // 区間の番号は変わり得るので、頂点・インデックスのバッファと材質で対応させる。
        VariableArray<uint32_t> sectionRows(tables.Sections.size(), NoSceneRow);
        VariableArray<uint8_t> seenSections(expected.Sections.size(), 0u);
        if (tables.Sections.size() != expected.Sections.size())
        {
            note("Sections", tables.Sections.size());
        }
        for (size_t row = 0; row < tables.Sections.size(); ++row)
        {
            const SceneSection &section = tables.Sections[row];
            for (size_t other = 0; other < expected.Sections.size(); ++other)
            {
                const auto *now = section.Representative;
                const auto *reference = expected.Sections[other].Representative;
                if (now && reference && now->VertexBuffer.get() == reference->VertexBuffer.get() &&
                    now->IndexBuffer.get() == reference->IndexBuffer.get() && IsSameMaterial(now->Material, reference->Material))
                {
                    sectionRows[row] = static_cast<uint32_t>(other);
                    if (seenSections[other] != 0u || section.ClusterTotal != expected.Sections[other].ClusterTotal ||
                        section.bVertexExtra != expected.Sections[other].bVertexExtra)
                    {
                        note("Sections", row);
                    }
                    seenSections[other] = 1u;
                    break;
                }
            }
            if (sectionRows[row] == NoSceneRow)
            {
                note("Sections", row);
            }
        }
        const auto sameMesh = [&](uint32_t row, uint32_t other) -> bool
        {
            if (row >= tables.Meshes.size() || other >= expected.Meshes.size() ||
                row >= tables.MeshOwners.size() || other >= expected.MeshOwners.size())
            {
                return false;
            }
            GPUMegaMesh mesh = tables.Meshes[row];
            if (mesh.ClusterCount > 0)
            {
                if (mesh.SectionIndex >= sectionRows.size() || sectionRows[mesh.SectionIndex] == NoSceneRow)
                {
                    return false;
                }
                mesh.SectionIndex = sectionRows[mesh.SectionIndex];
            }
            return std::memcmp(&mesh, &expected.Meshes[other], sizeof(mesh)) == 0 &&
                   tables.MeshOwners[row].get() == expected.MeshOwners[other].get();
        };
        if (tables.MeshOwners.size() != tables.Meshes.size())
        {
            note("MeshOwners", tables.MeshOwners.size());
        }
        // 使われていないメッシュの行も、対応する中身と持ち主を持つことを確かめる。
        for (uint32_t row = 0; row < tables.Meshes.size(); ++row)
        {
            bool bFound = false;
            for (uint32_t other = 0; other < expected.Meshes.size(); ++other)
            {
                if (sameMesh(row, other))
                {
                    bFound = true;
                    break;
                }
            }
            if (!bFound)
            {
                note("Meshes", row);
            }
        }

        const size_t rowCount = tables.Entries.size();
        const uint64_t flatBegin = static_cast<uint64_t>(tables.BvhInstanceCount) + tables.BvhSpareCount;
        VariableArray<uint8_t> liveRows(rowCount, 0u);
        VariableArray<uint8_t> holeRows(rowCount, 0u);
        uint32_t listedHoles = 0;
        for (const auto &bucket : m_SceneFlatHoles)
        {
            for (const SceneFlatHole &hole : bucket.second)
            {
                ++listedHoles;
                if (hole.Row < flatBegin || hole.Row >= rowCount || hole.Row >= tables.ShadowInstances.size() ||
                    (hole.Row + 1u < rowCount && hole.Row + 1u >= tables.ShadowInstances.size()) || holeRows[hole.Row] != 0u)
                {
                    note("HoleList", hole.Row);
                    continue;
                }
                holeRows[hole.Row] = 1u;
                const uint64_t end = hole.Row + 1u < rowCount ? tables.Entries[hole.Row + 1u].FirstGroup : tables.TotalGroups;
                const uint64_t shadowEnd = hole.Row + 1u < rowCount
                                               ? tables.ShadowInstances[hole.Row + 1u].FirstGroup : tables.ShadowTotalGroups;
                if (end < tables.Entries[hole.Row].FirstGroup || shadowEnd < tables.ShadowInstances[hole.Row].FirstGroup ||
                    end - tables.Entries[hole.Row].FirstGroup != bucket.first ||
                    shadowEnd - tables.ShadowInstances[hole.Row].FirstGroup != hole.ShadowGroups)
                {
                    note("HoleCapacity", hole.Row);
                }
            }
        }
        if (listedHoles != m_SceneFlatHoleCount)
        {
            note("HoleCount", listedHoles);
        }
        if (tables.Drawables.size() != rowCount || tables.ShadowInstances.size() != rowCount || flatBegin > rowCount ||
            m_SceneInstanceRows.size() != m_Instances.size() || m_SceneTablesCheckRows.size() != m_Instances.size())
        {
            note("Rows", rowCount);
        }
        else
        {
            uint32_t bvhCount = 0;
            uint32_t casterCount = 0;
            for (size_t position = 0; position < m_Instances.size(); ++position)
            {
                const uint32_t row = m_SceneInstanceRows[position];
                const uint32_t other = m_SceneTablesCheckRows[position];
                if (row == NoSceneRow && other == NoSceneRow)
                {
                    continue;
                }
                if (row >= rowCount || other >= expected.Entries.size())
                {
                    note("InstanceRows", position);
                    continue;
                }
                if (liveRows[row] != 0u)
                {
                    note("DuplicateRows", row);
                }
                liveRows[row] = 1u;
                const GPUMegaEntry &entry = tables.Entries[row];
                const GPUMegaEntry &reference = expected.Entries[other];
                if (entry.Slot != reference.Slot || !sameMesh(entry.MeshIndex, reference.MeshIndex) ||
                    (tables.bHasEmptyMesh && entry.Slot == tables.EmptySlot) || holeRows[row] != 0u)
                {
                    note("Entries", row);
                }
                const bool bBvh = other < expected.BvhInstanceCount;
                bvhCount += bBvh ? 1u : 0u;
                if (bBvh != (row < tables.BvhInstanceCount) || (!bBvh && row < flatBegin))
                {
                    note("BvhRows", row);
                }
                if (tables.Drawables[row].InstanceIndex != position ||
                    tables.Drawables[row].GpuData != expected.Drawables[other].GpuData)
                {
                    note("Drawables", row);
                }
                MegaGeometryShadowInstance shadow = tables.ShadowInstances[row];
                MegaGeometryShadowInstance referenceShadow = expected.ShadowInstances[other];
                shadow.FirstGroup = 0;
                referenceShadow.FirstGroup = 0;
                if (std::memcmp(&shadow, &referenceShadow, sizeof(shadow)) != 0)
                {
                    note("ShadowInstances", row);
                }
                casterCount += (shadow.Flags & MegaGeometryShadowFlagCaster) != 0u ? 1u : 0u;
            }
            if (bvhCount != tables.BvhInstanceCount || casterCount != tables.ShadowCasterCount)
            {
                note("LiveCounts", 0);
            }
            const GPUMegaMesh emptyMesh{};
            const MegaGeometryShadowInstance emptyShadow{};
            for (size_t row = 0; row < rowCount; ++row)
            {
                const GPUMegaEntry &entry = tables.Entries[row];
                const MegaGeometryShadowInstance &shadow = tables.ShadowInstances[row];
                const uint64_t endGroup = row + 1u < rowCount ? tables.Entries[row + 1u].FirstGroup : tables.TotalGroups;
                const uint64_t shadowEnd = row + 1u < rowCount ? tables.ShadowInstances[row + 1u].FirstGroup : tables.ShadowTotalGroups;
                if (entry.MeshIndex >= tables.Meshes.size())
                {
                    note("MeshIndex", row);
                    continue;
                }
                const GPUMegaMesh &mesh = tables.Meshes[entry.MeshIndex];
                const uint64_t groups = (static_cast<uint64_t>(mesh.ClusterCount) + 63u) / 64u;
                if ((row == 0 && (entry.FirstGroup != 0u || shadow.FirstGroup != 0u)) ||
                    endGroup < entry.FirstGroup || endGroup > tables.TotalGroups ||
                    shadowEnd < shadow.FirstGroup || shadowEnd > tables.ShadowTotalGroups)
                {
                    note("FirstGroupOrder", row);
                }
                else if ((row < flatBegin ? endGroup != entry.FirstGroup : endGroup - entry.FirstGroup < groups) ||
                         ((shadow.Flags & MegaGeometryShadowFlagCaster) != 0u && shadowEnd - shadow.FirstGroup < groups))
                {
                    note("GroupCapacity", row);
                }
                if (tables.bUniformBvhShadow && row < flatBegin && (shadow.FirstGroup != row * tables.BvhShadowGroups ||
                                       shadowEnd != (row + 1u) * tables.BvhShadowGroups))
                {
                    note("BvhShadowGroups", row);
                }
                if (liveRows[row] == 0u)
                {
                    holes += row >= flatBegin ? 1u : 0u;
                    MegaGeometryShadowInstance empty = shadow;
                    empty.FirstGroup = 0;
                    if (row < tables.BvhInstanceCount || entry.Slot != tables.EmptySlot ||
                        std::memcmp(&mesh, &emptyMesh, sizeof(mesh)) != 0 ||
                        std::memcmp(&empty, &emptyShadow, sizeof(empty)) != 0 ||
                        tables.Drawables[row].GpuData != nullptr || tables.Drawables[row].InstanceIndex != NoSceneRow ||
                        (row >= flatBegin && holeRows[row] == 0u) || (row < flatBegin && holeRows[row] != 0u))
                    {
                        note("EmptyRows", row);
                    }
                }
            }
        }
        // 影の記録（VSM の無効化が前と比べる値）も、全部を作ったときと同じであること
        if (m_ShadowRecords.size() != m_SceneTablesCheckRecords.size())
        {
            note("ShadowRecords", m_ShadowRecords.size());
        }
        else
        {
            for (size_t index = 0; index < m_ShadowRecords.size(); ++index)
            {
                const ShadowInstanceRecord &record = m_ShadowRecords[index];
                const ShadowInstanceRecord &expectedRecord = m_SceneTablesCheckRecords[index];
                if (record.bCaster != expectedRecord.bCaster || record.bHasBounds != expectedRecord.bHasBounds ||
                    std::memcmp(record.Sphere, expectedRecord.Sphere, sizeof(record.Sphere)) != 0)
                {
                    note("ShadowRecords", index);
                }
            }
        }

        // 照合の表がメッシュの区画の持ち主を持ち続けないようにする
        m_SceneTablesCheck.MeshOwners.clear();
        ++stats.Checks;
        if (mismatchedRows > 0)
        {
            ++stats.Mismatches;
            // 食い違った表は使い続けない（次の表は全部を作る）
            m_bSceneTablesValid = false;
            NORVES_LOG_ERROR("MegaGeometryPass",
                             "MEGA_TABLES_MISMATCH table=%s row=%zu rows=%u 差分で直した表が、全部を作り直した表と一致しません",
                             firstTable, firstRow, mismatchedRows);
        }
        NORVES_LOG_INFO("MegaGeometryPass",
                        "MEGA_TABLES mismatch=%u checks=%u full=%u delta=%u delta_rows=%llu moved=%llu removed=%llu added=%llu "
                        "full_state=%u full_shadow=%u full_mesh=%u full_missing=%u full_spare=%u full_bvh_groups=%u full_holes=%u "
                        "full_overflow=%u full_flat_capacity=%u full_unused=%u rows=%zu instances=%zu "
                        "spare=%u holes=%u shadow_groups=%u uniform=%u",
                        stats.Mismatches, stats.Checks, stats.FullBuilds, stats.DeltaBuilds,
                        static_cast<unsigned long long>(stats.DeltaRows), static_cast<unsigned long long>(stats.Moved),
                        static_cast<unsigned long long>(stats.Removed), static_cast<unsigned long long>(stats.Added),
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::State)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::ShadowRebuild)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::MeshChanged)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::MissingMesh)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::Spare)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::BvhGroups)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::Holes)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::Overflow)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::FlatCapacity)],
                        stats.FullReasons[static_cast<size_t>(SceneFullReason::MeshUnused)],
                        tables.Entries.size(), m_Instances.size(), tables.BvhSpareCount, holes, tables.BvhShadowGroups,
                        tables.bUniformBvhShadow ? 1u : 0u);
        stats.FullBuilds = 0;
        stats.DeltaBuilds = 0;
        stats.DeltaRows = 0;
        stats.Moved = 0;
        stats.Removed = 0;
        stats.Added = 0;
        std::fill(std::begin(stats.FullReasons), std::end(stats.FullReasons), 0u);
    }

    bool MegaGeometryPass::ShadowMeshState::operator==(const ShadowMeshState &other) const
    {
        return VertexBuffer == other.VertexBuffer && IndexBuffer == other.IndexBuffer && ClusterBuffer == other.ClusterBuffer &&
               VertexBufferOffsetBytes == other.VertexBufferOffsetBytes &&
               IndexBufferOffsetBytes == other.IndexBufferOffsetBytes &&
               ClusterBufferOffsetBytes == other.ClusterBufferOffsetBytes && ClusterCount == other.ClusterCount &&
               PageTableBase == other.PageTableBase && PageCount == other.PageCount &&
               std::memcmp(TotalBounds, other.TotalBounds, sizeof(TotalBounds)) == 0 && Residency == other.Residency;
    }

    bool MegaGeometryPass::UpdateShadowMeshState(MegaGeometry::MegaMeshHandle handle,
                                                 const MegaGeometry::MegaMeshGPUData &data,
                                                 bool bResidencyFresh)
    {
        ShadowMeshState state;
        state.VertexBuffer = data.VertexBuffer.get();
        state.IndexBuffer = data.IndexBuffer.get();
        state.ClusterBuffer = data.ClusterBuffer.get();
        state.VertexBufferOffsetBytes = data.VertexBufferOffsetBytes;
        state.IndexBufferOffsetBytes = data.IndexBufferOffsetBytes;
        state.ClusterBufferOffsetBytes = data.ClusterBufferOffsetBytes;
        state.ClusterCount = data.ClusterCount;
        state.PageTableBase = data.PageTableBase;
        state.PageCount = data.PageCount;
        state.TotalBounds[0] = data.TotalBounds.CenterX;
        state.TotalBounds[1] = data.TotalBounds.CenterY;
        state.TotalBounds[2] = data.TotalBounds.CenterZ;
        state.TotalBounds[3] = data.TotalBounds.Radius;
        state.Stamp = m_ShadowMeshStamp;

        const auto found = m_ShadowMeshes.find(handle.Id);
        const bool bKnown = found != m_ShadowMeshes.end();
        // 常駐の署名はページを読み込むメッシュだけが持つ（全部が常駐のままのメッシュは変わらない）。
        // ページの表の写しが変わったフレームと、初めて載せるメッシュだけ作り直す
        if (data.bPagesStreamed)
        {
            state.Residency = (bResidencyFresh || !bKnown)
                                  ? HashPageResidency(m_ShadowPageEntries, data.PageTableBase, data.PageCount)
                                  : found->second.Residency;
        }
        if (!bKnown)
        {
            m_ShadowMeshes.emplace(handle.Id, state);
            return true;
        }
        const bool bChanged = !(found->second == state);
        if (bChanged && found->second.Residency != state.Residency)
        {
            ShadowMeshState sameResidency = state;
            sameResidency.Residency = found->second.Residency;
            m_ShadowDirtyStats.ResidencyChanges += found->second == sameResidency ? 1u : 0u;
        }
        found->second = state;
        return bChanged;
    }

    void MegaGeometryPass::PushShadowInvalidation(const ShadowInstanceRecord &before, const ShadowInstanceRecord &after)
    {
        if (!before.bCaster && !after.bCaster)
        {
            return;
        }
        MegaGeometryShadowInvalidation &invalidation = m_ShadowInvalidation;
        if (invalidation.bInvalidateAll)
        {
            return;
        }
        // 境界の分からない投影物が変わった・積んだ数が上限に達した: 範囲を絞れないので全ページを描き直す
        if ((before.bCaster && !before.bHasBounds) || (after.bCaster && !after.bHasBounds) ||
            invalidation.Boxes.size() >= ShadowInvalidationMaxBoxes)
        {
            invalidation.Boxes.clear();
            invalidation.bInvalidateAll = true;
            ++m_ShadowDirtyStats.InvalidateAll;
            return;
        }
        // 前の境界と今の境界を合わせた箱を 1 つ積む（動いた物は元の場所と今の場所の両方の影を描き直す）
        MegaGeometryShadowBox box;
        bool bHasBox = false;
        for (const ShadowInstanceRecord *record : {&before, &after})
        {
            if (!record->bCaster)
            {
                continue;
            }
            for (uint32_t axis = 0; axis < 3u; ++axis)
            {
                const float low = record->Sphere[axis] - record->Sphere[3];
                const float high = record->Sphere[axis] + record->Sphere[3];
                box.Min[axis] = bHasBox ? std::min(box.Min[axis], low) : low;
                box.Max[axis] = bHasBox ? std::max(box.Max[axis], high) : high;
            }
            bHasBox = true;
        }
        invalidation.Boxes.push_back(box);
        ++m_ShadowDirtyStats.Boxes;
    }

    void MegaGeometryPass::BeginShadowRebuild(bool bKeepInstances)
    {
        // 表を作る前に何度作り直しても、比べる元は最後に表を作ったときの並び
        if (m_bShadowRebuildPending)
        {
            return;
        }
        m_bShadowRebuildPending = true;
        if (bKeepInstances)
        {
            m_ShadowPreviousInstances = m_Instances;
        }
        else
        {
            m_ShadowPreviousInstances.clear();
            m_ShadowPreviousInstances.swap(m_Instances);
        }
        m_ShadowPreviousRecords.clear();
        m_ShadowPreviousRecords.swap(m_ShadowRecords);
        // 記録の無い位置（まだ表を作っていない並び）は投影物でないものとして比べる
        m_ShadowPreviousRecords.resize(m_ShadowPreviousInstances.size());
        m_ShadowDirtyPositions.clear();
    }

    void MegaGeometryPass::NoteShadowPatched(size_t position, const MegaMeshInstance &before, const MegaMeshInstance &after)
    {
        // 作り直しを待つ間は、次の表で全部を鍵で比べる
        if (m_bShadowRebuildPending)
        {
            return;
        }
        const bool bChanged = before.Handle.Id != after.Handle.Id || before.bCastShadow != after.bCastShadow ||
                              std::memcmp(before.WorldMatrix, after.WorldMatrix, sizeof(after.WorldMatrix)) != 0 ||
                              std::memcmp(&before.WorldBounds, &after.WorldBounds, sizeof(after.WorldBounds)) != 0;
        if (!bChanged)
        {
            return;
        }
        if (position >= m_ShadowDirtyMarks.size())
        {
            m_ShadowDirtyMarks.resize(m_Instances.size(), 0u);
        }
        if (position < m_ShadowDirtyMarks.size() && m_ShadowDirtyMarks[position] == 0u)
        {
            m_ShadowDirtyMarks[position] = 1u;
            m_ShadowDirtyPositions.push_back(static_cast<uint32_t>(position));
        }
    }

    void MegaGeometryPass::FlushShadowRebuildWithoutInstances()
    {
        if (!m_bShadowRebuildPending || !m_Instances.empty())
        {
            return;
        }
        for (const ShadowInstanceRecord &before : m_ShadowPreviousRecords)
        {
            PushShadowInvalidation(before, ShadowInstanceRecord{});
        }
        m_ShadowPreviousInstances.clear();
        m_ShadowPreviousRecords.clear();
        m_ShadowRecords.clear();
        m_ShadowDirtyMarks.clear();
        m_ShadowDirtyPositions.clear();
        m_bShadowRebuildPending = false;
    }

    void MegaGeometryPass::TakeShadowInvalidation(MegaGeometryShadowInvalidation &out)
    {
        out.Boxes.clear();
        out.Boxes.swap(m_ShadowInvalidation.Boxes);
        out.bInvalidateAll = m_ShadowInvalidation.bInvalidateAll;
        m_ShadowInvalidation.bInvalidateAll = false;
    }

    void MegaGeometryPass::PublishShadowCasterInputs(const FrameSlot &slot, SceneTables &tables)
    {
        // 常駐の表（描く順の表・影の表・メッシュの表）と、このフレームのページの表を VSM の投影物のカリングへ渡す。
        // 影を落とすインスタンスが無い・ワークグループの数が 32 ビットに収まらないときは入力を作らない
        if (m_ShadowTableBuffer && tables.ShadowCasterCount > 0 && tables.ShadowTotalGroups <= 0xFFFFFFFFull)
        {
            m_ShadowCasterInputs.bValid = true;
            m_ShadowCasterInputs.InstanceBuffer = m_InstanceTableBuffer;
            m_ShadowCasterInputs.ShadowInstanceBuffer = m_ShadowTableBuffer;
            m_ShadowCasterInputs.MeshBuffer = m_MeshTableBuffer;
            m_ShadowCasterInputs.PageTableBuffer = slot.PageTableBuffer;
            m_ShadowCasterInputs.InstanceCount = static_cast<uint32_t>(tables.Entries.size());
            m_ShadowCasterInputs.CasterCount = tables.ShadowCasterCount;
            m_ShadowCasterInputs.TotalGroups = static_cast<uint32_t>(tables.ShadowTotalGroups);
        }
    }

    void MegaGeometryPass::ReleaseIdleMeshRegionOwners(uint32_t inFlightIndex, uint64_t frameSerial)
    {
        if (frameSerial == 0 || inFlightIndex >= FrameUseRingMaxInFlightSlots)
        {
            return;
        }
        // 枠を選ぶと、同じ番号の前のフレーム（GPU の仕事が終わっている）が使った組だけが渡される。
        // インスタンスの無いフレームが飛行中のフレームの数だけ続けば、どの組もメッシュの区画を持たなくなる
        // 前のフレームの表の持ち主は CPU の一覧で、GPU が読むのは組の持ち主なので、すぐ手放してよい
        if (m_bFrameSlotMeshOwnersHeld)
        {
            m_SceneTables.MeshOwners.clear();
            m_bSceneTablesValid = false;
        }
        m_FrameSlots.BeginFrame(inFlightIndex, frameSerial);
        m_FrameSlots.ForEachIdleInActiveSlot([this](FrameSlot &slot)
        {
            slot.MeshRegionOwners.clear();
            ReleaseStaleFrameSlotDescriptors(slot);
        });
    }

    void MegaGeometryPass::ReleaseStaleFrameSlotDescriptors(FrameSlot &slot)
    {
        // この組は同じ枠の前の提出の GPU が読み終えている。今のフレームに借りた組は対象にしない。
        // 置き換え前のバッファを結んだセットはここで手放し、次に使う段だけ作り直す。
        const auto releaseIfStale = [this](RHI::DescriptorSetPtr &set, uint64_t &revision)
        {
            if (set && revision != 0 && revision != m_DescriptorBufferRevision)
            {
                set.reset();
                revision = 0;
            }
        };
        for (uint32_t index = 0; index < 4; ++index)
        {
            releaseIfStale(slot.SceneScatterDescriptorSet[index], slot.SceneScatterBufferRevision[index]);
        }
        for (uint32_t passIndex = 0; passIndex < 2; ++passIndex)
        {
            releaseIfStale(slot.CullDescriptorSet[passIndex], slot.CullBufferRevision[passIndex]);
            for (BvhStageDraw &stage : slot.BvhStages[passIndex])
            {
                releaseIfStale(stage.DescriptorSet, stage.BufferRevision);
            }
        }
        for (SectionDraw &section : slot.Sections)
        {
            releaseIfStale(section.DescriptorSet, section.BufferRevision);
        }
    }

    void MegaGeometryPass::PrepareSceneTables(const MegaGeometryPassCommand &command, RHI::ICommandList *commandList)
    {
        NORVES_PROFILE_SCOPE("MegaGeometryPass.PrepareSceneTables");
        m_PreparedSceneTables = PreparedSceneTables{};
        // 通し番号が無いコマンドは記録ごとに別のフレームとして扱うので、前段の表を記録へ渡せない（記録が自分で作る）
        if (m_Instances.empty() || !m_CullPipeline || !command.MegaGeometry || command.RenderFrameSerial == 0 ||
            !commandList)
        {
            return;
        }

        if (m_bSceneSlotsDirty)
        {
            AssignSceneTableSlots();
        }
        BuildSceneTables(command, m_SceneTables);
        m_PreparedSceneTables.bSectionsReady = true;
        if (m_SceneTables.Entries.empty() || m_SceneTables.TotalGroups > 0xFFFFFFFFull)
        {
            return;
        }

        // このフレームの資源の組を 1 つ取り、同じフレームの記録へ渡す（記録は同じ枠・同じ通し番号なら取り直さない）。
        // ページの表の版はここで決め、同じフレームの記録（主の描画・ID のラスタ）と VSM が同じ版を使う
        m_FrameSlots.BeginFrame(command.InFlightIndex, command.RenderFrameSerial);
        m_FrameSlots.ForEachIdleInActiveSlot([this](FrameSlot &slot) { ReleaseStaleFrameSlotDescriptors(slot); });
        FrameSlot &slot = m_FrameSlots.Acquire();
        uint64_t pageTableBytes = 0;
        if (!SyncPageTable(slot, *command.MegaGeometry, &pageTableBytes) ||
            !UpdateResidentSceneTables(slot, m_SceneTables, commandList, pageTableBytes))
        {
            // 記録が自分で作り直し、同じ失敗ならそこで記録する
            return;
        }
        PublishShadowCasterInputs(slot, m_SceneTables);

        m_PreparedSceneTables.bPrepared = true;
        m_PreparedSceneTables.FrameSerial = command.RenderFrameSerial;
        m_PreparedSceneTables.InFlightIndex = command.InFlightIndex;
        m_PreparedSceneTables.Slot = &slot;
    }

    void MegaGeometryPass::RecordFrameCommand(const MegaGeometryPassCommand &command,
                                              RHI::ICommandList *commandList,
                                              IDrawSink *sink)
    {
        // CPU の記録時間（trace の Type=Scope 行）と、記録した区間の GPU 時間（Type=GPU 行 "MegaGeometry"）
        NORVES_PROFILE_SCOPE("MegaGeometryPass.RecordFrameCommand");
        ScopedGpuTimestamp gpuTimestamp(commandList, "MegaGeometry");

        if (m_HighlightPlan.Draw.bValid)
        {
            m_HighlightPlan = HighlightDrawPlan{};
        }
#if NORVES_ENABLE_STATS
        // 同じフレームでも、次のカリングは共通の間接描画バッファを使い回す。
        if (m_bObjectIdRedrawRecordEnabled)
        {
            m_ObjectIdRedrawRecord.Clear();
        }
#endif

        // 前のフレームの描画の写しのために残したバッファが戻されていなければ戻し、写しも捨てる
        // （ビジビリティバッファのラスタが取り出さなかったフレームの後始末）
        m_VisibilityPlan = VisibilityDrawPlan{};
        ReleaseVisibilityDrawBuffers(commandList);
        m_bSwRasterBinned = false;
        m_SwRasterCapacity = 0;
        // 同じフレーム・同じ枠で前段が表を書いていれば、その表とフレームスロットを使う（1 回だけ。同じフレームの
        // 次のビューポートは自分で作る）。使わない記録は、VSM の入力を自分が表を書けたときだけ有効にする
        const bool bPreparedTables = m_PreparedSceneTables.bPrepared && command.RenderFrameSerial != 0 &&
                                     m_PreparedSceneTables.FrameSerial == command.RenderFrameSerial &&
                                     m_PreparedSceneTables.InFlightIndex == command.InFlightIndex &&
                                     m_PreparedSceneTables.Slot != nullptr;
        FrameSlot *preparedSlot = bPreparedTables ? m_PreparedSceneTables.Slot : nullptr;
        const float terrainWetness = m_PreparedSceneTables.FrameSerial == command.RenderFrameSerial &&
                                     m_PreparedSceneTables.InFlightIndex == command.InFlightIndex
                                         ? m_PreparedSceneTables.TerrainWetness : 0.0f;
        const FrameUploadAllocation environmentConstants =
            m_PreparedSceneTables.FrameSerial == command.RenderFrameSerial &&
            m_PreparedSceneTables.InFlightIndex == command.InFlightIndex
                ? m_PreparedSceneTables.EnvironmentConstants : FrameUploadAllocation{};
        const bool bMatchingPuddleFrame = m_PreparedSceneTables.FrameSerial == command.RenderFrameSerial &&
                                          m_PreparedSceneTables.InFlightIndex == command.InFlightIndex;
        const FrameUploadAllocation puddleSurfaceConstants = bMatchingPuddleFrame
            ? m_PreparedSceneTables.PuddleSurfaceConstants : FrameUploadAllocation{};
        const RHI::TexturePtr overheadHeightMap = bMatchingPuddleFrame && m_PreparedSceneTables.OverheadHeightMap
            ? m_PreparedSceneTables.OverheadHeightMap : m_DefaultWhiteTexture;
        const RHI::SamplerPtr overheadHeightMapSampler = bMatchingPuddleFrame && m_PreparedSceneTables.OverheadHeightMapSampler
            ? m_PreparedSceneTables.OverheadHeightMapSampler : m_TerrainSplatSampler;
        const RHI::TexturePtr puddleField = bMatchingPuddleFrame && m_PreparedSceneTables.PuddleField
            ? m_PreparedSceneTables.PuddleField : m_DefaultBlackTexture;
        m_PreparedSceneTables = PreparedSceneTables{};
        if (!bPreparedTables)
        {
            m_ShadowCasterInputs = MegaGeometryShadowCasterInputs{};
        }

        if (m_Instances.empty() || !m_CullPipeline || !commandList || !command.MegaGeometry || !command.bHasMainCamera)
        {
            return;
        }

        bool bDrawPipelinesReady = m_DrawPipeline != nullptr;
#if NORVES_BUILD_DEVELOPMENT
        bDrawPipelinesReady = bDrawPipelinesReady && m_DrawWireframePipeline != nullptr;
#endif

        if (!m_GBufferRenderPass || !m_GBufferFramebuffer || !bDrawPipelinesReady)
        {
            return;
        }

        auto *cmdList = commandList;

        auto recordEmptyRenderPass = [this, &command, cmdList, sink]() -> void
        {
            if (sink)
            {
                // GBuffer の添付の状態遷移は、呼び出し側が済ませてある
                return;
            }
            cmdList->BeginRenderPass(m_GBufferRenderPass, m_GBufferFramebuffer);
            cmdList->SetViewport(command.Viewport);
            cmdList->SetScissor(command.Scissor);
            cmdList->EndRenderPass();
        };

        using namespace NorvesLib::Math;

        const auto &cam = command.MainCamera;
        const bool bOrthographic = cam.Projection == ProjectionType::Orthographic;
        // 主のシェーダーの正射影 texel は 1 m なので、画素単位の許容をワールドの長さへ直す。
        const float lodWorldUnitsPerPixel = bOrthographic && m_CurrentHeight > 0
                                                ? std::abs(cam.OrthoHeight) / static_cast<float>(m_CurrentHeight)
                                                : 1.0f;
        const float aspectRatio = m_CurrentHeight > 0
                                      ? static_cast<float>(m_CurrentWidth) / static_cast<float>(m_CurrentHeight)
                                      : 1.0f;
        const CameraViewConstants cameraConstants =
            CameraViewConstants::BuildForDevice(cam, aspectRatio, m_Device);
        // velocity は前のカメラが無ければ0（GBufferPass と同じ）。
        const CameraViewConstants previousCameraConstants = CameraViewConstants::BuildForDevice(
            command.bHasPreviousCamera ? command.PreviousCamera : cam, aspectRatio, m_Device);
        const auto &caps = m_Device->GetCapabilities();
        const bool bMegaGeometryDebugPayloadRequested =
            IsMegaGeometryDebugPayloadMode(command.DebugMode);
        const bool bMegaGeometryDebugPayloadSupported =
            bMegaGeometryDebugPayloadRequested &&
            caps.bDrawIndirectFirstInstance;
        // デバッグ表示でなければ、描いているクラスタのLODの段を渡す（変位した材質が段の頂点の間隔を知るため）。
        const bool bLODLevelPayload = !bMegaGeometryDebugPayloadRequested && caps.bDrawIndirectFirstInstance;
        const uint32_t debugPayloadMode =
            bLODLevelPayload ? DEBUG_PAYLOAD_MODE_LOD_LEVEL
                             : GetMegaGeometryDebugPayloadMode(command.DebugMode, bMegaGeometryDebugPayloadSupported);

        if (bMegaGeometryDebugPayloadRequested &&
            !caps.bDrawIndirectFirstInstance &&
            !m_bMegaGeometryDebugPayloadUnsupportedWarned)
        {
            NORVES_LOG_WARNING("MegaGeometryPass",
                               "%s のデバッグ表示は DrawIndirectFirstInstance が要るため、"
                               "通常の MegaGeometry の陰影で描きます",
                               DebugViewModeToString(command.DebugMode));
            m_bMegaGeometryDebugPayloadUnsupportedWarned = true;
        }

        const ClipSpaceFrustumPlanes frustumPlanes =
            MatrixUtils::ExtractClipSpaceFrustumPlanes(cameraConstants.ViewProjectionMatrix,
                                                       ClipSpaceDepthRange::ZeroToOne);

        // ========================================
        // 遮蔽カリングの経路を決める
        // ========================================
        // 2パス: 1パス目（前のフレームの HZB に隠れていないもの）→ HZB（その時点の深度から）→ 2パス目（回したものを遮蔽の判定で選ぶ）。
        // 使えないとき（--mega-occlusion=off・HZBが作れない・描く範囲が深度と一致しない）は、
        // 従来の1回の判定（遮蔽の判定なし）で描く。
        bool bTwoPass = CanUseTwoPassOcclusion(command);
        // 記録の回数（2パスでないフレームも数える。ページの要求の印と、フレームの通し番号の代わりに使う）
        ++m_OcclusionFrameCount;
        // フレームごとの資源の組を選ぶ。1フレームの複数のビューポートは同じ通し番号なので、組が別々に渡る。
        // 通し番号 0（FrameCommand::CreateMegaGeometryPass で直接組んだコマンドなど）はフレームの境目が分からず、そのままだと
        // 組が記録ごとに増え続け、退避したバッファの寿命も進まず解放されない。記録の回数を代わりの番号にして、
        // 記録ごとに別のフレームとして扱う（1 フレームに複数回記録する呼び出し側は、通し番号を渡すこと）
        uint64_t frameSerial = command.RenderFrameSerial;
        if (frameSerial == 0)
        {
            if (!m_bUnsetFrameSerialWarned)
            {
                m_bUnsetFrameSerialWarned = true;
                NORVES_LOG_WARNING("MegaGeometryPass", "FRAME_SERIAL_UNSET "
                                                       "フレームの通し番号が無いコマンドです。記録ごとに"
                                                       "別のフレームとして扱います");
            }
            frameSerial = m_OcclusionFrameCount;
        }
        if (m_RenderFrameCount == 0 || frameSerial != m_LastRenderFrameSerial)
        {
            ++m_RenderFrameCount;
            m_LastRenderFrameSerial = frameSerial;
        }
        m_FrameSlots.BeginFrame(command.InFlightIndex, frameSerial);
        m_FrameSlots.ForEachIdleInActiveSlot([this](FrameSlot &slot) { ReleaseStaleFrameSlotDescriptors(slot); });
        // 決定的な撮影のエポック（読み込み完了）の最初のフレームから、統計の行に相対フレームの番号を付ける
        // 前のフレームの HZB も時間的な状態なので、エポックの最初のフレームは使わない（読み込み完了までの
        // フレーム数の違いが、エポックの最初のフレームの1パス目の数に出ないようにする）
        m_bDropOcclusionContinuity = command.bDeterministicCapture && command.bTemporalEpochStart;
        if (m_bDropOcclusionContinuity)
        {
            m_bStatsEpochActive = true;
        }
        const int64_t epochFrame =
            (command.bDeterministicCapture && m_bStatsEpochActive) ? static_cast<int64_t>(command.TemporalFrameIndex) : -1;

        // ========================================
        // インスタンスの表・メッシュの表・影の表（前段が書いたフレームはそれを使い、書いていなければここで作る）
        // ========================================
        using Section = SceneSection;
        using Drawable = SceneDrawable;
        if (!bPreparedTables)
        {
            if (m_bSceneSlotsDirty)
            {
                AssignSceneTableSlots();
            }
            BuildSceneTables(command, m_SceneTables);
        }
        SceneTables orthographicTables;
        if (bOrthographic)
        {
            // 通常の表の写しを使い、次の透視の記録へ換算済みの床や平らな並びを残さない。
            orthographicTables = m_SceneTables;
            for (GPUMegaMesh &mesh : orthographicTables.Meshes)
            {
                mesh.MainLodFloorPixels *= lodWorldUnitsPerPixel;
            }
            // BVH の節の誤差は透視の式なので、全インスタンスを平らなクラスタの列で判定する。
            // 影の表と予備行は同じ位置に保ち、主の判定のワークグループだけを振り直す。
            orthographicTables.TotalGroups = 0;
            for (GPUMegaEntry &entry : orthographicTables.Entries)
            {
                entry.FirstGroup = static_cast<uint32_t>(orthographicTables.TotalGroups);
                orthographicTables.TotalGroups +=
                    (static_cast<uint64_t>(orthographicTables.Meshes[entry.MeshIndex].ClusterCount) + 63u) / 64u;
            }
            orthographicTables.BvhInstanceCount = 0;
            orthographicTables.BvhLevelCapacity.clear();
            orthographicTables.BvhLeafCapacity = 0;
        }
        SceneTables &tables = bOrthographic ? orthographicTables : m_SceneTables;
        VariableArray<Section> &sections = tables.Sections;
        const VariableArray<Drawable> &drawables = tables.Drawables;
        const VariableArray<GPUMegaEntry> &instanceTable = tables.Entries;
        const uint64_t totalGroups = tables.TotalGroups;
        const uint32_t bvhInstanceCount = tables.BvhInstanceCount;
        const VariableArray<uint64_t> &bvhLevelCapacity = tables.BvhLevelCapacity;
        const uint64_t bvhLeafCapacity = tables.BvhLeafCapacity;

        if (instanceTable.empty() || totalGroups > 0xFFFFFFFFull)
        {
            recordEmptyRenderPass();
            return;
        }

        // BVH のたどりの列の配置（容量は固定）: 節の列 0・節の列 1・葉の列。段 0（席）の入力は、範囲の段が節の列 0 へ積んだ
        // 範囲の一覧か 2 パス目の根の入力。段 s（1以上）は節の列 s & 1 を読み、次の段の列 (s + 1) & 1 へ書く
        const uint32_t bvhLevelCount = static_cast<uint32_t>(bvhLevelCapacity.size());
        const auto bvhNodeQueueBase = [](uint32_t stage) -> uint32_t { return (stage & 1u) * BvhNodeQueueCapacity; };
        constexpr uint32_t bvhLeafQueueBase = 2u * BvhNodeQueueCapacity;
        if (bvhInstanceCount != m_LoggedBvhInstances || bvhLevelCount != m_LoggedBvhLevels ||
            static_cast<uint32_t>(instanceTable.size()) - bvhInstanceCount != m_LoggedFlatInstances)
        {
            m_LoggedBvhInstances = bvhInstanceCount;
            m_LoggedBvhLevels = bvhLevelCount;
            m_LoggedFlatInstances = static_cast<uint32_t>(instanceTable.size()) - bvhInstanceCount;
            // scene_leaves は全インスタンスの葉の合計（列の容量ではない）。列の容量は本数によらず固定
            NORVES_LOG_INFO("MegaGeometryPass",
                            "MEGA_BVH bvh_instances=%u flat_instances=%u levels=%u "
                            "scene_leaves=%llu node_queue_capacity=%u leaf_queue_capacity=%u defer_node_capacity=%u "
                            "defer_cluster_capacity=%u flat_groups=%llu dispatches_per_pass=%u instance_ranges=%u",
                            bvhInstanceCount,
                            static_cast<uint32_t>(instanceTable.size()) - bvhInstanceCount,
                            bvhLevelCount,
                            static_cast<unsigned long long>(bvhLeafCapacity),
                            BvhNodeQueueCapacity,
                            BvhLeafQueueCapacity,
                            BvhDeferNodeCapacity,
                            BvhDeferClusterCapacity,
                            static_cast<unsigned long long>(totalGroups),
                            (totalGroups > 0 ? 1u : 0u) + (bvhInstanceCount > 0 ? bvhLevelCount + 2u : 0u),
                            (bvhInstanceCount + BvhRangeSeats - 1u) / BvhRangeSeats);
        }

        // ソフトウェアラスタの振り分けを使えるか。要求されたときだけ判定し、使えない理由は 1 回だけログへ出す。
        // 64bit のバッファ（深度 + ID）への書き込みが 64bit アトミックを使い、合流が ID のラスタ（sink）の後ろにあるので、
        // どちらかが無ければ振り分けない。振り分けた一覧はパスごとなので、2 パスの遮蔽の判定のときだけ使う
        bool bSwRasterBin = false;
        // ソフトの振り分けの画素半径は透視の式なので、正射影ではハードだけで描く。
        if (m_bSwRasterRequested && !bOrthographic)
        {
            const char *fallbackReason = nullptr;
            if (!sink)
            {
                fallbackReason = m_bProgramRasterFrame ? "gbuffer_program" :
                                 m_bSkipGBufferDraw ? "resolve_unavailable" :
                                 m_bVisibilityPlanEnabled ? "debug_mode" : "visibility_buffer_off";
            }
            else if (!VisibilityMerge::IsSupported(caps))
            {
                fallbackReason = "int64_atomics_unsupported";
            }
            else if (!bTwoPass)
            {
                fallbackReason = "occlusion_off";
            }
            if (fallbackReason)
            {
                if (!m_bSwRasterFallbackLogged)
                {
                    NORVES_LOG_INFO("MegaGeometryPass", "SW_RASTER_FALLBACK reason=%s", fallbackReason);
                    m_bSwRasterFallbackLogged = true;
                }
            }
            else
            {
                bSwRasterBin = true;
            }
        }

        // 統計（MEGA_OCCLUSION）を取るか。読み戻しのあるビルド（開発）で、フレームの持ち主があるときだけ。
        // 読み戻し先は、描く直前にフレームの持ち主から借りる（提出の完了の後に OnFrameReadback で受け取ってログへ出す）
        bool bWantStats = false;
#if NORVES_ENABLE_STATS
        bWantStats = bTwoPass && command.FrameResources != nullptr;
#endif

        // ========================================
        // 区間のコマンドの範囲と、GPUバッファ・フレームスロットの用意
        // ========================================
        const uint32_t sectionCount = static_cast<uint32_t>(sections.size());
        const uint32_t passCount = bTwoPass ? 2u : 1u;
        // 可視クラスタの binning の数え（区間の表の要素ごとにハード/ソフトの 2 区画）と全体の列
        const uint32_t binSlotCount = sectionCount * passCount;
        const uint32_t binCount = binSlotCount * 2u;
        if (!EnsureBinBuffers(binSlotCount))
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "可視クラスタの binning の数えのバッファを用意できませんでした");
            recordEmptyRenderPass();
            return;
        }

        const uint32_t visibleListCapacity = ResolveVisibleListCapacity();
        const bool bCanCompact = m_Settings.bUseBinning && m_BinPrefixPipeline && m_BinScatterPipeline && m_VisibleListBuffer;
        uint64_t maxSectionClusterTotal = 0;
        for (const Section &section : sections)
        {
            maxSectionClusterTotal = std::max(maxSectionClusterTotal, section.ClusterTotal);
        }
        // GPU が書く件数は区間の容量で頭打ちにならず、1 パスでその区間に見えたクラスタ数（ClusterTotal 以下）まで増える。
        // 件数バッファの値も装置の maxDrawIndirectCount 以下でなければならない。超えうるフレームは、
        // 多重描画か 1 件ずつの間接描画で区間の容量まで描く。
        const bool bUseIndirectCount = caps.bDrawIndirectCount && maxSectionClusterTotal <= caps.MaxDrawIndirectCount;
        // 件数つきか多重の能力がある装置では、そのフレームで件数つきを使うかに関わらず、区間の容量を装置の上限以下に抑える。
        // どちらの能力も無い装置は 1 件ずつ描き、設定値を区間の上限として使う。
        const uint32_t drawCallLimit = (caps.bDrawIndirectCount || caps.bMultiDrawIndirect)
                                           ? std::min(m_Settings.MaxDrawCount, caps.MaxDrawIndirectCount)
                                           : m_Settings.MaxDrawCount;
        uint64_t commandsPerPass = 0;
        const auto assignSectionCapacities = [&](bool bUseCompact) -> void
        {
            commandsPerPass = 0;
            const uint32_t sectionLimit = bUseCompact ? std::min(drawCallLimit, visibleListCapacity) : drawCallLimit;
            for (Section &section : sections)
            {
                section.Capacity = static_cast<uint32_t>(std::min<uint64_t>(section.ClusterTotal, sectionLimit));
                section.CommandBase = static_cast<uint32_t>(commandsPerPass);
                commandsPerPass += section.Capacity;
            }
        };
        assignSectionCapacities(bCanCompact);
        uint64_t commandsTotal = commandsPerPass * passCount;

        // 詰めた経路の記録は全パス共通の可視列の位置を使い、区間ごとのコマンドの後ろへ置く。
        // バイト位置の上限に収まらなければ、旧の経路の区間容量へ戻す。
        constexpr uint64_t maxBatchCommands = 0x7FFFFFFFull / IndirectCommandBytes;
        uint32_t recordSlots = 0;
        if (bCanCompact)
        {
            recordSlots = static_cast<uint32_t>(std::min<uint64_t>(commandsTotal, visibleListCapacity));
            if (commandsTotal + recordSlots > maxBatchCommands)
            {
                recordSlots = 0;
            }
            if (recordSlots == 0)
            {
                assignSectionCapacities(false);
                commandsTotal = commandsPerPass * passCount;
            }
        }
        if (commandsTotal == 0 || commandsTotal > maxBatchCommands)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_BATCH_COMMAND_COUNT_INVALID commands=%llu", static_cast<unsigned long long>(commandsTotal));
            recordEmptyRenderPass();
            return;
        }
        const bool bCompact = recordSlots != 0;
        uint64_t commandCeilingPerPass = commandsPerPass;
        if (bCompact && (commandsTotal + recordSlots > m_CommandCapacity ||
                         (bSwRasterBin && std::min<uint64_t>(commandsPerPass, visibleListCapacity) > m_SwRasterBufferCapacity)))
        {
            // 拡張するときだけ、転送待ちも含む登録済みインスタンスの CPU 情報から天井を求める。
            // 描画の表には転送完了済みだけを載せたまま、同じメッシュの件数をまとめてから区間へ足す。
            UnorderedMap<uint64_t, uint64_t> instanceCounts;
            for (const MegaMeshInstance &instance : m_Instances)
            {
                ++instanceCounts[instance.Handle.Id];
            }
            VariableArray<Section> knownSections;
            for (const auto &entry : instanceCounts)
            {
                const auto *gpuData = command.MegaGeometry->GetMegaMeshGPUData(MegaGeometry::MegaMeshHandle{entry.first});
                if (!gpuData || gpuData->ClusterCount == 0 || !ResolveSceneMeshAddressing(*gpuData).IsUsable())
                {
                    continue;
                }
                size_t sectionIndex = 0;
                for (; sectionIndex < knownSections.size(); ++sectionIndex)
                {
                    const auto *representative = knownSections[sectionIndex].Representative;
                    if (representative->VertexBuffer.get() == gpuData->VertexBuffer.get() &&
                        representative->IndexBuffer.get() == gpuData->IndexBuffer.get() &&
                        IsSameMaterial(representative->Material, gpuData->Material))
                    {
                        break;
                    }
                }
                if (sectionIndex == knownSections.size())
                {
                    Section section;
                    section.Representative = gpuData;
                    knownSections.push_back(section);
                }
                knownSections[sectionIndex].ClusterTotal += entry.second * gpuData->ClusterCount;
            }
            uint64_t knownClusterTotal = 0;
            const uint32_t sectionLimit = std::min(drawCallLimit, visibleListCapacity);
            for (const Section &section : knownSections)
            {
                knownClusterTotal += section.ClusterTotal;
            }
            // 実在する区間の枠をまとめて確保し、読み込み中の小さな増分で天井が上がるのを避ける。
            // 区間の予備は足さず、シーン全体で CPU が知るクラスタ総数を超えて予約しない。
            const uint64_t knownCommandsPerPass = std::min(knownClusterTotal,
                static_cast<uint64_t>(knownSections.size()) * sectionLimit);
            commandCeilingPerPass = std::max(commandsPerPass, knownCommandsPerPass);
        }
        const uint64_t commandCeilingTotal = commandCeilingPerPass * passCount;
        const uint32_t recordSlotCeiling = bCompact
            ? static_cast<uint32_t>(std::min<uint64_t>(commandCeilingTotal, visibleListCapacity)) : 0u;
        const uint32_t batchGrowthCeiling = bCompact
            ? static_cast<uint32_t>(std::min(maxBatchCommands, commandCeilingTotal + recordSlotCeiling)) : 0u;
        const uint32_t recordCommandBase = static_cast<uint32_t>(commandsTotal);
        const uint32_t recordTableWordBase = BinRecordTableWordBase(binSlotCount);
        // 区間のカウンタの語数（詰めた経路は後ろに記録の区間の表）
        const uint32_t drawCountWords = bCompact ? recordTableWordBase + 2u * binSlotCount : binSlotCount;

        FrameSlot &frameSlot = preparedSlot ? *preparedSlot : m_FrameSlots.Acquire();
        if (!EnsureBatchBuffers(static_cast<uint32_t>(commandsTotal) + recordSlots, drawCountWords, batchGrowthCeiling) ||
            !EnsureFrameSlot(frameSlot, sectionCount * passCount, sectionCount) ||
            (bvhInstanceCount > 0 &&
             (!EnsureBvhStageResources(frameSlot, 0, bvhLevelCount + 2u) ||
              (bTwoPass && !EnsureBvhStageResources(frameSlot, 1, bvhLevelCount + 5u)))))
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "まとめた描画の資源を用意できませんでした");
            recordEmptyRenderPass();
            return;
        }
        // BVH の固定容量の列。作れなければ（VRAM の不足など）このフレームの描画を見送る（ERROR は作れなくなった最初の 1 回だけ）
        if (bvhInstanceCount > 0 && !EnsureBvhQueueBuffers())
        {
            recordEmptyRenderPass();
            return;
        }

        // ソフトウェアラスタの一覧。作れなければ振り分けずにハードだけで描く
        const uint32_t swRasterCapacity = static_cast<uint32_t>(bCompact ? std::min<uint64_t>(commandsPerPass, visibleListCapacity)
                                                                         : commandsPerPass);
        const uint32_t swRasterCeiling = bCompact
            ? static_cast<uint32_t>(std::min<uint64_t>(commandCeilingPerPass, visibleListCapacity)) : 0u;
        if (bSwRasterBin && !EnsureSwRasterBuffer(swRasterCapacity, swRasterCeiling))
        {
            if (!m_bSwRasterFallbackLogged)
            {
                NORVES_LOG_INFO("MegaGeometryPass", "SW_RASTER_FALLBACK reason=buffer_unavailable");
                m_bSwRasterFallbackLogged = true;
            }
            bSwRasterBin = false;
        }
        m_bSwRasterBinned = bSwRasterBin;
        m_SwRasterCapacity = bSwRasterBin ? swRasterCapacity : 0u;
        // ソフトのラスタが走るフレームだけ、一覧へ積めたクラスタのハードのコマンドを空振りにする（走らないなら積むだけ）。
        // bSwRasterBin は sink と 2 パスの遮蔽の判定を前提にしている
        const bool bSwRasterSkipHardware = bSwRasterBin && sink != nullptr && sink->PrepareSwRaster();

        // ページの表（常駐の状態）をこのフレームのスロットへ写し、常駐の表へ差分を書く（前段が済ませたフレームは、前段の版の
        // ページの表と表をそのまま使う。前段の後に常駐が変わっても、VSM とこの記録が同じ版を読むよう写し直さない）。
        // フレームの間は変わらないので、2パスの判定が食い違わない
        if (!bPreparedTables)
        {
            uint64_t pageTableBytes = 0;
            if (!SyncPageTable(frameSlot, *command.MegaGeometry, &pageTableBytes))
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "ページの表のバッファを用意できませんでした");
                recordEmptyRenderPass();
                return;
            }
            if (!UpdateResidentSceneTables(frameSlot, tables, cmdList, pageTableBytes))
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "常駐の表へ差分を書けませんでした");
                recordEmptyRenderPass();
                return;
            }
            // 影へは主の平らな判定用の規模を渡さず、元の表の集計値を公開する。
            // 影専用の並びとメッシュの BVH は写しでも保ち、主の床は影が読まない。
            PublishShadowCasterInputs(frameSlot, m_SceneTables);
        }
        else if (bOrthographic)
        {
            // 前段のページの版と資源は引き継ぐ。散在書き込みの staging は別の組から借り、
            // 既に記録された前段の転送内容を上書きせずに、主の判定用の表へ切り替える。
            FrameSlot &uploadSlot = m_FrameSlots.Acquire();
            if (!UpdateResidentSceneTables(uploadSlot, tables, cmdList, 0u))
            {
                recordEmptyRenderPass();
                return;
            }
        }

        // ページの要求を書くバッファ（このフレームのもの。獲得できなければ容量 0 で、統計用の代わりのバッファを束ねる）。
        // 要求が指す表の位置を後で引き直せるよう、このフレームのシェーダーが見る表の版を結び付ける
        command.MegaGeometry->SetCurrentPageTableVersion(frameSlot.PageTableVersion);
        RHI::BufferPtr pageRequestBuffer = command.MegaGeometry->GetCurrentPageRequestBuffer();
        const uint32_t pageRequestCapacity = pageRequestBuffer ? command.MegaGeometry->GetCurrentPageRequestCapacity() : 0u;
        if (!pageRequestBuffer || pageRequestCapacity == 0)
        {
            pageRequestBuffer = m_DummyStatsBuffer;
        }

        // 区間の表を書く（ホストが書き、カリングが読む）
        {
            VariableArray<uint32_t> sectionTable;
            sectionTable.reserve(static_cast<size_t>(sectionCount) * passCount * 2u);
            for (uint32_t passIndex = 0; passIndex < passCount; ++passIndex)
            {
                for (const Section &section : sections)
                {
                    sectionTable.push_back(static_cast<uint32_t>(passIndex * commandsPerPass) + section.CommandBase);
                    sectionTable.push_back(section.Capacity);
                }
            }
            frameSlot.SectionBuffer->Update(sectionTable.data(), sectionTable.size() * sizeof(uint32_t));
        }

        // ========================================
        // 区間ごとの描画入力（定数・テクスチャ）を準備
        // ========================================
        for (uint32_t sectionIndex = 0; sectionIndex < sectionCount; ++sectionIndex)
        {
            const auto *gpuData = sections[sectionIndex].Representative;
            SectionDraw &sectionDraw = frameSlot.Sections[sectionIndex];

            SectionUniformData uniform{};
            if (sections[sectionIndex].bVertexExtra)
            {
                const uint64_t address = gpuData->VertexBuffer->GetDeviceAddress();
                uniform.ExtraParams[0] = static_cast<uint32_t>(address & 0xFFFFFFFFull);
                uniform.ExtraParams[1] = static_cast<uint32_t>(address >> 32);
            }
            MakeSpecularAAConstants(uniform.SpecularAAParams);
            std::memcpy(uniform.VertexAnimTime, m_VertexAnimTime, sizeof(uniform.VertexAnimTime));
            cameraConstants.CopyShaderView(uniform.View);
            cameraConstants.CopyShaderProjection(uniform.Projection);
            cameraConstants.CopyCameraPosition(uniform.CameraPosition);
            previousCameraConstants.CopyShaderView(uniform.PreviousView);
            previousCameraConstants.CopyShaderProjection(uniform.PreviousProjection);
            uniform.FrameParams[0] = command.bHasPreviousCamera ? 1.0f : 0.0f;
            // 発光はプリエクスポージャ後の値で GBuffer_Emissive へ書く（GBufferPass・LightingPass と同じ値）。
            uniform.FrameParams[1] = ResolveSceneColorPreExposure(&cam);

            // マテリアル値を設定
            const auto &mat = gpuData->Material;
            if (mat.bViewClearanceOccluder && cam.ViewClearance.bAffectOccluders)
            {
                uniform.ViewClearance = MakeViewClearanceGpuData(cam.ViewClearance, true);
                uniform.ViewClearance.Control[2] = static_cast<float>(command.FrameNumber % 64u);
            }
            uniform.VtFeedbackParams[3] = static_cast<float>(ToGBufferShadingModelId(mat.Shading));
            for (uint32_t index = 0; index < ShadingParamCount; ++index)
            {
                uniform.ShadingParams[index] = mat.ShadingParams[index];
            }
            // 予約成分を使い、切り抜かずに描く Masked のαが天球の判定に使われないようにする。
            uniform.ShadingParams[ShadingParamReserved] = mat.Blend == BlendMode::Masked ? 1.0f : 0.0f;
            uniform.ObjectColor[0] = mat.BaseColor[0];
            uniform.ObjectColor[1] = mat.BaseColor[1];
            uniform.ObjectColor[2] = mat.BaseColor[2];
            uniform.ObjectColor[3] = mat.BaseColor[3];
            uniform.EmissiveChromaticityAndLuminanceNits[0] = mat.EmissiveColor[0];
            uniform.EmissiveChromaticityAndLuminanceNits[1] = mat.EmissiveColor[1];
            uniform.EmissiveChromaticityAndLuminanceNits[2] = mat.EmissiveColor[2];
            uniform.EmissiveChromaticityAndLuminanceNits[3] = mat.EmissiveLuminanceNits;
            uniform.PomParams[0] = mat.HeightScale;
            uniform.PomParams[1] = mat.bHasHeightMap ? 1.0f : 0.0f;
            uniform.PomParams[2] = static_cast<float>(static_cast<uint8_t>(command.DebugMode));
            uniform.PomParams[3] = bMegaGeometryDebugPayloadSupported ? 1.0f : 0.0f;
            uniform.FrameParams[2] = mat.DisplacementUVSpacing > 0.0f ? mat.DisplacementUVSpacing : 0.0f;
            uniform.FrameParams[3] = bLODLevelPayload ? 1.0f : 0.0f;

            // PBRテクスチャ（マテリアルテクスチャまたはデフォルトにフォールバック）
            // 材質はハンドルしか持たないので、描画のたびに引き直す（解放済みならデフォルトに落ちる）。
            auto resolveTexture = [&command](TextureHandle handle, const RHI::TexturePtr &fallback) -> RHI::TexturePtr
            {
                if (command.Textures && handle.IsValid())
                {
                    if (RHI::TexturePtr texture = command.Textures->GetRHITexturePtr(handle))
                    {
                        return texture;
                    }
                }
                return fallback;
            };
            // ORM は metallic の枠に張り、シェーダーへフラグで伝える（descriptor の binding は増やさない）。
            // texture が解決できないときは別々の枠（既定値）の経路へ落とす。
            const RHI::TexturePtr orm = resolveTexture(mat.ORMTexture, nullptr);
            uniform.MaterialParams[0] = orm ? 1.0f : 0.0f;
            uniform.MaterialParams[1] = mat.bNormalTwoChannel ? 1.0f : 0.0f;

            if (!std::isfinite(mat.Metallic) || !std::isfinite(mat.Roughness) || !std::isfinite(mat.OcclusionStrength))
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "材質の定数が有限値ではありません");
                continue;
            }
            const auto constant = [&](float value) -> RHI::TexturePtr
            {
                if (!m_ConstantMaterialTextures)
                {
                    m_ConstantMaterialTextures = Container::MakeUnique<ConstantMaterialTextureCache>();
                }
                return m_ConstantMaterialTextures->GetOrCreate(m_Device, value);
            };
            // PBRテクスチャ
            auto albedo = resolveTexture(mat.AlbedoTexture, m_DefaultWhiteTexture);
            auto normal = resolveTexture(mat.NormalTexture, m_DefaultFlatNormalTexture);
            auto metallic = orm ? orm
                                : resolveTexture(mat.MetallicTexture,
                                                 mat.Metallic >= 0 ? constant(mat.Metallic) : m_DefaultBlackTexture);
            auto roughness = orm ? orm
                                 : resolveTexture(mat.RoughnessTexture,
                                                  mat.Roughness >= 0 ? constant(mat.Roughness) : m_DefaultWhiteTexture);
            auto ao = orm ? orm
                          : resolveTexture(mat.AOTexture, mat.OcclusionStrength == 1 ? m_DefaultWhiteTexture
                                                                                     : constant(mat.OcclusionStrength));
            auto height = resolveTexture(mat.HeightTexture, m_DefaultBlackTexture);
            auto emissive = resolveTexture(mat.EmissiveTexture, m_DefaultWhiteTexture);
            if (!metallic || !roughness || !ao)
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "材質の定数テクスチャを準備できません");
                continue;
            }

            // 地形の 2・3 層目。6 枚とも引けたときだけ混ぜ合わせを有効にする（引けなければ 1 層目だけの材質として描く）。
            // 地形でない材質は、読まない枠を 1 層目のテクスチャで埋める
            const MegaGeometry::MegaTerrainBlend &terrain = mat.TerrainBlend;
            RHI::TexturePtr terrainTextures[TerrainLayerTextureCount] = {albedo, normal, metallic, albedo, normal, metallic};
            bool bTerrainBlend = false;
            if (terrain.bEnabled)
            {
                const TextureHandle terrainHandles[TerrainLayerTextureCount] = {
                    terrain.Dirt.AlbedoTexture, terrain.Dirt.NormalTexture, terrain.Dirt.ORMTexture,
                    terrain.Rock.AlbedoTexture, terrain.Rock.NormalTexture, terrain.Rock.ORMTexture};
                bTerrainBlend = true;
                for (uint32_t index = 0; index < TerrainLayerTextureCount; ++index)
                {
                    RHI::TexturePtr texture = resolveTexture(terrainHandles[index], nullptr);
                    if (!texture)
                    {
                        bTerrainBlend = false;
                        break;
                    }
                    terrainTextures[index] = texture;
                }
                if (!bTerrainBlend)
                {
                    terrainTextures[0] = albedo;
                    terrainTextures[1] = normal;
                    terrainTextures[2] = metallic;
                    terrainTextures[3] = albedo;
                    terrainTextures[4] = normal;
                    terrainTextures[5] = metallic;
                }
            }
            // スプラットは 4 枚とも引けたときだけ使い、欠けたときは全て代替の配列に戻す
            const auto &splat = terrain.Splat;
            RHI::TexturePtr splatTextures[4] = {m_DefaultTerrainSplatArray, m_DefaultTerrainSplatArray,
                                                m_DefaultTerrainSplatArray, m_DefaultTerrainSplatArray};
            bool bSplat = false;
            if (terrain.IsSplatEnabled())
            {
                const TextureHandle splatHandles[4] = {splat.AlbedoArrayTexture, splat.NormalArrayTexture,
                                                        splat.ArmArrayTexture, splat.SplatArrayTexture};
                bSplat = true;
                for (uint32_t index = 0; index < 4u; ++index)
                {
                    RHI::TexturePtr texture = resolveTexture(splatHandles[index], nullptr);
                    if (!texture)
                    {
                        bSplat = false;
                        break;
                    }
                    splatTextures[index] = texture;
                }
                if (!bSplat)
                {
                    for (RHI::TexturePtr &texture : splatTextures)
                    {
                        texture = m_DefaultTerrainSplatArray;
                    }
                }
            }
            const uint32_t splatFlags =
                (splat.bNormalTwoChannel ? TERRAIN_SPLAT_FLAG_NORMAL_TWO_CHANNEL : 0u) |
                (IsTerrainAlbedoSrgbDecodeNeeded(splatTextures[0].get())
                     ? TERRAIN_SPLAT_FLAG_ALBEDO_SRGB_DECODE : 0u);
            float splatParams[TERRAIN_SPLAT_PARAM_FLOATS] = {};
            PackTerrainSplatParams(splat, bSplat, splatFlags, terrainWetness, splatParams);

            // 地表の分類の地図は引けたときだけ使う（引けなければ傾斜の式だけで混ぜる）。読まない枠はアルベドで埋める
            RHI::TexturePtr surfaceMask =
                bTerrainBlend ? resolveTexture(terrain.SurfaceMaskTexture, nullptr) : RHI::TexturePtr();
            // 遠景の地図も引けたときだけ使う（引けなければ遠くでも画素ごとの式で描く）
            RHI::TexturePtr farMap = bTerrainBlend ? resolveTexture(terrain.FarMapTexture, nullptr) : RHI::TexturePtr();
            // 3 層のアルベドが UNORM で張られていれば、シェーダーが sRGB から線形へ戻す
            const uint32_t albedoDecodeBits = ResolveTerrainAlbedoDecodeBits(albedo.get(), terrainTextures[0].get(),
                                                                             terrainTextures[3].get());
            PackTerrainBlendParams(terrain, bTerrainBlend, surfaceMask != nullptr, farMap != nullptr, albedoDecodeBits,
                                   uniform.TerrainParams);
            if (!surfaceMask)
            {
                surfaceMask = albedo;
            }
            if (!farMap)
            {
                farMap = albedo;
            }

            const bool bSampleEmissive = mat.EmissiveTexture.IsValid() && mat.EmissiveLuminanceNits > 0.0f;
            const bool bVirtualEmissive = AnySparseTexture(emissive);
            const uint32_t materialTextureFlags =
                (bSampleEmissive ? 1u : 0u) | (mat.NormalScale != 1.0f ? 2u : 0u) | (bVirtualEmissive ? 4u : 0u);
            if (materialTextureFlags != 0u)
            {
                uniform.SpecularAAParams[1] = mat.NormalScale;
                uniform.SpecularAAParams[2] = static_cast<float>(materialTextureFlags);
            }

            // 張るテクスチャに sparse（VT）が1枚でもあれば、シェーダーは常駐しないタイルを読まず粗いミップへ逃げる。
            uniform.MaterialParams[2] = AnySparseTexture(albedo, normal, metallic, roughness, ao, height, terrainTextures[0],
                                                         terrainTextures[1], terrainTextures[2], terrainTextures[3],
                                                         terrainTextures[4], terrainTextures[5], surfaceMask, farMap) ||
                                                bVirtualEmissive
                                            ? 1.0f
                                            : 0.0f;
            // VT の要求を書く先（このフレームのバッファ。対応しないデバイスでは null で、シェーダーに binding は入らない）。
            // アルベドが VT のとき、シェーダーがこのフレームの要求を書く（24bit 以下の整数は float に正確に載る）
            const TextureResources::VirtualTextureFeedbackTarget feedbackTarget =
                command.Textures ? command.Textures->GetVirtualTextureFeedbackTarget()
                                 : TextureResources::VirtualTextureFeedbackTarget{};
            uniform.MaterialParams[3] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(command.Textures, mat.AlbedoTexture, albedo.get(), feedbackTarget));
            // 法線・ORM・高さ・発光も VT のとき、それぞれの表の番号で要求を書く（ORM の枠は metallic に張ったテクスチャ）
            uniform.VtFeedbackParams[0] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(command.Textures, mat.NormalTexture, normal.get(), feedbackTarget));
            uniform.VtFeedbackParams[1] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(command.Textures, mat.ORMTexture, orm.get(), feedbackTarget));
            uniform.VtFeedbackParams[2] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(command.Textures, mat.HeightTexture, height.get(), feedbackTarget));
            uniform.SpecularAAParams[3] = bSampleEmissive
                ? static_cast<float>(ResolveVirtualTextureFeedbackParam(command.Textures, mat.EmissiveTexture,
                                                                        emissive.get(), feedbackTarget))
                : 0.0f;

            sectionDraw.Uniform->Update(&uniform, sizeof(SectionUniformData));
            sectionDraw.TerrainSplatUniform->Update(splatParams, sizeof(splatParams));

            const RHI::DescriptorSetPtr &descriptorSet = sectionDraw.DescriptorSet;
            descriptorSet->BindConstantBuffer(0, sectionDraw.Uniform, 0,
                                              static_cast<uint32_t>(sizeof(SectionUniformData)));
            if (environmentConstants.IsValid())
            {
                descriptorSet->BindConstantBuffer(EnvironmentBindingIndex, environmentConstants.Buffer,
                                                  environmentConstants.GetOffset32(), environmentConstants.GetSize32());
            }
            else
            {
                descriptorSet->BindConstantBuffer(EnvironmentBindingIndex, m_DefaultEnvironmentBuffer, 0,
                                                  static_cast<uint32_t>(sizeof(GPUEnvironmentParams)));
            }
            if (puddleSurfaceConstants.IsValid())
            {
                descriptorSet->BindConstantBuffer(PuddleSurfaceBindingIndex, puddleSurfaceConstants.Buffer,
                                                  puddleSurfaceConstants.GetOffset32(), puddleSurfaceConstants.GetSize32());
            }
            else
            {
                descriptorSet->BindConstantBuffer(PuddleSurfaceBindingIndex, m_DefaultPuddleSurfaceBuffer, 0,
                                                  static_cast<uint32_t>(sizeof(PuddleSurfaceGpuParams)));
            }
            descriptorSet->BindTexture(OverheadHeightMapBindingIndex, overheadHeightMap);
            descriptorSet->BindSampler(OverheadHeightMapBindingIndex, overheadHeightMapSampler);
            descriptorSet->BindTexture(PuddleFieldBindingIndex, puddleField);
            descriptorSet->BindSampler(PuddleFieldBindingIndex, m_TerrainSplatSampler);
            descriptorSet->BindConstantBuffer(TERRAIN_SPLAT_MEGA_PARAMS_BINDING, sectionDraw.TerrainSplatUniform, 0,
                                              static_cast<uint32_t>(sizeof(splatParams)));

            // PBRテクスチャバインド（地形の混ぜ合わせの材質は、3 層とも異方性のサンプラーで標本する）
            const RHI::SamplerPtr &layerSampler = bTerrainBlend ? m_TerrainSampler : m_DefaultLinearSampler;
            descriptorSet->BindTexture(1, albedo);
            descriptorSet->BindSampler(1, layerSampler);
            descriptorSet->BindTexture(2, normal);
            descriptorSet->BindSampler(2, layerSampler);
            descriptorSet->BindTexture(3, metallic);
            descriptorSet->BindSampler(3, layerSampler);
            descriptorSet->BindTexture(4, roughness);
            descriptorSet->BindSampler(4, m_DefaultLinearSampler);
            descriptorSet->BindTexture(5, ao);
            descriptorSet->BindSampler(5, m_DefaultLinearSampler);
            descriptorSet->BindTexture(6, height);
            descriptorSet->BindSampler(6, m_DefaultLinearSampler);
            descriptorSet->BindTexture(EmissiveTextureBindingIndex, emissive);
            descriptorSet->BindSampler(EmissiveTextureBindingIndex, m_DefaultLinearSampler);
            for (uint32_t index = 0; index < TerrainLayerTextureCount; ++index)
            {
                descriptorSet->BindTexture(TerrainLayerTextureBindingFirst + index, terrainTextures[index]);
                descriptorSet->BindSampler(TerrainLayerTextureBindingFirst + index, layerSampler);
            }
            descriptorSet->BindTexture(TerrainSurfaceMaskBindingIndex, surfaceMask);
            descriptorSet->BindSampler(TerrainSurfaceMaskBindingIndex, layerSampler);
            descriptorSet->BindTexture(TerrainFarMapBindingIndex, farMap);
            descriptorSet->BindSampler(TerrainFarMapBindingIndex, layerSampler);
            const uint32_t splatBindings[4] = {TERRAIN_SPLAT_MEGA_ALBEDO_BINDING, TERRAIN_SPLAT_MEGA_NORMAL_BINDING,
                                               TERRAIN_SPLAT_MEGA_ARM_BINDING, TERRAIN_SPLAT_MEGA_SPLAT_BINDING};
            for (uint32_t index = 0; index < 4u; ++index)
            {
                descriptorSet->BindTexture(splatBindings[index], splatTextures[index]);
                descriptorSet->BindSampler(splatBindings[index], index == 3u ? m_TerrainSplatSampler : m_TerrainSampler);
            }
            BindVirtualTextureFeedback(*descriptorSet, VirtualTextureFeedbackBindingIndex, feedbackTarget);

            // 頂点シェーダーが引くインスタンスの表・メッシュの表と描画情報
            descriptorSet->BindStorageBuffer(8, m_InstanceTableBuffer, 0,
                                             static_cast<uint32_t>(instanceTable.size() * sizeof(GPUMegaInstance)));
            descriptorSet->BindStorageBuffer(MegaMeshTableBindingIndex, m_MeshTableBuffer, 0,
                                             static_cast<uint32_t>(tables.Meshes.size() * sizeof(GPUMegaMesh)));
            descriptorSet->BindStorageBuffer(9, m_DrawInfoBuffer, 0,
                                             static_cast<uint32_t>(m_DrawInfoBuffer->GetSize()));
            descriptorSet->BindStorageBuffer(DrawExtraBindingIndex, m_DrawExtraBuffer, 0,
                                             static_cast<uint32_t>(m_DrawExtraBuffer->GetSize()));

            descriptorSet->Update();
            sectionDraw.BufferRevision = m_DescriptorBufferRevision;
        }

        // ========================================
        // クラスタカリングの記録（パスごと）
        // ========================================
        // カリング用ユニフォームの、パスによらない部分
        CullUniformData baseUniform{};
        cameraConstants.CopyShaderView(baseUniform.ViewMatrix);
        cameraConstants.CopyShaderProjection(baseUniform.ProjectionMatrix);
        cameraConstants.CopyCameraPosition(baseUniform.CameraPosition);
        baseUniform.CameraPosition[3] = 0.0f;
        frustumPlanes.CopyToShaderData(baseUniform.FrustumPlanes);
        baseUniform.InstanceCount = static_cast<uint32_t>(instanceTable.size());
        baseUniform.TotalGroupCount = static_cast<uint32_t>(totalGroups);
        // TAA の View（投影にジッタがある）は画素より細かい位置を標本して貯めるので、細かい段まで描く（TemporalAAGeometryLodScale）
        const bool bProjectionJittered = cam.ProjectionJitterNdcX != 0.0f || cam.ProjectionJitterNdcY != 0.0f;
        baseUniform.LODBias =
            m_Settings.LODBias * (bProjectionJittered ? GetTemporalAABlendParams().GeometryLodScale : 1.0f);
        if (bOrthographic)
        {
            baseUniform.OrthoLod = 1u;
            baseUniform.LODBias *= lodWorldUnitsPerPixel;
        }
        baseUniform.ScreenHeight = static_cast<float>(m_CurrentHeight);
        // 透視の誤差を画素へ直す倍率（正射影の LOD では使わない）
        const float halfFovTan = std::tan(cameraConstants.FieldOfViewRadians * 0.5f);
        baseUniform.ProjectionFactor = (halfFovTan > 1e-6f)
                                           ? static_cast<float>(m_CurrentHeight) / (2.0f * halfFovTan)
                                           : 1.0f;
        baseUniform.DebugPayloadMode = debugPayloadMode;
        // ページの要求の重複を省く印（記録ごとに変わり、0 にならない）
        baseUniform.PageRequestStamp = PageRequestStampOf(m_OcclusionFrameCount);
        baseUniform.BvhDeferCapacity = BvhDeferCapacity;
        baseUniform.BvhDeferNodeCapacity = BvhDeferNodeCapacity;
        baseUniform.BvhDeferClusterCapacity = BvhDeferClusterCapacity;
        baseUniform.BvhRootCount = bvhInstanceCount;
        baseUniform.BvhNodeCapacity = BvhNodeQueueCapacity;
        baseUniform.BvhLeafCapacity = BvhLeafQueueCapacity;
        // インスタンスの判定: 範囲の数・距離・画素の大きさ（描く範囲が描画先の全体のときだけ）
        const uint32_t bvhRangeCount = (bvhInstanceCount + BvhRangeSeats - 1u) / BvhRangeSeats;
        baseUniform.BvhRangeCount = bvhRangeCount;
        // 正射影では視点からの距離で除外せず、平らな判定では使わない画素の除外も無効にする。
        baseUniform.InstanceCullDistance = bOrthographic ? 0.0f : m_Settings.InstanceCullDistance;
        if (!bOrthographic && m_Settings.bInstancePixelCull &&
            IsPixelCullViewport(command.Viewport, m_CurrentWidth, m_CurrentHeight))
        {
            baseUniform.PixelCullWidth = static_cast<float>(m_CurrentWidth);
            baseUniform.PixelCullHeight = static_cast<float>(m_CurrentHeight);
        }
        baseUniform.PageRequestCapacity = pageRequestCapacity;
        baseUniform.bSwRasterEnabled = bSwRasterSkipHardware ? 2u : (bSwRasterBin ? 1u : 0u);
        baseUniform.SwRasterCapacity = bSwRasterBin ? swRasterCapacity : 0u;
        baseUniform.SwRasterMaxPixels = m_SwRasterMaxPixels;
        baseUniform.SwRasterNearPlane = cam.NearPlane;

        // メッシュ共通のLOD球を持つメッシュの選ばれる段を、変わったときに記録する
        for (const Drawable &drawable : drawables)
        {
            if (!bOrthographic && drawable.GpuData && drawable.GpuData->LODBounds.IsValid())
            {
                LogUniformLODSelection(m_Instances[drawable.InstanceIndex], *drawable.GpuData, baseUniform);
            }
        }

        RHI::BufferPtr statsBuffer = m_DummyStatsBuffer;
        // この記録の統計の読み戻し（借りられたときだけ。statsSlot が null なら統計を取らない）
        PendingStats statsRecord;
        PendingStats *statsSlot = nullptr;
        if (bWantStats)
        {
            FrameReadbackRequest readbackRequest;
            readbackRequest.Receiver = &m_StatsReadback;
            readbackRequest.Size = StatsBufferBytes;
            readbackRequest.ViewId = command.ViewId;
            readbackRequest.ViewportId = command.ViewportId;
            const FrameReadbackTarget statsTarget = command.FrameResources->RequestReadback(readbackRequest);
            // 束縛は先頭から（借りた読み戻し先の位置は常に 0）
            if (statsTarget.IsValid() && statsTarget.Offset == 0)
            {
                statsBuffer = statsTarget.Buffer;
                // 1フレームぶんの統計を GPU で 0 から数える（借りた読み戻し先は前の受け取りが終わった後）
                cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::HostRead, RHI::ResourceState::CopyDest);
                cmdList->FillBuffer(statsBuffer, 0, StatsBufferBytes, 0);
                cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
                statsRecord.RequestId = statsTarget.RequestId;
                statsRecord.Frame = m_OcclusionFrameCount;
                statsRecord.RenderFrame = command.FrameNumber;
                statsRecord.EpochFrame = epochFrame;
                statsRecord.bSwRasterBin = bSwRasterBin;
                statsRecord.SwDispatches = 0;
                statsSlot = &statsRecord;
            }
        }

        // 区間のカウンタ（全パス分）を0にし、コマンド・描画情報をカリングが書ける状態にする。
        // 件数つきの間接描画を使わないフレームでは、積まれなかったコマンドが
        // instanceCount=0 の空振りになるよう、コマンドも0で埋める。
        cmdList->BufferBarrier(m_DrawCountBuffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
        cmdList->FillBuffer(m_DrawCountBuffer, 0, static_cast<uint64_t>(drawCountWords) * sizeof(uint32_t), 0);
        cmdList->BufferBarrier(m_DrawCountBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
        if (bUseIndirectCount)
        {
            cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
        }
        else
        {
            cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
            cmdList->FillBuffer(m_IndirectDrawBuffer, 0, commandsTotal * IndirectCommandBytes, 0);
            cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
        }
        cmdList->BufferBarrier(m_DrawInfoBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
        cmdList->BufferBarrier(m_DrawExtraBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
        if (bSwRasterBin)
        {
            // ソフトの一覧の頭（間接 dispatch の引数と積もうとした数）を 0 にする。一覧の中身は積んだ分だけが読まれるので消さない
            cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
            cmdList->FillBuffer(m_SwRasterBuffer, 0, SwRasterHeaderWords * sizeof(uint32_t), 0);
            cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
        }

        // 可視クラスタの binning: 新旧の照合は、開発ビルドで統計を読み戻す 2 パスのフレームで、全体の列と照合の印があるときだけ
        bool bBinCheck = false;
#if NORVES_BUILD_DEVELOPMENT
        // （詰めた経路は区間ごとのコマンドを書かないので照合しない）
        bBinCheck = !bCompact && statsSlot != nullptr && bTwoPass && m_BinPrefixPipeline && m_BinCheckPipeline && m_VisibleListBuffer &&
                    m_BinCheckMarkBuffer;
#endif
        uint32_t binCheckStamp = 0;
        if (bBinCheck)
        {
            // 照合ごとに変わる印（0 は使わない）。印の配列を 0 で埋め直さずに、前の照合の書き込みと区別する
            if (++m_BinCheckStamp == 0)
            {
                ++m_BinCheckStamp;
            }
            binCheckStamp = m_BinCheckStamp;
        }
        if (statsSlot)
        {
            statsSlot->bBinCheck = bBinCheck;
            statsSlot->BinCount = binCount;
            statsSlot->VisibleListCapacity = m_VisibleListBuffer ? ResolveVisibleListCapacity() : 0u;
        }
        // 数えを 0 にし、頭の語（区画の数・区間の表の要素の数・ソフトの一覧の容量・照合の印・区間の数・記録の枠の数・
        // 記録用のコマンドの先頭・記録の区間の表の先頭）を書く。転送どうしの書き込みが重ならないよう、頭の語の前後を分けて 0 で埋める
        {
            const uint64_t binWordsBytes = BinCounterWords(binSlotCount) * sizeof(uint32_t);
            const auto wordBytes = [](uint32_t word) -> uint64_t { return static_cast<uint64_t>(word) * sizeof(uint32_t); };
            const auto fillBinWord = [&](uint32_t word, uint32_t value) -> void
            {
                cmdList->FillBuffer(m_BinCounterBuffer, wordBytes(word), sizeof(uint32_t), value);
            };
            cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
            cmdList->FillBuffer(m_BinCounterBuffer, 0, wordBytes(BinCountWord), 0);
            fillBinWord(BinCountWord, binCount);
            fillBinWord(BinSlotWord, binSlotCount);
            fillBinWord(BinSwCapacityWord, bSwRasterBin ? swRasterCapacity : 0u);
            fillBinWord(BinCheckStampWord, binCheckStamp);
            cmdList->FillBuffer(m_BinCounterBuffer, wordBytes(BinCheckStampWord + 1u),
                                wordBytes(BinSectionCountWord) - wordBytes(BinCheckStampWord + 1u), 0);
            fillBinWord(BinSectionCountWord, sectionCount);
            fillBinWord(BinRecordCapacityWord, recordSlots);
            fillBinWord(BinRecordCommandBaseWord, recordCommandBase);
            fillBinWord(BinRecordTableWord, recordTableWordBase);
            cmdList->FillBuffer(m_BinCounterBuffer, wordBytes(BinRecordTableWord + 1u),
                                binWordsBytes - wordBytes(BinRecordTableWord + 1u), 0);
            cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
        }
        if (m_VisibleListBuffer)
        {
            // 列の中身は積んだ分だけが読まれるので消さない
            cmdList->BufferBarrier(m_VisibleListBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
        }
        if (bBinCheck)
        {
            // 照合の印は作った直後だけ 0 で埋める（以後は照合ごとに変わる印で区別する）
            if (!m_bBinCheckMarksCleared)
            {
                cmdList->BufferBarrier(m_BinCheckMarkBuffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
                cmdList->FillBuffer(m_BinCheckMarkBuffer, 0, m_BinCheckMarkBuffer->GetSize(), 0);
                cmdList->BufferBarrier(m_BinCheckMarkBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
                m_bBinCheckMarksCleared = true;
            }
            else
            {
                cmdList->BufferBarrier(m_BinCheckMarkBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
            }
        }

        // BVH のたどりの列・カウンタを、このフレームで使い始めたか（最初のパスの前に Common から使える状態にする）
        bool bBvhBuffersUsed = false;
        // 2 パス目へ回す列を、このフレームの 1 パス目が使い始めたか（2 パス目は回された範囲・節・クラスタだけを読む）
        bool bBvhPass2Used = false;
        // 両パスが使う前のフレームの HZB と、その深度を描いた VP（契約が合うフレームだけ。null なら 1 パス目は遮蔽の判定をせず全部を描く）
        RHI::TexturePtr prevHiZTexture;
        uint32_t prevHiZMipCount = 0;
        Math::Matrix4x4 prevHiZViewProjection = Math::Matrix4x4::Identity;

        // cullPass: 0=従来の1回の判定、1=1パス目、2=2パス目。hiZTexture は2パス目の遮蔽の判定が読む HZB（null なら判定しない）
        auto recordCull = [&](uint32_t cullPass, const RHI::TexturePtr &hiZTexture) -> void
        {
            const bool bSecond = cullPass == CULL_PASS_SECOND;
            const uint32_t passIndex = bSecond ? 1u : 0u;
            ScopedGpuTimestamp cullTimestamp(cmdList, bSecond ? "MegaGeometryCull2" : "MegaGeometryCull1");

            // ----------------------------------------
            // 1. カリングユニフォーム更新
            // ----------------------------------------
            CullUniformData uniformData = baseUniform;
            uniformData.CullPass = cullPass;
            uniformData.bStatsEnabled = (statsSlot && cullPass != CULL_PASS_SINGLE) ? 1u : 0u;
            uniformData.SectionBase = passIndex * sectionCount;

            // 記述子が使う前の HZB の条件は、ユニフォームと同じまま保つ
            const bool bPrevHiZ = cullPass != CULL_PASS_SINGLE && prevHiZTexture && m_DepthTexture;
            CullOcclusionInputs occlusionInputs;
            occlusionInputs.DepthWidth = m_DepthTexture ? m_DepthTexture->GetWidth() : 0;
            occlusionInputs.DepthHeight = m_DepthTexture ? m_DepthTexture->GetHeight() : 0;
            occlusionInputs.bCurrentHiZ = hiZTexture && m_DepthTexture;
            occlusionInputs.CurrentHiZMipCount = m_HiZ[m_HiZIndex].GetMipCount();
            occlusionInputs.bPrevHiZ = bPrevHiZ;
            occlusionInputs.PrevHiZMipCount = prevHiZMipCount;
            occlusionInputs.PrevViewProjection = prevHiZViewProjection;
            ApplyCullOcclusion(uniformData, cullPass, occlusionInputs);
            frameSlot.CullUniform[passIndex]->Update(&uniformData, sizeof(CullUniformData));

            // ----------------------------------------
            // 2. カリングディスクリプタセット（平らな判定と BVH の各段で、UBO だけが違う）
            // ----------------------------------------
            const auto bindCullDescriptors = [&](const RHI::DescriptorSetPtr &descriptorSet,
                                                 const RHI::BufferPtr &cullUniformBuffer, uint64_t &bufferRevision) -> void
            {
                descriptorSet->BindConstantBuffer(CullUniformBinding, cullUniformBuffer, 0,
                                                  static_cast<uint32_t>(sizeof(CullUniformData)));
                descriptorSet->BindStorageBuffer(CullInstanceTableBinding, m_InstanceTableBuffer, 0,
                                                 static_cast<uint32_t>(instanceTable.size() * sizeof(GPUMegaInstance)));
                descriptorSet->BindStorageBuffer(MegaMeshTableBindingIndex, m_MeshTableBuffer, 0,
                                                 static_cast<uint32_t>(tables.Meshes.size() * sizeof(GPUMegaMesh)));
                descriptorSet->BindStorageBuffer(CullIndirectDrawBinding, m_IndirectDrawBuffer, 0,
                                                 static_cast<uint32_t>(m_IndirectDrawBuffer->GetSize()));
                descriptorSet->BindStorageBuffer(CullDrawCountBinding, m_DrawCountBuffer, 0,
                                                 static_cast<uint32_t>(m_DrawCountBuffer->GetSize()));

                // binding 4 の HZB は2パス目の遮蔽の判定（bHiZEnabled=1）だけが読む
                descriptorSet->BindTexture(CullHiZBinding, (bSecond && hiZTexture) ? hiZTexture : m_DefaultBlackTexture);
                descriptorSet->BindSampler(CullHiZBinding, m_DefaultLinearSampler);
                // binding 26 の前のフレームの HZB は前の HZB を使うフレームの両パス（bPrevHiZEnabled=1）だけが読む
                descriptorSet->BindTexture(PrevHiZBinding, bPrevHiZ ? prevHiZTexture : m_DefaultBlackTexture);
                descriptorSet->BindSampler(PrevHiZBinding, m_DefaultLinearSampler);

                // binding 6: 統計（統計を取らない記録は代わりのバッファ）
                descriptorSet->BindStorageBuffer(CullStatsBinding, statsBuffer, 0, StatsBufferBytes);
                descriptorSet->BindStorageBuffer(CullSectionBinding, frameSlot.SectionBuffer, 0,
                                                 static_cast<uint32_t>(sectionCount * passCount * 2u * sizeof(uint32_t)));
                descriptorSet->BindStorageBuffer(CullDrawInfoBinding, m_DrawInfoBuffer, 0,
                                                 static_cast<uint32_t>(m_DrawInfoBuffer->GetSize()));
                descriptorSet->BindStorageBuffer(CullDrawExtraBinding, m_DrawExtraBuffer, 0,
                                                 static_cast<uint32_t>(m_DrawExtraBuffer->GetSize()));
                // binding 9・10・14: BVH のたどりの列・カウンタ・2 パス目へ回す列（BVH を使わない経路は触らない。
                // BVH のインスタンスがまだ現れず列を作っていなければ、代わりにカウンタを結ぶ）
                const RHI::BufferPtr &bvhQueue = m_BvhQueueBuffer ? m_BvhQueueBuffer : m_BvhCounterBuffer;
                const RHI::BufferPtr &bvhPass2 = m_BvhPass2Buffer ? m_BvhPass2Buffer : m_BvhCounterBuffer;
                descriptorSet->BindStorageBuffer(BvhQueueBinding, bvhQueue, 0, static_cast<uint32_t>(bvhQueue->GetSize()));
                descriptorSet->BindStorageBuffer(BvhCounterBinding, m_BvhCounterBuffer, 0, BvhCounterBytes);
                descriptorSet->BindStorageBuffer(BvhPass2Binding, bvhPass2, 0, static_cast<uint32_t>(bvhPass2->GetSize()));
                // binding 15: 範囲の境界（常駐の表を書けた記録だけが走るので在る。無ければ代わりにカウンタを結ぶ）
                const RHI::BufferPtr &rangeBounds = m_RangeBoundsBuffer ? m_RangeBoundsBuffer : m_BvhCounterBuffer;
                descriptorSet->BindStorageBuffer(RangeBoundsBinding, rangeBounds, 0,
                                                 static_cast<uint32_t>(rangeBounds->GetSize()));
                // binding 11・12: ページの表（このフレームの常駐）と、ページの要求の列
                descriptorSet->BindStorageBuffer(CullPageTableBinding, frameSlot.PageTableBuffer, 0,
                                                 static_cast<uint32_t>(frameSlot.PageTableBuffer->GetSize()));
                descriptorSet->BindStorageBuffer(CullPageRequestBinding, pageRequestBuffer, 0,
                                                 static_cast<uint32_t>(pageRequestBuffer->GetSize()));
                // binding 13: ソフトウェアラスタの一覧（振り分けないフレームは触らないので代わりのバッファを結ぶ）
                if (bSwRasterBin)
                {
                    descriptorSet->BindStorageBuffer(CullSwRasterBinding, m_SwRasterBuffer, 0,
                                                     static_cast<uint32_t>(m_SwRasterBuffer->GetSize()));
                }
                else
                {
                    descriptorSet->BindStorageBuffer(CullSwRasterBinding, m_DummyStatsBuffer, 0, StatsBufferBytes);
                }
                // binding 23〜25: 可視クラスタの全体の列・binning の数え・照合の印。列を作れなかった・照合しないときは代わりのバッファを
                // 結ぶ（列は代わりのバッファの長さを容量として積み、その中身は読まれない）
                const RHI::BufferPtr &visibleList = m_VisibleListBuffer ? m_VisibleListBuffer : m_DummyStatsBuffer;
                const RHI::BufferPtr &binMarks = bBinCheck ? m_BinCheckMarkBuffer : m_DummyStatsBuffer;
                descriptorSet->BindStorageBuffer(VisibleListBinding, visibleList, 0, static_cast<uint32_t>(visibleList->GetSize()));
                descriptorSet->BindStorageBuffer(BinCounterBinding, m_BinCounterBuffer, 0,
                                                 static_cast<uint32_t>(m_BinCounterBuffer->GetSize()));
                descriptorSet->BindStorageBuffer(BinCheckMarkBinding, binMarks, 0, static_cast<uint32_t>(binMarks->GetSize()));
                descriptorSet->Update();
                bufferRevision = m_DescriptorBufferRevision;
            };

            // 1次元のスレッド数を、x 方向の上限を避けて2次元のワークグループで出す
            const auto dispatchThreads = [&](uint64_t threads) -> void
            {
                const uint64_t groups = (threads + 63u) / 64u;
                const uint32_t dispatchX = static_cast<uint32_t>(std::min<uint64_t>(groups, 65535u));
                const uint32_t dispatchY = static_cast<uint32_t>((groups + dispatchX - 1u) / dispatchX);
                cmdList->Dispatch(dispatchX, dispatchY, 1);
            };

            // ----------------------------------------
            // 3. 平らな判定（BVH を持たないインスタンス。全部を1回の dispatch で）。
            //    このパスのセットは binning の接頭和・照合も使うので、平らな判定が無いパスでも結ぶ
            // ----------------------------------------
            const RHI::DescriptorSetPtr &cullDescriptorSet = frameSlot.CullDescriptorSet[passIndex];
            bindCullDescriptors(cullDescriptorSet, frameSlot.CullUniform[passIndex], frameSlot.CullBufferRevision[passIndex]);
            if (totalGroups > 0)
            {
                cmdList->SetPipeline(m_CullPipeline);
                cmdList->SetDescriptorSet(cullDescriptorSet, 0);
                dispatchThreads(totalGroups * 64u);
            }

            // ----------------------------------------
            // 3b. BVH をたどる判定（BVH を持つインスタンス）。節を段ごとの dispatch で判定して枝を切り、
            //     残った葉のクラスタを平らな判定と同じ判定にかける
            // ----------------------------------------
            if (bvhInstanceCount > 0)
            {
                // クラスタの判定の書き込み（描画コマンド・カウンタ・描画情報・全体の列と数え・統計・ページの要求）を、
                // 続けて書く次のクラスタの判定へ見せる
                const auto barrierClusterWrites = [&]() -> void
                {
                    cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawCountBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawInfoBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawExtraBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    if (m_VisibleListBuffer)
                    {
                        cmdList->BufferBarrier(m_VisibleListBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    if (bSwRasterBin)
                    {
                        cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    if (uniformData.bStatsEnabled != 0)
                    {
                        cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    if (pageRequestCapacity != 0)
                    {
                        cmdList->BufferBarrier(frameSlot.PageTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                        cmdList->BufferBarrier(pageRequestBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                };
                if (totalGroups > 0)
                {
                    // 平らな判定の書き込みを、BVH の葉のクラスタの判定へ見せる
                    barrierClusterWrites();
                }

                // 列とカウンタを使える状態にし、カウンタと間接 dispatch の引数をパスごとに0へ戻す
                cmdList->BufferBarrier(m_BvhCounterBuffer,
                                       bBvhBuffersUsed ? RHI::ResourceState::UnorderedAccess : RHI::ResourceState::Common,
                                       RHI::ResourceState::CopyDest);
                if (!bBvhBuffersUsed)
                {
                    cmdList->BufferBarrier(m_BvhQueueBuffer, RHI::ResourceState::Common, RHI::ResourceState::UnorderedAccess);
                    bBvhBuffersUsed = true;
                }
                cmdList->FillBuffer(m_BvhCounterBuffer, 0, BvhCounterBytes, 0);
                cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
                cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::IndirectArgument);

                // 2 パス目へ回す列: 1 パス目の前に頭（引数・数）だけを 0 にし、1 パス目の範囲・席・節・葉の段が積む。2 パス目はその書き込みを
                // 入力と間接 dispatch の引数として読む（各パスの頭で 0 にするカウンタとは別のバッファ）
                if (cullPass == CULL_PASS_FIRST)
                {
                    cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::Common, RHI::ResourceState::CopyDest);
                    cmdList->FillBuffer(m_BvhPass2Buffer, 0, BvhPass2HeaderWords * sizeof(uint32_t), 0);
                    cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::CopyDest, RHI::ResourceState::UnorderedAccess);
                    bBvhPass2Used = true;
                }
                const bool bPass2Roots = bSecond && bBvhPass2Used;
                if (bPass2Roots)
                {
                    cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::IndirectArgument);
                }

                // 1 パス目・1 回の判定は、範囲の段が通った範囲を節の列 0 へ積み、段 0（席）はその範囲の数から書いた引数で
                // 間接 dispatch する（1 範囲 = 1 ワークグループ）。2 パス目の段 0 は、全部の根を見直す dispatch（列が溢れたときだけ
                // 引数が 0 でない）・回した範囲の dispatch・回した節の dispatch で、段 1 の列へ積む。
                // 段 1 以降と葉の段は、前の段が積んだ数（容量で頭打ち）から書いた引数で間接 dispatch する。2 パス目は葉の段の後に、
                // 回したクラスタの dispatch を足す
                cmdList->SetPipeline(m_BvhCullPipeline);
                const bool bSeatsFromRanges = !bPass2Roots;
                if (bSeatsFromRanges)
                {
#if NORVES_ENABLE_STATS
                    char rangeTimestampName[32] = {};
                    std::snprintf(rangeTimestampName, sizeof(rangeTimestampName), "MegaBvhC%uRange", passIndex + 1u);
                    ScopedGpuTimestamp rangeTimestamp(cmdList, rangeTimestampName);
#endif
                    CullUniformData rangeUniform = uniformData;
                    rangeUniform.BvhStage = BvhStageRanges;
                    rangeUniform.BvhNextBase = bvhNodeQueueBase(0);
                    rangeUniform.BvhLeafBase = bvhLeafQueueBase;
                    BvhStageDraw &rangeDraw = frameSlot.BvhStages[passIndex][bvhLevelCount + 1u];
                    rangeDraw.Uniform->Update(&rangeUniform, sizeof(CullUniformData));
                    bindCullDescriptors(rangeDraw.DescriptorSet, rangeDraw.Uniform, rangeDraw.BufferRevision);
                    cmdList->SetDescriptorSet(rangeDraw.DescriptorSet, 0);
                    dispatchThreads(bvhRangeCount);
                    // 席の段が、範囲の段が積んだ一覧・カウンタと引数を読む
                    cmdList->BufferBarrier(m_BvhQueueBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::IndirectArgument);
                    if (cullPass == CULL_PASS_FIRST)
                    {
                        // 範囲の段が 2 パス目へ回した範囲の列へ積んだ数と引数に、席の段が続けて積む
                        cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                }
                for (uint32_t stage = 0; stage <= bvhLevelCount; ++stage)
                {
                    const bool bClusterStage = stage == bvhLevelCount;

#if NORVES_ENABLE_STATS
                    // 段ごとの GPU 時間（段 0 = インスタンスごとの根の判定。最後の段 = 葉のクラスタの判定）。
                    // 名前は 1 パス目が MegaBvhC1S<段>、2 パス目が MegaBvhC2S<段>、葉のクラスタの段は S<段> の代わりに Leaf
                    char stageTimestampName[32] = {};
                    if (bClusterStage)
                    {
                        std::snprintf(stageTimestampName, sizeof(stageTimestampName), "MegaBvhC%uLeaf", passIndex + 1u);
                    }
                    else
                    {
                        std::snprintf(stageTimestampName, sizeof(stageTimestampName), "MegaBvhC%uS%u", passIndex + 1u, stage);
                    }
                    ScopedGpuTimestamp stageTimestamp(cmdList, stageTimestampName);
#endif

                    CullUniformData stageUniform = uniformData;
                    stageUniform.BvhStage = bClusterStage ? BvhStageClusters : stage;
                    stageUniform.BvhInputBase = !bClusterStage ? bvhNodeQueueBase(stage) : 0u;
                    stageUniform.bBvhSeatsFromRanges = (stage == 0 && bSeatsFromRanges) ? BvhSeatsFromRanges : BvhSeatsFromRoots;
                    stageUniform.BvhNextBase = bvhNodeQueueBase(stage + 1u);
                    stageUniform.BvhLeafBase = bvhLeafQueueBase;
                    BvhStageDraw &stageDraw = frameSlot.BvhStages[passIndex][stage];
                    stageDraw.Uniform->Update(&stageUniform, sizeof(CullUniformData));
                    bindCullDescriptors(stageDraw.DescriptorSet, stageDraw.Uniform, stageDraw.BufferRevision);
                    cmdList->SetDescriptorSet(stageDraw.DescriptorSet, 0);
                    bool bDispatched = true;
                    if (stage == 0 && !bSeatsFromRanges)
                    {
                        bDispatched = cmdList->DispatchIndirect(m_BvhPass2Buffer, 0);
                    }
                    else
                    {
                        // 段 0 の引数（範囲の段が書く）は段 0 の位置にある
                        const uint32_t argsStage = bClusterStage ? BvhLeafCounter : stage;
                        const uint64_t argsOffset =
                            static_cast<uint64_t>(BvhArgsBaseWords + argsStage * BvhArgsStrideWords) * sizeof(uint32_t);
                        bDispatched = cmdList->DispatchIndirect(m_BvhCounterBuffer, argsOffset);
                    }
                    if (!bDispatched)
                    {
                        NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_BVH_INDIRECT_FAILED pass=%u stage=%u", passIndex + 1u, stage);
                    }
                    // 2 パス目の段 0 の続き: 1 パス目が前のフレームの HZB に隠れたとして回した範囲の席と節を、別の dispatch で判定する
                    // （範囲は 1 要素 = 1 ワークグループ、節は 1 要素 1 スレッド。どれかの列が溢れたフレームはシェーダーが何もせず、
                    // 全部の根を見直す dispatch が受け持つ）。同じ段 1 の列・カウンタへ積むので、間に書き込みの順序を入れる
                    if (stage == 0 && bPass2Roots)
                    {
                        const auto dispatchDeferred = [&](uint32_t slotIndex, uint32_t bvhStage, uint32_t seatsFrom, uint32_t argsWord,
                                                          const char *label) -> void
                        {
                            cmdList->BufferBarrier(m_BvhQueueBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                            cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                            if (uniformData.bStatsEnabled != 0)
                            {
                                cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                            }
                            CullUniformData deferUniform = stageUniform;
                            deferUniform.BvhStage = bvhStage;
                            deferUniform.bBvhSeatsFromRanges = seatsFrom;
                            BvhStageDraw &deferDraw = frameSlot.BvhStages[passIndex][slotIndex];
                            deferDraw.Uniform->Update(&deferUniform, sizeof(CullUniformData));
                            bindCullDescriptors(deferDraw.DescriptorSet, deferDraw.Uniform, deferDraw.BufferRevision);
                            cmdList->SetDescriptorSet(deferDraw.DescriptorSet, 0);
                            if (!cmdList->DispatchIndirect(m_BvhPass2Buffer, static_cast<uint64_t>(argsWord) * sizeof(uint32_t)))
                            {
                                NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_BVH_INDIRECT_FAILED pass=%u stage=%s", passIndex + 1u, label);
                            }
                        };
                        dispatchDeferred(bvhLevelCount + 2u, 0u, BvhSeatsFromDeferred, BvhDeferArgsWord, "deferred_ranges");
                        dispatchDeferred(bvhLevelCount + 3u, BvhStageDeferredNodes, BvhSeatsFromRoots, BvhDeferNodeArgsWord,
                                         "deferred_nodes");
                    }
                    // 2 パス目の葉の段の続き: 1 パス目が前のフレームの HZB に隠れたとして回したクラスタを判定する（1 要素 1 スレッド）。
                    // 葉の段と同じく描画コマンド・全体の列などへ書くので、その書き込みの後に並べる
                    if (bClusterStage && bPass2Roots)
                    {
                        barrierClusterWrites();
                        CullUniformData deferUniform = stageUniform;
                        deferUniform.BvhStage = BvhStageDeferredClusters;
                        BvhStageDraw &deferDraw = frameSlot.BvhStages[passIndex][bvhLevelCount + 4u];
                        deferDraw.Uniform->Update(&deferUniform, sizeof(CullUniformData));
                        bindCullDescriptors(deferDraw.DescriptorSet, deferDraw.Uniform, deferDraw.BufferRevision);
                        cmdList->SetDescriptorSet(deferDraw.DescriptorSet, 0);
                        if (!cmdList->DispatchIndirect(m_BvhPass2Buffer, static_cast<uint64_t>(BvhDeferClusterArgsWord) * sizeof(uint32_t)))
                        {
                            NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_BVH_INDIRECT_FAILED pass=%u stage=deferred_clusters", passIndex + 1u);
                        }
                    }

                    // 次の段が、この段が積んだ列・カウンタ（シェーダーの読み取り）と引数（間接 dispatch）を読む
                    cmdList->BufferBarrier(m_BvhQueueBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::IndirectArgument);
                }
            }

            // ----------------------------------------
            // 3c. 可視クラスタの binning: 区画の数の接頭和（各パス）と、開発ビルドの新旧の照合（2 パス目の後）
            // ----------------------------------------
            if (m_BinPrefixPipeline)
            {
                ScopedGpuTimestamp binTimestamp(cmdList, bSecond ? "MegaBin2" : "MegaBin1");
                // 判定の書き込み（数え・全体の列・区間のカウンタ・ソフトの一覧の頭）を接頭和へ見せる
                cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                cmdList->BufferBarrier(m_DrawCountBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                if (bSwRasterBin)
                {
                    cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                }
                if (bCompact && bSecond)
                {
                    // 詰めた経路の 2 パス目: 接頭和・書き出しが、1 パス目の描画（間接描画の引数・数、頂点シェーダーの描画情報）と
                    // 記録の計算が読んだバッファの別の範囲へ書く。読み取りの後に書き込みを並べる
                    cmdList->BufferBarrier(m_DrawCountBuffer, RHI::ResourceState::IndirectArgument, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::IndirectArgument, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawInfoBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawExtraBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
                }
                cmdList->SetPipeline(m_BinPrefixPipeline);
                cmdList->SetDescriptorSet(cullDescriptorSet, 0);
                cmdList->Dispatch(1, 1, 1);
                // 次の書き手（書き出し・照合・次のパスの判定）が接頭和の書き込みの後に読み書きする
                cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);

                if (bCompact)
                {
                    // 詰めた経路の書き出し: このパスが列へ積んだ要素から、詰めた並びの位置 P で描画情報・記録用のコマンドを書き、
                    // ハードの要素は区間のコマンドの範囲へ詰め、ソフトの要素はソフトの一覧へ積む。引数は接頭和が書いた間接 dispatch の引数
                    cmdList->BufferBarrier(m_VisibleListBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    if (uniformData.bStatsEnabled != 0)
                    {
                        cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    if (bSwRasterBin)
                    {
                        cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::IndirectArgument);
                    cmdList->SetPipeline(m_BinScatterPipeline);
                    cmdList->SetDescriptorSet(cullDescriptorSet, 0);
                    if (!cmdList->DispatchIndirect(m_BinCounterBuffer, static_cast<uint64_t>(BinScatterArgsWord) * sizeof(uint32_t)))
                    {
                        // 間接 dispatch を断るコマンドリスト: 列の容量の分のスレッドで直接 dispatch する（余りはシェーダーが範囲で捨てる）
                        dispatchThreads(ResolveVisibleListCapacity());
                    }
                    cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::IndirectArgument, RHI::ResourceState::UnorderedAccess);
                }

                if (bBinCheck && bSecond)
                {
                    // 照合は全体の列・区間のコマンド・描画情報・ソフトの一覧を読み、統計と照合の印へ書く。
                    // 引数は接頭和が数えのバッファの頭へ書いた間接 dispatch の引数
                    if (m_VisibleListBuffer)
                    {
                        cmdList->BufferBarrier(m_VisibleListBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    }
                    cmdList->BufferBarrier(m_IndirectDrawBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawInfoBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_DrawExtraBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                    cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::IndirectArgument);
                    cmdList->SetPipeline(m_BinCheckPipeline);
                    cmdList->SetDescriptorSet(cullDescriptorSet, 0);
                    if (!cmdList->DispatchIndirect(m_BinCounterBuffer, static_cast<uint64_t>(BinCheckArgsWord) * sizeof(uint32_t)))
                    {
                        NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_BIN_CHECK_DISPATCH_FAILED");
                    }
                }
            }

            // ----------------------------------------
            // 4. バリア: Compute UAV → IndirectArgument（描画情報は頂点シェーダーが読む）
            // ----------------------------------------
            cmdList->BufferBarrier(m_IndirectDrawBuffer,
                                   RHI::ResourceState::UnorderedAccess,
                                   RHI::ResourceState::IndirectArgument);
            cmdList->BufferBarrier(m_DrawCountBuffer,
                                   RHI::ResourceState::UnorderedAccess,
                                   RHI::ResourceState::IndirectArgument);
            cmdList->BufferBarrier(m_DrawInfoBuffer,
                                   RHI::ResourceState::UnorderedAccess,
                                   RHI::ResourceState::GenericRead);
            cmdList->BufferBarrier(m_DrawExtraBuffer,
                                   RHI::ResourceState::UnorderedAccess,
                                   RHI::ResourceState::GenericRead);
            if (bSwRasterBin)
            {
                // 次のパスのカリングが同じバッファの別の範囲へ続けて書く
                cmdList->BufferBarrier(m_SwRasterBuffer,
                                       RHI::ResourceState::UnorderedAccess,
                                       RHI::ResourceState::UnorderedAccess);
            }
            if (uniformData.bStatsEnabled != 0)
            {
                // 統計のカウンタへ、次のディスパッチが続けて足す
                cmdList->BufferBarrier(statsBuffer,
                                       RHI::ResourceState::UnorderedAccess,
                                       RHI::ResourceState::UnorderedAccess);
            }
        };

        const bool bSkipGBufferDraw = ShouldSkipGBufferDraw(command.DebugMode);
        const bool bResolveAfterRaster = m_bProgramRasterFrame && IsResolveFrame(command.DebugMode);

        // 最初の GBuffer 描画で引いた結果を、2 パス目と ID の計画でも使う。
        // 独自のパイプラインを使って描いた区間だけを ID のラスタから外す。
        Container::VariableArray<RHI::PipelinePtr> programPipelines;

        // 遷移中の個体だけから描く順の行・メッシュ・区間を引く。
        const bool bHasLodCrossfade = !m_LodCrossfadePositions.empty();
        if (bHasLodCrossfade)
        {
            if (m_SectionLodCrossfadeStamps.size() < sectionCount)
            {
                m_SectionLodCrossfadeStamps.resize(sectionCount, 0u);
            }
            ++m_LodCrossfadeStamp;
            if (m_LodCrossfadeStamp == 0u)
            {
                std::fill(m_SectionLodCrossfadeStamps.begin(), m_SectionLodCrossfadeStamps.end(), 0u);
                m_LodCrossfadeStamp = 1u;
            }
            for (const size_t instanceIndex : m_LodCrossfadePositions)
            {
                if (instanceIndex >= m_SceneInstanceRows.size())
                {
                    continue;
                }
                const uint32_t row = m_SceneInstanceRows[instanceIndex];
                if (row >= instanceTable.size())
                {
                    continue;
                }
                const uint32_t meshIndex = instanceTable[row].MeshIndex;
                if (meshIndex < tables.Meshes.size())
                {
                    const uint32_t sectionIndex = tables.Meshes[meshIndex].SectionIndex;
                    if (sectionIndex < sectionCount)
                    {
                        m_SectionLodCrossfadeStamps[sectionIndex] = m_LodCrossfadeStamp;
                    }
                }
            }
        }
        const auto sectionHasLodCrossfade = [&](uint32_t sectionIndex) -> bool
        {
            return bHasLodCrossfade && m_SectionLodCrossfadeStamps[sectionIndex] == m_LodCrossfadeStamp;
        };

        // ビジビリティバッファのラスタが引く、このフレームの描画の写し（カリングの結果のバッファと区間の表）
        const auto buildVisibilityPlan = [&](VisibilityDrawPlan &plan) -> void
        {
            plan.bValid = true;
            plan.PassCount = passCount;
            plan.SectionCount = sectionCount;
            plan.CommandsPerPass = static_cast<uint32_t>(commandsPerPass);
            plan.CommandsTotal = static_cast<uint32_t>(commandsTotal);
            plan.bUseIndirectCount = bUseIndirectCount;
            plan.IndirectBuffer = m_IndirectDrawBuffer;
            plan.CountBuffer = m_DrawCountBuffer;
            plan.DrawInfoBuffer = m_DrawInfoBuffer;
            plan.DrawExtraBuffer = m_DrawExtraBuffer;
            plan.InstanceBuffer = m_InstanceTableBuffer;
            plan.InstanceBufferBytes = static_cast<uint64_t>(instanceTable.size()) * sizeof(GPUMegaInstance);
            plan.MeshBuffer = m_MeshTableBuffer;
            plan.MeshBufferBytes = static_cast<uint64_t>(tables.Meshes.size()) * sizeof(GPUMegaMesh);
            plan.SectionBuffer = frameSlot.SectionBuffer;
            plan.SectionBufferBytes = static_cast<uint64_t>(sectionCount) * passCount * 2u * sizeof(uint32_t);
            // 記録: 旧の経路はコマンドの通しの位置（区間の表と区間のカウンタ）、詰めた経路は詰めた並びの位置 P
            // （接頭和が区間のカウンタの後ろに書いた記録の区間の表と、書き出しが書いた P 番の記録用のコマンド）
            plan.bCompactRecords = bCompact;
            plan.RecordSlots = bCompact ? recordSlots : static_cast<uint32_t>(commandsTotal);
            plan.RecordSlotCeiling = recordSlotCeiling;
            plan.RecordCommandBase = bCompact ? recordCommandBase : 0u;
            plan.RecordSectionBuffer = bCompact ? m_DrawCountBuffer : frameSlot.SectionBuffer;
            plan.RecordSectionOffset = bCompact ? static_cast<uint64_t>(recordTableWordBase) * sizeof(uint32_t) : 0u;
            plan.RecordSectionBytes = plan.SectionBufferBytes;
            if (bSwRasterBin)
            {
                plan.SwRasterBuffer = m_SwRasterBuffer;
                plan.SwRasterCapacity = swRasterCapacity;
                plan.SwRasterMaxPixels = m_SwRasterMaxPixels;
            }
            plan.StatsBuffer = statsBuffer;
            plan.bStatsEnabled = statsSlot != nullptr;
            for (uint32_t sectionIndex = 0; sectionIndex < sectionCount; ++sectionIndex)
            {
                const Section &section = sections[sectionIndex];
                VisibilityDrawPlan::Section planSection;
                planSection.VertexBuffer = section.Representative->VertexBuffer;
                planSection.IndexBuffer = section.Representative->IndexBuffer;
                planSection.Capacity = section.Capacity;
                planSection.CommandBase = section.CommandBase;
                planSection.Material = section.Representative->Material;
                planSection.bLodCrossfade = sectionHasLodCrossfade(sectionIndex);
                planSection.bRasterOnly = bResolveAfterRaster && !programPipelines.empty() &&
                                          programPipelines[sectionIndex] != nullptr;
                plan.Sections.push_back(planSection);
            }
        };

        // 描画（GBuffer render pass をパスごとに1回だけ開き、材質の区間ごとに間接描画を発行する）
        auto recordDraws = [&](const RHI::RenderPassPtr &renderPass,
                               const RHI::FramebufferPtr &framebuffer,
                               uint32_t passIndex) -> void
        {
            if (sink)
            {
                // GBuffer の描画は止めている。添付の状態遷移は呼び出し側が済ませ、2パスの描画は sink が行う
                return;
            }
            ScopedGpuTimestamp drawTimestamp(cmdList, passIndex == 0 ? "MegaGeometryDraw1" : "MegaGeometryDraw2");

            cmdList->BeginRenderPass(renderPass, framebuffer);
            if (bSkipGBufferDraw)
            {
                // 添付の状態遷移（render pass の開始と終了）だけ行う
                cmdList->EndRenderPass();
                return;
            }
            cmdList->SetViewport(command.Viewport);
            cmdList->SetScissor(command.Scissor);
            const RHI::PipelinePtr defaultPipeline = SelectDrawPipeline(command.DebugMode);
            RHI::PipelinePtr currentPipeline;

            for (uint32_t sectionIndex = 0; sectionIndex < sectionCount; ++sectionIndex)
            {
                const Section &section = sections[sectionIndex];
                if (section.Capacity == 0)
                {
                    continue;
                }

                const auto *gpuData = section.Representative;
                if (passIndex == 0 && command.DebugMode == DebugViewMode::Normal &&
                    gpuData->Material.Program != kStandardGBufferProgramId)
                {
                    if (programPipelines.empty())
                    {
                        programPipelines.resize(sectionCount);
                    }
                    programPipelines[sectionIndex] = ResolveProgramPipeline(section, false);
                }
                RHI::PipelinePtr pipeline = programPipelines.empty() ? RHI::PipelinePtr{} : programPipelines[sectionIndex];
                const bool bUseProgram = pipeline != nullptr;
                if (!bUseProgram)
                {
                    const bool bUseTwoSided = gpuData->Material.bTwoSided &&
                                              defaultPipeline.get() == m_DrawPipeline.get() && m_DrawTwoSidedPipeline;
                    pipeline = bUseTwoSided ? m_DrawTwoSidedPipeline : defaultPipeline;
                    if (gpuData->Material.bViewClearanceOccluder && command.DebugMode == DebugViewMode::Normal &&
                        defaultPipeline.get() == m_DrawPipeline.get())
                    {
                        const RHI::PipelinePtr &clearancePipeline = gpuData->Material.bTwoSided
                            ? m_DrawClearanceTwoSidedPipeline : m_DrawClearancePipeline;
                        if (clearancePipeline)
                        {
                            pipeline = clearancePipeline;
                        }
                    }
                    else if (sectionHasLodCrossfade(sectionIndex) && command.DebugMode == DebugViewMode::Normal &&
                             defaultPipeline.get() == m_DrawPipeline.get())
                    {
                        const RHI::PipelinePtr &crossfadePipeline = gpuData->Material.bTwoSided
                            ? m_DrawCrossfadeTwoSidedPipeline : m_DrawCrossfadePipeline;
                        if (crossfadePipeline)
                        {
                            pipeline = crossfadePipeline;
                        }
                    }
                    if (section.bVertexExtra && command.DebugMode == DebugViewMode::Normal)
                    {
                        // 視界確保と、対応する拡張版を作れなかった場合は選択済みのものを使う。
                        if (pipeline.get() == m_DrawPipeline.get() && m_DrawExtPipeline)
                        {
                            pipeline = m_DrawExtPipeline;
                        }
                        else if (pipeline.get() == m_DrawTwoSidedPipeline.get() && m_DrawExtTwoSidedPipeline)
                        {
                            pipeline = m_DrawExtTwoSidedPipeline;
                        }
                        else if (pipeline.get() == m_DrawCrossfadePipeline.get() && m_DrawCrossfadeExtPipeline)
                        {
                            pipeline = m_DrawCrossfadeExtPipeline;
                        }
                        else if (pipeline.get() == m_DrawCrossfadeTwoSidedPipeline.get() && m_DrawCrossfadeExtTwoSidedPipeline)
                        {
                            pipeline = m_DrawCrossfadeExtTwoSidedPipeline;
                        }
                    }
                }
                if (currentPipeline.get() != pipeline.get())
                {
                    cmdList->SetPipeline(pipeline);
                    currentPipeline = pipeline;
                }

                cmdList->SetDescriptorSet(frameSlot.Sections[sectionIndex].DescriptorSet, 0);

                // 頂点/インデックスバッファ設定（プールの塊の先頭から。メッシュの位置はコマンドの基点が持つ）
                cmdList->SetVertexBuffer(gpuData->VertexBuffer, 0, 0);
                cmdList->SetIndexBuffer(gpuData->IndexBuffer, 0);

                // IndirectDraw発行
                // 件数つきの間接描画を使うフレームは、GPU 側の件数と区間の容量の小さい方まで描く。
                // それ以外のフレームは区間の容量まで、多重描画に対応していればまとめて、非対応なら1件ずつ発行する。
                // 積まれなかったコマンドは instanceCount=0 で空振りする。
                const uint64_t commandOffsetBytes =
                    (static_cast<uint64_t>(passIndex) * commandsPerPass + section.CommandBase) * IndirectCommandBytes;
                if (bUseIndirectCount)
                {
                    cmdList->DrawIndexedIndirectCount(m_IndirectDrawBuffer, commandOffsetBytes, m_DrawCountBuffer,
                                                      static_cast<uint64_t>(passIndex * sectionCount + sectionIndex) *
                                                          sizeof(uint32_t),
                                                      section.Capacity, IndirectCommandBytes);
                }
                else if (caps.bMultiDrawIndirect)
                {
                    cmdList->DrawIndexedIndirect(m_IndirectDrawBuffer, commandOffsetBytes, section.Capacity,
                                                 IndirectCommandBytes);
                }
                else
                {
                    for (uint32_t i = 0; i < section.Capacity; ++i)
                    {
                        cmdList->DrawIndexedIndirect(m_IndirectDrawBuffer,
                                                     commandOffsetBytes + static_cast<uint64_t>(i) * IndirectCommandBytes,
                                                     1, IndirectCommandBytes);
                    }
                }
#if NORVES_ENABLE_STATS
                // 開発ビルドで撮影用 AOV を出すビューだけ、発行済みの間接描画を記録する。
                if (m_bObjectIdRedrawRecordEnabled)
                {
                    const bool bCullNone = bUseProgram ? gpuData->Material.bTwoSided :
                                           pipeline.get() == m_DrawTwoSidedPipeline.get() ||
                                           pipeline.get() == m_DrawClearanceTwoSidedPipeline.get() ||
                                           pipeline.get() == m_DrawCrossfadeTwoSidedPipeline.get() ||
                                           pipeline.get() == m_DrawExtTwoSidedPipeline.get() ||
                                           pipeline.get() == m_DrawCrossfadeExtTwoSidedPipeline.get();
                    m_ObjectIdRedrawRecord.Sections.push_back({
                        gpuData->VertexBuffer, gpuData->IndexBuffer, frameSlot.Sections[sectionIndex].DescriptorSet,
                        passIndex, sectionIndex, section.Capacity, section.CommandBase,
                        bCullNone ? RHI::CullMode::None : RHI::CullMode::Back});
                }
#endif
            }

            cmdList->EndRenderPass();
        };

        // sink に描かせるのは2パスのときだけ（1回の判定は、描画の写しを残してラスタが全部を1回で描く）
        const bool bStaged = sink != nullptr && bTwoPass;
        VisibilityDrawPlan stagedPlan;
        const uint32_t swDispatchesBefore = sink ? sink->GetSwRasterDispatchCount() : 0u;

        if (!bTwoPass)
        {
            // 従来の経路: 全インスタンスを1回の判定（遮蔽の判定なし）で選び、1回の render pass で描く
            recordCull(CULL_PASS_SINGLE, nullptr);
            recordDraws(m_GBufferRenderPass, m_GBufferFramebuffer, 0);
        }
        else
        {
            if (bStaged)
            {
                buildVisibilityPlan(stagedPlan);
            }

            // HZB は 2 枚を交互に作る。前のフレームが作った方（m_HiZIndex）とその契約を残し、今のフレームはもう一方へ作る。
            // 前の HZB が今のフレームの 1 パス目の遮蔽の判定に使えるかを、契約と今のフレームの値で決める
            MegaHiZContract currentContract;
            currentContract.bValid = true;
            currentContract.RenderFrame = m_RenderFrameCount;
            currentContract.GameFrame = command.FrameNumber;
            currentContract.ViewProjection = cameraConstants.ViewProjectionMatrix;
            currentContract.DepthWidth = m_DepthTexture->GetWidth();
            currentContract.DepthHeight = m_DepthTexture->GetHeight();
            currentContract.SceneGeneration = m_SceneGeneration;
            currentContract.SceneResyncCount = m_SceneResyncCount;
            currentContract.CameraId = command.MainCamera.CameraId;
            currentContract.SourceCameraId = command.MainCamera.SourceCameraId;
            currentContract.CutSerial = command.MainCamera.CutSerial;
            currentContract.ViewId = command.ViewId;
            currentContract.ViewportId = command.ViewportId;
            const uint32_t previousHiZIndex = m_HiZIndex;
            m_PrevHiZStatus = EvaluatePreviousHiZ(m_HiZContracts[previousHiZIndex], currentContract,
                                                  m_bDropOcclusionContinuity);
            LogPreviousHiZStatus(m_HiZContracts[previousHiZIndex], currentContract, epochFrame);
            // 契約が合うフレームだけ、1 パス目の範囲・席・節・クラスタを前の HZB で判定する。合わないフレームは 1 パス目が
            // 遮蔽の判定をせずに全部を描き、2 パス目へは何も回さない
            const bool bUsePrevHiZ = CanUsePreviousHiZ(m_PrevHiZStatus, m_HiZ[previousHiZIndex].IsReady());
            if (bUsePrevHiZ)
            {
                prevHiZTexture = m_HiZ[previousHiZIndex].GetTexture();
                prevHiZMipCount = m_HiZ[previousHiZIndex].GetMipCount();
                prevHiZViewProjection = m_HiZContracts[previousHiZIndex].ViewProjection;
            }
            if (statsSlot)
            {
                statsSlot->bPrevHiZUsed = bUsePrevHiZ;
                statsSlot->PrevHiZStatus = m_PrevHiZStatus;
            }

            // 1パス目: 前の HZB に隠れていないものを描き、隠れた範囲・席・節・クラスタは 2 パス目へ回す
            recordCull(CULL_PASS_FIRST, nullptr);
            if (bStaged)
            {
                sink->RecordFirstPassDraws(cmdList, stagedPlan);
                // HZB の元の深度へ、ハードのラスタの外で書かれた深度（ソフトウェアラスタ）を合流させる
                sink->RecordMergeBeforeHiZ(cmdList, stagedPlan);
            }
            else
            {
                recordDraws(m_GBufferRenderPass, m_GBufferFramebuffer, 0);
            }

            // 深度（GBufferPass の不透明＋1パス目。sink があるときは ID のラスタが描いた塊＋1パス目＋合流した値）から HZB を作る
            // （深度は1パス目の終わりで ShaderResource）。
            // 作れなかったときは遮蔽の判定をしない（1パス目が回したものを全て描く）
            m_HiZIndex = 1u - previousHiZIndex;
            const bool bHiZBuilt = m_HiZ[m_HiZIndex].Build(cmdList, m_DepthTexture);
            currentContract.bValid = bHiZBuilt;
            m_HiZContracts[m_HiZIndex] = currentContract;

            // 1パス目が描いたクラスタの使用の印（ページの表の要求の印と要求の列）を、2パス目の書き込みへ見せる。
            // 同じフレームの印での重複の省略と、列の件数の加算が、パスをまたいで続くため
            if (pageRequestCapacity != 0)
            {
                cmdList->BufferBarrier(frameSlot.PageTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
                cmdList->BufferBarrier(pageRequestBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
            }

            // 2パス目: 1パス目が回したものを HZB で判定し、見えるものを描く
            // 区間ごとに積む経路は、ソフト描画を含む 1 パス目の後、カリングが拡張の位置を直接書く。
            // 詰めた経路は接頭和の直前に書き込み状態へ戻す。
            if (!bCompact)
            {
                cmdList->BufferBarrier(m_DrawExtraBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
            }
            recordCull(CULL_PASS_SECOND, bHiZBuilt ? m_HiZ[m_HiZIndex].GetTexture() : RHI::TexturePtr{});
            if (bStaged)
            {
                sink->RecordSecondPassDraws(cmdList, stagedPlan);
            }
            else
            {
                recordDraws(m_SecondGBufferRenderPass, m_SecondGBufferFramebuffer, 1);
            }
            if (statsSlot && sink)
            {
                // このフレームで sink が記録したソフトの dispatch の数（ログの sw_dispatches）
                statsSlot->SwDispatches = sink->GetSwRasterDispatchCount() - swDispatchesBefore;
            }

            if (statsSlot)
            {
                // 全体の列へ積もうとした数を、照合とは別に数えのバッファから統計へ写す（列を確保できず照合しないフレームでも
                // MEGA_CAPACITY の溢れと最大を出すため）。数えは照合の間接 dispatch の引数として読まれた後か、判定と接頭和の書き込みの後
                cmdList->BufferBarrier(m_BinCounterBuffer,
                                       bBinCheck ? RHI::ResourceState::IndirectArgument : RHI::ResourceState::UnorderedAccess,
                                       RHI::ResourceState::CopySource);
                cmdList->BufferBarrier(statsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::CopyDest);
                cmdList->CopyBuffer(m_BinCounterBuffer, statsBuffer, sizeof(uint32_t),
                                    static_cast<uint64_t>(BinListCounterWord) * sizeof(uint32_t),
                                    static_cast<uint64_t>(StatBinListAttempted) * sizeof(uint32_t));
                cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::CopySource, RHI::ResourceState::UnorderedAccess);
                // 統計のシェーダーと写しの書き込みを、ホストの読み取りへ見せる。提出の完了の後に OnFrameReadback で受け取る
                cmdList->BufferBarrier(statsBuffer,
                                       RHI::ResourceState::CopyDest,
                                       RHI::ResourceState::HostRead);
                m_PendingStats.push_back(*statsSlot);
            }
        }

        // ページの要求の列へのシェーダーの書き込みを、ホストの読み取りへ見せる（数フレーム後に読み戻す）
        if (pageRequestCapacity != 0)
        {
            command.MegaGeometry->RecordPageRequestHostBarrier(*cmdList);
        }

        // ソフトの一覧を次のフレーム用に戻す
        if (bSwRasterBin)
        {
            cmdList->BufferBarrier(m_SwRasterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        }

        // BVH のたどりの列・カウンタを次のフレーム用に戻す
        if (bBvhBuffersUsed)
        {
            cmdList->BufferBarrier(m_BvhQueueBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
            cmdList->BufferBarrier(m_BvhCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        }
        if (bBvhPass2Used)
        {
            cmdList->BufferBarrier(m_BvhPass2Buffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        }

        // binning の数え・全体の列・照合の印を次のフレーム用に戻す
        cmdList->BufferBarrier(m_BinCounterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        if (m_VisibleListBuffer)
        {
            cmdList->BufferBarrier(m_VisibleListBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        }
        if (bBinCheck)
        {
            cmdList->BufferBarrier(m_BinCheckMarkBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::Common);
        }

#if NORVES_ENABLE_STATS
        // 2 パスの場合も、両方の描画を発行した後で同じビューの記録として公開する。
        if (m_bObjectIdRedrawRecordEnabled && !m_ObjectIdRedrawRecord.Sections.empty())
        {
            auto& redraw = m_ObjectIdRedrawRecord;
            redraw.IndirectBuffer = m_IndirectDrawBuffer;
            redraw.CountBuffer = m_DrawCountBuffer;
            redraw.DrawInfoBuffer = m_DrawInfoBuffer;
            redraw.Viewport = command.Viewport;
            redraw.Scissor = command.Scissor;
            redraw.FrameSerial = frameSerial;
            redraw.ViewId = command.ViewId;
            redraw.ViewportId = command.ViewportId;
            redraw.CommandsPerPass = static_cast<uint32_t>(commandsPerPass);
            redraw.SectionCount = sectionCount;
            redraw.bDrawIndirectCount = caps.bDrawIndirectCount;
            redraw.bMultiDrawIndirect = caps.bMultiDrawIndirect;
        }
#endif

        if (m_bVisibilityPlanEnabled || bStaged)
        {
            // ビジビリティバッファのラスタが同じコマンドをもう一度描くので、バッファは戻さず、描画の写しを渡す
            // （ラスタが使い終わった後に ReleaseVisibilityDrawBuffers で Common へ戻す）。
            // sink に描かせたフレームは、写しを sink へ渡し済みなので残さない
            if (!bStaged)
            {
                buildVisibilityPlan(m_VisibilityPlan);
            }
            m_bVisibilityBuffersHeld = true;
            m_HeldIndirectDrawBuffer = m_IndirectDrawBuffer;
            m_HeldDrawCountBuffer = m_DrawCountBuffer;
            m_HeldDrawInfoBuffer = m_DrawInfoBuffer;
            m_HeldDrawExtraBuffer = m_DrawExtraBuffer;
        }
        else
        {
            // IndirectDrawバッファ・カウンタ・描画情報を次のフレーム用に戻す
            cmdList->BufferBarrier(m_IndirectDrawBuffer,
                                   RHI::ResourceState::IndirectArgument,
                                   RHI::ResourceState::Common);
            cmdList->BufferBarrier(m_DrawCountBuffer,
                                   RHI::ResourceState::IndirectArgument,
                                   RHI::ResourceState::Common);
            cmdList->BufferBarrier(m_DrawInfoBuffer,
                                   RHI::ResourceState::GenericRead,
                                   RHI::ResourceState::Common);
            cmdList->BufferBarrier(m_DrawExtraBuffer,
                                   RHI::ResourceState::GenericRead,
                                   RHI::ResourceState::Common);
        }

        // どの描画経路でも、全パスの記録後に同じカリング結果を参照する。
        if (m_bHighlightPlanEnabled && !m_HighlightPositions.empty())
        {
            auto &plan = m_HighlightPlan;
            for (const size_t position : m_HighlightPositions)
            {
                if (position >= m_SceneInstanceRows.size() || position >= m_Instances.size())
                {
                    continue;
                }
                const uint32_t row = m_SceneInstanceRows[position];
                if (row >= instanceTable.size())
                {
                    continue;
                }
                const uint32_t meshIndex = instanceTable[row].MeshIndex;
                if (meshIndex >= tables.Meshes.size())
                {
                    continue;
                }
                const GPUMegaMesh &mesh = tables.Meshes[meshIndex];
                const uint32_t section = mesh.SectionIndex;
                if (section >= sectionCount)
                {
                    continue;
                }

                // 描画行を持つ個体が一つもなければ、バッファの参照も区間の表も作らない。
                if (plan.TaggedRows.empty())
                {
                    buildVisibilityPlan(plan.Draw);
                    plan.RowCount = static_cast<uint32_t>(instanceTable.size());
                    plan.TaggedRows.reserve(m_HighlightPositions.size());
                    plan.SectionCapacities.resize(sectionCount, 0u);
                    plan.FrameSerial = frameSerial;
                    plan.ViewId = command.ViewId;
                    plan.ViewportId = command.ViewportId;
                }
                plan.TaggedRows.push_back({row, m_Instances[position].Highlight});

                // 同じクラスタは両パスを合わせて最大 1 回だけ積まれる。加算のたびに記録できる数で抑える。
                const uint64_t limit = plan.Draw.bCompactRecords
                    ? plan.Draw.RecordSlots
                    : static_cast<uint64_t>(plan.Draw.Sections[section].Capacity) * plan.Draw.PassCount;
                uint32_t &capacity = plan.SectionCapacities[section];
                capacity = static_cast<uint32_t>(std::min(limit, static_cast<uint64_t>(capacity) + mesh.ClusterCount));
            }
        }

        ReleaseStaleBuffers();
#if NORVES_BUILD_DEVELOPMENT
        UpdateGpuSceneVram();
#endif
    }

    void MegaGeometryPass::SetHighlightPlanEnabled(bool bEnabled)
    {
        m_bHighlightPlanEnabled = bEnabled;
        if (!bEnabled && m_HighlightPlan.Draw.bValid)
        {
            m_HighlightPlan = HighlightDrawPlan{};
        }
    }

    bool MegaGeometryPass::HasHighlightInstances(const ViewRenderContext& context)
    {
        if (context.SnapshotMegaMirror)
        {
            return context.SnapshotMegaMirror->GetHighlightCount() != 0;
        }
        if (context.SnapshotMegaGeometryProxies)
        {
            for (const MegaGeometryProxy& proxy : *context.SnapshotMegaGeometryProxies)
            {
                if (proxy.IsHighlighted())
                {
                    return true;
                }
            }
        }
        return false;
    }

    const MegaGeometryPass::HighlightDrawPlan* MegaGeometryPass::FindHighlightDrawPlan(const ViewRenderContext& context) const
    {
        const auto& plan = m_HighlightPlan;
        const auto* viewport = context.CurrentViewport;
        if (m_bHighlightPlanEnabled && plan.Draw.bValid &&
            plan.FrameSerial == context.ResolveRenderFrameSerial() &&
            plan.ViewId == (viewport ? viewport->ViewId : UINT32_MAX) &&
            plan.ViewportId == (viewport ? viewport->ViewportId : UINT32_MAX))
        {
            return &plan;
        }
        return nullptr;
    }

#if NORVES_ENABLE_STATS
    bool MegaGeometryPass::HasObjectIdRedrawRecord(const ViewRenderContext& context) const
    {
        const auto& redraw = m_ObjectIdRedrawRecord;
        const auto* viewport = context.CurrentViewport;
        return m_bObjectIdRedrawRecordEnabled && !redraw.Sections.empty() &&
               redraw.FrameSerial == context.ResolveRenderFrameSerial() &&
               redraw.ViewId == (viewport ? viewport->ViewId : UINT32_MAX) &&
               redraw.ViewportId == (viewport ? viewport->ViewportId : UINT32_MAX);
    }

    bool MegaGeometryPass::RecordObjectIdRedraw(ViewRenderContext& context, const RHI::RenderPassPtr& renderPass,
                                                const RHI::FramebufferPtr& framebuffer,
                                                const RHI::DescriptorSetPtr& lookupSet)
    {
        RHI::ICommandList* commandList = context.CommandList;
        if (!commandList || !framebuffer || !lookupSet || !HasObjectIdRedrawRecord(context))
        {
            return false;
        }

        const auto& redraw = m_ObjectIdRedrawRecord;
        for (const auto& section : redraw.Sections)
        {
            if (!PrepareObjectIdRedrawPipeline(context, renderPass, section.Cull))
            {
                return false;
            }
        }
        // 可視バッファ側が保持している間は既に読み取り用の状態にある。
        const bool bRestoreCommon = !m_bVisibilityBuffersHeld;
        if (bRestoreCommon)
        {
            commandList->BufferBarrier(redraw.IndirectBuffer, RHI::ResourceState::Common, RHI::ResourceState::IndirectArgument);
            if (redraw.bDrawIndirectCount)
            {
                commandList->BufferBarrier(redraw.CountBuffer, RHI::ResourceState::Common, RHI::ResourceState::IndirectArgument);
            }
            commandList->BufferBarrier(redraw.DrawInfoBuffer, RHI::ResourceState::Common, RHI::ResourceState::GenericRead);
        }

        commandList->BeginRenderPass(renderPass, framebuffer);
        commandList->SetViewport(redraw.Viewport);
        commandList->SetScissor(redraw.Scissor);
        RHI::PipelinePtr currentPipeline;
        constexpr uint32_t commandBytes = sizeof(MegaGeometry::DrawIndexedIndirectCommand);
        for (const auto& section : redraw.Sections)
        {
            const auto& pipeline = m_ObjectIdRedrawPipelines[static_cast<size_t>(section.Cull)];
            if (currentPipeline.get() != pipeline.get())
            {
                commandList->SetPipeline(pipeline);
                commandList->SetDescriptorSet(lookupSet, 1);
                currentPipeline = pipeline;
            }
            commandList->SetDescriptorSet(section.DescriptorSet, 0);
            commandList->SetVertexBuffer(section.VertexBuffer, 0, 0);
            commandList->SetIndexBuffer(section.IndexBuffer, 0);

            const uint64_t commandOffset =
                (static_cast<uint64_t>(section.PassIndex) * redraw.CommandsPerPass + section.CommandBase) * commandBytes;
            if (redraw.bDrawIndirectCount)
            {
                const uint64_t countOffset =
                    (static_cast<uint64_t>(section.PassIndex) * redraw.SectionCount + section.SectionIndex) * sizeof(uint32_t);
                commandList->DrawIndexedIndirectCount(redraw.IndirectBuffer, commandOffset, redraw.CountBuffer,
                                                      countOffset, section.Capacity, commandBytes);
            }
            else if (redraw.bMultiDrawIndirect)
            {
                commandList->DrawIndexedIndirect(redraw.IndirectBuffer, commandOffset, section.Capacity, commandBytes);
            }
            else
            {
                for (uint32_t i = 0; i < section.Capacity; ++i)
                {
                    commandList->DrawIndexedIndirect(redraw.IndirectBuffer,
                                                     commandOffset + static_cast<uint64_t>(i) * commandBytes,
                                                     1, commandBytes);
                }
            }
        }
        commandList->EndRenderPass();

        if (bRestoreCommon)
        {
            commandList->BufferBarrier(redraw.IndirectBuffer, RHI::ResourceState::IndirectArgument, RHI::ResourceState::Common);
            if (redraw.bDrawIndirectCount)
            {
                commandList->BufferBarrier(redraw.CountBuffer, RHI::ResourceState::IndirectArgument, RHI::ResourceState::Common);
            }
            commandList->BufferBarrier(redraw.DrawInfoBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::Common);
        }
        return true;
    }
#endif

    bool MegaGeometryPass::TakeVisibilityDrawPlan(VisibilityDrawPlan &outPlan)
    {
        const bool bValid = m_VisibilityPlan.bValid;
        outPlan = std::move(m_VisibilityPlan);
        m_VisibilityPlan = VisibilityDrawPlan{};
        return bValid;
    }

    void MegaGeometryPass::ReleaseVisibilityDrawBuffers(RHI::ICommandList *commandList,
                                                        RHI::ResourceState indirectState)
    {
        if (!m_bVisibilityBuffersHeld)
        {
            return;
        }
        m_bVisibilityBuffersHeld = false;
        if (commandList)
        {
            if (m_HeldIndirectDrawBuffer)
            {
                commandList->BufferBarrier(m_HeldIndirectDrawBuffer, indirectState, RHI::ResourceState::Common);
            }
            if (m_HeldDrawCountBuffer)
            {
                commandList->BufferBarrier(m_HeldDrawCountBuffer, indirectState, RHI::ResourceState::Common);
            }
            if (m_HeldDrawInfoBuffer)
            {
                commandList->BufferBarrier(m_HeldDrawInfoBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::Common);
            }
            if (m_HeldDrawExtraBuffer)
            {
                commandList->BufferBarrier(m_HeldDrawExtraBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::Common);
            }
        }
        m_HeldIndirectDrawBuffer.reset();
        m_HeldDrawCountBuffer.reset();
        m_HeldDrawInfoBuffer.reset();
        m_HeldDrawExtraBuffer.reset();
    }

    void MegaGeometryPass::LogUniformLODSelection(const MegaMeshInstance &instance,
                                                  const MegaGeometry::MegaMeshGPUData &gpuData,
                                                  const CullUniformData &uniformData)
    {
        if (gpuData.LevelRanges.empty())
        {
            return;
        }

        // ワールド行列は行ベクトル規約（並進は行3）。半径は最大の軸の伸びで広げる（cluster_cull.comp と同じ）。
        const float *world = instance.WorldMatrix;
        const BoundingSphere &local = gpuData.LODBounds;
        float center[3] = {};
        float maxScaleSquared = 0.0f;
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            center[axis] = local.CenterX * world[0 + axis] + local.CenterY * world[4 + axis] +
                           local.CenterZ * world[8 + axis] + world[12 + axis];
            const float lengthSquared = world[axis * 4 + 0] * world[axis * 4 + 0] +
                                        world[axis * 4 + 1] * world[axis * 4 + 1] +
                                        world[axis * 4 + 2] * world[axis * 4 + 2];
            maxScaleSquared = std::max(maxScaleSquared, lengthSquared);
        }
        const float scale = std::sqrt(maxScaleSquared);
        const float dx = center[0] - uniformData.CameraPosition[0];
        const float dy = center[1] - uniformData.CameraPosition[1];
        const float dz = center[2] - uniformData.CameraPosition[2];
        const float centerDistance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float radius = local.Radius * scale;

        // 中心の深さと画角は、シェーダーへ渡す列優先の行列から cluster_cull.comp と同じく求める
        // （配列の [列 * 4 + 行]。深さはクリップ座標の w を projection[2][3] で割った値）。
        const float *view = uniformData.ViewMatrix;
        const float *projection = uniformData.ProjectionMatrix;
        float viewPosition[4] = {};
        for (uint32_t row = 0; row < 4; ++row)
        {
            viewPosition[row] =
                view[0 * 4 + row] * center[0] + view[1 * 4 + row] * center[1] + view[2 * 4 + row] * center[2] +
                view[3 * 4 + row];
        }
        float clipW = 0.0f;
        for (uint32_t column = 0; column < 4; ++column)
        {
            clipW += projection[column * 4 + 3] * viewPosition[column];
        }
        const float depthScale = std::abs(projection[2 * 4 + 3]);
        const float centerDepth = depthScale > 1.0e-6f ? clipW / depthScale : 0.0f;
        const float tanHalfFovX = 1.0f / std::max(std::abs(projection[0 * 4 + 0]), 1.0e-6f);
        const float tanHalfFovY = 1.0f / std::max(std::abs(projection[1 * 4 + 1]), 1.0e-6f);
        const float errorScale = MegaGeometry::ComputeLODSphereErrorPixelsPerMeter(centerDistance,
                                                                                    centerDepth,
                                                                                    radius,
                                                                                    uniformData.ProjectionFactor,
                                                                                    tanHalfFovX,
                                                                                    tanHalfFovY) *
                                 scale;
        const uint32_t level = MegaGeometry::SelectCoarsestLODWithinError(gpuData.LevelRanges,
                                                                           errorScale,
                                                                           uniformData.LODBias);

        LoggedUniformLOD *logged = nullptr;
        for (LoggedUniformLOD &entry : m_LoggedUniformLODs)
        {
            if (entry.MegaMeshId == instance.Handle.Id)
            {
                logged = &entry;
                break;
            }
        }
        if (logged && logged->Level == level)
        {
            return;
        }
        if (!logged)
        {
            m_LoggedUniformLODs.push_back(LoggedUniformLOD{instance.Handle.Id, level});
        }
        else
        {
            logged->Level = level;
        }

        const MegaGeometry::MegaMeshLevelRange &range = gpuData.LevelRanges[level];
        const bool bHasCoarser = level + 1u < gpuData.LevelRanges.size();
        NORVES_LOG_INFO("MegaGeometryPass",
                        "mega_lod_select mesh=\"%s\" level=%u level_triangles=%u "
                        "camera_to_lod_center_m=%.3f "
                        "lod_radius_m=%.3f center_depth_m=%.3f perspective_stretch=%.3f "
                        "threshold_px=%.2f "
                        "level_error_px=%.3f coarser_level_error_px=%.3f",
                        gpuData.DebugName.empty() ? "" : gpuData.DebugName.c_str(),
                        level,
                        range.IndexCount / 3u,
                        static_cast<double>(centerDistance),
                        static_cast<double>(radius),
                        static_cast<double>(centerDepth),
                        static_cast<double>(MegaGeometry::ComputeLODSpherePerspectiveStretch(
                            centerDistance, centerDepth, radius, tanHalfFovX, tanHalfFovY)),
                        static_cast<double>(uniformData.LODBias),
                        static_cast<double>(range.Error * errorScale),
                        bHasCoarser ? static_cast<double>(gpuData.LevelRanges[level + 1u].Error * errorScale) : -1.0);
    }

    // ========================================
    // MegaMeshインスタンス管理
    // ========================================

    void MegaGeometryPass::AddMegaMeshInstance(MegaGeometry::MegaMeshHandle handle, const float *worldMatrix)
    {
        MegaMeshInstance instance;
        instance.Handle = handle;
        if (worldMatrix)
        {
            std::memcpy(instance.WorldMatrix, worldMatrix, sizeof(float) * 16);
        }
        else
        {
            // 単位行列
            std::memset(instance.WorldMatrix, 0, sizeof(float) * 16);
            instance.WorldMatrix[0] = 1.0f;
            instance.WorldMatrix[5] = 1.0f;
            instance.WorldMatrix[10] = 1.0f;
            instance.WorldMatrix[15] = 1.0f;
        }
        // VSM のキャッシュ: 並びが変わるので、次に表を作るときに今の並びと鍵で引いて比べる
        BeginShadowRebuild(true);
        m_Instances.push_back(instance);
        UpdateInstancePositions(m_Instances.size() - 1u);
        m_InstanceSourceRevision = 0;
        m_InstanceSourceProxies = nullptr;
        // 前のフレームの HZB の契約: 席の表を決め直すので全量の再同期として数える
        ++m_SceneResyncCount;
        m_bSceneSlotsDirty = true;
        m_bSceneRowsAllDirty = true;
        m_bSceneTablesValid = false;
    }

    void MegaGeometryPass::ClearMegaMeshInstances()
    {
        // VSM のキャッシュ: 前に表へ載せた投影物の境界を無効化へ積む
        BeginShadowRebuild(false);
        m_Instances.clear();
        m_LodCrossfadePositions.clear();
        m_HighlightPositions.clear();
        FlushShadowRebuildWithoutInstances();
        m_InstanceSourceRevision = 0;
        m_InstanceSourceProxies = nullptr;
        ++m_SceneResyncCount;
        m_bSceneSlotsDirty = true;
        m_bSceneRowsAllDirty = true;
        m_bSceneTablesValid = false;
    }

    namespace
    {
        uint32_t NextPowerOfTwo(uint32_t value)
        {
            if (value <= 1u)
            {
                return 1u;
            }
            --value;
            value |= value >> 1;
            value |= value >> 2;
            value |= value >> 4;
            value |= value >> 8;
            value |= value >> 16;
            return value + 1u;
        }

        // まとめた描画のコマンドの容量。LargeCommandCapacityStep までは 2 の累乗、それより上は LargeCommandCapacityStep の
        // 倍数へ切り上げる（最も細かい LOD の数千万のコマンドを 2 の累乗へ丸めると、使わない枠だけで GB 単位の VRAM を取り、
        // 後の確保が VRAM の予算に当たって落ちる）
        uint32_t RoundUpCommandCapacity(uint32_t value)
        {
            constexpr uint32_t LargeCommandCapacityStep = 1u << 22;
            if (value <= LargeCommandCapacityStep)
            {
                return NextPowerOfTwo(value);
            }
            const uint64_t rounded = (static_cast<uint64_t>(value) + LargeCommandCapacityStep - 1u) /
                                     LargeCommandCapacityStep * LargeCommandCapacityStep;
            return static_cast<uint32_t>(std::min<uint64_t>(rounded, 0xFFFFFFFFull));
        }
    } // namespace

    // ========================================
    // カリング用GPUリソース作成
    // ========================================

    bool MegaGeometryPass::CreateCullResources(RHI::IDevice *device)
    {
        if (!device)
        {
            return false;
        }

        // IndirectDrawコマンド・区間のカウンタ・描画情報（足りなくなったら EnsureBatchBuffers が作り直す）
        constexpr uint32_t InitialCommandCapacity = 4096;
        constexpr uint32_t InitialCounterCapacity = 64;
        if (!EnsureBatchBuffers(InitialCommandCapacity, InitialCounterCapacity))
        {
            return false;
        }

        // 従来の経路が binding 6 に結ぶ代わりのバッファ（シェーダーは触らない）
        RHI::BufferDesc dummyStatsDesc(
            StatsBufferBytes,
            RHI::ResourceUsage::StorageBuffer,
            false,
            "MegaGeometry_DummyStats");
        m_DummyStatsBuffer = device->CreateBuffer(dummyStatsDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(m_DummyStatsBuffer, dummyStatsDesc, false);
#endif
        if (!m_DummyStatsBuffer)
        {
            return false;
        }

        // BVH のたどりのカウンタ（平らな判定のディスクリプタセットも binding 9・10・14 に結ぶので、常に作っておく。
        // 固定容量の列と 2 パス目の根の入力は、BVH のインスタンスが初めて現れた記録で作る）
        return EnsureBvhCounterBuffer();
    }

    bool MegaGeometryPass::EnsureBvhCounterBuffer()
    {
        if (!m_Device)
        {
            return false;
        }
        if (m_BvhCounterBuffer)
        {
            return true;
        }

        // 頭は段ごとの間接 dispatch の引数になるので IndirectBuffer も持つ。各パスの頭で FillBuffer で 0 にする
        RHI::BufferDesc counterDesc(BvhCounterBytes,
                                    RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer |
                                        RHI::ResourceUsage::TransferDst,
                                    false,
                                    "MegaGeometry_BvhCounters");
        m_BvhCounterBuffer = m_Device->CreateBuffer(counterDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(m_BvhCounterBuffer, counterDesc, false);
#endif
        return m_BvhCounterBuffer != nullptr;
    }

    bool MegaGeometryPass::EnsureBvhQueueBuffers()
    {
        if (!m_Device || !m_BvhCounterBuffer)
        {
            return false;
        }
        if (m_BvhQueueBuffer && m_BvhPass2Buffer)
        {
            return true;
        }

        // 容量は固定なので作り直さない。割り当ての失敗（VRAM の不足）は例外で届くので、ここで受けて描画を見送る側へ返す
        RHI::BufferPtr queueBuffer = m_BvhQueueBuffer;
        RHI::BufferPtr pass2Buffer = m_BvhPass2Buffer;
        const uint64_t queueBytes = BvhQueueEntries * 2u * sizeof(uint32_t);
        const uint64_t pass2Bytes = BvhPass2Words * sizeof(uint32_t);
        try
        {
            if (!queueBuffer)
            {
                RHI::BufferDesc queueDesc(queueBytes, RHI::ResourceUsage::StorageBuffer, false, "MegaGeometry_BvhQueue");
                queueBuffer = m_Device->CreateBuffer(queueDesc);
#if NORVES_BUILD_DEVELOPMENT
                NoteGpuSceneBuffer(queueBuffer, queueDesc, false);
#endif
            }
            if (!pass2Buffer)
            {
                // 頭は 2 パス目の間接 dispatch の引数になるので IndirectBuffer も持つ。1 パス目の前に頭を FillBuffer で 0 にする
                RHI::BufferDesc pass2Desc(pass2Bytes,
                                          RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer |
                                              RHI::ResourceUsage::TransferDst,
                                          false,
                                          "MegaGeometry_BvhPass2Deferred");
                pass2Buffer = m_Device->CreateBuffer(pass2Desc);
#if NORVES_BUILD_DEVELOPMENT
                NoteGpuSceneBuffer(pass2Buffer, pass2Desc, false);
#endif
            }
        }
        catch (const std::exception &exception)
        {
            if (!m_bBvhQueueAllocFailedLogged)
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_BVH_QUEUE_ALLOC_FAILED queue_bytes=%llu pass2_bytes=%llu reason=%s。描画を見送ります",
                                 static_cast<unsigned long long>(queueBytes),
                                 static_cast<unsigned long long>(pass2Bytes),
                                 exception.what());
                m_bBvhQueueAllocFailedLogged = true;
            }
            return false;
        }
        if (!queueBuffer || !pass2Buffer)
        {
            if (!m_bBvhQueueAllocFailedLogged)
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_BVH_QUEUE_ALLOC_FAILED queue_bytes=%llu pass2_bytes=%llu reason=null。描画を見送ります",
                                 static_cast<unsigned long long>(queueBytes),
                                 static_cast<unsigned long long>(pass2Bytes));
                m_bBvhQueueAllocFailedLogged = true;
            }
            // 作れた方は持っておき、次の記録で残りだけを作り直す
            m_BvhQueueBuffer = queueBuffer;
            m_BvhPass2Buffer = pass2Buffer;
            return false;
        }

        m_BvhQueueBuffer = queueBuffer;
        m_BvhPass2Buffer = pass2Buffer;
        m_bBvhQueueAllocFailedLogged = false;
        NORVES_LOG_INFO("MegaGeometryPass",
                        "VRAM_LEDGER bvh_queue mb=%.2f node_capacity=%u leaf_capacity=%u pass2_mb=%.2f "
                        "defer_capacity=%u defer_node_capacity=%u defer_cluster_capacity=%u",
                        static_cast<double>(queueBytes) / (1024.0 * 1024.0),
                        BvhNodeQueueCapacity,
                        BvhLeafQueueCapacity,
                        static_cast<double>(pass2Bytes) / (1024.0 * 1024.0),
                        BvhDeferCapacity,
                        BvhDeferNodeCapacity,
                        BvhDeferClusterCapacity);
        return true;
    }

    bool MegaGeometryPass::EnsureSwRasterBuffer(uint32_t capacity, uint32_t growthCeiling)
    {
        if (!m_Device || capacity == 0)
        {
            return false;
        }
        if (m_SwRasterBuffer && capacity <= m_SwRasterBufferCapacity)
        {
            return true;
        }

        // 最初は必要数で作り、詰めた経路の拡張では CPU が把握している天井まで広げる。
        const uint32_t newCapacity = growthCeiling != 0
            ? std::max(capacity, m_SwRasterBuffer ? growthCeiling : 0u)
            : NextPowerOfTwo(std::max(capacity, m_SwRasterBufferCapacity));
        const uint64_t words = static_cast<uint64_t>(SwRasterHeaderWords) + 2ull * newCapacity;
        // 頭は間接 dispatch の引数になるので IndirectBuffer も持つ。頭は FillBuffer で 0 にする
        RHI::BufferDesc desc(words * sizeof(uint32_t),
                             RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer | RHI::ResourceUsage::TransferDst,
                             false,
                             "MegaGeometry_SwRaster");
        RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(buffer, desc, false);
#endif
        if (!buffer)
        {
            return false;
        }

        // 古いバッファは、直前のフレームのGPUがまだ使っているかもしれないので、しばらく保持してから破棄する
        if (m_SwRasterBuffer)
        {
            m_RetiredBuffers.push_back(RetiredBuffer{m_SwRasterBuffer, m_RenderFrameCount});
            ++m_DescriptorBufferRevision;
        }
        m_SwRasterBuffer = buffer;
        m_SwRasterBufferCapacity = newCapacity;
        NORVES_LOG_INFO("MegaGeometryPass",
                        "VRAM_LEDGER sw_raster_list mb=%.2f capacity=%u",
                        static_cast<double>(desc.Size) / (1024.0 * 1024.0),
                        newCapacity);
        return true;
    }

    bool MegaGeometryPass::EnsureBinBuffers(uint32_t slotCount)
    {
        if (!m_Device || slotCount == 0)
        {
            return false;
        }

        // 数え（区間の数で大きさが変わる。足りないときだけ作り直す）。頭は照合の間接 dispatch の引数になるので IndirectBuffer も持ち、
        // フレームの頭に FillBuffer で 0 にする。積もうとした数を統計へ CopyBuffer で写すので転送元にもなる
        const uint64_t counterWords = BinCounterWords(slotCount);
        if (counterWords > 0xFFFFFFFFull / sizeof(uint32_t))
        {
            return false;
        }
        if (!m_BinCounterBuffer || counterWords > m_BinCounterCapacity)
        {
            const uint32_t newWords = NextPowerOfTwo(std::max(static_cast<uint32_t>(counterWords), m_BinCounterCapacity));
            RHI::BufferDesc desc(static_cast<uint64_t>(newWords) * sizeof(uint32_t),
                                 RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer | RHI::ResourceUsage::TransferSrc |
                                     RHI::ResourceUsage::TransferDst,
                                 false,
                                 "MegaGeometry_BinCounters");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(buffer, desc, false);
#endif
            if (!buffer)
            {
                return false;
            }
            // 古いバッファは、直前のフレームのGPUがまだ使っているかもしれないので、しばらく保持してから破棄する
            if (m_BinCounterBuffer)
            {
                m_RetiredBuffers.push_back(RetiredBuffer{m_BinCounterBuffer, m_RenderFrameCount});
                ++m_DescriptorBufferRevision;
            }
            m_BinCounterBuffer = buffer;
            m_BinCounterCapacity = newWords;
        }

        // 全体の列と照合の印（固定容量で作り直さない）。割り当ての失敗（VRAM の不足）は例外で届くので受け、以後は作らずに
        // 代わりのバッファを結ぶ（判定は列を溢れとして数えるだけになり、描画は区間ごとのコマンドで続く）
        if (!m_VisibleListBuffer && !m_bVisibleListAllocFailedLogged)
        {
            const bool bWantMarks = m_BinCheckPipeline != nullptr;
            const uint32_t visibleListCapacity = ResolveVisibleListCapacity();
            const uint64_t visibleListBytes = VisibleListBytesOf(visibleListCapacity);
            const uint64_t markBytes = static_cast<uint64_t>(visibleListCapacity) * sizeof(uint32_t);
            RHI::BufferPtr listBuffer;
            RHI::BufferPtr markBuffer;
            const char *failure = nullptr;
            try
            {
                RHI::BufferDesc listDesc(visibleListBytes, RHI::ResourceUsage::StorageBuffer, false, "MegaGeometry_VisibleList");
                listBuffer = m_Device->CreateBuffer(listDesc);
#if NORVES_BUILD_DEVELOPMENT
                NoteGpuSceneBuffer(listBuffer, listDesc, false);
#endif
                if (bWantMarks)
                {
                    RHI::BufferDesc markDesc(markBytes,
                                             RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst,
                                             false,
                                             "MegaGeometry_BinCheckMarks");
                    markBuffer = m_Device->CreateBuffer(markDesc);
#if NORVES_BUILD_DEVELOPMENT
                    NoteGpuSceneBuffer(markBuffer, markDesc, true);
#endif
                }
                if (!listBuffer || (bWantMarks && !markBuffer))
                {
                    failure = "null";
                }
            }
            catch (const std::exception &exception)
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_VISIBLE_LIST_ALLOC_FAILED list_bytes=%llu reason=%s。全体の列を使わずに描きます",
                                 static_cast<unsigned long long>(visibleListBytes),
                                 exception.what());
                m_bVisibleListAllocFailedLogged = true;
                return true;
            }
            if (failure)
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_VISIBLE_LIST_ALLOC_FAILED list_bytes=%llu reason=%s。全体の列を使わずに描きます",
                                 static_cast<unsigned long long>(visibleListBytes),
                                 failure);
                m_bVisibleListAllocFailedLogged = true;
                return true;
            }
            m_VisibleListBuffer = listBuffer;
            m_BinCheckMarkBuffer = markBuffer;
            m_bBinCheckMarksCleared = false;
            NORVES_LOG_INFO("MegaGeometryPass",
                            "VRAM_LEDGER visible_list mb=%.2f capacity=%u check_marks_mb=%.2f",
                            static_cast<double>(visibleListBytes) / (1024.0 * 1024.0),
                            visibleListCapacity,
                            markBuffer ? static_cast<double>(markBytes) / (1024.0 * 1024.0) : 0.0);
        }
        return true;
    }

    bool MegaGeometryPass::EnsureBvhStageResources(FrameSlot &slot, uint32_t passIndex, uint32_t stageCount)
    {
        // FrameUseRing の枠（FrameSlot）の資源。Acquire と作成が別の区間（準備の段と記録の段）になることがあるので、
        // 作る所で守られていない上書きの見張りへ「守られている」と登録する
        RHI::FrameResourceProtectedCreationScope protectedCreation;
        if (!m_Device)
        {
            return false;
        }

        const RHI::DescriptorSetDesc cullDsDesc = BuildCullDescriptorSetDesc();
        while (slot.BvhStages[passIndex].size() < stageCount)
        {
            BvhStageDraw stageDraw;
            RHI::BufferDesc desc(sizeof(CullUniformData),
                                 RHI::ResourceUsage::ConstantBuffer,
                                 true,
                                 "MegaGeometry_BvhCullUBO");
            stageDraw.Uniform = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(stageDraw.Uniform, desc, false);
#endif
            stageDraw.DescriptorSet = m_Device->CreateDescriptorSet(cullDsDesc);
            if (!stageDraw.Uniform || !stageDraw.DescriptorSet)
            {
                return false;
            }
            slot.BvhStages[passIndex].push_back(stageDraw);
        }
        // 使わない間に古いセットを手放した段は、再び使うときだけ作る。
        for (uint32_t index = 0; index < stageCount; ++index)
        {
            BvhStageDraw &stageDraw = slot.BvhStages[passIndex][index];
            if (!stageDraw.DescriptorSet)
            {
                stageDraw.DescriptorSet = m_Device->CreateDescriptorSet(cullDsDesc);
                if (!stageDraw.DescriptorSet)
                {
                    return false;
                }
            }
        }
        return true;
    }

    bool MegaGeometryPass::EnsureBatchBuffers(uint32_t commandCapacity, uint32_t counterCapacity, uint32_t growthCeiling)
    {
        if (!m_Device)
        {
            return false;
        }

        const bool bHasCommandBuffers = m_IndirectDrawBuffer && m_DrawInfoBuffer && m_DrawExtraBuffer;
        if (bHasCommandBuffers && m_DrawCountBuffer &&
            commandCapacity <= m_CommandCapacity && counterCapacity <= m_CounterCapacity)
        {
            return true;
        }

        // 区間のカウンタだけが不足したとき、大きなコマンド・描画情報・拡張の位置の列は作り直さない。
        if (growthCeiling != 0 && bHasCommandBuffers && commandCapacity <= m_CommandCapacity)
        {
            const uint32_t newCounterCapacity = NextPowerOfTwo(std::max(counterCapacity, m_CounterCapacity));
            RHI::BufferDesc countDesc(static_cast<uint64_t>(newCounterCapacity) * sizeof(uint32_t),
                                      RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer | RHI::ResourceUsage::TransferDst,
                                      false,
                                      "MegaGeometry_DrawCount");
            RHI::BufferPtr countBuffer = m_Device->CreateBuffer(countDesc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(countBuffer, countDesc, false);
#endif
            if (!countBuffer)
            {
                return false;
            }
            if (m_DrawCountBuffer)
            {
                m_RetiredBuffers.push_back(RetiredBuffer{m_DrawCountBuffer, m_RenderFrameCount});
                ++m_DescriptorBufferRevision;
            }
            m_DrawCountBuffer = countBuffer;
            m_CounterCapacity = newCounterCapacity;
            NORVES_LOG_INFO("MegaGeometryPass",
                            "VRAM_LEDGER mega_batch mb=%.2f command_capacity=%u counter_capacity=%u",
                            static_cast<double>(m_IndirectDrawBuffer->GetSize() + countDesc.Size + m_DrawInfoBuffer->GetSize() +
                                                m_DrawExtraBuffer->GetSize()) / (1024.0 * 1024.0),
                            m_CommandCapacity,
                            m_CounterCapacity);
            return true;
        }

        // 最初は必要数で作り、詰めた経路の拡張では丸めずにシーンの天井まで一度に広げる。
        const uint32_t requestedCapacity = growthCeiling != 0 && m_IndirectDrawBuffer
            ? std::max(commandCapacity, growthCeiling) : commandCapacity;
        const uint32_t newCommandCapacity = growthCeiling != 0
            ? std::max(requestedCapacity, m_CommandCapacity)
            : RoundUpCommandCapacity(std::max(commandCapacity, m_CommandCapacity));
        const uint32_t newCounterCapacity = NextPowerOfTwo(std::max(counterCapacity, m_CounterCapacity));

        // IndirectDrawコマンドバッファ (SSBO + IndirectBuffer)
        RHI::BufferDesc indirectDesc(
            static_cast<uint64_t>(newCommandCapacity) * sizeof(MegaGeometry::DrawIndexedIndirectCommand),
            RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer | RHI::ResourceUsage::TransferDst,
            false,
            "MegaGeometry_IndirectDraw");
        RHI::BufferPtr indirectBuffer = m_Device->CreateBuffer(indirectDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(indirectBuffer, indirectDesc, false);
#endif

        // 区間ごとのカウンタ（atomic counter用 SSBO。DrawIndexedIndirectCount のカウントバッファも兼ねる）
        RHI::BufferDesc countDesc(
            static_cast<uint64_t>(newCounterCapacity) * sizeof(uint32_t),
            RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer | RHI::ResourceUsage::TransferDst,
            false,
            "MegaGeometry_DrawCount");
        RHI::BufferPtr countBuffer = m_Device->CreateBuffer(countDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(countBuffer, countDesc, false);
#endif

        // コマンドごとの描画情報（インスタンスの番号・payload）。カリングが書き、頂点シェーダーが読む
        RHI::BufferDesc drawInfoDesc(
            static_cast<uint64_t>(newCommandCapacity) * 2u * sizeof(uint32_t),
            RHI::ResourceUsage::StorageBuffer,
            false,
            "MegaGeometry_DrawInfo");
        RHI::BufferPtr drawInfoBuffer = m_Device->CreateBuffer(drawInfoDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(drawInfoBuffer, drawInfoDesc, false);
#endif

        // 描画情報と同じ添字で、頂点の拡張の位置を 1 語ずつ書く。
        RHI::BufferDesc drawExtraDesc(
            static_cast<uint64_t>(newCommandCapacity) * sizeof(uint32_t),
            RHI::ResourceUsage::StorageBuffer,
            false,
            "MegaGeometry_DrawExtra");
        RHI::BufferPtr drawExtraBuffer = m_Device->CreateBuffer(drawExtraDesc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(drawExtraBuffer, drawExtraDesc, false);
#endif

        if (!indirectBuffer || !countBuffer || !drawInfoBuffer || !drawExtraBuffer)
        {
            return false;
        }

        // 古いバッファは、直前のフレームのGPUがまだ使っているかもしれないので、しばらく保持してから破棄する
        if (m_IndirectDrawBuffer || m_DrawCountBuffer || m_DrawInfoBuffer || m_DrawExtraBuffer)
        {
            ++m_DescriptorBufferRevision;
        }
        for (RHI::BufferPtr *old : {&m_IndirectDrawBuffer, &m_DrawCountBuffer, &m_DrawInfoBuffer, &m_DrawExtraBuffer})
        {
            if (*old)
            {
                m_RetiredBuffers.push_back(RetiredBuffer{*old, m_RenderFrameCount});
            }
        }
        m_IndirectDrawBuffer = indirectBuffer;
        m_DrawCountBuffer = countBuffer;
        m_DrawInfoBuffer = drawInfoBuffer;
        m_DrawExtraBuffer = drawExtraBuffer;
        m_CommandCapacity = newCommandCapacity;
        m_CounterCapacity = newCounterCapacity;
        NORVES_LOG_INFO("MegaGeometryPass",
                        "VRAM_LEDGER mega_batch mb=%.2f command_capacity=%u counter_capacity=%u",
                        static_cast<double>(indirectDesc.Size + countDesc.Size + drawInfoDesc.Size + drawExtraDesc.Size) / (1024.0 * 1024.0),
                        newCommandCapacity,
                        newCounterCapacity);
        return true;
    }

    void MegaGeometryPass::ApplyCullOcclusion(MegaGeometry::CullUniformData& uniform, uint32_t cullPass,
                                              const CullOcclusionInputs& inputs)
    {
        // 遮蔽の判定（2パス目だけ）。HZB の元の深度の解像度を渡す（HZB のミップ0 はその半分）
        if (cullPass == CULL_PASS_SECOND && inputs.bCurrentHiZ)
        {
            uniform.HiZWidth = inputs.DepthWidth;
            uniform.HiZHeight = inputs.DepthHeight;
            uniform.HiZMipCount = inputs.CurrentHiZMipCount;
            uniform.bHiZEnabled = 1;
        }
        // 前のフレームの HZB（1 パス目は隠れたものを回す判定、2 パス目は 1 パス目が描いたかの判定し直し）。
        // 寸法は契約で今の深度と同じことを確かめてある
        if (cullPass != CULL_PASS_SINGLE && inputs.bPrevHiZ)
        {
            uniform.HiZWidth = inputs.DepthWidth;
            uniform.HiZHeight = inputs.DepthHeight;
            uniform.PrevHiZMipCount = inputs.PrevHiZMipCount;
            uniform.bPrevHiZEnabled = 1;
            Math::MatrixUtils::TransposeToShaderData(inputs.PrevViewProjection, uniform.PrevViewProjection);
        }
    }

    bool MegaGeometryPass::CanUsePreviousHiZ(MegaPrevHiZStatus status, bool bPreviousHiZBuilt)
    {
        return status == MegaPrevHiZStatus::Ready && bPreviousHiZBuilt;
    }

    RHI::DescriptorSetDesc MegaGeometryPass::BuildCullDescriptorSetDesc()
    {
        RHI::DescriptorSetDesc desc;
        auto addBinding = [&desc](uint32_t binding, RHI::ResourceBindType type) -> void
        {
            RHI::DescriptorBinding descriptorBinding;
            descriptorBinding.binding = binding;
            descriptorBinding.type = type;
            descriptorBinding.stages = RHI::ShaderStage::Compute;
            desc.bindings.push_back(descriptorBinding);
        };
        addBinding(CullUniformBinding, RHI::ResourceBindType::ConstantBuffer);          // カリング用ユニフォーム
        addBinding(CullInstanceTableBinding, RHI::ResourceBindType::StructuredBuffer);  // インスタンスの表
        addBinding(CullIndirectDrawBinding, RHI::ResourceBindType::RWBuffer);           // IndirectDrawコマンド
        addBinding(CullDrawCountBinding, RHI::ResourceBindType::RWBuffer);              // 区間ごとのカウンタ
        addBinding(CullHiZBinding, RHI::ResourceBindType::CombinedImageSampler);        // Hi-Z
        addBinding(CullStatsBinding, RHI::ResourceBindType::RWBuffer);                  // 統計
        addBinding(CullSectionBinding, RHI::ResourceBindType::StructuredBuffer);        // 区間の表
        addBinding(CullDrawInfoBinding, RHI::ResourceBindType::RWBuffer);               // 描画情報
        addBinding(CullDrawExtraBinding, RHI::ResourceBindType::RWBuffer);              // 拡張の位置
        addBinding(BvhQueueBinding, RHI::ResourceBindType::RWBuffer);                   // BVH のたどりの列
        addBinding(BvhCounterBinding, RHI::ResourceBindType::RWBuffer);                 // BVH のたどりのカウンタ
        addBinding(CullPageTableBinding, RHI::ResourceBindType::RWBuffer);              // ページの表（常駐 + 要求の印）
        addBinding(CullPageRequestBinding, RHI::ResourceBindType::RWBuffer);            // ページの要求の列
        addBinding(CullSwRasterBinding, RHI::ResourceBindType::RWBuffer);               // ソフトウェアラスタの一覧と間接 dispatch の引数
        addBinding(BvhPass2Binding, RHI::ResourceBindType::RWBuffer);                   // BVH のたどりの 2 パス目へ回す列と間接 dispatch の引数
        addBinding(RangeBoundsBinding, RHI::ResourceBindType::StructuredBuffer);        // 範囲の境界（インスタンスの判定の範囲の段）
        addBinding(MegaMeshTableBindingIndex, RHI::ResourceBindType::StructuredBuffer); // メッシュの表
        addBinding(VisibleListBinding, RHI::ResourceBindType::RWBuffer);                // 可視クラスタの全体の列
        addBinding(BinCounterBinding, RHI::ResourceBindType::RWBuffer);                 // binning の数え・接頭和・照合の引数
        addBinding(BinCheckMarkBinding, RHI::ResourceBindType::RWBuffer);               // 照合の印（開発ビルドの照合だけが使う）
        addBinding(PrevHiZBinding, RHI::ResourceBindType::CombinedImageSampler);        // 前のフレームの HZB（前の HZB を使うフレームの両パスが読む）
        return desc;
    }

    RHI::DescriptorSetDesc MegaGeometryPass::BuildDrawDescriptorSetDesc() const
    {
        // GBufferPassと同じ（set=0, binding 0=UBO, 1-6=textures）に、頂点シェーダーが引く
        // インスタンスの表（8）・描画情報（9）・メッシュの表（22）・拡張の位置（29）と地形の材質（10〜21・23）を足した形
        RHI::DescriptorSetDesc desc;
        RHI::DescriptorBinding uboBinding;
        uboBinding.binding = 0;
        uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
        uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
        desc.bindings.push_back(uboBinding);

        for (uint32_t i = 1; i <= 6; ++i)
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = i;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(texBinding);
        }
        // 地形の 2・3 層目のテクスチャ（10-15）
        for (uint32_t index = 0; index < TerrainLayerTextureCount; ++index)
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = TerrainLayerTextureBindingFirst + index;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(texBinding);
        }
        // 地形の地表の分類の地図（16）と遠景の地図（17）
        for (const uint32_t binding : {TerrainSurfaceMaskBindingIndex, TerrainFarMapBindingIndex})
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = binding;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(texBinding);
        }
        // スプラットの層と重みの配列（18〜21）と、並びの UBO（23）
        for (const uint32_t binding : {TERRAIN_SPLAT_MEGA_ALBEDO_BINDING, TERRAIN_SPLAT_MEGA_NORMAL_BINDING,
                                       TERRAIN_SPLAT_MEGA_ARM_BINDING, TERRAIN_SPLAT_MEGA_SPLAT_BINDING})
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = binding;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(texBinding);
        }
        RHI::DescriptorBinding splatParamsBinding;
        splatParamsBinding.binding = TERRAIN_SPLAT_MEGA_PARAMS_BINDING;
        splatParamsBinding.type = RHI::ResourceBindType::ConstantBuffer;
        splatParamsBinding.stages = RHI::ShaderStage::Pixel;
        desc.bindings.push_back(splatParamsBinding);
        RHI::DescriptorBinding environmentBinding;
        environmentBinding.binding = EnvironmentBindingIndex;
        environmentBinding.type = RHI::ResourceBindType::ConstantBuffer;
        environmentBinding.stages = RHI::ShaderStage::Pixel;
        desc.bindings.push_back(environmentBinding);
        RHI::DescriptorBinding emissiveTextureBinding;
        emissiveTextureBinding.binding = EmissiveTextureBindingIndex;
        emissiveTextureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
        emissiveTextureBinding.stages = RHI::ShaderStage::Pixel;
        desc.bindings.push_back(emissiveTextureBinding);
        RHI::DescriptorBinding puddleSurfaceBinding;
        puddleSurfaceBinding.binding = PuddleSurfaceBindingIndex;
        puddleSurfaceBinding.type = RHI::ResourceBindType::ConstantBuffer;
        puddleSurfaceBinding.stages = RHI::ShaderStage::Pixel;
        desc.bindings.push_back(puddleSurfaceBinding);
        for (const uint32_t binding : {OverheadHeightMapBindingIndex, PuddleFieldBindingIndex})
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = binding;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(texBinding);
        }
        if (UsesVirtualTextureFeedbackBinding(m_Device))
        {
            AddVirtualTextureFeedbackBinding(desc, VirtualTextureFeedbackBindingIndex);
        }

        for (uint32_t binding : {8u, 9u, MegaMeshTableBindingIndex, DrawExtraBindingIndex})
        {
            RHI::DescriptorBinding bufferBinding;
            bufferBinding.binding = binding;
            bufferBinding.type = RHI::ResourceBindType::StructuredBuffer;
            bufferBinding.stages = RHI::ShaderStage::Vertex;
            desc.bindings.push_back(bufferBinding);
        }
        return desc;
    }

    RHI::DescriptorSetDesc MegaGeometryPass::BuildSceneScatterDescriptorSetDesc()
    {
        RHI::DescriptorSetDesc desc;
        auto addBinding = [&desc](uint32_t binding, RHI::ResourceBindType type) -> void
        {
            RHI::DescriptorBinding descriptorBinding;
            descriptorBinding.binding = binding;
            descriptorBinding.type = type;
            descriptorBinding.stages = RHI::ShaderStage::Compute;
            desc.bindings.push_back(descriptorBinding);
        };
        addBinding(0, RHI::ResourceBindType::StructuredBuffer); // 記録の列（staging）
        addBinding(1, RHI::ResourceBindType::RWBuffer);         // 席の表
        addBinding(2, RHI::ResourceBindType::RWBuffer);         // 描く順の表
        addBinding(3, RHI::ResourceBindType::RWBuffer);         // 影の表
        addBinding(4, RHI::ResourceBindType::RWBuffer);         // メッシュの表
        addBinding(5, RHI::ResourceBindType::RWBuffer);         // 範囲の境界
        return desc;
    }

    bool MegaGeometryPass::EnsureResidentTable(RHI::BufferPtr &buffer, uint32_t &capacity, uint32_t required,
                                               uint32_t minimumCapacity, uint64_t elementBytes, const char *debugName,
                                               RHI::ICommandList *commandList, bool &bOutGrown, bool &bOutCopied)
    {
        bOutGrown = false;
        bOutCopied = false;
        if (!m_Device)
        {
            return false;
        }
        if (buffer && required <= capacity)
        {
            return true;
        }

        const uint32_t newCapacity = std::max(minimumCapacity, NextPowerOfTwo(std::max(required, 1u)));
        // コピーの元と先になる（広げるときに古い表の中身を写す。開発ビルドの検査が読み戻す）
        RHI::BufferDesc desc(static_cast<uint64_t>(newCapacity) * elementBytes,
                             RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferSrc |
                                 RHI::ResourceUsage::TransferDst,
                             false,
                             debugName);
        RHI::BufferPtr newBuffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
        NoteGpuSceneBuffer(newBuffer, desc, false);
#endif
        if (!newBuffer)
        {
            return false;
        }
        uint64_t copiedBytes = 0;
        if (buffer)
        {
            // 古い表の中身を新しい表の先頭へ写す。古い表はどの更新の後も読み取りの状態にあり、前のフレームの散在書き込みは
            // 同じキューの前の記録なので、バリアで前の読み手・書き手の後に並ぶ。写した行は送り直さずに済む
            copiedBytes = std::min(buffer->GetSize(), desc.Size);
            if (commandList && copiedBytes > 0)
            {
                commandList->BufferBarrier(buffer, RHI::ResourceState::GenericRead, RHI::ResourceState::CopySource);
                commandList->CopyBuffer(buffer, newBuffer, copiedBytes, 0, 0);
                commandList->BufferBarrier(newBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::GenericRead);
                bOutCopied = true;
            }
            else
            {
                copiedBytes = 0;
            }
            // 古い表は、前のフレームの GPU がまだ読んでいるかもしれない（このフレームのコピーも読む）ので、しばらく保持してから破棄する
            m_RetiredBuffers.push_back(RetiredBuffer{buffer, m_RenderFrameCount});
            ++m_DescriptorBufferRevision;
        }
        buffer = newBuffer;
        capacity = newCapacity;
        bOutGrown = true;
        NORVES_LOG_INFO("MegaGeometryPass",
                        "VRAM_LEDGER %s mb=%.2f capacity=%u copied_bytes=%llu",
                        debugName,
                        static_cast<double>(desc.Size) / (1024.0 * 1024.0),
                        newCapacity,
                        static_cast<unsigned long long>(copiedBytes));
        return true;
    }

    void MegaGeometryPass::AssignSceneTableSlots()
    {
        m_bSceneSlotsDirty = false;
        m_bSceneSlotsPatchable = true;
        // 席の表の番号が変わるので、次の表は全部を作る
        m_bSceneTablesValid = false;
        // 0 番は空行専用。行の席と表の席を同じ番号にして、出し入れでも予約を保つ。
        uint32_t slotLimit = 1;
        for (const MegaMeshInstance &instance : m_Instances)
        {
            slotLimit = std::max(slotLimit, instance.SceneSlot + 1u);
        }
        m_SceneSlotSeen.assign(slotLimit, static_cast<uint8_t>(0));
        uint32_t nextLocalSlot = slotLimit;
        for (MegaMeshInstance &instance : m_Instances)
        {
            if (instance.SceneSlot != 0 && m_SceneSlotSeen[instance.SceneSlot] == 0u)
            {
                m_SceneSlotSeen[instance.SceneSlot] = 1u;
                instance.TableSlot = instance.SceneSlot;
            }
            else
            {
                m_bSceneSlotsPatchable = false;
                instance.TableSlot = nextLocalSlot++;
            }
        }
    }

    bool MegaGeometryPass::UpdateResidentSceneTables(FrameSlot &slot, const SceneTables &tables,
                                                     RHI::ICommandList *commandList, uint64_t pageTableBytes)
    {
        NORVES_PROFILE_SCOPE("MegaGeometryPass.UpdateResidentSceneTables");
        // 更新を完了できなかったら、写しを GPU の表に書いたものと見なさず、次の更新で送り直す
        const auto invalidateCopies = [this]() -> void
        {
            for (uint8_t &state : m_SlotRowStates)
            {
                if (state == 1u)
                {
                    state = 2u;
                }
            }
            m_bSceneRowsAllDirty = true;
            m_EntryCopyCount = 0;
            m_ShadowRowCopyCount = 0;
            m_bSceneUploadAllRows = true;
            m_bSceneUploadCopiesAreSceneTables = false;
            m_bMeshCopiesValid = false;
        };
        if (&tables != &m_SceneTables)
        {
            m_bSceneUploadAllRows = true;
        }
        if (!m_Device || !commandList || !m_SceneScatterPipeline)
        {
            invalidateCopies();
            return false;
        }

        // この組を前に使った記録の GPU の仕事は終わっている。そのときの読み戻しを照合し、そのときのメッシュの区画の持ち主を
        // このフレームの記録が読むメッシュの持ち主に替える（替えた古い持ち主の区画は、GpuRetireQueue を通って空きへ戻る）
        ResolveSceneTableCheck(slot);
        slot.MeshRegionOwners.assign(tables.MeshOwners.begin(), tables.MeshOwners.end());
        m_bFrameSlotMeshOwnersHeld = m_bFrameSlotMeshOwnersHeld || !slot.MeshRegionOwners.empty();

        ++m_SceneUpdateStamp;
        if (m_SceneUpdateStamp == 0u)
        {
            // 番号が一周したら、古い番号を今の番号と取り違えないよう消し、全行を比べてから 1 に戻す
            m_bSceneUploadAllRows = true;
            std::fill(m_SlotRowChangedStamps.begin(), m_SlotRowChangedStamps.end(), 0u);
            m_SceneUpdateStamp = 1u;
        }
        const uint32_t stamp = m_SceneUpdateStamp;
        const uint32_t entryCount = static_cast<uint32_t>(tables.Entries.size());
        const uint32_t meshCount = static_cast<uint32_t>(tables.Meshes.size());

        // ----------------------------------------
        // 1. 席の表: 確かめる行（Setup が作り直したなら全部、直したなら直した位置）の中身を写しと比べる
        // ----------------------------------------
        // 席の表が無いときは確保前に全席を数える。コピーできずに確保し直す場合も収まる大きさにする
        bool bAllRows = m_bSceneRowsAllDirty || !m_SlotTableBuffer;
        bool bCompareAllRows = m_bSceneUploadAllRows || bAllRows || !m_bSceneUploadCopiesAreSceneTables ||
                               &tables != &m_SceneTables || m_SceneInstanceRows.size() != m_Instances.size();
        Container::VariableArray<uint32_t> compareRows;
        if (!bCompareAllRows)
        {
            // 表で直した行と席を確かめる位置に対応する行を、重複の無い昇順にする
            compareRows.reserve(m_SceneUploadRows.size() + m_SceneDirtyPositions.size());
            for (const uint32_t row : m_SceneUploadRows)
            {
                if (row < entryCount)
                {
                    compareRows.push_back(row);
                }
            }
            for (const uint32_t position : m_SceneDirtyPositions)
            {
                if (position < m_SceneInstanceRows.size())
                {
                    const uint32_t row = m_SceneInstanceRows[position];
                    if (row != NoSceneRow && row < entryCount)
                    {
                        compareRows.push_back(row);
                    }
                }
            }
            std::sort(compareRows.begin(), compareRows.end());
            compareRows.erase(std::unique(compareRows.begin(), compareRows.end()), compareRows.end());
        }
        uint32_t slotLimit = 0;
        if (bAllRows)
        {
            for (const MegaMeshInstance &instance : m_Instances)
            {
                slotLimit = std::max(slotLimit, instance.TableSlot + 1u);
            }
        }
        else
        {
            for (const uint32_t position : m_SceneDirtyPositions)
            {
                if (position < m_Instances.size())
                {
                    slotLimit = std::max(slotLimit, m_Instances[position].TableSlot + 1u);
                }
            }
        }
        // 描く順の行が指す席も収める。差分以外の席は前の更新で既に収まっている
        if (bCompareAllRows)
        {
            for (const GPUMegaEntry &entry : tables.Entries)
            {
                slotLimit = std::max(slotLimit, entry.Slot + 1u);
            }
        }
        else
        {
            for (const uint32_t row : compareRows)
            {
                slotLimit = std::max(slotLimit, tables.Entries[row].Slot + 1u);
            }
        }
        bool bSlotTableGrown = false;
        bool bSlotTableCopied = false;
        if (!EnsureResidentTable(m_SlotTableBuffer, m_SlotTableCapacity, slotLimit, 1024u, sizeof(GPUMegaSlotRow),
                                 "MegaGeometry_SlotTable", commandList, bSlotTableGrown, bSlotTableCopied))
        {
            invalidateCopies();
            return false;
        }
        bool bCopiedAnyTable = bSlotTableCopied;
        if (bSlotTableGrown)
        {
            if (!bSlotTableCopied)
            {
                // 新しい席の表は中身を持たない。覚えている行は送り直すが、中身は変わっていない（描く順の表は組み直さない）
                for (uint8_t &state : m_SlotRowStates)
                {
                    if (state == 1u)
                    {
                        state = 2u;
                    }
                }
                bAllRows = true;
                bCompareAllRows = true;
                m_bSceneUploadAllRows = true;
            }
            // コピーしたときは、古い表にあった行は新しい表の同じ位置にあるので、写しの状態をそのまま引き継ぐ
            m_SlotRowCopies.resize(m_SlotTableCapacity);
            m_SlotRowStates.resize(m_SlotTableCapacity, 0u);
            m_SlotRowChangedStamps.resize(m_SlotTableCapacity, 0u);
        }

        Container::VariableArray<uint32_t> rowSlots;
        const auto checkRow = [&](const MegaMeshInstance &instance) -> void
        {
            const uint32_t tableSlot = instance.TableSlot;
            GPUMegaSlotRow row{};
            std::memcpy(row.WorldMatrix, instance.WorldMatrix, sizeof(row.WorldMatrix));
            std::memcpy(row.PreviousWorldMatrix, instance.PreviousWorldMatrix, sizeof(row.PreviousWorldMatrix));
            row.Tint = instance.Tint;
            row.VariationSeed = instance.VariationSeed;
            uint8_t &state = m_SlotRowStates[tableSlot];
            GPUMegaSlotRow &copy = m_SlotRowCopies[tableSlot];
            const bool bSame = state != 0u && std::memcmp(&copy, &row, sizeof(GPUMegaSlotRow)) == 0;
            if (bSame && state == 1u)
            {
                return;
            }
            if (!bSame)
            {
                copy = row;
                m_SlotRowChangedStamps[tableSlot] = stamp;
            }
            state = 1u;
            rowSlots.push_back(tableSlot);
        };
        if (bAllRows)
        {
            for (const MegaMeshInstance &instance : m_Instances)
            {
                checkRow(instance);
            }
        }
        else
        {
            for (const uint32_t position : m_SceneDirtyPositions)
            {
                if (position < m_Instances.size())
                {
                    checkRow(m_Instances[position]);
                }
            }
        }
        if (tables.bHasEmptyMesh)
        {
            // 空行の席も通常の写しと転送に載せる。変換は固定なので、初期化か再確保のときだけ送る。
            MegaMeshInstance emptyInstance{};
            emptyInstance.TableSlot = tables.EmptySlot;
            emptyInstance.WorldMatrix[0] = emptyInstance.WorldMatrix[5] =
                emptyInstance.WorldMatrix[10] = emptyInstance.WorldMatrix[15] = 1.0f;
            std::memcpy(emptyInstance.PreviousWorldMatrix, emptyInstance.WorldMatrix, sizeof(emptyInstance.WorldMatrix));
            checkRow(emptyInstance);
        }
        m_bSceneRowsAllDirty = false;
        m_SceneDirtyPositions.clear();

        // ----------------------------------------
        // 2. 描く順の表・影の表: 並びの出所が変わった行と、席の行の中身が変わった行
        // ----------------------------------------
        bool bInstanceTableGrown = false;
        bool bInstanceTableCopied = false;
        if (!EnsureResidentTable(m_InstanceTableBuffer, m_InstanceTableCapacity, entryCount, 256u,
                                 sizeof(GPUMegaInstance), "MegaGeometry_InstanceTable", commandList, bInstanceTableGrown,
                                 bInstanceTableCopied))
        {
            invalidateCopies();
            return false;
        }
        uint32_t shadowCapacity = (m_ShadowTableBuffer && !bInstanceTableGrown) ? m_InstanceTableCapacity : 0u;
        bool bShadowTableGrown = false;
        bool bShadowTableCopied = false;
        if (!EnsureResidentTable(m_ShadowTableBuffer, shadowCapacity, m_InstanceTableCapacity, m_InstanceTableCapacity,
                                 sizeof(MegaGeometryShadowInstance), "MegaGeometry_ShadowInstanceTable", commandList,
                                 bShadowTableGrown, bShadowTableCopied))
        {
            invalidateCopies();
            return false;
        }
        bCopiedAnyTable = bCopiedAnyTable || bInstanceTableCopied || bShadowTableCopied;
        // コピーしたときは、古い表の行が新しい表の同じ位置にあるので、写しの行数を引き継ぐ
        if (bInstanceTableGrown)
        {
            if (!bInstanceTableCopied)
            {
                m_EntryCopyCount = 0;
                m_bSceneUploadAllRows = true;
                bCompareAllRows = true;
            }
            m_EntryCopies.resize(m_InstanceTableCapacity);
        }
        if (bShadowTableGrown)
        {
            if (!bShadowTableCopied)
            {
                m_ShadowRowCopyCount = 0;
                m_bSceneUploadAllRows = true;
                bCompareAllRows = true;
            }
            m_ShadowRowCopies.resize(m_InstanceTableCapacity);
        }

        Container::VariableArray<uint32_t> entryIndices;
        Container::VariableArray<uint32_t> shadowIndices;
        const auto compareRow = [&](uint32_t index) -> void
        {
            const GPUMegaEntry &entry = tables.Entries[index];
            GPUMegaEntry &entryCopy = m_EntryCopies[index];
            const bool bSameEntry = index < m_EntryCopyCount && entryCopy.Slot == entry.Slot &&
                                    entryCopy.MeshIndex == entry.MeshIndex && entryCopy.FirstGroup == entry.FirstGroup;
            if (!bSameEntry || m_SlotRowChangedStamps[entry.Slot] == stamp)
            {
                entryCopy = entry;
                entryIndices.push_back(index);
            }

            const MegaGeometryShadowInstance &shadow = tables.ShadowInstances[index];
            MegaGeometryShadowInstance &shadowCopy = m_ShadowRowCopies[index];
            if (index >= m_ShadowRowCopyCount ||
                std::memcmp(&shadowCopy, &shadow, sizeof(MegaGeometryShadowInstance)) != 0)
            {
                shadowCopy = shadow;
                shadowIndices.push_back(index);
            }
        };
        if (bCompareAllRows)
        {
            for (uint32_t index = 0; index < entryCount; ++index)
            {
                compareRow(index);
            }
        }
        else
        {
            for (const uint32_t index : compareRows)
            {
                compareRow(index);
            }
        }
        m_EntryCopyCount = entryCount;
        m_ShadowRowCopyCount = entryCount;

        // ----------------------------------------
        // 3. メッシュの表: 中身が変わったら全部を書く（メッシュの数は少ない）
        // ----------------------------------------
        bool bMeshTableGrown = false;
        bool bMeshTableCopied = false;
        if (!EnsureResidentTable(m_MeshTableBuffer, m_MeshTableCapacity, meshCount, 16u, sizeof(GPUMegaMesh),
                                 "MegaGeometry_MeshTable", commandList, bMeshTableGrown, bMeshTableCopied))
        {
            invalidateCopies();
            return false;
        }
        bCopiedAnyTable = bCopiedAnyTable || bMeshTableCopied;
        const bool bMeshesChanged = (bMeshTableGrown && !bMeshTableCopied) || !m_bMeshCopiesValid || m_MeshCopies.size() != tables.Meshes.size() ||
                                    (meshCount > 0 &&
                                     std::memcmp(m_MeshCopies.data(), tables.Meshes.data(), meshCount * sizeof(GPUMegaMesh)) != 0);
        const uint32_t meshRecords = bMeshesChanged ? meshCount : 0u;
        if (bMeshesChanged)
        {
            m_MeshCopies.assign(tables.Meshes.begin(), tables.Meshes.end());
            m_bMeshCopiesValid = true;
        }

        // ----------------------------------------
        // 3b. 範囲の境界: 描く順の行が変わった範囲だけを作り直す（メッシュの表が変わったら、境界の球が変わりうるので全部）
        // ----------------------------------------
        const uint32_t rangeCount = (entryCount + BvhRangeSeats - 1u) / BvhRangeSeats;
        bool bRangeTableGrown = false;
        bool bRangeTableCopied = false;
        if (!EnsureResidentTable(m_RangeBoundsBuffer, m_RangeBoundsCapacity, rangeCount, 16u, RangeBoundsBytes,
                                 "MegaGeometry_RangeBounds", commandList, bRangeTableGrown, bRangeTableCopied))
        {
            invalidateCopies();
            return false;
        }
        Container::VariableArray<uint32_t> dirtyRanges;
        if ((bRangeTableGrown && !bRangeTableCopied) || meshRecords > 0)
        {
            dirtyRanges.reserve(rangeCount);
            for (uint32_t range = 0; range < rangeCount; ++range)
            {
                dirtyRanges.push_back(range);
            }
        }
        else
        {
            // entryIndices は昇順なので、同じ範囲は続けて並ぶ
            for (const uint32_t index : entryIndices)
            {
                const uint32_t range = index / BvhRangeSeats;
                if (dirtyRanges.empty() || dirtyRanges.back() != range)
                {
                    dirtyRanges.push_back(range);
                }
            }
            // 行が減ったら、末尾の範囲から消えた行の境界を外す（行の中身が変わっていなくても作り直す）
            if (entryCount > 0 && entryCount < m_RangeBoundsRowCount)
            {
                const uint32_t lastRange = (entryCount - 1u) / BvhRangeSeats;
                if (dirtyRanges.empty() || dirtyRanges.back() != lastRange)
                {
                    dirtyRanges.push_back(lastRange);
                }
            }
        }
        m_RangeBoundsRowCount = entryCount;

        // ----------------------------------------
        // 4. 記録の列を staging へ書き、散在書き込みを記録する（書くものが無ければ何もしない）
        // ----------------------------------------
        constexpr uint32_t HeaderWords = 4u;
        constexpr uint32_t RowRecordWords = 4u + 36u;    // 席の番号の uvec4 + 席の行（144 B）
        constexpr uint32_t EntryRecordWords = 8u;        // 2 語の uvec4
        constexpr uint32_t ShadowRecordWords = 4u + 12u; // 描く順の番号の uvec4 + 影の表の行（48 B）
        constexpr uint32_t MeshRecordWords = 4u + 20u;   // メッシュの表の番号の uvec4 + メッシュの表の行（80 B）
        constexpr uint32_t RegionAlignWords = 64u;       // 区画の先頭を 256 B にそろえる（storage のオフセットの整列）
        static_assert(sizeof(GPUMegaSlotRow) == 36u * sizeof(uint32_t));
        static_assert(sizeof(MegaGeometryShadowInstance) == 12u * sizeof(uint32_t));
        static_assert(sizeof(GPUMegaMesh) == 20u * sizeof(uint32_t));

        const uint32_t rowCount = static_cast<uint32_t>(rowSlots.size());
        const uint32_t entryRecords = static_cast<uint32_t>(entryIndices.size());
        const uint32_t shadowRecords = static_cast<uint32_t>(shadowIndices.size());
        const uint64_t rowRegionWords = rowCount > 0 ? HeaderWords + static_cast<uint64_t>(rowCount) * RowRecordWords : 0u;
        const uint64_t tableRecords = static_cast<uint64_t>(entryRecords) + shadowRecords + meshRecords;
        const uint64_t tableRegionWords =
            tableRecords > 0 ? HeaderWords + static_cast<uint64_t>(entryRecords) * EntryRecordWords +
                                   static_cast<uint64_t>(shadowRecords) * ShadowRecordWords +
                                   static_cast<uint64_t>(meshRecords) * MeshRecordWords
                             : 0u;
        const uint64_t tableRegionOffsetWords = (rowRegionWords + RegionAlignWords - 1u) / RegionAlignWords * RegionAlignWords;
        // 段 2 の記録: 作り直す範囲の番号を 1 語ずつ（uvec4 に 4 つ詰める）
        const uint32_t rangeRecords = static_cast<uint32_t>(dirtyRanges.size());
        const uint64_t rangeRegionWords =
            rangeRecords > 0 ? HeaderWords + (static_cast<uint64_t>(rangeRecords) + 3u) / 4u * 4u : 0u;
        const uint64_t rangeRegionOffsetWords =
            (tableRegionOffsetWords + tableRegionWords + RegionAlignWords - 1u) / RegionAlignWords * RegionAlignWords;
        // 段 3 の区画: ヘッダだけ（メッシュの表を書き直したときに、全メッシュの締まった球の半径を広げる。メッシュの表の番号は
        // ワークグループの通し番号）
        const uint64_t boundsRegionWords = meshRecords > 0 ? HeaderWords : 0u;
        const uint64_t boundsRegionOffsetWords =
            (rangeRegionOffsetWords + rangeRegionWords + RegionAlignWords - 1u) / RegionAlignWords * RegionAlignWords;
        const uint64_t uploadBytes = (rowRegionWords + tableRegionWords + rangeRegionWords + boundsRegionWords) * sizeof(uint32_t);
        if (bCopiedAnyTable)
        {
            ++m_SceneUploadStats.Grows;
        }
        if (rowRegionWords == 0 && tableRegionWords == 0 && rangeRegionWords == 0)
        {
            if (bCopiedAnyTable)
            {
                RecordSceneTableCheck(slot, commandList, entryCount, meshCount);
            }
            m_SceneUploadRows.clear();
            m_bSceneUploadAllRows = false;
            m_bSceneUploadCopiesAreSceneTables = &tables == &m_SceneTables;
            NoteSceneUpload(pageTableBytes, 0u, 0u, 0u, 0u, pageTableBytes, tables);
            return true;
        }

        const uint64_t totalWords = boundsRegionWords > 0  ? boundsRegionOffsetWords + boundsRegionWords
                                    : rangeRegionWords > 0 ? rangeRegionOffsetWords + rangeRegionWords
                                                           : tableRegionOffsetWords + tableRegionWords;
        if (totalWords * sizeof(uint32_t) > 0xFFFFFFFFull)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_SCENE_UPLOAD_TOO_LARGE bytes=%llu",
                             static_cast<unsigned long long>(totalWords * sizeof(uint32_t)));
            invalidateCopies();
            return false;
        }
        m_SceneScatterWords.assign(static_cast<size_t>(totalWords), 0u);
        uint32_t *words = m_SceneScatterWords.data();
        if (rowRegionWords > 0)
        {
            words[0] = rowCount;
            words[1] = 0u; // 段 0
            uint32_t *record = words + HeaderWords;
            for (const uint32_t tableSlot : rowSlots)
            {
                record[0] = tableSlot;
                std::memcpy(record + 4u, &m_SlotRowCopies[tableSlot], sizeof(GPUMegaSlotRow));
                record += RowRecordWords;
            }
        }
        if (tableRegionWords > 0)
        {
            uint32_t *region = words + tableRegionOffsetWords;
            region[0] = entryRecords;
            region[1] = 1u; // 段 1
            region[2] = shadowRecords;
            region[3] = meshRecords;
            uint32_t *record = region + HeaderWords;
            for (const uint32_t index : entryIndices)
            {
                const GPUMegaEntry &entry = tables.Entries[index];
                record[0] = index;
                record[1] = entry.Slot;
                record[2] = entry.MeshIndex;
                record[3] = entry.FirstGroup;
                record[4] = 0u; // 予約
                record += EntryRecordWords;
            }
            for (const uint32_t index : shadowIndices)
            {
                record[0] = index;
                std::memcpy(record + 4u, &tables.ShadowInstances[index], sizeof(MegaGeometryShadowInstance));
                record += ShadowRecordWords;
            }
            for (uint32_t meshIndex = 0; meshIndex < meshRecords; ++meshIndex)
            {
                record[0] = meshIndex;
                std::memcpy(record + 4u, &tables.Meshes[meshIndex], sizeof(GPUMegaMesh));
                record += MeshRecordWords;
            }
        }
        if (rangeRegionWords > 0)
        {
            uint32_t *region = words + rangeRegionOffsetWords;
            region[0] = rangeRecords;
            region[1] = 2u; // 段 2
            region[2] = entryCount;
            std::memcpy(region + HeaderWords, dirtyRanges.data(), static_cast<size_t>(rangeRecords) * sizeof(uint32_t));
        }
        if (boundsRegionWords > 0)
        {
            uint32_t *region = words + boundsRegionOffsetWords;
            region[0] = meshRecords;
            region[1] = 3u; // 段 3
        }

        // staging はフレームスロットのもの（この組を前に使ったフレームの GPU の仕事は終わっている）
        const uint64_t stagingBytes = totalWords * sizeof(uint32_t);
        if (!slot.SceneStaging || slot.SceneStagingCapacity < stagingBytes)
        {
            // 2 GiB を超える大きさは 2 の冪へ丸めると 32 ビットで溢れるので、そのときは必要な大きさのまま取る
            const uint64_t rounded = stagingBytes <= 0x80000000ull ? NextPowerOfTwo(static_cast<uint32_t>(stagingBytes))
                                                                   : stagingBytes;
            const uint64_t capacity = std::max<uint64_t>(64ull * 1024ull, rounded);
            RHI::BufferDesc desc(capacity, RHI::ResourceUsage::StorageBuffer, true, "MegaGeometry_SceneStaging");
            RHI::FrameResourceProtectedCreationScope protectedCreation;
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(buffer, desc, false);
#endif
            if (!buffer)
            {
                invalidateCopies();
                return false;
            }
            slot.SceneStaging = buffer;
            slot.SceneStagingCapacity = capacity;
        }
        slot.SceneStaging->Update(m_SceneScatterWords.data(), stagingBytes);

        const RHI::DescriptorSetDesc scatterDesc = BuildSceneScatterDescriptorSetDesc();
        for (RHI::DescriptorSetPtr &descriptorSet : slot.SceneScatterDescriptorSet)
        {
            if (!descriptorSet)
            {
                RHI::FrameResourceProtectedCreationScope protectedCreation;
                descriptorSet = m_Device->CreateDescriptorSet(scatterDesc);
                if (!descriptorSet)
                {
                    invalidateCopies();
                    return false;
                }
            }
        }
        const auto bindTables = [this, &slot](const RHI::DescriptorSetPtr &descriptorSet, uint64_t offsetWords,
                                              uint64_t sizeWords, uint32_t index) -> void
        {
            descriptorSet->BindStorageBuffer(0, slot.SceneStaging, static_cast<uint32_t>(offsetWords * sizeof(uint32_t)),
                                             static_cast<uint32_t>(sizeWords * sizeof(uint32_t)));
            descriptorSet->BindStorageBuffer(1, m_SlotTableBuffer, 0, static_cast<uint32_t>(m_SlotTableBuffer->GetSize()));
            descriptorSet->BindStorageBuffer(2, m_InstanceTableBuffer, 0,
                                             static_cast<uint32_t>(m_InstanceTableBuffer->GetSize()));
            descriptorSet->BindStorageBuffer(3, m_ShadowTableBuffer, 0, static_cast<uint32_t>(m_ShadowTableBuffer->GetSize()));
            descriptorSet->BindStorageBuffer(4, m_MeshTableBuffer, 0, static_cast<uint32_t>(m_MeshTableBuffer->GetSize()));
            descriptorSet->BindStorageBuffer(5, m_RangeBoundsBuffer, 0, static_cast<uint32_t>(m_RangeBoundsBuffer->GetSize()));
            descriptorSet->Update();
            slot.SceneScatterBufferRevision[index] = m_DescriptorBufferRevision;
        };
        const auto dispatchRecords = [commandList](uint64_t records) -> void
        {
            const uint64_t groups = (records + 63u) / 64u;
            const uint32_t dispatchX = static_cast<uint32_t>(std::min<uint64_t>(groups, 65535u));
            const uint32_t dispatchY = static_cast<uint32_t>((groups + dispatchX - 1u) / dispatchX);
            commandList->Dispatch(dispatchX, dispatchY, 1);
        };

        // 前のフレームの読み手（カリング・頂点・解決・VSM）が読み終えてから書き、書き終えてから読ませる。
        // 同じキューの記録の順なので、パイプラインのバリアで足りる
        const RHI::BufferPtr residentTables[] = {m_SlotTableBuffer, m_InstanceTableBuffer, m_ShadowTableBuffer, m_MeshTableBuffer,
                                                 m_RangeBoundsBuffer};
        for (const RHI::BufferPtr &table : residentTables)
        {
            commandList->BufferBarrier(table, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
        }
        commandList->SetPipeline(m_SceneScatterPipeline);
        if (rowRegionWords > 0)
        {
            bindTables(slot.SceneScatterDescriptorSet[0], 0u, rowRegionWords, 0u);
            commandList->SetDescriptorSet(slot.SceneScatterDescriptorSet[0], 0);
            dispatchRecords(rowCount);
            // 段 1 が席の表から描く順の表を組むので、段 0 の書き込みを見せる
            commandList->BufferBarrier(m_SlotTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
        }
        if (tableRegionWords > 0)
        {
            bindTables(slot.SceneScatterDescriptorSet[1], tableRegionOffsetWords, tableRegionWords, 1u);
            commandList->SetDescriptorSet(slot.SceneScatterDescriptorSet[1], 0);
            dispatchRecords(tableRecords);
        }
        if (boundsRegionWords > 0)
        {
            // 段 3 が段 1 の写したメッシュの行（クラスタ配列のアドレス・ホストの球）を読んで半径を広げるので、段 1 の書き込みを見せる。
            // 段 2 はこの後のバリアの後に、広げた半径を読む
            commandList->BufferBarrier(m_MeshTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
            bindTables(slot.SceneScatterDescriptorSet[3], boundsRegionOffsetWords, boundsRegionWords, 3u);
            commandList->SetDescriptorSet(slot.SceneScatterDescriptorSet[3], 0);
            // 1 ワークグループ（64 スレッド）= 1 メッシュ
            dispatchRecords(static_cast<uint64_t>(meshRecords) * 64u);
        }
        if (rangeRegionWords > 0)
        {
            // 段 2 が段 1 の書いた描く順の表とメッシュの表から範囲の境界を作るので、段 1 の書き込みを見せる
            commandList->BufferBarrier(m_InstanceTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
            commandList->BufferBarrier(m_MeshTableBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
            bindTables(slot.SceneScatterDescriptorSet[2], rangeRegionOffsetWords, rangeRegionWords, 2u);
            commandList->SetDescriptorSet(slot.SceneScatterDescriptorSet[2], 0);
            // 1 ワークグループ = 1 範囲
            dispatchRecords(static_cast<uint64_t>(rangeRecords) * BvhRangeSeats);
        }
        for (const RHI::BufferPtr &table : residentTables)
        {
            commandList->BufferBarrier(table, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::GenericRead);
        }
        if (bCopiedAnyTable)
        {
            RecordSceneTableCheck(slot, commandList, entryCount, meshCount);
        }

        m_SceneUploadRows.clear();
        m_bSceneUploadAllRows = false;
        m_bSceneUploadCopiesAreSceneTables = &tables == &m_SceneTables;
        NoteSceneUpload(uploadBytes + pageTableBytes, rowCount, entryRecords, shadowRecords, meshRecords, pageTableBytes, tables);
        return true;
    }

    void MegaGeometryPass::NoteSceneUpload(uint64_t bytes, uint32_t rows, uint32_t entries, uint32_t shadows,
                                           uint32_t meshes, uint64_t pageTableBytes, const SceneTables &tables)
    {
        SceneUploadStats &stats = m_SceneUploadStats;
        ++stats.Updates;
        if (bytes == 0)
        {
            ++stats.ZeroUpdates;
        }
        stats.WindowBytes += bytes;
        if (stats.bLoggedOnce && stats.Updates < 120u)
        {
            return;
        }

#if NORVES_BUILD_DEVELOPMENT
        // 変わった席の数え漏れの検査: 差分を書いた直後なので、全インスタンスの席の行の写しが m_Instances と一致し、
        // GPU の表にある（状態 1）こと。Setup が直した位置を記録し損ねると、ここで食い違う
        uint32_t mismatches = 0;
        for (const MegaMeshInstance &instance : m_Instances)
        {
            const uint32_t tableSlot = instance.TableSlot;
            if (tableSlot >= m_SlotRowStates.size() || m_SlotRowStates[tableSlot] != 1u ||
                std::memcmp(m_SlotRowCopies[tableSlot].WorldMatrix, instance.WorldMatrix, sizeof(instance.WorldMatrix)) != 0 ||
                std::memcmp(m_SlotRowCopies[tableSlot].PreviousWorldMatrix, instance.PreviousWorldMatrix,
                            sizeof(instance.PreviousWorldMatrix)) != 0 ||
                m_SlotRowCopies[tableSlot].Tint != instance.Tint ||
                m_SlotRowCopies[tableSlot].VariationSeed != instance.VariationSeed)
            {
                ++mismatches;
            }
        }
        if (mismatches > 0)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_SCENE_UPLOAD_MISMATCH mismatch=%u instances=%zu 席の表の写しが"
                                                 "インスタンスと一致しません（変わった席の数え漏れ）",
                             mismatches, m_Instances.size());
        }
        // 表で直した行の数え漏れも、写しが有効なときに全行で確かめる
        if (m_EntryCopyCount == tables.Entries.size() && m_ShadowRowCopyCount == tables.ShadowInstances.size() &&
            m_EntryCopies.size() >= tables.Entries.size() && m_ShadowRowCopies.size() >= tables.ShadowInstances.size())
        {
            uint32_t entryMismatches = 0;
            for (size_t row = 0; row < tables.Entries.size(); ++row)
            {
                const GPUMegaEntry &entry = tables.Entries[row];
                const GPUMegaEntry &copy = m_EntryCopies[row];
                if (copy.Slot != entry.Slot || copy.MeshIndex != entry.MeshIndex || copy.FirstGroup != entry.FirstGroup)
                {
                    ++entryMismatches;
                }
            }
            uint32_t shadowMismatches = 0;
            for (size_t row = 0; row < tables.ShadowInstances.size(); ++row)
            {
                if (std::memcmp(&m_ShadowRowCopies[row], &tables.ShadowInstances[row],
                                sizeof(MegaGeometryShadowInstance)) != 0)
                {
                    ++shadowMismatches;
                }
            }
            if (entryMismatches > 0)
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_SCENE_UPLOAD_MISMATCH table=entries mismatch=%u rows=%zu "
                                                     "描く順の表の写しが表と一致しません（変わった行の数え漏れ）",
                                 entryMismatches, tables.Entries.size());
            }
            if (shadowMismatches > 0)
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "MEGA_SCENE_UPLOAD_MISMATCH table=shadows mismatch=%u rows=%zu "
                                                     "影の表の写しが表と一致しません（変わった行の数え漏れ）",
                                 shadowMismatches, tables.ShadowInstances.size());
            }
            mismatches += entryMismatches + shadowMismatches;
        }
        // 表を広げた後の GPU の表の読み戻しの照合（窓の間に食い違った行）も、数え漏れと同じ食い違いとして数える
        stats.Mismatches = mismatches + stats.GpuMismatches;
#else
        (void)tables;
#endif

        // bytes は、この更新で常駐の表とページの表へ書いたバイト数。インスタンスも常駐も変わらない更新は 0。
        // grows は表を広げて古い表をコピーした更新の数、gpu_checks はその後の読み戻しを照合した数（窓の間）
        NORVES_LOG_INFO("MegaGeometryPass",
                        "MEGA_SCENE_UPLOAD bytes=%llu rows=%u entries=%u shadows=%u meshes=%u page_bytes=%llu "
                        "updates=%u zero_updates=%u window_bytes=%llu slot_capacity=%u instance_capacity=%u "
                        "grows=%u gpu_checks=%u gpu_mismatch=%u mismatch=%u",
                        static_cast<unsigned long long>(bytes),
                        rows,
                        entries,
                        shadows,
                        meshes,
                        static_cast<unsigned long long>(pageTableBytes),
                        stats.Updates,
                        stats.ZeroUpdates,
                        static_cast<unsigned long long>(stats.WindowBytes),
                        m_SlotTableCapacity,
                        m_InstanceTableCapacity,
                        stats.Grows,
                        stats.GpuChecks,
                        stats.GpuMismatches,
                        stats.Mismatches);
        stats.bLoggedOnce = true;
        stats.Updates = 0;
        stats.ZeroUpdates = 0;
        stats.WindowBytes = 0;
        stats.Grows = 0;
        stats.GpuChecks = 0;
        stats.GpuMismatches = 0;
    }

    void MegaGeometryPass::RecordSceneTableCheck(FrameSlot &slot, RHI::ICommandList *commandList, uint32_t entryCount,
                                                 uint32_t meshCount)
    {
#if NORVES_BUILD_DEVELOPMENT
        // 表ごとに先頭のこの行数までを見る（席が非常に多いシーンで、読み戻しと写しが大きくなりすぎないように）
        constexpr uint32_t SceneCheckMaxRows = 16384u;
        if (!m_Device || !commandList || !m_SlotTableBuffer || !m_InstanceTableBuffer || !m_ShadowTableBuffer ||
            !m_MeshTableBuffer)
        {
            return;
        }
        const uint32_t slotRows = std::min(m_SlotTableCapacity, SceneCheckMaxRows);
        const uint32_t entryRows = std::min(entryCount, SceneCheckMaxRows);
        const uint32_t meshRows = std::min(meshCount, SceneCheckMaxRows);
        const uint64_t slotBytes = static_cast<uint64_t>(slotRows) * sizeof(GPUMegaSlotRow);
        const uint64_t instanceBytes = static_cast<uint64_t>(entryRows) * sizeof(GPUMegaInstance);
        const uint64_t shadowBytes = static_cast<uint64_t>(entryRows) * sizeof(MegaGeometryShadowInstance);
        const uint64_t meshBytes = static_cast<uint64_t>(meshRows) * sizeof(GPUMegaMesh);
        const uint64_t totalBytes = slotBytes + instanceBytes + shadowBytes + meshBytes;
        if (totalBytes == 0)
        {
            return;
        }
        if (!slot.SceneCheckReadback || slot.SceneCheckCapacity < totalBytes)
        {
            RHI::BufferDesc desc(totalBytes, RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst, true,
                                 "MegaGeometry_SceneCheckReadback");
            RHI::FrameResourceProtectedCreationScope protectedCreation;
            slot.SceneCheckReadback = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(slot.SceneCheckReadback, desc, true);
#endif
            slot.SceneCheckCapacity = slot.SceneCheckReadback ? totalBytes : 0u;
            if (!slot.SceneCheckReadback)
            {
                return;
            }
        }

        // 期待する中身: 席の表は写し（GPU の表にある行だけ照合する）、描く順の表は写しの出所と席の行から
        // mega_scene_scatter.comp と同じ並び。席の行 9 語の末尾 1 語の先頭 2 要素をメッシュの表の番号・
        // 最初のワークグループで上書きし、色味・個体差の種は席の行のまま残す
        slot.SceneCheckExpected.assign(static_cast<size_t>(totalBytes), static_cast<uint8_t>(0));
        slot.SceneCheckSlotMask.assign(slotRows, static_cast<uint8_t>(0));
        uint8_t *expected = slot.SceneCheckExpected.data();
        for (uint32_t row = 0; row < slotRows && row < m_SlotRowStates.size(); ++row)
        {
            if (m_SlotRowStates[row] == 1u)
            {
                slot.SceneCheckSlotMask[row] = 1u;
                std::memcpy(expected + row * sizeof(GPUMegaSlotRow), &m_SlotRowCopies[row], sizeof(GPUMegaSlotRow));
            }
        }
        expected += slotBytes;
        for (uint32_t row = 0; row < entryRows; ++row)
        {
            const GPUMegaEntry &entry = m_EntryCopies[row];
            uint32_t words[sizeof(GPUMegaInstance) / sizeof(uint32_t)] = {};
            if (entry.Slot < m_SlotRowCopies.size())
            {
                std::memcpy(words, &m_SlotRowCopies[entry.Slot], sizeof(GPUMegaSlotRow));
            }
            words[32] = entry.MeshIndex;
            words[33] = entry.FirstGroup;
            std::memcpy(expected + row * sizeof(GPUMegaInstance), words, sizeof(GPUMegaInstance));
        }
        expected += instanceBytes;
        if (entryRows > 0)
        {
            std::memcpy(expected, m_ShadowRowCopies.data(), shadowBytes);
        }
        expected += shadowBytes;
        if (meshRows > 0)
        {
            std::memcpy(expected, m_MeshCopies.data(), meshBytes);
        }

        // 常駐の表は読み取りの状態（GenericRead はコピー元を含む）。読み戻しはホストが前に読んだ後
        commandList->BufferBarrier(slot.SceneCheckReadback, RHI::ResourceState::HostRead, RHI::ResourceState::CopyDest);
        uint64_t offset = 0;
        const auto copyTable = [&](const RHI::BufferPtr &table, uint64_t bytes) -> void
        {
            if (bytes > 0)
            {
                commandList->CopyBuffer(table, slot.SceneCheckReadback, bytes, 0, offset);
            }
            offset += bytes;
        };
        copyTable(m_SlotTableBuffer, slotBytes);
        copyTable(m_InstanceTableBuffer, instanceBytes);
        copyTable(m_ShadowTableBuffer, shadowBytes);
        copyTable(m_MeshTableBuffer, meshBytes);
        commandList->BufferBarrier(slot.SceneCheckReadback, RHI::ResourceState::CopyDest, RHI::ResourceState::HostRead);
        slot.SceneCheckSlotRows = slotRows;
        slot.SceneCheckEntryRows = entryRows;
        slot.SceneCheckMeshRows = meshRows;
        slot.bSceneCheckPending = true;
#else
        (void)slot;
        (void)commandList;
        (void)entryCount;
        (void)meshCount;
#endif
    }

    void MegaGeometryPass::ResolveSceneTableCheck(FrameSlot &slot)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!slot.bSceneCheckPending)
        {
            return;
        }
        slot.bSceneCheckPending = false;
        const uint64_t slotBytes = static_cast<uint64_t>(slot.SceneCheckSlotRows) * sizeof(GPUMegaSlotRow);
        const uint64_t instanceBytes = static_cast<uint64_t>(slot.SceneCheckEntryRows) * sizeof(GPUMegaInstance);
        const uint64_t shadowBytes = static_cast<uint64_t>(slot.SceneCheckEntryRows) * sizeof(MegaGeometryShadowInstance);
        const uint64_t meshBytes = static_cast<uint64_t>(slot.SceneCheckMeshRows) * sizeof(GPUMegaMesh);
        const uint64_t totalBytes = slotBytes + instanceBytes + shadowBytes + meshBytes;
        if (!slot.SceneCheckReadback || totalBytes == 0 || slot.SceneCheckExpected.size() < totalBytes)
        {
            return;
        }
        const uint8_t *mapped = static_cast<const uint8_t *>(slot.SceneCheckReadback->Map(0, totalBytes));
        if (!mapped)
        {
            return;
        }
        const uint8_t *expected = slot.SceneCheckExpected.data();
        uint32_t slotMismatches = 0;
        for (uint32_t row = 0; row < slot.SceneCheckSlotRows; ++row)
        {
            const uint64_t at = static_cast<uint64_t>(row) * sizeof(GPUMegaSlotRow);
            if (slot.SceneCheckSlotMask[row] != 0u && std::memcmp(mapped + at, expected + at, sizeof(GPUMegaSlotRow)) != 0)
            {
                ++slotMismatches;
            }
        }
        // compareBytes は行の先頭から比べるバイト数（行の大きさ以下）
        const auto countRows = [&](uint64_t base, uint32_t rows, uint64_t rowBytes, uint64_t compareBytes) -> uint32_t
        {
            uint32_t count = 0;
            for (uint32_t row = 0; row < rows; ++row)
            {
                const uint64_t at = base + static_cast<uint64_t>(row) * rowBytes;
                if (std::memcmp(mapped + at, expected + at, static_cast<size_t>(compareBytes)) != 0)
                {
                    ++count;
                }
            }
            return count;
        };
        const uint32_t entryMismatches =
            countRows(slotBytes, slot.SceneCheckEntryRows, sizeof(GPUMegaInstance), sizeof(GPUMegaInstance));
        const uint32_t shadowMismatches = countRows(slotBytes + instanceBytes, slot.SceneCheckEntryRows,
                                                    sizeof(MegaGeometryShadowInstance), sizeof(MegaGeometryShadowInstance));
        // メッシュの行の末尾の語（締まった球の半径）は mega_scene_scatter.comp の段 3 が GPU で広げるので、写しと比べない
        const uint32_t meshMismatches = countRows(slotBytes + instanceBytes + shadowBytes, slot.SceneCheckMeshRows,
                                                  sizeof(GPUMegaMesh), offsetof(GPUMegaMesh, BoundsSphere) + 3u * sizeof(float));
        slot.SceneCheckReadback->Unmap();

        const uint32_t mismatches = slotMismatches + entryMismatches + shadowMismatches + meshMismatches;
        ++m_SceneUploadStats.GpuChecks;
        m_SceneUploadStats.GpuMismatches += mismatches;
        if (mismatches > 0)
        {
            NORVES_LOG_ERROR("MegaGeometryPass",
                             "MEGA_SCENE_GROW_CHECK slot_rows=%u entry_rows=%u mesh_rows=%u slot_mismatch=%u "
                             "entry_mismatch=%u shadow_mismatch=%u mesh_mismatch=%u mismatch=%u "
                             "広げた常駐の表の中身が写しと一致しません",
                             slot.SceneCheckSlotRows, slot.SceneCheckEntryRows, slot.SceneCheckMeshRows, slotMismatches,
                             entryMismatches, shadowMismatches, meshMismatches, mismatches);
        }
        else
        {
            NORVES_LOG_INFO("MegaGeometryPass",
                            "MEGA_SCENE_GROW_CHECK slot_rows=%u entry_rows=%u mesh_rows=%u mismatch=0",
                            slot.SceneCheckSlotRows, slot.SceneCheckEntryRows, slot.SceneCheckMeshRows);
        }
#else
        (void)slot;
#endif
    }

    bool MegaGeometryPass::EnsureFrameSlot(FrameSlot &slot,
                                           uint32_t sectionTableEntries,
                                           uint32_t sectionCount)
    {
        // FrameUseRing の枠（FrameSlot）の資源。Acquire と作成が別の区間（準備の段と記録の段）になることがあるので、
        // 作る所で守られていない上書きの見張りへ「守られている」と登録する
        RHI::FrameResourceProtectedCreationScope protectedCreation;
        if (!m_Device)
        {
            return false;
        }

        if (!slot.SectionBuffer || slot.SectionCapacity < sectionTableEntries)
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(sectionTableEntries));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * 2u * sizeof(uint32_t),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "MegaGeometry_SectionTable");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(buffer, desc, false);
#endif
            if (!buffer)
            {
                return false;
            }
            slot.SectionBuffer = buffer;
            slot.SectionCapacity = capacity;
        }

        const RHI::DescriptorSetDesc cullDsDesc = BuildCullDescriptorSetDesc();
        for (uint32_t passIndex = 0; passIndex < 2; ++passIndex)
        {
            if (!slot.CullUniform[passIndex])
            {
                RHI::BufferDesc desc(sizeof(CullUniformData),
                                     RHI::ResourceUsage::ConstantBuffer,
                                     true,
                                     "MegaGeometry_CullUBO");
                slot.CullUniform[passIndex] = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
                NoteGpuSceneBuffer(slot.CullUniform[passIndex], desc, false);
#endif
            }
            if (!slot.CullDescriptorSet[passIndex])
            {
                slot.CullDescriptorSet[passIndex] = m_Device->CreateDescriptorSet(cullDsDesc);
            }
            if (!slot.CullUniform[passIndex] || !slot.CullDescriptorSet[passIndex])
            {
                return false;
            }
        }

        if (slot.Sections.size() < sectionCount)
        {
            const RHI::DescriptorSetDesc drawDsDesc = BuildDrawDescriptorSetDesc();
            while (slot.Sections.size() < sectionCount)
            {
                RHI::BufferDesc desc(SectionUniformBufferBytes,
                                     RHI::ResourceUsage::ConstantBuffer,
                                     true,
                                     "MegaGeometry_DrawUBO");
                SectionDraw sectionDraw;
                sectionDraw.Uniform = m_Device->CreateBuffer(desc);
                RHI::BufferDesc splatDesc(TERRAIN_SPLAT_PARAM_FLOATS * sizeof(float),
                                          RHI::ResourceUsage::ConstantBuffer,
                                          true,
                                          "MegaGeometry_TerrainSplatUBO");
                sectionDraw.TerrainSplatUniform = m_Device->CreateBuffer(splatDesc);
#if NORVES_BUILD_DEVELOPMENT
                NoteGpuSceneBuffer(sectionDraw.Uniform, desc, false);
                NoteGpuSceneBuffer(sectionDraw.TerrainSplatUniform, splatDesc, false);
#endif
                sectionDraw.DescriptorSet = m_Device->CreateDescriptorSet(drawDsDesc);
                if (!sectionDraw.Uniform || !sectionDraw.TerrainSplatUniform || !sectionDraw.DescriptorSet)
                {
                    return false;
                }
                slot.Sections.push_back(sectionDraw);
            }
        }
        // 区間の数が再び増えたとき、手放したセットをその区間だけ作り直す。
        RHI::DescriptorSetDesc drawDsDesc;
        bool bHaveDrawDsDesc = false;
        for (uint32_t index = 0; index < sectionCount; ++index)
        {
            SectionDraw &section = slot.Sections[index];
            if (!section.DescriptorSet)
            {
                if (!bHaveDrawDsDesc)
                {
                    drawDsDesc = BuildDrawDescriptorSetDesc();
                    bHaveDrawDsDesc = true;
                }
                section.DescriptorSet = m_Device->CreateDescriptorSet(drawDsDesc);
                if (!section.DescriptorSet)
                {
                    return false;
                }
            }
        }

        return true;
    }

    bool MegaGeometryPass::SyncPageTable(FrameSlot &slot, MegaGeometryResources &resources, uint64_t *outBytes)
    {
        if (outBytes)
        {
            *outBytes = 0;
        }
        if (!m_Device)
        {
            return false;
        }

        // バッファが無いスロットは、どの版とも一致しない版から始めて、必ず1回は書く
        uint64_t version = slot.PageTableBuffer ? slot.PageTableVersion : ~0ull;
        Container::VariableArray<MegaGeometry::GeometryPageTable::Entry> entries;
        const bool bChanged = resources.CopyPageTableIfChanged(version, entries);
        if (slot.PageTableBuffer && !bChanged)
        {
            return true;
        }

        // この組を直前に使ったのは前のフレーム（飛行中のフレームの番号が同じ）で、そのGPUの仕事は終わっているので、作り直して置き換えてよい
        const uint32_t entryCount = static_cast<uint32_t>(entries.size());
        if (!slot.PageTableBuffer || slot.PageTableCapacity < entryCount)
        {
            const uint32_t capacity = std::max(64u, NextPowerOfTwo(entryCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * sizeof(MegaGeometry::GeometryPageTable::Entry),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "MegaGeometry_PageTable");
            RHI::FrameResourceProtectedCreationScope protectedCreation;
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
#if NORVES_BUILD_DEVELOPMENT
            NoteGpuSceneBuffer(buffer, desc, false);
#endif
            if (!buffer)
            {
                return false;
            }
            slot.PageTableBuffer = buffer;
            slot.PageTableCapacity = capacity;
        }
        if (entryCount > 0)
        {
            slot.PageTableBuffer->Update(entries.data(),
                                         static_cast<size_t>(entryCount) * sizeof(MegaGeometry::GeometryPageTable::Entry));
            if (outBytes)
            {
                *outBytes = static_cast<uint64_t>(entryCount) * sizeof(MegaGeometry::GeometryPageTable::Entry);
            }
        }
        slot.PageTableVersion = version;
        return true;
    }

    // ========================================
    // GBuffer互換グラフィックスパイプライン作成
    // ========================================

    void MegaGeometryPass::RefreshGBufferPrograms()
    {
        const GBufferProgramRegistry *registry = m_SceneView ? &m_SceneView->GetGBufferProgramRegistry() : nullptr;
        const uint64_t revision = registry ? registry->GetRevision() : 0;
        if (registry != m_ProgramRegistry || revision != m_ProgramRegistryRevision)
        {
            m_ProgramPipelines.Clear();
            m_ProgramShaders.clear();
            m_ProgramRegistry = registry;
            m_ProgramRegistryRevision = revision;
        }
    }

    bool MegaGeometryPass::PrepareProgramShaders(const ViewRenderContext &context, GBufferProgramId id)
    {
        auto [entry, inserted] = m_ProgramShaders.try_emplace(id);
        MegaProgramShaders &shaders = entry->second;
        if (!inserted)
        {
            return shaders.bValid;
        }

        const GBufferProgramDesc *desc = m_ProgramRegistry ? m_ProgramRegistry->Find(id) : nullptr;
        if (desc)
        {
            shaders.Name = desc->Name;
            try
            {
                if (!desc->MegaFragmentShader.empty())
                {
                    shaders.Fragment = context.ShaderMgr->LoadShader(desc->MegaFragmentShader, RHI::ShaderStage::Pixel);
                }
                if (!desc->MegaExtraFragmentShader.empty())
                {
                    shaders.ExtraFragment = context.ShaderMgr->LoadShader(desc->MegaExtraFragmentShader, RHI::ShaderStage::Pixel);
                }
                // 宣言した断片シェーダーはすべて読み込めたときだけ使う。
                shaders.bValid = (shaders.Fragment || shaders.ExtraFragment) &&
                                 (desc->MegaFragmentShader.empty() || shaders.Fragment) &&
                                 (desc->MegaExtraFragmentShader.empty() || shaders.ExtraFragment);
            }
            catch (...)
            {
                shaders.bValid = false;
            }
        }
#if NORVES_ENABLE_LOGGING
        if (!shaders.bValid && m_WarnedPrograms.emplace(id, true).second)
        {
            char idText[16];
            std::snprintf(idText, sizeof(idText), "%u", id);
            NORVES_LOG_WARNING("MegaGeometryPass",
                               "MegaGeometry では独自プログラム '%s' の断片シェーダーを使えないため標準で描画します (id=%u)",
                               desc ? shaders.Name.c_str() : idText, id);
        }
#endif
        return shaders.bValid;
    }

    RHI::PipelinePtr MegaGeometryPass::CreateProgramDrawPipeline(const GBufferPipelineKey &key)
    {
        const auto found = m_ProgramShaders.find(key.Program);
        if (found == m_ProgramShaders.end() || !found->second.bValid)
        {
            return nullptr;
        }

        const MegaProgramShaders &shaders = found->second;
        // 拡張版だけを宣言した場合、拡張のない区間には頂点シェーダーが既定値を渡す。
        const bool bUseExtra = key.bVertexExtra || !shaders.Fragment;
        const auto &vertex = bUseExtra ? m_DrawExtVertexShader : m_DrawVertexShader;
        const auto &fragment = bUseExtra ? shaders.ExtraFragment : shaders.Fragment;
        if (!vertex || !fragment)
        {
            return nullptr;
        }

        RHI::PipelinePtr pipeline;
        try
        {
            if (!CreateDrawPipelineVariant(RHI::PolygonMode::Fill, key.Cull, pipeline, fragment, vertex))
            {
                return nullptr;
            }
        }
        catch (...)
        {
            return nullptr;
        }
        return pipeline;
    }

    RHI::PipelinePtr MegaGeometryPass::ResolveProgramPipeline(const SceneSection &section, bool bCreate)
    {
        const auto &material = section.Representative->Material;
        if (material.Program == kStandardGBufferProgramId)
        {
            return nullptr;
        }

        GBufferPipelineKey key;
        key.Program = material.Program;
        key.Cull = material.bTwoSided ? RHI::CullMode::None : RHI::CullMode::Back;
        key.bVertexExtra = section.bVertexExtra;
        const auto resolve = [this, bCreate](const GBufferPipelineKey &pipelineKey)
        {
            if (!bCreate)
            {
                return m_ProgramPipelines.Find(pipelineKey);
            }
#if NORVES_ENABLE_LOGGING
            const uint32_t previousCount = m_ProgramPipelines.GetCreatedCount();
#endif
            RHI::PipelinePtr pipeline = m_ProgramPipelines.GetOrCreate(
                pipelineKey, [this](const GBufferPipelineKey &newKey) { return CreateProgramDrawPipeline(newKey); });
#if NORVES_ENABLE_LOGGING
            if (pipeline && m_ProgramPipelines.GetCreatedCount() != previousCount)
            {
                NORVES_LOG_INFO("MegaGeometryPass", "MegaGeometryProgramPipelineCreated program=%s ext=%u cull=%s total=%u",
                                m_ProgramShaders.find(pipelineKey.Program)->second.Name.c_str(),
                                static_cast<uint32_t>(pipelineKey.bVertexExtra),
                                pipelineKey.Cull == RHI::CullMode::Back ? "back" : "none", m_ProgramPipelines.GetCreatedCount());
            }
#endif
            return pipeline;
        };
        RHI::PipelinePtr pipeline = resolve(key);
        if (!pipeline && key.bVertexExtra)
        {
            key.bVertexExtra = false;
            pipeline = resolve(key);
        }
        return pipeline;
    }

    void MegaGeometryPass::ResetDrawPipelines()
    {
        m_ProgramPipelines.Clear();
        m_ProgramShaders.clear();
        m_DrawPipeline.reset();
        m_DrawTwoSidedPipeline.reset();
        m_DrawClearancePipeline.reset();
        m_DrawClearanceTwoSidedPipeline.reset();
        m_DrawCrossfadePipeline.reset();
        m_DrawCrossfadeTwoSidedPipeline.reset();
        m_DrawExtPipeline.reset();
        m_DrawExtTwoSidedPipeline.reset();
        m_DrawCrossfadeExtPipeline.reset();
        m_DrawCrossfadeExtTwoSidedPipeline.reset();
        m_DrawWireframePipeline.reset();
    }

    bool MegaGeometryPass::CreateDrawPipeline(ViewRenderContext &context,
                                              bool bRequireDrawPipeline,
                                              bool bUseRenderGraphAttachmentStates)
    {
        if (!m_Device)
        {
            return false;
        }

        // GBuffer互換レンダーパス作成（Load既存内容）
        RHI::RenderPassDesc rpDesc;
        const RHI::ResourceState colorInitialState = bUseRenderGraphAttachmentStates
                                                         ? RHI::ResourceState::RenderTarget
                                                         : RHI::ResourceState::ShaderResource;
        const RHI::ResourceState depthInitialState = bUseRenderGraphAttachmentStates
                                                         ? RHI::ResourceState::DepthWrite
                                                         : RHI::ResourceState::ShaderResource;

        // Albedo: Load（GBufferPassで書いた内容を保持）
        RHI::AttachmentDesc albedoAttach;
        albedoAttach.format = RHI::Format::R8G8B8A8_UNORM;
        albedoAttach.isDepthStencil = false;
        albedoAttach.clear = false;
        albedoAttach.loadOp = RHI::AttachmentLoadOp::Load;
        albedoAttach.storeOp = RHI::AttachmentStoreOp::Store;
        albedoAttach.initialState = colorInitialState;
        albedoAttach.finalState = RHI::ResourceState::ShaderResource;
        rpDesc.colorAttachments.push_back(albedoAttach);

        // Normal: Load
        RHI::AttachmentDesc normalAttach;
        normalAttach.format = RHI::Format::R16G16B16A16_FLOAT;
        normalAttach.isDepthStencil = false;
        normalAttach.clear = false;
        normalAttach.loadOp = RHI::AttachmentLoadOp::Load;
        normalAttach.storeOp = RHI::AttachmentStoreOp::Store;
        normalAttach.initialState = colorInitialState;
        normalAttach.finalState = RHI::ResourceState::ShaderResource;
        rpDesc.colorAttachments.push_back(normalAttach);

        // Material: Load
        RHI::AttachmentDesc materialAttach;
        materialAttach.format = RHI::Format::R8G8B8A8_UNORM;
        materialAttach.isDepthStencil = false;
        materialAttach.clear = false;
        materialAttach.loadOp = RHI::AttachmentLoadOp::Load;
        materialAttach.storeOp = RHI::AttachmentStoreOp::Store;
        materialAttach.initialState = colorInitialState;
        materialAttach.finalState = RHI::ResourceState::ShaderResource;
        rpDesc.colorAttachments.push_back(materialAttach);

        // Emissive: Load
        RHI::AttachmentDesc emissiveAttach;
        emissiveAttach.format = RHI::Format::R16G16B16A16_FLOAT;
        emissiveAttach.isDepthStencil = false;
        emissiveAttach.clear = false;
        emissiveAttach.loadOp = RHI::AttachmentLoadOp::Load;
        emissiveAttach.storeOp = RHI::AttachmentStoreOp::Store;
        emissiveAttach.initialState = colorInitialState;
        emissiveAttach.finalState = RHI::ResourceState::ShaderResource;
        rpDesc.colorAttachments.push_back(emissiveAttach);

        // Velocity: Load
        RHI::AttachmentDesc velocityAttach;
        velocityAttach.format = m_VelocityTexture ? m_VelocityTexture->GetFormat() : RHI::Format::R16G16_FLOAT;
        velocityAttach.isDepthStencil = false;
        velocityAttach.clear = false;
        velocityAttach.loadOp = RHI::AttachmentLoadOp::Load;
        velocityAttach.storeOp = RHI::AttachmentStoreOp::Store;
        velocityAttach.initialState = colorInitialState;
        velocityAttach.finalState = RHI::ResourceState::ShaderResource;
        rpDesc.colorAttachments.push_back(velocityAttach);

        // Depth: Load + DepthTest
        rpDesc.hasDepthStencil = true;
        rpDesc.depthStencilAttachment.format = RHI::Format::D32_FLOAT;
        rpDesc.depthStencilAttachment.isDepthStencil = true;
        rpDesc.depthStencilAttachment.clear = false;
        rpDesc.depthStencilAttachment.loadOp = RHI::AttachmentLoadOp::Load;
        rpDesc.depthStencilAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        rpDesc.depthStencilAttachment.initialState = depthInitialState;
        rpDesc.depthStencilAttachment.finalState = RHI::ResourceState::ShaderResource;

        m_GBufferRenderPass = m_Device->CreateRenderPass(rpDesc);
        if (!m_GBufferRenderPass)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "GBuffer互換レンダーパスの作成に失敗");
            return false;
        }

        // フレームバッファ作成（GBufferPassと同じテクスチャを参照）
        RHI::FramebufferDesc fbDesc;
        fbDesc.renderPass = m_GBufferRenderPass;
        fbDesc.colorTargets.push_back(m_AlbedoTexture);
        fbDesc.colorTargets.push_back(m_NormalTexture);
        fbDesc.colorTargets.push_back(m_MaterialTexture);
        fbDesc.colorTargets.push_back(m_EmissiveTexture);
        fbDesc.colorTargets.push_back(m_VelocityTexture);
        fbDesc.depthStencilTarget = m_DepthTexture;
        fbDesc.width = m_CurrentWidth;
        fbDesc.height = m_CurrentHeight;

        m_GBufferFramebuffer = m_Device->CreateFramebuffer(fbDesc);
        if (!m_GBufferFramebuffer)
        {
            NORVES_LOG_ERROR("MegaGeometryPass", "フレームバッファの作成に失敗");
            return false;
        }

        // 2パス目のレンダーパス・フレームバッファ。1パス目の描画の後に続けて開くので、全てのアタッチメントが
        // 1パス目の終わりの状態（ShaderResource）から始まる。作れなければ2パスの遮蔽カリングは使わない。
        m_SecondGBufferRenderPass.reset();
        m_SecondGBufferFramebuffer.reset();
        {
            RHI::RenderPassDesc secondRenderPassDesc = rpDesc;
            for (RHI::AttachmentDesc &attachment : secondRenderPassDesc.colorAttachments)
            {
                attachment.initialState = RHI::ResourceState::ShaderResource;
            }
            secondRenderPassDesc.depthStencilAttachment.initialState = RHI::ResourceState::ShaderResource;

            RHI::RenderPassPtr secondRenderPass = m_Device->CreateRenderPass(secondRenderPassDesc);
            if (secondRenderPass)
            {
                RHI::FramebufferDesc secondFbDesc = fbDesc;
                secondFbDesc.renderPass = secondRenderPass;
                RHI::FramebufferPtr secondFramebuffer = m_Device->CreateFramebuffer(secondFbDesc);
                if (secondFramebuffer)
                {
                    m_SecondGBufferRenderPass = secondRenderPass;
                    m_SecondGBufferFramebuffer = secondFramebuffer;
                }
            }
            if (!m_SecondGBufferRenderPass || !m_SecondGBufferFramebuffer)
            {
                NORVES_LOG_WARNING("MegaGeometryPass", "2パス目のGBuffer互換レンダーパスの作成に失敗。"
                                                       "遮蔽カリングは使いません");
            }
        }

        m_bGBufferRenderPassUsesRenderGraphAttachmentStates = bUseRenderGraphAttachmentStates;

        ResetDrawPipelines();
        if (!bRequireDrawPipeline)
        {
            return true;
        }

        if (!m_DrawVertexShader || !m_DrawFragmentShader)
        {
            return false;
        }

        if (!CreateDrawPipelineVariant(RHI::PolygonMode::Fill, RHI::CullMode::Back, m_DrawPipeline, m_DrawFragmentShader))
        {
            return false;
        }

#if NORVES_BUILD_DEVELOPMENT
        if (!CreateDrawPipelineVariant(RHI::PolygonMode::Line, RHI::CullMode::Back, m_DrawWireframePipeline, m_DrawFragmentShader))
        {
            return false;
        }
#endif

        try
        {
            CreateDrawPipelineVariant(RHI::PolygonMode::Fill, RHI::CullMode::None, m_DrawTwoSidedPipeline, m_DrawFragmentShader);
        }
        catch (...)
        {
            // 作成時の例外も片面のパイプラインへの代替として扱う。
            m_DrawTwoSidedPipeline.reset();
            m_DrawClearancePipeline.reset();
            m_DrawClearanceTwoSidedPipeline.reset();
        }
        if (!m_DrawTwoSidedPipeline && !m_bTwoSidedPipelineWarningLogged)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "両面のパイプラインを作れないため、片面のパイプラインで描きます");
            m_bTwoSidedPipelineWarningLogged = true;
        }

        // 変種ごとに作成し、失敗したものだけ選択時に元のパイプラインを使う。
        const auto createOptionalPipeline = [this](RHI::CullMode cullMode, RHI::PipelinePtr &pipeline,
                                                    const RHI::ShaderPtr &vertexShader, const RHI::ShaderPtr &fragmentShader)
        {
            if (!vertexShader || !fragmentShader)
            {
                return;
            }
            try
            {
                CreateDrawPipelineVariant(RHI::PolygonMode::Fill, cullMode, pipeline, fragmentShader, vertexShader);
            }
            catch (...)
            {
                pipeline.reset();
            }
        };
        createOptionalPipeline(RHI::CullMode::Back, m_DrawClearancePipeline, m_DrawVertexShader, m_DrawClearanceFragmentShader);
        createOptionalPipeline(RHI::CullMode::None, m_DrawClearanceTwoSidedPipeline, m_DrawVertexShader, m_DrawClearanceFragmentShader);
        if ((!m_DrawClearancePipeline || !m_DrawClearanceTwoSidedPipeline) && !m_bClearancePipelineWarningLogged)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "視界確保のパイプラインを作れないため、該当区間を通常のパイプラインで描きます");
            m_bClearancePipelineWarningLogged = true;
        }

        createOptionalPipeline(RHI::CullMode::Back, m_DrawCrossfadePipeline, m_DrawVertexShader, m_DrawCrossfadeFragmentShader);
        createOptionalPipeline(RHI::CullMode::None, m_DrawCrossfadeTwoSidedPipeline, m_DrawVertexShader, m_DrawCrossfadeFragmentShader);
        if ((!m_DrawCrossfadePipeline || !m_DrawCrossfadeTwoSidedPipeline) && !m_bCrossfadePipelineWarningLogged)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "段の遷移のパイプラインを作れないため、該当区間を通常のパイプラインで描きます");
            m_bCrossfadePipelineWarningLogged = true;
        }

        createOptionalPipeline(RHI::CullMode::Back, m_DrawExtPipeline, m_DrawExtVertexShader, m_DrawExtFragmentShader);
        createOptionalPipeline(RHI::CullMode::None, m_DrawExtTwoSidedPipeline, m_DrawExtVertexShader, m_DrawExtFragmentShader);
        createOptionalPipeline(RHI::CullMode::Back, m_DrawCrossfadeExtPipeline, m_DrawExtVertexShader, m_DrawCrossfadeExtFragmentShader);
        createOptionalPipeline(RHI::CullMode::None, m_DrawCrossfadeExtTwoSidedPipeline, m_DrawExtVertexShader, m_DrawCrossfadeExtFragmentShader);
#if NORVES_BUILD_DEVELOPMENT
        if ((!m_DrawExtPipeline || !m_DrawExtTwoSidedPipeline || !m_DrawCrossfadeExtPipeline ||
             !m_DrawCrossfadeExtTwoSidedPipeline) && !m_bExtPipelineWarningLogged)
        {
            NORVES_LOG_WARNING("MegaGeometryPass", "頂点の拡張を読むパイプラインを作れない区間は、拡張なしで描きます");
            m_bExtPipelineWarningLogged = true;
        }
#endif

        return true;
    }

#if NORVES_ENABLE_STATS
    bool MegaGeometryPass::PrepareObjectIdRedrawPipeline(const ViewRenderContext& context,
                                                       const RHI::RenderPassPtr& renderPass, RHI::CullMode cull)
    {
        if (!renderPass || renderPass->GetColorAttachmentCount() != 1 ||
            renderPass->GetColorAttachmentFormat(0) != RHI::Format::R32G32B32A32_FLOAT ||
            !renderPass->HasDepthStencilAttachment())
        {
            return false;
        }
        const RHI::Format depthFormat = renderPass->GetDepthStencilFormat();
        if (m_ObjectIdRedrawDepthFormat != depthFormat)
        {
            m_ObjectIdRedrawPipelines = {};
            m_ObjectIdRedrawDepthFormat = depthFormat;
        }
        auto& pipeline = m_ObjectIdRedrawPipelines[static_cast<size_t>(cull)];
        if (pipeline)
        {
            return true;
        }
        if (!m_Device || !context.ShaderMgr)
        {
            return false;
        }

        RHI::GraphicsPipelineDesc desc;
        desc.vertexShader = context.ShaderMgr->LoadShader("megageometry_object_id.vert", RHI::ShaderStage::Vertex);
        desc.pixelShader = context.ShaderMgr->LoadShader("object_id_mega.frag", RHI::ShaderStage::Pixel);
        if (!desc.vertexShader || !desc.pixelShader)
        {
            return false;
        }

        desc.vertexBindings.push_back({0, sizeof(Mesh3DVertex), RHI::VertexInputRate::Vertex});
        desc.vertexAttributes = {
            {0, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Mesh3DVertex, Position)},
            {1, 0, RHI::Format::R32G32B32_FLOAT, offsetof(Mesh3DVertex, Normal)},
            {2, 0, RHI::Format::R32G32_FLOAT, offsetof(Mesh3DVertex, TexCoord)},
        };
        desc.rasterState.cullMode = cull;
        desc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        desc.depthStencilState.depthTestEnable = true;
        desc.depthStencilState.depthWriteEnable = false;
        desc.depthStencilState.depthCompareOp = RHI::CompareOp::Equal;
        desc.blendState.attachments.push_back(ObjectIdBlendAttachment);
        desc.renderPass = renderPass;
        desc.descriptorSetLayouts.push_back(BuildDrawDescriptorSetDesc());

        RHI::DescriptorSetDesc lookupLayout;
        lookupLayout.bindings.push_back({0, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel});
        desc.descriptorSetLayouts.push_back(lookupLayout);

        pipeline = m_Device->CreateGraphicsPipeline(desc);
        return static_cast<bool>(pipeline);
    }
#endif

    bool MegaGeometryPass::CreateDrawPipelineVariant(RHI::PolygonMode polygonMode, RHI::CullMode cullMode,
                                                      RHI::PipelinePtr &outPipeline, const RHI::ShaderPtr &fragmentShader,
                                                      const RHI::ShaderPtr &vertexShader)
    {
        const RHI::ShaderPtr &selectedVertexShader = vertexShader ? vertexShader : m_DrawVertexShader;
        if (!m_Device || !m_GBufferRenderPass || !selectedVertexShader || !fragmentShader)
        {
            return false;
        }

        // グラフィックスパイプライン作成
        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = selectedVertexShader;
        pipelineDesc.pixelShader = fragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

        // 頂点入力レイアウト（Mesh3DVertex互換）
        RHI::VertexBindingDesc vertexBinding;
        vertexBinding.binding = 0;
        vertexBinding.stride = sizeof(Mesh3DVertex);
        vertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        pipelineDesc.vertexBindings.push_back(vertexBinding);

        // Position: location=0, vec3
        RHI::VertexAttributeDesc posAttr;
        posAttr.location = 0;
        posAttr.binding = 0;
        posAttr.format = RHI::Format::R32G32B32_FLOAT;
        posAttr.offset = 0;
        pipelineDesc.vertexAttributes.push_back(posAttr);

        // Normal: location=1, vec3
        RHI::VertexAttributeDesc normalAttr;
        normalAttr.location = 1;
        normalAttr.binding = 0;
        normalAttr.format = RHI::Format::R32G32B32_FLOAT;
        normalAttr.offset = sizeof(float) * 3;
        pipelineDesc.vertexAttributes.push_back(normalAttr);

        // TexCoord: location=2, vec2
        RHI::VertexAttributeDesc texCoordAttr;
        texCoordAttr.location = 2;
        texCoordAttr.binding = 0;
        texCoordAttr.format = RHI::Format::R32G32_FLOAT;
        texCoordAttr.offset = sizeof(float) * 6;
        pipelineDesc.vertexAttributes.push_back(texCoordAttr);

        // ラスタライザ
        pipelineDesc.rasterState.polygonMode = polygonMode;
        pipelineDesc.rasterState.cullMode = cullMode;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;

        // デプステスト有効
        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = true;
        pipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOp();

        // MRT用ブレンドステート（Albedo・Normal・Material・Emissive・Velocity の5カラーアタッチメント分）
        for (int i = 0; i < 5; ++i)
        {
            RHI::BlendAttachmentDesc blendAttachment;
            blendAttachment.blendEnable = false;
            blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
            pipelineDesc.blendState.attachments.push_back(blendAttachment);
        }

        pipelineDesc.renderPass = m_GBufferRenderPass;

        // ディスクリプタセットレイアウト（GBufferPassの set=0, binding 0=UBO, 1-6=textures に、
        // インスタンスの表・描画情報を足した形）
        pipelineDesc.descriptorSetLayouts.push_back(BuildDrawDescriptorSetDesc());

        outPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!outPipeline)
        {
            if (cullMode != RHI::CullMode::None && fragmentShader.get() == m_DrawFragmentShader.get())
            {
                NORVES_LOG_ERROR("MegaGeometryPass", "グラフィックスパイプラインの作成に失敗");
            }
            return false;
        }

        return true;
    }

    RHI::PipelinePtr MegaGeometryPass::SelectDrawPipeline(DebugViewMode mode) const
    {
#if NORVES_BUILD_DEVELOPMENT
        if (mode == DebugViewMode::Wireframe && m_DrawWireframePipeline)
        {
            return m_DrawWireframePipeline;
        }
#endif

        return m_DrawPipeline;
    }

    bool MegaGeometryPass::CanUseTwoPassOcclusion(const MegaGeometryPassCommand &command)
    {
        auto logFallbackOnce = [this](const char *reason) -> void
        {
            if (!m_bOcclusionFallbackLogged)
            {
                NORVES_LOG_INFO("MegaGeometryPass", "MEGA_OCCLUSION_OFF reason=%s", reason);
                m_bOcclusionFallbackLogged = true;
            }
        };

        if (!command.MegaGeometry || !command.MegaGeometry->IsOcclusionCullingEnabled())
        {
            logFallbackOnce("disabled");
            return false;
        }
        if (!m_bHiZReady || !m_DepthTexture || !m_SecondGBufferRenderPass || !m_SecondGBufferFramebuffer || !m_DummyStatsBuffer)
        {
            logFallbackOnce("unavailable");
            return false;
        }

        // 遮蔽の判定は深度の全体を画面（UV の 0〜1）と見るので、描く範囲が深度の全体と一致するときだけ使う
        const uint32_t depthWidth = m_DepthTexture->GetWidth();
        const uint32_t depthHeight = m_DepthTexture->GetHeight();
        const RHI::Viewport &viewport = command.Viewport;
        if (viewport.x != 0.0f ||
            std::fabs(viewport.width - static_cast<float>(depthWidth)) > 0.5f ||
            std::fabs(std::fabs(viewport.height) - static_cast<float>(depthHeight)) > 0.5f)
        {
            logFallbackOnce("viewport");
            return false;
        }

        // 判定は保存される深度がNDCの深度そのもの（範囲が0〜1）であることを前提にする
        if (viewport.minDepth != 0.0f || viewport.maxDepth != 1.0f)
        {
            logFallbackOnce("depth_range");
            return false;
        }

        // 2 枚とも同じ寸法にする（寸法が替わると前の HZB は作り直されて消えるが、契約の寸法が違うので使わない）
        if (!m_HiZ[0].Resize(depthWidth, depthHeight) || !m_HiZ[1].Resize(depthWidth, depthHeight))
        {
            logFallbackOnce("hiz");
            return false;
        }
        return true;
    }

    void MegaGeometryPass::LogPreviousHiZStatus(const MegaHiZContract &previous, const MegaHiZContract &current,
                                                int64_t epochFrame)
    {
        const bool bReady = m_PrevHiZStatus == MegaPrevHiZStatus::Ready;
        if (bReady)
        {
            ++m_PrevHiZReadyCount;
        }
        else
        {
            ++m_PrevHiZNotReadyCount;
        }
#if NORVES_BUILD_DEVELOPMENT
        const uint64_t evaluations = m_PrevHiZReadyCount + m_PrevHiZNotReadyCount;
        const bool bChanged = !m_bPrevHiZLogged || m_PrevHiZLoggedStatus != m_PrevHiZStatus;
        if (!bChanged && evaluations % 300u != 0u)
        {
            return;
        }
        m_bPrevHiZLogged = true;
        m_PrevHiZLoggedStatus = m_PrevHiZStatus;
        // 前の HZB の契約（作ったフレーム・ゲームのフレーム・寸法・世代・作り直しの回数）と今のフレームの値を並べる
        NORVES_LOG_INFO("MegaGeometryPass",
                        "MEGA_PREV_HIZ ready=%u reason=%s frame=%llu epoch_frame=%lld render_frame=%llu "
                        "prev_render_frame=%llu prev_frame=%llu size=%ux%u prev_size=%ux%u generation=%llu "
                        "prev_generation=%llu resync=%llu prev_resync=%llu ready_frames=%llu not_ready_frames=%llu",
                        bReady ? 1u : 0u, ToString(m_PrevHiZStatus),
                        static_cast<unsigned long long>(current.GameFrame), static_cast<long long>(epochFrame),
                        static_cast<unsigned long long>(current.RenderFrame),
                        static_cast<unsigned long long>(previous.RenderFrame),
                        static_cast<unsigned long long>(previous.GameFrame), current.DepthWidth, current.DepthHeight,
                        previous.DepthWidth, previous.DepthHeight,
                        static_cast<unsigned long long>(current.SceneGeneration),
                        static_cast<unsigned long long>(previous.SceneGeneration),
                        static_cast<unsigned long long>(current.SceneResyncCount),
                        static_cast<unsigned long long>(previous.SceneResyncCount),
                        static_cast<unsigned long long>(m_PrevHiZReadyCount),
                        static_cast<unsigned long long>(m_PrevHiZNotReadyCount));
#else
        (void)previous;
        (void)current;
        (void)epochFrame;
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    void MegaGeometryPass::NoteGpuSceneBuffer(const RHI::BufferPtr& buffer, const RHI::BufferDesc& desc,
                                               bool bDevelopmentOnly)
    {
        if (!buffer)
        {
            return;
        }
        Thread::ScopedLock lock(m_GpuSceneVramMutex);
        for (const GpuSceneBufferAllocation& allocation : m_GpuSceneBuffers)
        {
            // アドレスが再利用されても別の確保として数えられるよう、所有権を比較する。
            if (!allocation.Buffer.owner_before(buffer) && !buffer.owner_before(allocation.Buffer))
            {
                return;
            }
        }
        GpuSceneBufferAllocation allocation;
        allocation.Buffer = buffer;
        allocation.Bytes = buffer->GetSize();
        allocation.Name = desc.DebugName ? desc.DebugName : "unnamed";
        allocation.bCPUAccessible = desc.CPUAccessible;
        allocation.bExcludeDeviceLocal = desc.bExcludeDeviceLocal;
        allocation.bDevelopmentOnly = bDevelopmentOnly;
        m_GpuSceneBuffers.push_back(std::move(allocation));
    }

    void MegaGeometryPass::UpdateGpuSceneVram()
    {
        Thread::ScopedLock lock(m_GpuSceneVramMutex);
        const uint64_t previousDevicePeakBytes = m_GpuSceneVramStats.Device.PeakBytes;
        // 最大値は残し、今回のフレームの合計だけ数え直す。
        GpuSceneVramUsage* usages[] = {&m_GpuSceneVramStats.All, &m_GpuSceneVramStats.Device,
                                      &m_GpuSceneVramStats.AllDevice, &m_GpuSceneVramStats.DevelopmentOnlyDevice,
                                      &m_GpuSceneVramStats.Host, &m_GpuSceneVramStats.HostMaybeDevice};
        for (GpuSceneVramUsage* usage : usages)
        {
            usage->LiveBytes = 0;
            usage->PendingBytes = 0;
        }
        const auto addUsage = [](GpuSceneVramUsage& usage, const GpuSceneBufferAllocation& allocation)
        {
            if (allocation.bPending)
            {
                usage.PendingBytes += allocation.Bytes;
            }
            else
            {
                usage.LiveBytes += allocation.Bytes;
            }
        };
        for (size_t index = 0; index < m_GpuSceneBuffers.size();)
        {
            GpuSceneBufferAllocation& allocation = m_GpuSceneBuffers[index];
            allocation.bPending = allocation.Buffer.expired();
            if (allocation.bPending)
            {
                if (allocation.ExpiredFrame == ~0ull)
                {
                    allocation.ExpiredFrame = m_RenderFrameCount;
                }
                // 弱参照の失効後、RHI は遅延破棄に積んだときの提出の通し番号を記録し、
                // 同じ枠のフェンス待ちでその提出の完了を確認して破棄する。Vulkan の飛行中は 2 フレームだが、
                // エンジンが扱う飛行中の枠の上限まで、失効を見たフレームから保守的に pending に数える。
                if (m_RenderFrameCount - allocation.ExpiredFrame >= FrameUseRingMaxInFlightSlots)
                {
                    if (index + 1u < m_GpuSceneBuffers.size())
                    {
                        allocation = std::move(m_GpuSceneBuffers.back());
                    }
                    m_GpuSceneBuffers.pop_back();
                    continue;
                }
            }
            addUsage(m_GpuSceneVramStats.All, allocation);
            if (allocation.bCPUAccessible)
            {
                addUsage(m_GpuSceneVramStats.Host, allocation);
                // ホスト可視でも、除外の指定が無ければ BAR のデバイスメモリに載る可能性を別に残す。
                if (!allocation.bExcludeDeviceLocal)
                {
                    addUsage(m_GpuSceneVramStats.HostMaybeDevice, allocation);
                }
            }
            else
            {
                addUsage(m_GpuSceneVramStats.AllDevice, allocation);
                addUsage(allocation.bDevelopmentOnly ? m_GpuSceneVramStats.DevelopmentOnlyDevice
                                                    : m_GpuSceneVramStats.Device, allocation);
            }
            ++index;
        }
        for (GpuSceneVramUsage* usage : usages)
        {
            const uint64_t bytes = usage->LiveBytes + usage->PendingBytes;
            if (bytes > usage->PeakBytes)
            {
                usage->PeakBytes = bytes;
                usage->PeakLiveBytes = usage->LiveBytes;
                usage->PeakPendingBytes = usage->PendingBytes;
                usage->PeakFrame = m_RenderFrameCount;
            }
        }
        if (m_GpuSceneVramStats.Device.PeakBytes > previousDevicePeakBytes)
        {
            // 山が変わったときだけ、そのフレームで数えた名前・状態ごとの内訳を保存する。
            struct PeakBuffer
            {
                Container::AnsiString Name;
                uint64_t Bytes = 0;
                bool bPending = false;
            };
            Container::VariableArray<PeakBuffer> buffers;
            for (const GpuSceneBufferAllocation& allocation : m_GpuSceneBuffers)
            {
                if (allocation.bCPUAccessible || allocation.bDevelopmentOnly)
                {
                    continue;
                }
                const auto found = std::find_if(buffers.begin(), buffers.end(), [&allocation](const PeakBuffer& entry)
                {
                    return entry.Name == allocation.Name && entry.bPending == allocation.bPending;
                });
                if (found != buffers.end())
                {
                    found->Bytes += allocation.Bytes;
                }
                else
                {
                    buffers.push_back(PeakBuffer{allocation.Name, allocation.Bytes, allocation.bPending});
                }
            }
            std::sort(buffers.begin(), buffers.end(), [](const PeakBuffer& left, const PeakBuffer& right)
            {
                return left.Bytes > right.Bytes;
            });
            Container::AnsiStringBuilder builder;
            bool bFirst = true;
            for (const PeakBuffer& buffer : buffers)
            {
                if (!bFirst)
                {
                    builder.Append(",");
                }
                bFirst = false;
                builder.AppendFormat("%s:%s:%.3f", buffer.Name.c_str(), buffer.bPending ? "pending" : "live",
                                     static_cast<double>(buffer.Bytes) / (1024.0 * 1024.0));
            }
            m_GpuSceneDevicePeakBuffers = builder.ToString();
        }
    }
#endif

    void MegaGeometryPass::ReleaseStaleBuffers()
    {
        // 手放したフレームより後のフレームなら参照を落とす（GPU が使い終わるまでの破棄の遅延は RHI が行う）
        for (size_t index = 0; index < m_RetiredBuffers.size();)
        {
            if (m_RenderFrameCount - m_RetiredBuffers[index].RetiredFrame > RetiredBufferFrames)
            {
                m_RetiredBuffers[index] = m_RetiredBuffers.back();
                m_RetiredBuffers.pop_back();
                continue;
            }
            ++index;
        }
    }

    void MegaGeometryPass::OnFrameReadback(const FrameReadbackResult &result)
    {
        const auto it = std::find_if(m_PendingStats.begin(), m_PendingStats.end(),
                                     [&result](const PendingStats &entry) { return entry.RequestId == result.RequestId; });
        if (it == m_PendingStats.end())
        {
            return;
        }
        const PendingStats pending = *it;
        m_PendingStats.erase(it);
        // 提出しなかったフレームの統計（取り消し）は出さない
        const uint32_t *const stats = result.Size >= StatsBufferBytes ? static_cast<const uint32_t *>(result.Data) : nullptr;
        if (result.Status != FrameReadbackStatus::Delivered || !stats)
        {
            return;
        }
        // 書いたフレームの提出は完了している
        // エポックが始まっていれば相対フレームが30の倍数のフレームで出す（撮影の間で同じ相対フレームを突き合わせられる）
        const bool bSampleFrame = pending.EpochFrame >= 0 ? (pending.EpochFrame % 30 == 0) : (pending.Frame % 30 == 0);
        // 全体の列へ積もうとした数は、照合の有無・列の確保の成否によらず読み戻したフレームごとに有効
        const uint32_t visibleListAttempted = stats[StatBinListAttempted];
        m_VisibleListPeak = std::max(m_VisibleListPeak, visibleListAttempted);

        // 可視クラスタの binning の新旧の照合（照合したフレームごと）。新は全体の列（容量で頭打ち）、旧は区間ごとのコマンドと
        // ソフトの一覧。数・範囲の外の要素・詰めた位置の重なり・区間ごとの数・集合の hash の和のどれかが違えば mismatch に数え、
        // 0 でなければ ERROR で出す（続けて違うときは、記録するフレームだけ出す）
        if (pending.bBinCheck)
        {
            const uint32_t listed = std::min(visibleListAttempted, pending.VisibleListCapacity);
            const auto difference = [](uint32_t a, uint32_t b) -> uint32_t { return a > b ? a - b : b - a; };
            const auto hashDiffers = [stats](uint32_t newWord, uint32_t oldWord) -> uint32_t
            { return (stats[newWord] != stats[oldWord] || stats[newWord + 1u] != stats[oldWord + 1u]) ? 1u : 0u; };
            const uint32_t hashMismatch = hashDiffers(StatBinNewHash, StatBinOldHash) + hashDiffers(StatBinNewSwHash, StatBinOldSwHash);
            const uint32_t mismatch = difference(listed, stats[StatBinOldCount]) + difference(stats[StatBinNewSw], stats[StatBinOldSw]) +
                                      stats[StatBinInvalid] + stats[StatBinDuplicate] + stats[StatBinSectionMismatch] + hashMismatch;
            if (mismatch != 0 && (!m_bBinMismatchLogged || bSampleFrame))
            {
                NORVES_LOG_ERROR("MegaGeometryPass",
                                 "MEGA_BIN mismatch=%u entries=%u old=%u sw_entries=%u old_sw=%u invalid=%u duplicate=%u "
                                 "section_mismatch=%u hash_mismatch=%u bins=%u frame=%llu epoch_frame=%lld",
                                 mismatch, listed, stats[StatBinOldCount], stats[StatBinNewSw], stats[StatBinOldSw],
                                 stats[StatBinInvalid], stats[StatBinDuplicate], stats[StatBinSectionMismatch], hashMismatch,
                                 pending.BinCount,
                                 static_cast<unsigned long long>(pending.RenderFrame),
                                 static_cast<long long>(pending.EpochFrame));
                m_bBinMismatchLogged = true;
            }
            else if (mismatch == 0 && (!m_bBinCheckLoggedOnce || bSampleFrame || m_Settings.bStatsEveryFrame))
            {
                NORVES_LOG_INFO("MegaGeometryPass",
                                "MEGA_BIN mismatch=0 entries=%u old=%u sw_entries=%u old_sw=%u bins=%u frame=%llu epoch_frame=%lld",
                                listed, stats[StatBinOldCount], stats[StatBinNewSw], stats[StatBinOldSw], pending.BinCount,
                                static_cast<unsigned long long>(pending.RenderFrame),
                                static_cast<long long>(pending.EpochFrame));
                m_bBinCheckLoggedOnce = true;
            }
        }
        if (!m_bStatsLoggedOnce || bSampleFrame || m_Settings.bStatsEveryFrame)
        {
            NORVES_LOG_INFO("MegaGeometryPass",
                            "MEGA_OCCLUSION frame=%llu epoch_frame=%lld pass1=%u "
                            "pass2_tested=%u pass2_drawn=%u occluded=%u",
                            static_cast<unsigned long long>(pending.RenderFrame),
                            static_cast<long long>(pending.EpochFrame),
                            stats[0],
                            stats[1],
                            stats[2],
                            stats[3]);
            // 1 パス目を前のフレームの HZB で判定した結果。pass1_seats は 1 パス目でたどった席（前の HZB を使うフレームだけ）、
            // deferred_ranges・deferred_seats は前の HZB に隠れて 2 パス目へ回した範囲と席（範囲ごと回した席は数えない）、
            // deferred_nodes・deferred_clusters は同じく回した節とクラスタ（平らな判定のクラスタは 2 パス目が全部を判定し直す）、
            // defer_entries・defer_overflow は回した範囲の列へ積もうとした要素と容量を超えた要素、node_overflow・cluster_overflow は
            // 節・クラスタの列の容量を超えた要素（どれも 0 が合格。超えたら rescan=1 で 2 パス目が全部の根を席の遮蔽なしで見直す）、
            // pass2_tested・pass2_passed は 2 パス目が回された範囲から判定した席と、今のフレームの HZB でも隠れずにたどった席
            NORVES_LOG_INFO("MegaGeometryPass",
                            "MEGA_TWOPASS prev_hiz=%u reason=%s pass1_seats=%u deferred_ranges=%u deferred_seats=%u "
                            "deferred_nodes=%u deferred_clusters=%u defer_entries=%u defer_overflow=%u node_overflow=%u "
                            "cluster_overflow=%u rescan=%u pass2_tested=%u pass2_passed=%u frame=%llu epoch_frame=%lld",
                            pending.bPrevHiZUsed ? 1u : 0u,
                            ToString(pending.PrevHiZStatus),
                            stats[StatTwoPassPass1Seats],
                            stats[StatTwoPassDeferRanges],
                            stats[StatTwoPassDeferSeats],
                            stats[StatTwoPassDeferNodes],
                            stats[StatTwoPassDeferClusters],
                            stats[StatTwoPassDeferEntries],
                            stats[StatTwoPassDeferOverflow],
                            stats[StatTwoPassNodeOverflow],
                            stats[StatTwoPassClusterOverflow],
                            stats[13],
                            stats[StatTwoPassPass2Tested],
                            stats[StatTwoPassPass2Passed],
                            static_cast<unsigned long long>(pending.RenderFrame),
                            static_cast<long long>(pending.EpochFrame));
            if (pending.bSwRasterBin)
            {
                // 振り分けの結果。ソフトのラスタが無い間は、ハードがすべてのクラスタを描く（hw は一覧へ積まなかった数）
                NORVES_LOG_INFO("MegaGeometryPass",
                                "SW_RASTER_BIN pass1=%u pass2=%u hw=%u overflow=%u "
                                "zeroed=%u sw_groups=%u sw_dispatches=%u frame=%llu "
                                "epoch_frame=%lld",
                                stats[4], stats[5], stats[6], stats[7],
                                stats[8], stats[10], pending.SwDispatches,
                                static_cast<unsigned long long>(pending.RenderFrame),
                                static_cast<long long>(pending.EpochFrame));
                // ソフトが 1 スレッド 1 三角形で走査する矩形（一辺の上限は振り分けのしきい値から max(64, ceil(2 × しきい値) + 2) 画素で決める）を超えて描かなかった三角形の数。振り分けのしきい値が保守的なら 0
                NORVES_LOG_INFO("MegaGeometryPass",
                                "SW_RASTER_OVERSIZE=%u frame=%llu epoch_frame=%lld",
                                stats[9],
                                static_cast<unsigned long long>(pending.RenderFrame),
                                static_cast<long long>(pending.EpochFrame));
            }
            // 描かれなかったクラスタの数（0 が合格）と、インスタンス数に比例して膨らむバッファの大きさ
            // （visibility_bytes は撮影のスクリプトが読む鍵として残し、クラスタごとの「見えた」印を持たないので常に 0）。
            // bvh_overflow は BVH のたどりの固定容量の列を超えて判定から落ちた要素の数（0 が合格）、bvh_pass2_fallback は
            // 2 パス目へ回した列が溢れて全部の根を判定し直したか、bvh_node_peak・bvh_leaf_peak は節の列の 1 段・葉の列へ
            // 積もうとした数の最大（容量を超えた分も含む）。BVH の列（bvh_queue_bytes）は本数によらず一定。
            // visible_list_* は可視クラスタの全体の列（全パス通しの固定容量）: 枠（要素数・バイト数）、このフレームの溢れ
            // （積もうとした数 − 容量。列を確保できなかったときは容量 0 で、積もうとした数がそのまま溢れ。0 が合格）、
            // 積もうとした数の最大（読み戻したフレームから）
#if NORVES_BUILD_DEVELOPMENT
            const auto bufferBytes = [](const RHI::BufferPtr &buffer) -> unsigned long long
            { return buffer ? static_cast<unsigned long long>(buffer->GetSize()) : 0ull; };
            const uint32_t visibleListCapacity = pending.VisibleListCapacity;
            GpuSceneVramStats sceneVram;
            Container::AnsiString devicePeakBuffers;
            {
                Thread::ScopedLock lock(m_GpuSceneVramMutex);
                sceneVram = m_GpuSceneVramStats;
                if (sceneVram.Device.PeakBytes > m_LastLoggedGpuSceneDevicePeakBytes)
                {
                    devicePeakBuffers = m_GpuSceneDevicePeakBuffers;
                    m_LastLoggedGpuSceneDevicePeakBytes = sceneVram.Device.PeakBytes;
                }
            }
            constexpr double BytesPerMiB = 1024.0 * 1024.0;
            NORVES_LOG_INFO("MegaGeometryPass",
                            "MEGA_CAPACITY draw_dropped=%u max_draw_count=%u command_capacity=%u "
                            "visibility_bytes=%llu indirect_bytes=%llu draw_info_bytes=%llu draw_extra_bytes=%llu "
                            "bvh_queue_bytes=%llu bvh_pass2_bytes=%llu bvh_overflow=%u bvh_pass2_fallback=%u "
                            "bvh_node_peak=%u bvh_leaf_peak=%u "
                            "visible_list_capacity=%u visible_list_bytes=%llu visible_list_overflow=%u visible_list_peak=%u "
                            "sw_raster_bytes=%llu "
                            "scene_vram_live_mb=%.1f scene_vram_peak_mb=%.1f "
                            "scene_vram_device_live_mb=%.1f scene_vram_device_pending_mb=%.1f "
                            "scene_vram_device_peak_mb=%.1f scene_vram_device_peak_frame=%llu "
                            "scene_vram_dev_only_device_mb=%.1f scene_vram_host_mb=%.1f "
                            "scene_vram_all_device_peak_mb=%.1f scene_vram_host_peak_mb=%.1f "
                            "scene_vram_dev_only_device_live_mb=%.1f scene_vram_dev_only_device_pending_mb=%.1f "
                            "scene_vram_host_live_mb=%.1f scene_vram_host_pending_mb=%.1f "
                            "scene_vram_host_maybe_device_live_mb=%.1f scene_vram_host_maybe_device_pending_mb=%.1f "
                            "frame=%llu epoch_frame=%lld",
                            stats[11],
                            m_Settings.MaxDrawCount,
                            m_CommandCapacity,
                            0ull,
                            bufferBytes(m_IndirectDrawBuffer),
                            bufferBytes(m_DrawInfoBuffer),
                            bufferBytes(m_DrawExtraBuffer),
                            bufferBytes(m_BvhQueueBuffer),
                            bufferBytes(m_BvhPass2Buffer),
                            stats[12],
                            stats[13],
                            stats[14],
                            stats[15],
                            visibleListCapacity,
                            bufferBytes(m_VisibleListBuffer),
                            visibleListAttempted > visibleListCapacity ? visibleListAttempted - visibleListCapacity : 0u,
                            m_VisibleListPeak,
                            bufferBytes(m_SwRasterBuffer),
                            static_cast<double>(sceneVram.All.LiveBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.All.PeakBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Device.LiveBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Device.PendingBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Device.PeakBytes) / BytesPerMiB,
                            static_cast<unsigned long long>(sceneVram.Device.PeakFrame),
                            static_cast<double>(sceneVram.DevelopmentOnlyDevice.LiveBytes + sceneVram.DevelopmentOnlyDevice.PendingBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Host.LiveBytes + sceneVram.Host.PendingBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.AllDevice.PeakBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Host.PeakBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.DevelopmentOnlyDevice.LiveBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.DevelopmentOnlyDevice.PendingBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Host.LiveBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.Host.PendingBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.HostMaybeDevice.LiveBytes) / BytesPerMiB,
                            static_cast<double>(sceneVram.HostMaybeDevice.PendingBytes) / BytesPerMiB,
                            static_cast<unsigned long long>(pending.RenderFrame),
                            static_cast<long long>(pending.EpochFrame));
            if (!devicePeakBuffers.empty())
            {
                NORVES_LOG_INFO("MegaGeometryPass",
                                "MEGA_SCENE_VRAM_PEAK frame=%llu device_mb=%.1f live_mb=%.1f pending_mb=%.1f buffers=%s",
                                static_cast<unsigned long long>(sceneVram.Device.PeakFrame),
                                static_cast<double>(sceneVram.Device.PeakBytes) / BytesPerMiB,
                                static_cast<double>(sceneVram.Device.PeakLiveBytes) / BytesPerMiB,
                                static_cast<double>(sceneVram.Device.PeakPendingBytes) / BytesPerMiB,
                                devicePeakBuffers.c_str());
            }
#endif
            m_bStatsLoggedOnce = true;
        }
    }

} // namespace NorvesLib::Core::Rendering
