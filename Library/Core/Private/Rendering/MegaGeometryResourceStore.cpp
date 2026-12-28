#include "Rendering/MegaGeometryResourceStore.h"

#include "Rendering/GpuRetireQueue.h"
#include "Rendering/MegaGeometry/GeometryPageLinks.h"
#include "Rendering/MegaGeometry/LODHierarchyBuilder.h"
#include "Rendering/MegaGeometry/MegaGeometryBvhSelection.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/TileUploader.h"
#include "RHI/IBuffer.h"
#include "RHI/IDevice.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using LoadProfileClock = std::chrono::steady_clock;

        LoadProfileClock::time_point LoadProfileNow()
        {
            return LoadProfileClock::now();
        }

        double LoadProfileElapsedMs(LoadProfileClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(LoadProfileClock::now() - startTime).count();
        }

        // 1回にリングへ積むチャンクの大きさ。リング（32 MiB）とフレームのコピー量の上限より十分小さくする
        constexpr uint64_t UploadChunkBytes = 4ull * 1024ull * 1024ull;
        // 区画の中の各領域の整列。storage buffer の範囲のオフセット（minStorageBufferOffsetAlignment の上限 256）を満たす
        constexpr uint64_t RegionAlignmentBytes = GeometryPool::DefaultAlignmentBytes;
        // ページを流すメッシュの塊に残しておくページの置き場の見込みは、流すページの区画の合計のこの分の 1。
        // 1 つの視点で常駐するのは、各メッシュのページのうち見えている所の要る段だけなので、全部は見込まない
        constexpr uint64_t PageRoomDivisor = 4;

        // 置き場の見込みの分母。撮り比べのため、環境変数 NORVES_GEOMETRY_PAGE_ROOM_DIVISOR（1〜64）で替えられる
        // （開発ビルドだけ。最初に呼ばれたときに 1 回だけ読む）。見込みの合計がジオメトリの目標を超えると、
        // 収まらないメッシュは見込みを諦めて詰め込まれる（Game の --wasteland-finest-lod は分母を替えず、塊を大きくして分け置く）
        uint64_t ResolvePageRoomDivisor()
        {
#if NORVES_BUILD_DEVELOPMENT
            static const uint64_t divisor = []()
            {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
                const char *text = std::getenv("NORVES_GEOMETRY_PAGE_ROOM_DIVISOR");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
                if (text != nullptr && text[0] != '\0')
                {
                    char *end = nullptr;
                    const unsigned long value = std::strtoul(text, &end, 10);
                    if (end != text && *end == '\0' && value >= 1ul && value <= 64ul)
                    {
                        return static_cast<uint64_t>(value);
                    }
                }
                return PageRoomDivisor;
            }();
            return divisor;
#else
            return PageRoomDivisor;
#endif
        }

        // ページを流すメッシュを分け置く塊の数。既定の 1 は、見込みの収まる最初の塊へ置く。2 以上（環境変数
        // NORVES_GEOMETRY_POOL_SPREAD、2〜8。開発ビルドだけ。最初に呼ばれたときに 1 回だけ読む）は、塊がその数に満たない間は
        // 塊を足し、そろったら見込みの合計が最も少ない塊へ置く。読み込みの順に隣り合う区画が別々の塊に入り、1 つの視点の
        // ページの需要が塊どうしで分かれる（比較の撮影 Game の --wasteland-finest-lod が、見える地形を全部最も細かい段で描くため）
        uint32_t ResolvePoolSpread()
        {
#if NORVES_BUILD_DEVELOPMENT
            static const uint32_t spread = []()
            {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
                const char *text = std::getenv("NORVES_GEOMETRY_POOL_SPREAD");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
                if (text != nullptr && text[0] != '\0')
                {
                    char *end = nullptr;
                    const unsigned long value = std::strtoul(text, &end, 10);
                    if (end != text && *end == '\0' && value >= 2ul && value <= 8ul)
                    {
                        return static_cast<uint32_t>(value);
                    }
                }
                return 1u;
            }();
            return spread;
#else
            return 1u;
#endif
        }

        constexpr uint64_t AlignUpBytes(uint64_t value, uint64_t alignment)
        {
            return (value + alignment - 1) / alignment * alignment;
        }
    }

    // 区画の返却先の待ち行列への窓口。区画の持ち主がストア（と待ち行列）より長く生きても、閉じた後は触らない
    struct MegaGeometryRetireSink
    {
        Thread::Mutex Mutex;
        GpuRetireQueue *Queue = nullptr;
    };

    /**
     * @brief プールの区画の共有の持ち主
     *
     * ストアのエントリと、区画を参照するレイトレーシングのスナップショットが共有する。最後の参照が消えたときに、
     * 区画を GpuRetireQueue へ渡す（最後に使った提出の完了まで空きへ戻らない）。待ち行列が無ければすぐ返す。
     */
    class MegaGeometryRegionHolder final
    {
    public:
        MegaGeometryRegionHolder(GeometryPool::RegionLease lease, Container::TSharedPtr<MegaGeometryRetireSink> sink)
            : Lease(std::move(lease)),
              m_Sink(std::move(sink))
        {
        }

        ~MegaGeometryRegionHolder()
        {
            if (!Lease.IsValid())
            {
                return;
            }
            if (m_Sink)
            {
                Thread::ScopedLock lock(m_Sink->Mutex);
                if (m_Sink->Queue)
                {
                    // 空きへ戻るまで、塊の返却待ちの量に数える（ストリーマが、返却を待たずにページを外し続けないため）
                    Lease.MarkRetiring();
                    m_Sink->Queue->Retire(std::move(Lease));
                    return;
                }
            }
            Lease.Reset();
        }

        MegaGeometryRegionHolder(const MegaGeometryRegionHolder &) = delete;
        MegaGeometryRegionHolder &operator=(const MegaGeometryRegionHolder &) = delete;

        GeometryPool::RegionLease Lease;

    private:
        Container::TSharedPtr<MegaGeometryRetireSink> m_Sink;
    };

    MegaGeometryResourceStore::MegaGeometryResourceStore(Container::TSharedPtr<RHI::IDevice> device,
                                                         Thread::Atomic<uint64_t> &nextHandleId,
                                                         GeometryPool *pool,
                                                         TileUploader *uploader,
                                                         GpuRetireQueue *retireQueue)
        : m_Device(std::move(device)),
          m_NextHandleId(nextHandleId),
          m_Pool(pool),
          m_Uploader(uploader),
          m_RetireQueue(retireQueue),
          m_RetireSink(Container::MakeShared<MegaGeometryRetireSink>())
    {
        m_RetireSink->Queue = retireQueue;
    }

    MegaGeometryResourceStore::~MegaGeometryResourceStore()
    {
        // 区画の持ち主がこの後まで生きても、破棄済みかもしれない待ち行列へは渡さない
        Thread::ScopedLock lock(m_RetireSink->Mutex);
        m_RetireSink->Queue = nullptr;
    }

    MegaGeometry::MegaMeshHandle MegaGeometryResourceStore::CreateMegaMesh(
        const MegaGeometry::MegaMeshCreateInfo &createInfo)
    {
        if (!m_Device || !m_Pool || !m_Uploader || !createInfo.VertexData || !createInfo.IndexData)
        {
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        if (createInfo.VertexDataSize == 0 || createInfo.IndexCount == 0 || createInfo.Clusters.empty())
        {
            NORVES_LOG_ERROR("MegaGeometryResources", "Invalid MegaMesh create info: %s",
                             createInfo.DebugName.c_str());
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        // プールの頂点は 32 バイト刻み（位置・法線・UV）だけを受ける。描画の頂点の結び付け（MegaGeometryPass）・ページの配置・
        // RT の BLAS の入力と当たりの頂点の読み出しは、どれもプールの頂点をこの刻みで読む（別の刻みは複製しても描けない）
        if (createInfo.VertexStride != MegaGeometry::GeometryPageLayout::VertexStrideBytes)
        {
            NORVES_LOG_ERROR("MegaGeometryResources", "MegaMesh の頂点の刻みが %llu バイトではありません: %s stride=%u",
                             static_cast<unsigned long long>(MegaGeometry::GeometryPageLayout::VertexStrideBytes),
                             createInfo.DebugName.c_str(), createInfo.VertexStride);
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        if (!std::isfinite(createInfo.Material.Metallic) || !std::isfinite(createInfo.Material.Roughness) ||
            !std::isfinite(createInfo.Material.OcclusionStrength))
        {
            NORVES_LOG_ERROR("MegaGeometryResources", "材質の定数が有限値ではありません");
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        float canonicalEmissiveColor[3] = {0.0f, 0.0f, 0.0f};
        float canonicalEmissiveLuminanceNits = 0.0f;
        if (!TryBuildCanonicalEmissive(createInfo.Material.EmissiveColor,
                                       createInfo.Material.EmissiveLuminanceNits,
                                       canonicalEmissiveColor,
                                       canonicalEmissiveLuminanceNits))
        {
            NORVES_LOG_ERROR("MegaGeometryResources", "Invalid MegaMesh emissive material: %s",
                             createInfo.DebugName.c_str());
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        MegaGeometry::MegaMeshMaterial canonicalMaterial = createInfo.Material;
        if (!std::isfinite(canonicalMaterial.NormalScale))
        {
            canonicalMaterial.NormalScale = 1.0f;
        }
        for (uint32_t index = 0; index < ShadingParamCount; ++index)
        {
            canonicalMaterial.ShadingParams[index] = SanitizeShadingParam(createInfo.Material.ShadingParams[index]);
        }
        canonicalMaterial.EmissiveColor[0] = canonicalEmissiveColor[0];
        canonicalMaterial.EmissiveColor[1] = canonicalEmissiveColor[1];
        canonicalMaterial.EmissiveColor[2] = canonicalEmissiveColor[2];
        canonicalMaterial.EmissiveLuminanceNits = canonicalEmissiveLuminanceNits;

        // GPU へ転送する前に、必要なら LOD 階層を作る。
        const void *uploadVertexData = createInfo.VertexData;
        size_t uploadVertexDataSize = createInfo.VertexDataSize;
        const uint32_t *uploadIndexData = createInfo.IndexData;
        uint32_t uploadIndexCount = createInfo.IndexCount;
        uint32_t uploadVertexCount = createInfo.VertexCount;
        const Container::VariableArray<MegaGeometry::MeshCluster> *uploadClusters = &createInfo.Clusters;
        BoundingSphere uploadTotalBounds = createInfo.TotalBounds;

        const MeshVertexExtra *uploadExtraVertexData = createInfo.ExtraVertexData;
        if (uploadExtraVertexData && createInfo.ExtraVertexCount != createInfo.VertexCount)
        {
            NORVES_LOG_WARNING("MegaGeometryResources",
                               "頂点数と拡張頂点数が異なるため、拡張頂点を使いません: %s vertices=%u extra_vertices=%u",
                               createInfo.DebugName.c_str(), createInfo.VertexCount, createInfo.ExtraVertexCount);
            uploadExtraVertexData = nullptr;
        }

        MegaGeometry::LODHierarchy lodHierarchy;

        // 焼き込み済みの階層（NVMESH v1）は全段のクラスタが揃っているので、実行時には構築しない
        if (createInfo.bBakedLODHierarchy)
        {
            // クラスタの頂点・インデックスの範囲が、渡されたバッファの中に収まっていることを確かめる
            // （範囲外を読むクラスタをGPUへ渡さない）。親の誤差は自分の誤差以上で、値が有限でなければならない
            for (const MegaGeometry::MeshCluster &cluster : createInfo.Clusters)
            {
                const uint64_t indexEnd = static_cast<uint64_t>(cluster.IndexOffset) + cluster.IndexCount;
                const uint64_t vertexEnd = static_cast<uint64_t>(cluster.VertexOffset) + cluster.VertexCount;
                const bool bRoot = cluster.GroupId == MegaGeometry::INVALID_CLUSTER_GROUP_ID;
                const bool bErrorValid = std::isfinite(cluster.LODError) && cluster.LODError >= 0.0f &&
                                         (bRoot || (std::isfinite(cluster.ParentError) &&
                                                    cluster.ParentError >= cluster.LODError));
                if (cluster.VertexOffset < 0 || indexEnd > createInfo.IndexCount ||
                    vertexEnd > createInfo.VertexCount || !bErrorValid)
                {
                    NORVES_LOG_ERROR("MegaGeometryResources", "焼き込み済みLOD階層のクラスタが不正です: %s",
                                     createInfo.DebugName.c_str());
                    return MegaGeometry::MegaMeshHandle::Invalid();
                }
            }

            // フォールバックの段は、影とレイトレーシングが1回の範囲で描くので、範囲が三角形の単位で
            // インデックスの中に収まり、全ての頂点の番号が頂点の数より小さいことを確かめる。
            if (createInfo.FallbackIndexCount > 0u)
            {
                const uint64_t fallbackEnd =
                    static_cast<uint64_t>(createInfo.FallbackIndexOffset) + createInfo.FallbackIndexCount;
                bool bFallbackValid = createInfo.IndexData != nullptr && createInfo.FallbackIndexCount % 3u == 0u &&
                                      createInfo.FallbackIndexOffset % 3u == 0u && fallbackEnd <= createInfo.IndexCount &&
                                      std::isfinite(createInfo.FallbackError) && createInfo.FallbackError >= 0.0f;
                for (uint32_t i = 0; bFallbackValid && i < createInfo.FallbackIndexCount; ++i)
                {
                    bFallbackValid = createInfo.IndexData[createInfo.FallbackIndexOffset + i] < createInfo.VertexCount;
                }
                if (!bFallbackValid)
                {
                    NORVES_LOG_ERROR("MegaGeometryResources", "焼き込み済みLOD階層のフォールバックの段が不正です: %s",
                                     createInfo.DebugName.c_str());
                    return MegaGeometry::MegaMeshHandle::Invalid();
                }
            }
        }

        // グループの BVH（NVMESH v1.1）。焼き込み済みの階層にだけ付き、GPU は節を段ごとの列へ積んでたどるので、
        // 構造（幅優先の並び・全クラスタがちょうど1つの葉に入る）が正しいものだけを受ける
        Container::VariableArray<uint32_t> groupBVHLevelNodeCounts;
        uint32_t groupBVHLeafCount = 0;
        if (!createInfo.GroupBVH.empty())
        {
            if (!createInfo.bBakedLODHierarchy ||
                !MegaGeometry::AnalyzeGroupBVH(createInfo.GroupBVH, static_cast<uint32_t>(createInfo.Clusters.size()),
                                               groupBVHLevelNodeCounts, groupBVHLeafCount))
            {
                NORVES_LOG_ERROR("MegaGeometryResources", "グループの BVH が不正です: %s", createInfo.DebugName.c_str());
                return MegaGeometry::MegaMeshHandle::Invalid();
            }
        }

        if (createInfo.bBuildLODHierarchy && !createInfo.bBakedLODHierarchy && createInfo.Clusters.size() > 1)
        {
            MegaGeometry::LODBuildSettings lodSettings;
            lodSettings.SimplificationRatio = createInfo.LODSimplificationRatio;
            lodSettings.MaxLODLevels = createInfo.MaxLODLevels;
            lodSettings.MinTrianglesForLOD = createInfo.MinTrianglesForLOD;

            lodHierarchy = MegaGeometry::LODHierarchyBuilder::Build(
                createInfo.VertexData,
                createInfo.VertexCount,
                createInfo.VertexStride,
                createInfo.IndexData,
                createInfo.IndexCount,
                lodSettings);

            if (!lodHierarchy.AllClusters.empty())
            {
                uploadVertexData = lodHierarchy.AllVertices.data();
                uploadVertexDataSize = lodHierarchy.AllVertices.size();
                uploadIndexData = lodHierarchy.AllIndices.data();
                uploadIndexCount = static_cast<uint32_t>(lodHierarchy.AllIndices.size());
                uploadVertexCount = lodHierarchy.TotalVertexCount;
                uploadClusters = &lodHierarchy.AllClusters;
                uploadTotalBounds = lodHierarchy.TotalBounds;
                if (uploadExtraVertexData)
                {
                    NORVES_LOG_WARNING("MegaGeometryResources",
                                       "LOD 階層の構築で頂点の対応が変わるため、拡張頂点を使いません: %s",
                                       createInfo.DebugName.c_str());
                    uploadExtraVertexData = nullptr;
                }

                NORVES_LOG_INFO("MegaGeometryResources",
                                "LOD hierarchy build succeeded: %s (%u levels, %u clusters)",
                                createInfo.DebugName.c_str(),
                                lodHierarchy.LODLevelCount,
                                static_cast<uint32_t>(lodHierarchy.AllClusters.size()));
            }
        }

        // BVH を持たずに渡されたメッシュ（v1.0・手続き・実行時に作るメッシュ）に、葉 8 クラスタ以下のグループの BVH を作る。
        // 葉は並べ替えの表の連続した範囲で、クラスタの記録は並べ替えない。インデックスの後ろに節と並べ替えの表を書き、
        // 描画は BVH の経路でたどる（葉のクラスタの判定が表でクラスタの番号を引く）
        MegaGeometry::BuiltClusterBVH builtBVH;
        bool bUploadBuiltBVH = false;
        if (createInfo.GroupBVH.empty())
        {
            const LoadProfileClock::time_point bvhStart = LoadProfileNow();
            const bool bBuilt = MegaGeometry::BuildClusterBVH(*uploadClusters, builtBVH);
            const double bvhBuildMs = LoadProfileElapsedMs(bvhStart);
            uint32_t bvhViolations = bBuilt ? 0u : 1u;
#if NORVES_BUILD_DEVELOPMENT
            if (bBuilt)
            {
                bvhViolations = MegaGeometry::ValidateClusterBVH(*uploadClusters, builtBVH);
            }
#endif
            NORVES_LOG_INFO("MegaGeometryResources",
                            "MEGA_BVH_BUILD mesh=\"%s\" built=%d clusters=%u nodes=%u leaves=%u levels=%u "
                            "violations=%u build_ms=%.3f",
                            createInfo.DebugName.c_str(), bBuilt ? 1 : 0, static_cast<uint32_t>(uploadClusters->size()),
                            static_cast<uint32_t>(builtBVH.Nodes.size()), builtBVH.LeafCount,
                            static_cast<uint32_t>(builtBVH.LevelNodeCounts.size()), bvhViolations, bvhBuildMs);
            if (bvhViolations > 0u)
            {
                // 約束を破った BVH は GPU へ書かず、このメッシュは平らなクラスタの列で判定する
                NORVES_LOG_ERROR("MegaGeometryResources", "実行時に作ったグループの BVH が約束を破っています: %s violations=%u",
                                 createInfo.DebugName.c_str(), bvhViolations);
            }
            else
            {
                bUploadBuiltBVH = true;
                groupBVHLevelNodeCounts = builtBVH.LevelNodeCounts;
                groupBVHLeafCount = builtBVH.LeafCount;
            }
        }

        // ページの親子の関係(クラスタごとの子のページ)とメッシュのページの数を、グループの表から求める。
        // 焼き込み済みの階層だけがページを持つ。それ以外は 1 ページで常駐のまま
        Container::VariableArray<uint32_t> childPageIds;
        MegaGeometry::GeometryPageLinkResult pageLinks;
        if (createInfo.bBakedLODHierarchy)
        {
            if (!MegaGeometry::ComputeGeometryPageLinks(*uploadClusters, createInfo.ClusterGroups, childPageIds, pageLinks))
            {
                NORVES_LOG_ERROR("MegaGeometryResources", "クラスタのページの番号が不正です: %s", createInfo.DebugName.c_str());
                return MegaGeometry::MegaMeshHandle::Invalid();
            }
            if (pageLinks.SplitGroups > 0 || pageLinks.AmbiguousClusters > 0)
            {
                NORVES_LOG_WARNING("MegaGeometryResources",
                                   "ページの親子の関係を決められない箇所があります（該当のページは常駐のまま固定します"
                                   "）: %s split_groups=%u ambiguous_clusters=%u pinned_pages=%u",
                                   createInfo.DebugName.c_str(), pageLinks.SplitGroups, pageLinks.AmbiguousClusters,
                                   static_cast<uint32_t>(pageLinks.PinnedPages.size()));
            }
        }

        // 根のページに転送量を絞る前に、後から読み込むページも含めて箱を求める。
        const size_t vertexStride = createInfo.VertexStride;
        const size_t boundsVertexCount = std::min<size_t>(uploadVertexCount, uploadVertexDataSize / vertexStride);
        const auto* vertexBytesForBounds = static_cast<const uint8_t*>(uploadVertexData);
        BoundingBox localBounds = BoundingBox::CreateInvalid();
        for (size_t i = 0; i < boundsVertexCount; ++i)
        {
            float position[3];
            std::memcpy(position, vertexBytesForBounds + i * vertexStride, sizeof(position));
            if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2]))
            {
                localBounds = BoundingBox::CreateInvalid();
                break;
            }
            localBounds.Expand(position[0], position[1], position[2]);
        }

        // ページをストリーミングするか。根のページの頂点・インデックスだけを区画へ書き、残りは要求から読む。
        // ページの範囲が整っていない・親子の関係を決められず固定するページがある（常駐のまま保つ必要がある）メッシュは、
        // ストリーミングせず全てを常駐させる。
        MegaGeometry::GeometryPageLayout::RootExtent rootExtent;
        bool bStreamPages = false;
        Container::VariableArray<uint32_t> residentIndices;
        uint32_t residentFallbackOffset = createInfo.FallbackIndexOffset;
        if (m_bPageStreamingEnabled && createInfo.bBakedLODHierarchy && createInfo.PageSource &&
            createInfo.Pages.size() >= 2)
        {
            if (!pageLinks.PinnedPages.empty())
            {
                NORVES_LOG_WARNING("MegaGeometryResources",
                                   "常駐のまま固定するページがあるため、全てのページを常駐させます: %s pinned_pages=%u",
                                   createInfo.DebugName.c_str(), static_cast<uint32_t>(pageLinks.PinnedPages.size()));
            }
            else if (createInfo.VertexStride != MegaGeometry::GeometryPageLayout::VertexStrideBytes ||
                     pageLinks.PageCount != createInfo.Pages.size() ||
                     !MegaGeometry::GeometryPageLayout::ValidatePages(
                         createInfo.Pages, createInfo.Clusters, createInfo.VertexCount, createInfo.IndexCount,
                         createInfo.IndexData, createInfo.FallbackIndexOffset, createInfo.FallbackIndexCount, rootExtent) ||
                     rootExtent.PageCount >= createInfo.Pages.size())
            {
                NORVES_LOG_WARNING("MegaGeometryResources",
                                   "ページの範囲が整っていないため、全てのページを常駐させます: %s pages=%u",
                                   createInfo.DebugName.c_str(), static_cast<uint32_t>(createInfo.Pages.size()));
            }
            else
            {
                bStreamPages = true;
                // 区画へ書くのは、根のページの頂点（先頭から連続）と、根のページのインデックスに続けたフォールバック
                residentIndices.reserve(static_cast<size_t>(rootExtent.IndexCount) + createInfo.FallbackIndexCount);
                residentIndices.insert(residentIndices.end(), createInfo.IndexData,
                                       createInfo.IndexData + rootExtent.IndexCount);
                residentIndices.insert(residentIndices.end(), createInfo.IndexData + createInfo.FallbackIndexOffset,
                                       createInfo.IndexData + createInfo.FallbackIndexOffset +
                                           createInfo.FallbackIndexCount);
                uploadVertexCount = rootExtent.VertexCount;
                uploadVertexDataSize =
                    static_cast<size_t>(rootExtent.VertexCount) * MegaGeometry::GeometryPageLayout::VertexStrideBytes;
                uploadIndexData = residentIndices.data();
                uploadIndexCount = static_cast<uint32_t>(residentIndices.size());
                residentFallbackOffset = MegaGeometry::GeometryPageLayout::ComputeResidentFallbackOffset(rootExtent);
            }
        }

        // 区画の大きさを決める。クラスタ・頂点・インデックスの順に 256 バイト整列で1つの区画へ並べる
        // （クラスタは storage buffer の範囲として結ぶので、区画の先頭＝プールの整列の位置に置く）。
        const uint64_t vertexBytes = static_cast<uint64_t>(uploadVertexDataSize);
        const uint64_t indexBytes = static_cast<uint64_t>(uploadIndexCount) * sizeof(uint32_t);
        const uint64_t clusterBytes =
            static_cast<uint64_t>(uploadClusters->size()) * sizeof(MegaGeometry::GPUClusterData);
        const uint64_t clusterRegionOffset = 0;
        const uint64_t vertexRegionOffset = AlignUpBytes(clusterBytes, RegionAlignmentBytes);
        const uint64_t indexRegionOffset = AlignUpBytes(vertexRegionOffset + vertexBytes, RegionAlignmentBytes);
        // グループの BVH はインデックスの後ろに置く。実行時に作った BVH は、節の配列の直後にクラスタの並べ替えの表（uint32）を続ける
        const uint32_t groupBVHNodeCount = bUploadBuiltBVH ? static_cast<uint32_t>(builtBVH.Nodes.size())
                                                           : static_cast<uint32_t>(createInfo.GroupBVH.size());
        const uint64_t groupBVHNodeBytes = static_cast<uint64_t>(groupBVHNodeCount) * sizeof(MegaGeometry::GPUGroupBVHNode);
        const uint64_t groupBVHBytes =
            groupBVHNodeBytes + (bUploadBuiltBVH ? static_cast<uint64_t>(builtBVH.ClusterOrder.size()) * sizeof(uint32_t) : 0ull);
        const uint64_t groupBVHRegionOffset =
            groupBVHBytes > 0 ? AlignUpBytes(indexRegionOffset + indexBytes, RegionAlignmentBytes) : 0;
        uint64_t regionBytes = groupBVHBytes > 0 ? groupBVHRegionOffset + groupBVHBytes : indexRegionOffset + indexBytes;

        // 常駐する頂点の分だけ、区画の末尾に 16 バイト整列で拡張頂点を置く。拡張がなければ余白も足さない。
        uint64_t extraRegionOffset = 0;
        uint64_t extraVertexBytes = 0;
        int32_t extraVertexBias = MegaGeometry::MEGA_EXTRA_VERTEX_BIAS_NONE;
        if (uploadExtraVertexData && uploadVertexCount > 0)
        {
            extraRegionOffset = AlignUpBytes(regionBytes, sizeof(MeshVertexExtra));
            extraVertexBytes = static_cast<uint64_t>(uploadVertexCount) * sizeof(MeshVertexExtra);
            regionBytes = extraRegionOffset + extraVertexBytes;
            extraVertexBias = static_cast<int32_t>((extraRegionOffset - vertexRegionOffset) / sizeof(MeshVertexExtra));
        }

        // ストリーミングするページの区画の合計と、メッシュと同じ塊に残しておくページの置き場の見込み
        uint64_t streamedPageBytes = 0;
        if (bStreamPages)
        {
            for (size_t pageId = rootExtent.PageCount; pageId < createInfo.Pages.size(); ++pageId)
            {
                streamedPageBytes += MegaGeometry::GeometryPageLayout::ComputePageRegionLayout(
                                         createInfo.Pages[pageId].VertexCount, createInfo.Pages[pageId].IndexCount,
                                         uploadExtraVertexData != nullptr)
                                         .RegionBytes;
            }
        }
        const uint64_t reservedPageBytes = streamedPageBytes / ResolvePageRoomDivisor();

        auto stageStartTime = LoadProfileNow();
        GeometryPool::RegionLease lease = AllocateMeshRegion(regionBytes, reservedPageBytes);
        if (!lease.IsValid())
        {
            NORVES_LOG_INFO(
                "AssetLoadProfile",
                "stage=megamesh_gpu_upload role=main_render debug_name=\"%s\" vertex_bytes=%llu index_bytes=%llu "
                "cluster_bytes=%llu vertex_ms=0.000 index_ms=0.000 cluster_ms=0.000 success=0",
                createInfo.DebugName.c_str(), static_cast<unsigned long long>(vertexBytes),
                static_cast<unsigned long long>(indexBytes), static_cast<unsigned long long>(clusterBytes));
            NORVES_LOG_ERROR("MegaGeometryResources",
                             "ジオメトリのプールに MegaMesh の区画を確保できません: %s (%llu バイト)",
                             createInfo.DebugName.c_str(), static_cast<unsigned long long>(regionBytes));
            return MegaGeometry::MegaMeshHandle::Invalid();
        }
        // クラスタの storage buffer の範囲のオフセットは 32 ビット（ディスクリプタの更新の引数）に収める
        if (lease.GetOffsetBytes() + clusterRegionOffset + clusterBytes > UINT32_MAX)
        {
            NORVES_LOG_ERROR("MegaGeometryResources", "MegaMesh のクラスタ領域が 32 ビットのオフセットの範囲を超えています: %s",
                             createInfo.DebugName.c_str());
            return MegaGeometry::MegaMeshHandle::Invalid();
        }
        const uint32_t meshBlockIndex = lease.GetBlockIndex();
        const double allocateMs = LoadProfileElapsedMs(stageStartTime);

        // クラスタのデータの storage buffer を作る。
        // MeshCluster を GPUClusterData へ変換する。
        Container::VariableArray<MegaGeometry::GPUClusterData> gpuClusters;
        gpuClusters.reserve(uploadClusters->size());
        for (size_t clusterIndex = 0; clusterIndex < uploadClusters->size(); ++clusterIndex)
        {
            const auto &cluster = (*uploadClusters)[clusterIndex];
            MegaGeometry::GPUClusterData gpuCluster{};
            gpuCluster.ChildPageId = MegaGeometry::INVALID_PAGE_ID;
            gpuCluster.ExtraVertexBias = bStreamPages && cluster.PageId >= rootExtent.PageCount
                                             ? MegaGeometry::MEGA_EXTRA_VERTEX_BIAS_NONE
                                             : extraVertexBias;
            gpuCluster.BoundsCenterX = cluster.Bounds.CenterX;
            gpuCluster.BoundsCenterY = cluster.Bounds.CenterY;
            gpuCluster.BoundsCenterZ = cluster.Bounds.CenterZ;
            gpuCluster.BoundsRadius = cluster.Bounds.Radius;
            gpuCluster.ConeAxisX = cluster.ConeAxisX;
            gpuCluster.ConeAxisY = cluster.ConeAxisY;
            gpuCluster.ConeAxisZ = cluster.ConeAxisZ;
            gpuCluster.ConeCutoff = cluster.ConeCutoff;
            gpuCluster.IndexOffset = cluster.IndexOffset;
            gpuCluster.IndexCount = cluster.IndexCount;
            gpuCluster.VertexOffset = cluster.VertexOffset;
            gpuCluster.MaterialIndex = cluster.MaterialIndex;
            gpuCluster.LODLevel = cluster.LODLevel;
            gpuCluster.LODError = cluster.LODError;
            gpuCluster.ParentStart = cluster.ParentStart;
            gpuCluster.ParentCount = cluster.ParentCount;
            if (createInfo.bBakedLODHierarchy)
            {
                // 根は親のグループが無く、親の誤差は判定に使わない（シェーダーは GroupId で根を見分ける）
                gpuCluster.Flags = MegaGeometry::GPU_CLUSTER_FLAG_BAKED_LOD;
                gpuCluster.ParentCenterX = cluster.ParentBounds.CenterX;
                gpuCluster.ParentCenterY = cluster.ParentBounds.CenterY;
                gpuCluster.ParentCenterZ = cluster.ParentBounds.CenterZ;
                gpuCluster.ParentRadius = cluster.ParentBounds.Radius;
                gpuCluster.ParentError = cluster.ParentError;
                gpuCluster.GroupId = cluster.GroupId;
                gpuCluster.PageId = cluster.PageId;
                gpuCluster.ChildPageId = childPageIds[clusterIndex];
            }
            gpuClusters.push_back(gpuCluster);
        }
        // ストリーミングするメッシュ: 全体の位置のままの記録を残し（ページを区画へ置くときに書き換えて写す）、
        // 区画へ書く記録の、根のページ以外のクラスタの位置は空にする（ページが常駐するまで描かれない）
        Container::VariableArray<MegaGeometry::GPUClusterData> streamedClusterRecords;
        if (bStreamPages)
        {
            streamedClusterRecords = gpuClusters;
            for (size_t clusterIndex = 0; clusterIndex < gpuClusters.size(); ++clusterIndex)
            {
                if ((*uploadClusters)[clusterIndex].PageId >= rootExtent.PageCount)
                {
                    gpuClusters[clusterIndex].IndexOffset = 0;
                    gpuClusters[clusterIndex].VertexOffset = 0;
                }
            }
        }

        // 区画の中身を CPU 側に組み立てる（リングへ積むまで持つ。呼び出し側の頂点・インデックスは返った後に手放される）
        Container::VariableArray<uint8_t> stagedBytes(static_cast<size_t>(regionBytes));
        auto clusterStageStartTime = LoadProfileNow();
        std::memcpy(stagedBytes.data() + clusterRegionOffset, gpuClusters.data(), static_cast<size_t>(clusterBytes));
        const double clusterUploadMs = LoadProfileElapsedMs(clusterStageStartTime);
        auto vertexStageStartTime = LoadProfileNow();
        std::memcpy(stagedBytes.data() + vertexRegionOffset, uploadVertexData, static_cast<size_t>(vertexBytes));
        if (extraVertexBytes > 0)
        {
            std::memcpy(stagedBytes.data() + extraRegionOffset, uploadExtraVertexData,
                        static_cast<size_t>(extraVertexBytes));
        }
        const double vertexUploadMs = LoadProfileElapsedMs(vertexStageStartTime) + allocateMs;
        auto indexStageStartTime = LoadProfileNow();
        std::memcpy(stagedBytes.data() + indexRegionOffset, uploadIndexData, static_cast<size_t>(indexBytes));
        if (bUploadBuiltBVH)
        {
            // 葉の First・Count は並べ替えの表の位置なので、GPU が表を引くよう葉に印を付けて書く
            for (uint32_t nodeIndex = 0; nodeIndex < groupBVHNodeCount; ++nodeIndex)
            {
                MegaGeometry::GPUGroupBVHNode node = builtBVH.Nodes[nodeIndex];
                if ((node.Flags & MegaGeometry::GPU_GROUP_BVH_NODE_FLAG_LEAF) != 0u)
                {
                    node.Flags |= MegaGeometry::GPU_GROUP_BVH_NODE_FLAG_CLUSTER_ORDER;
                }
                std::memcpy(stagedBytes.data() + groupBVHRegionOffset + static_cast<size_t>(nodeIndex) * sizeof(node), &node,
                            sizeof(node));
            }
            std::memcpy(stagedBytes.data() + groupBVHRegionOffset + groupBVHNodeBytes, builtBVH.ClusterOrder.data(),
                        builtBVH.ClusterOrder.size() * sizeof(uint32_t));
        }
        else if (groupBVHBytes > 0)
        {
            std::memcpy(stagedBytes.data() + groupBVHRegionOffset, createInfo.GroupBVH.data(),
                        static_cast<size_t>(groupBVHBytes));
        }
        const double indexUploadMs = LoadProfileElapsedMs(indexStageStartTime);

        // ハンドルを確保して GPU データを登録する。
        auto handle = AllocateHandle<MegaGeometry::MegaMeshHandle>();

        MegaGeometry::MegaMeshGPUData gpuData;
        // 区画の持ち主を先に作り、描画・影・RT のスナップショットが複製して持てるようにする
        auto regionHolder = Container::MakeShared<MegaGeometryRegionHolder>(std::move(lease), m_RetireSink);
        const GeometryPool::RegionLease &leaseRef = regionHolder->Lease;
        gpuData.RegionOwner = regionHolder;
        gpuData.VertexBuffer = leaseRef.GetBufferHandle();
        gpuData.IndexBuffer = leaseRef.GetBufferHandle();
        gpuData.ClusterBuffer = leaseRef.GetBufferHandle();
        gpuData.VertexBufferOffsetBytes = leaseRef.GetOffsetBytes() + vertexRegionOffset;
        gpuData.IndexBufferOffsetBytes = leaseRef.GetOffsetBytes() + indexRegionOffset;
        gpuData.ClusterBufferOffsetBytes = leaseRef.GetOffsetBytes() + clusterRegionOffset;
        gpuData.VertexBufferBytes = vertexBytes;
        gpuData.IndexBufferBytes = indexBytes;
        gpuData.ClusterBufferBytes = clusterBytes;
        if (extraVertexBytes > 0)
        {
            gpuData.ExtraVertexBufferOffsetBytes = leaseRef.GetOffsetBytes() + extraRegionOffset;
            gpuData.ExtraVertexBufferBytes = extraVertexBytes;
        }
        if (groupBVHBytes > 0)
        {
            gpuData.GroupBVHBufferOffsetBytes = leaseRef.GetOffsetBytes() + groupBVHRegionOffset;
            gpuData.GroupBVHBufferBytes = groupBVHBytes;
            gpuData.GroupBVHNodeCount = groupBVHNodeCount;
            gpuData.GroupBVHLeafCount = groupBVHLeafCount;
            gpuData.GroupBVHLevelNodeCounts = groupBVHLevelNodeCounts;
        }
        gpuData.VertexCount = uploadVertexCount;
        gpuData.IndexCount = uploadIndexCount;
        gpuData.ClusterCount = static_cast<uint32_t>(uploadClusters->size());
        gpuData.TotalBounds = uploadTotalBounds;
        if (localBounds.IsValid())
        {
            gpuData.LocalBounds = localBounds;
            gpuData.bHasLocalBounds = true;
        }
        gpuData.LODBounds = createInfo.LODBounds.IsValid() ? createInfo.LODBounds : BoundingSphere{};
        gpuData.Material = canonicalMaterial;
        gpuData.DebugName = createInfo.DebugName;
        // 影とレイトレーシングに使う段（既定はLOD0）のクラスタが、頂点の基点が全て0で統合インデックスの
        // 中に隙間なく並んでいれば、その範囲を1回の描画で描ける（CSM・点光源の影・光線で使う）。
        const uint32_t shadowLODLevel = createInfo.ShadowLODLevel;
        uint64_t shadowIndexBegin = UINT64_MAX;
        uint64_t shadowIndexEnd = 0;
        uint64_t shadowIndexSum = 0;
        bool bShadowLevelDrawableAsOneRange = true;
        for (const auto &cluster : *uploadClusters)
        {
            if (cluster.LODLevel != shadowLODLevel)
            {
                continue;
            }
            if (cluster.VertexOffset != 0 || (bStreamPages && cluster.PageId >= rootExtent.PageCount))
            {
                bShadowLevelDrawableAsOneRange = false;
                break;
            }
            shadowIndexBegin = std::min<uint64_t>(shadowIndexBegin, cluster.IndexOffset);
            shadowIndexEnd = std::max<uint64_t>(shadowIndexEnd,
                                                static_cast<uint64_t>(cluster.IndexOffset) + cluster.IndexCount);
            shadowIndexSum += cluster.IndexCount;
        }
        const bool bShadowRangeValid = bShadowLevelDrawableAsOneRange && shadowIndexEnd > 0u &&
                                       shadowIndexBegin < shadowIndexEnd &&
                                       shadowIndexEnd - shadowIndexBegin == shadowIndexSum &&
                                       shadowIndexEnd <= uploadIndexCount;
        gpuData.ShadowFirstIndex = bShadowRangeValid ? static_cast<uint32_t>(shadowIndexBegin) : 0u;
        gpuData.ShadowIndexCount =
            bShadowRangeValid ? static_cast<uint32_t>(shadowIndexEnd - shadowIndexBegin) : 0u;
        gpuData.ShadowLODLevel = shadowLODLevel;

        // 段ごとの範囲と誤差（影へカスケード・光源からの距離に見合う段を選ぶため）。段の範囲の決め方は
        // 影の段と同じで、1回の範囲で描けない段は IndexCount を0にする。
        {
            uint32_t maxLevel = 0;
            for (const auto &cluster : *uploadClusters)
            {
                maxLevel = std::max(maxLevel, cluster.LODLevel);
            }
            struct LevelAccumulator
            {
                uint64_t Begin = UINT64_MAX;
                uint64_t End = 0;
                uint64_t Sum = 0;
                bool bDrawableAsOneRange = true;
            };
            Container::VariableArray<LevelAccumulator> accumulators(static_cast<size_t>(maxLevel) + 1u);
            gpuData.LevelRanges.resize(static_cast<size_t>(maxLevel) + 1u);
            for (const auto &cluster : *uploadClusters)
            {
                LevelAccumulator &accumulator = accumulators[cluster.LODLevel];
                MegaGeometry::MegaMeshLevelRange &range = gpuData.LevelRanges[cluster.LODLevel];
                range.Error = std::max(range.Error, cluster.LODError);
                if (cluster.VertexOffset != 0 || (bStreamPages && cluster.PageId >= rootExtent.PageCount))
                {
                    accumulator.bDrawableAsOneRange = false;
                    continue;
                }
                accumulator.Begin = std::min<uint64_t>(accumulator.Begin, cluster.IndexOffset);
                accumulator.End = std::max<uint64_t>(accumulator.End,
                                                     static_cast<uint64_t>(cluster.IndexOffset) + cluster.IndexCount);
                accumulator.Sum += cluster.IndexCount;
            }
            for (size_t level = 0; level < accumulators.size(); ++level)
            {
                const LevelAccumulator &accumulator = accumulators[level];
                MegaGeometry::MegaMeshLevelRange &range = gpuData.LevelRanges[level];
                const bool bValid = accumulator.bDrawableAsOneRange && accumulator.End > 0u &&
                                    accumulator.Begin < accumulator.End &&
                                    accumulator.End - accumulator.Begin == accumulator.Sum &&
                                    accumulator.End <= uploadIndexCount;
                range.FirstIndex = bValid ? static_cast<uint32_t>(accumulator.Begin) : 0u;
                range.IndexCount = bValid ? static_cast<uint32_t>(accumulator.End - accumulator.Begin) : 0u;
            }
        }

        // 焼き込み済みの階層は、段のクラスタが全体の頂点の中に散らばるので1回の範囲では描けない。代わりに
        // 常駐のフォールバックの段（頂点の基点が0の1つの範囲）を最も粗い段として足し、影とレイトレーシングは
        // その範囲を使う（BLAS のキーは同じバッファの範囲なので、別のバッファは要らない）。
        if (createInfo.bBakedLODHierarchy && createInfo.FallbackIndexCount > 0u)
        {
            MegaGeometry::MegaMeshLevelRange fallbackRange;
            fallbackRange.FirstIndex = residentFallbackOffset;
            fallbackRange.IndexCount = createInfo.FallbackIndexCount;
            fallbackRange.Error = createInfo.FallbackError;
            gpuData.ShadowLODLevel = static_cast<uint32_t>(gpuData.LevelRanges.size());
            gpuData.ShadowFirstIndex = fallbackRange.FirstIndex;
            gpuData.ShadowIndexCount = fallbackRange.IndexCount;
            gpuData.LevelRanges.push_back(fallbackRange);
        }

        // クラスタの大きさ（1クラスタあたりの三角形数）を段ごとに記録する。極端に小さいと
        // カリングと間接描画の1件あたりの手間に対して描く量が少なくなる。
        {
            uint32_t maxLevel = 0;
            for (const auto &cluster : *uploadClusters)
            {
                maxLevel = std::max(maxLevel, cluster.LODLevel);
            }
            uint64_t lod0Clusters = 0;
            uint64_t lod0Triangles = 0;
            uint64_t lod0SmallClusters = 0;
            uint64_t allTriangles = 0;
            for (const auto &cluster : *uploadClusters)
            {
                const uint64_t triangles = cluster.IndexCount / 3u;
                allTriangles += triangles;
                if (cluster.LODLevel == 0u)
                {
                    ++lod0Clusters;
                    lod0Triangles += triangles;
                    if (triangles < 16u)
                    {
                        ++lod0SmallClusters;
                    }
                }
            }
            NORVES_LOG_INFO("MegaGeometryResources",
                            "stage=megamesh_cluster_stats debug_name=\"%s\" lod_levels=%u clusters=%u triangles=%llu "
                            "lod0_clusters=%llu lod0_triangles=%llu lod0_avg_triangles_per_cluster=%.2f "
                            "lod0_clusters_under16=%llu shadow_lod=%u shadow_triangles=%u uniform_lod=%d baked_lod=%d groups=%u",
                            createInfo.DebugName.c_str(),
                            maxLevel + 1u,
                            static_cast<uint32_t>(uploadClusters->size()),
                            static_cast<unsigned long long>(allTriangles),
                            static_cast<unsigned long long>(lod0Clusters),
                            static_cast<unsigned long long>(lod0Triangles),
                            lod0Clusters > 0u ? static_cast<double>(lod0Triangles) / static_cast<double>(lod0Clusters)
                                              : 0.0,
                            static_cast<unsigned long long>(lod0SmallClusters),
                            gpuData.ShadowLODLevel,
                            gpuData.ShadowIndexCount / 3u,
                            gpuData.LODBounds.IsValid() ? 1 : 0,
                            createInfo.bBakedLODHierarchy ? 1 : 0,
                            static_cast<uint32_t>(createInfo.ClusterGroups.size()));
        }

        {
            MegaMeshEntry entry;
            entry.Data = std::move(gpuData);
            entry.bGBufferProgram = canonicalMaterial.Program != kStandardGBufferProgramId;
            entry.Region = std::move(regionHolder);
            entry.StagedBytes = std::move(stagedBytes);
            if (!pageLinks.PinnedPages.empty())
            {
                entry.PinnedPages.assign(pageLinks.PageCount, 0);
                for (const uint32_t page : pageLinks.PinnedPages)
                {
                    entry.PinnedPages[page] = 1;
                }
            }
            if (bStreamPages)
            {
                // メッシュの区画の基点は、頂点・インデックスの単位。区画は 256 バイト整列なので割り切れる
                Container::TUniquePtr<StreamedMesh> streamed = Container::MakeUnique<StreamedMesh>();
                streamed->Source = createInfo.PageSource;
                streamed->Pages = createInfo.Pages;
                streamed->Clusters = std::move(streamedClusterRecords);
                MegaGeometry::GeometryPageLayout::ComputePageRelations(
                    *uploadClusters, childPageIds, static_cast<uint32_t>(createInfo.Pages.size()), streamed->Relations);
                streamed->PageLevels.assign(createInfo.Pages.size(), 0);
                for (size_t clusterIndex = 0; clusterIndex < uploadClusters->size(); ++clusterIndex)
                {
                    const MegaGeometry::MeshCluster &cluster = (*uploadClusters)[clusterIndex];
                    streamed->PageLevels[cluster.PageId] = std::max(streamed->PageLevels[cluster.PageId], cluster.LODLevel);
                }
                streamed->PageStates.resize(createInfo.Pages.size());
                streamed->BlockIndex = entry.Region->Lease.GetBlockIndex();
                streamed->MeshBases.VertexBase = static_cast<int64_t>(
                    entry.Data.VertexBufferOffsetBytes / MegaGeometry::GeometryPageLayout::VertexStrideBytes);
                streamed->MeshBases.IndexBase =
                    static_cast<int64_t>(entry.Data.IndexBufferOffsetBytes / sizeof(uint32_t));
                streamed->RootPageCount = rootExtent.PageCount;
                streamed->bVertexExtra = uploadExtraVertexData != nullptr;
                entry.Streamed = std::move(streamed);
                entry.Data.bPagesStreamed = true;
            }
            Thread::ScopedLock lock(m_Mutex);
            // ページの表の範囲。今は全ページが常駐の区画 0（ページごとの読み込みはストリーマが SetMegaMeshPageRegion で行う）
            uint32_t pageTableBase = 0;
            if (!m_PageTable.Allocate(handle.Id, pageLinks.PageCount, pageTableBase))
            {
                NORVES_LOG_ERROR("MegaGeometryResources", "ページの表に範囲を確保できません: %s pages=%u",
                                 createInfo.DebugName.c_str(), pageLinks.PageCount);
                RetireEntryLocked(entry);
                return MegaGeometry::MegaMeshHandle::Invalid();
            }
            entry.Data.PageTableBase = pageTableBase;
            entry.Data.PageCount = pageLinks.PageCount;
            entry.Data.PinnedPageCount = static_cast<uint32_t>(pageLinks.PinnedPages.size());
            if (bStreamPages)
            {
                // 根のページ以外は、ストリーマが書き終えて公開するまで非常駐（カリングは親の段で描いて子のページを要求する）
                for (uint32_t pageId = rootExtent.PageCount; pageId < pageLinks.PageCount; ++pageId)
                {
                    m_PageTable.SetRegion(pageTableBase, pageId, MegaGeometry::PAGE_NON_RESIDENT);
                }
            }
            m_MeshRegionBytes += entry.Region->Lease.GetSizeBytes();
            // 塊ごとの、メッシュの区画とページの置き場の見込みの合計（次のメッシュの塊を選ぶのに使う）
            entry.CommitBlock = meshBlockIndex;
            entry.CommittedBytes = entry.Region->Lease.GetSizeBytes() + reservedPageBytes;
            if (m_BlockCommittedBytes.size() <= entry.CommitBlock)
            {
                m_BlockCommittedBytes.resize(static_cast<size_t>(entry.CommitBlock) + 1, 0);
            }
            m_BlockCommittedBytes[entry.CommitBlock] += entry.CommittedBytes;
            if (entry.bGBufferProgram)
            {
                ++m_GBufferProgramMeshCount;
            }
            m_MegaMeshes[handle.Id] = std::move(entry);
            m_PendingUploadIds.push_back(handle.Id);
        }
        if (bStreamPages)
        {
            NORVES_LOG_INFO("MegaGeometryResources",
                            "GEOMETRY_PAGES_STREAMED mesh=\"%s\" pages=%u root_pages=%u root_region_bytes=%llu "
                            "streamed_page_bytes=%llu block=%u",
                            createInfo.DebugName.c_str(), static_cast<uint32_t>(createInfo.Pages.size()),
                            rootExtent.PageCount, static_cast<unsigned long long>(regionBytes),
                            static_cast<unsigned long long>(streamedPageBytes), meshBlockIndex);
        }

        NORVES_LOG_INFO("MegaGeometryResources",
                        "MegaMesh created: %s (vertices: %u, indices: %u, clusters: %u)",
                        createInfo.DebugName.c_str(),
                        createInfo.VertexCount,
                        createInfo.IndexCount,
                        static_cast<uint32_t>(createInfo.Clusters.size()));

        NORVES_LOG_INFO("AssetLoadProfile",
                        "stage=megamesh_gpu_upload role=main_render debug_name=\"%s\" vertex_bytes=%llu "
                        "index_bytes=%llu cluster_bytes=%llu vertex_ms=%.3f index_ms=%.3f cluster_ms=%.3f success=1",
                        createInfo.DebugName.c_str(), static_cast<unsigned long long>(vertexBytes),
                        static_cast<unsigned long long>(indexBytes), static_cast<unsigned long long>(clusterBytes),
                        vertexUploadMs, indexUploadMs, clusterUploadMs);

        return handle;
    }

    const MegaGeometry::MegaMeshGPUData *MegaGeometryResourceStore::GetMegaMeshGPUData(
        MegaGeometry::MegaMeshHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_MegaMeshes.find(handle.Id);
        if (it == m_MegaMeshes.end())
        {
            return nullptr;
        }
        return &it->second.Data;
    }

    const MegaGeometry::MegaMeshGPUData *MegaGeometryResourceStore::GetReadyMegaMeshGPUData(
        MegaGeometry::MegaMeshHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_MegaMeshes.find(handle.Id);
        if (it == m_MegaMeshes.end() || !IsEntryGpuReadyLocked(it->second))
        {
            return nullptr;
        }
        return &it->second.Data;
    }

    bool MegaGeometryResourceStore::IsMegaMeshGpuReady(MegaGeometry::MegaMeshHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_MegaMeshes.find(handle.Id);
        return it != m_MegaMeshes.end() && IsEntryGpuReadyLocked(it->second);
    }

    bool MegaGeometryResourceStore::IsEntryGpuReadyLocked(const MegaMeshEntry &entry) const
    {
        if (entry.bGpuReady)
        {
            return true;
        }
        // 全てをリングへ積み終え、その範囲宛てのコピーが GPU で完了（リングの区画が手放された）してから読める
        if (!entry.bFullyEnqueued || !m_Uploader ||
            m_Uploader->HasUnfinishedBufferCopies(entry.Region->Lease.GetBufferHandle(),
                                                  entry.Region->Lease.GetOffsetBytes(),
                                                  entry.Region->Lease.GetSizeBytes()))
        {
            return false;
        }
        entry.bGpuReady = true;
        return true;
    }

    uint64_t MegaGeometryResourceStore::PumpUploads(uint64_t maxBytes)
    {
        if (!m_Uploader || maxBytes == 0)
        {
            return 0;
        }

        Thread::ScopedLock lock(m_Mutex);
        if (m_PendingUploadIds.empty())
        {
            return 0;
        }

        uint64_t budget = std::min(maxBytes, m_Uploader->GetRecordableCopyBytes());
        uint64_t enqueuedTotal = 0;
        bool bAnyCompleted = false;
        for (size_t index = 0; index < m_PendingUploadIds.size() && budget > 0; ++index)
        {
            auto it = m_MegaMeshes.find(m_PendingUploadIds[index]);
            if (it == m_MegaMeshes.end())
            {
                continue;
            }
            MegaMeshEntry &entry = it->second;
            const uint64_t totalBytes = entry.StagedBytes.size();
            const GeometryPool::RegionLease &lease = entry.Region->Lease;
            const RHI::BufferPtr &buffer = lease.GetBufferHandle();
            bool bBlocked = false;
            while (entry.EnqueuedBytes < totalBytes)
            {
                const uint64_t chunkBytes = std::min({UploadChunkBytes, totalBytes - entry.EnqueuedBytes, budget});
                if (chunkBytes == 0)
                {
                    bBlocked = true;
                    break;
                }
                if (!m_Uploader->EnqueueBufferCopy(buffer, lease.GetOffsetBytes() + entry.EnqueuedBytes,
                                                   entry.StagedBytes.data() + entry.EnqueuedBytes, chunkBytes))
                {
                    // リングに空きが無い（フレームが進めば空く）。次のフレームでここから続ける
                    bBlocked = true;
                    break;
                }
                entry.EnqueuedBytes += chunkBytes;
                budget -= chunkBytes;
                enqueuedTotal += chunkBytes;
            }
            if (entry.EnqueuedBytes >= totalBytes)
            {
                entry.bFullyEnqueued = true;
                entry.StagedBytes = Container::VariableArray<uint8_t>();
                bAnyCompleted = true;
                NORVES_LOG_INFO("MegaGeometryResources",
                                "stage=megamesh_pool_upload_enqueued debug_name=\"%s\" region_bytes=%llu",
                                entry.Data.DebugName.c_str(),
                                static_cast<unsigned long long>(totalBytes));
            }
            if (bBlocked)
            {
                break;
            }
        }

        // 積み終えたメッシュを待ち行列から外す（残りの順序は保つ）
        if (bAnyCompleted)
        {
            Container::VariableArray<uint64_t> remaining;
            for (size_t index = 0; index < m_PendingUploadIds.size(); ++index)
            {
                auto it = m_MegaMeshes.find(m_PendingUploadIds[index]);
                if (it != m_MegaMeshes.end() && !it->second.bFullyEnqueued)
                {
                    remaining.push_back(m_PendingUploadIds[index]);
                }
            }
            m_PendingUploadIds = std::move(remaining);
        }
        return enqueuedTotal;
    }

    bool MegaGeometryResourceStore::HasPendingGpuUploads() const
    {
        Thread::ScopedLock lock(m_Mutex);
        for (const auto &pair : m_MegaMeshes)
        {
            if (!IsEntryGpuReadyLocked(pair.second))
            {
                return true;
            }
        }
        return false;
    }

    void MegaGeometryResourceStore::RetireEntryLocked(MegaMeshEntry &entry)
    {
        // ページの範囲を返す（描画は毎フレームの表の写しを引くので、返した範囲を次のメッシュが使ってよい）
        if (entry.Data.PageCount > 0)
        {
            m_PageTable.Free(entry.Data.PageTableBase);
            entry.Data.PageCount = 0;
            entry.Data.PageTableBase = 0;
        }
        // ページの区画: まだ GPU へ出していないコピーを無効にして、区画を手放す（GpuRetireQueue が提出の完了まで保つ）
        if (entry.Streamed)
        {
            for (StreamedPageState &page : entry.Streamed->PageStates)
            {
                if (page.Region && m_Uploader)
                {
                    const GeometryPool::RegionLease &lease = page.Region->Lease;
                    m_Uploader->AbandonBufferRange(lease.GetBufferHandle(), lease.GetOffsetBytes(), lease.GetSizeBytes());
                }
                page.Region.reset();
                page.Value = StreamedPageState::Phase::NonResident;
            }
        }
        if (!entry.Region)
        {
            return;
        }
        const uint64_t meshRegionBytes = entry.Region->Lease.GetSizeBytes();
        m_MeshRegionBytes = m_MeshRegionBytes > meshRegionBytes ? m_MeshRegionBytes - meshRegionBytes : 0;
        if (entry.CommittedBytes > 0 && entry.CommitBlock < m_BlockCommittedBytes.size())
        {
            uint64_t &committed = m_BlockCommittedBytes[entry.CommitBlock];
            committed = committed > entry.CommittedBytes ? committed - entry.CommittedBytes : 0;
            entry.CommittedBytes = 0;
        }
        // まだ GPU へ出していないコピーが、解放後に使い回される区画へ書き込まないようにする
        if (m_Uploader)
        {
            const GeometryPool::RegionLease &lease = entry.Region->Lease;
            m_Uploader->AbandonBufferRange(lease.GetBufferHandle(), lease.GetOffsetBytes(), lease.GetSizeBytes());
        }
        // ストアの参照を手放す。スナップショットなどが区画を参照している間は返却を待ち、最後の参照が消えたときに
        // 持ち主が区画を GpuRetireQueue へ渡す（待ち行列が無ければその場で空きへ戻す）
        entry.Region.reset();
    }

    void MegaGeometryResourceStore::ReleaseMegaMesh(MegaGeometry::MegaMeshHandle handle)
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_MegaMeshes.find(handle.Id);
        if (it == m_MegaMeshes.end())
        {
            return;
        }
        RetireEntryLocked(it->second);
        if (it->second.bGBufferProgram)
        {
            --m_GBufferProgramMeshCount;
        }
        m_MegaMeshes.erase(it);
        m_PendingUploadIds.erase(std::remove(m_PendingUploadIds.begin(), m_PendingUploadIds.end(), handle.Id),
                                 m_PendingUploadIds.end());
    }

    ModelHandle MegaGeometryResourceStore::RegisterModel(MegaGeometry::MegaMeshHandle megaMeshHandle,
                                                         const Container::String &debugName,
                                                         const Container::String &sourcePath)
    {
        if (!megaMeshHandle.IsValid())
        {
            return ModelHandle::Invalid();
        }

        auto handle = AllocateHandle<ModelHandle>();

        ModelResourceData modelData;
        modelData.MegaMesh = megaMeshHandle;
        modelData.DebugName = debugName;
        modelData.SourcePath = sourcePath;

        Thread::ScopedLock lock(m_Mutex);
        m_Models[handle.Id] = std::move(modelData);
        return handle;
    }

    MegaGeometry::MegaMeshHandle MegaGeometryResourceStore::GetModelMegaMeshHandle(ModelHandle handle) const
    {
        if (!handle.IsValid())
        {
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Models.find(handle.Id);
        if (it == m_Models.end())
        {
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        return it->second.MegaMesh;
    }

    Container::String MegaGeometryResourceStore::GetModelSourcePath(ModelHandle handle) const
    {
        if (!handle.IsValid())
        {
            return {};
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Models.find(handle.Id);
        if (it == m_Models.end())
        {
            return {};
        }

        return it->second.SourcePath;
    }

    uint32_t MegaGeometryResourceStore::GetGBufferProgramMeshCount() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_GBufferProgramMeshCount;
    }

    size_t MegaGeometryResourceStore::GetModelCount() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_Models.size();
    }

    void MegaGeometryResourceStore::ReleaseModel(ModelHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Models.find(handle.Id);
        if (it == m_Models.end())
        {
            return;
        }

        MegaGeometry::MegaMeshHandle megaMeshHandle = it->second.MegaMesh;
        m_Models.erase(it);

        if (megaMeshHandle.IsValid())
        {
            auto meshIt = m_MegaMeshes.find(megaMeshHandle.Id);
            if (meshIt != m_MegaMeshes.end())
            {
                RetireEntryLocked(meshIt->second);
                if (meshIt->second.bGBufferProgram)
                {
                    --m_GBufferProgramMeshCount;
                }
                m_MegaMeshes.erase(meshIt);
                m_PendingUploadIds.erase(
                    std::remove(m_PendingUploadIds.begin(), m_PendingUploadIds.end(), megaMeshHandle.Id),
                    m_PendingUploadIds.end());
            }
        }
    }

    bool MegaGeometryResourceStore::CopyPageTableIfChanged(
        uint64_t &inOutVersion, Container::VariableArray<MegaGeometry::GeometryPageTable::Entry> &out) const
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_PageTable.GetVersion() == inOutVersion)
        {
            return false;
        }
        out = m_PageTable.GetEntries();
        inOutVersion = m_PageTable.GetVersion();
        return true;
    }

    bool MegaGeometryResourceStore::ResolvePageTableIndex(uint32_t globalIndex, uint64_t tableVersion,
                                                          uint64_t &outMeshId, uint32_t &outPageId) const
    {
        Thread::ScopedLock lock(m_Mutex);
        MegaGeometry::GeometryPageTable::Location location;
        // 要求を書いたフレームの表の版より後に割り当てた範囲は、解放の後の再利用で、要求の持ち主ではない
        if (!m_PageTable.Resolve(globalIndex, location) || location.AllocatedVersion > tableVersion)
        {
            return false;
        }
        outMeshId = location.OwnerId;
        outPageId = location.PageId;
        return true;
    }

    bool MegaGeometryResourceStore::SetMegaMeshPageRegion(MegaGeometry::MegaMeshHandle handle, uint32_t pageId,
                                                          uint32_t region)
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_MegaMeshes.find(handle.Id);
        if (it == m_MegaMeshes.end() || pageId >= it->second.Data.PageCount)
        {
            return false;
        }
        // 固定したページは、親子の関係を決められない子のページの穴を防ぐため、常駐のまま保つ
        if (region == MegaGeometry::PAGE_NON_RESIDENT && pageId < it->second.PinnedPages.size() &&
            it->second.PinnedPages[pageId] != 0)
        {
            return false;
        }
        return m_PageTable.SetRegion(it->second.Data.PageTableBase, pageId, region);
    }

    void MegaGeometryResourceStore::SetPageStreamingEnabled(bool bEnabled)
    {
        Thread::ScopedLock lock(m_Mutex);
        m_bPageStreamingEnabled = bEnabled;
    }

    bool MegaGeometryResourceStore::IsPageStreamingEnabled() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_bPageStreamingEnabled;
    }

    uint64_t MegaGeometryResourceStore::GetMeshRegionBytes() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_MeshRegionBytes;
    }

    uint64_t MegaGeometryResourceStore::GetCommittedBytes() const
    {
        Thread::ScopedLock lock(m_Mutex);
        uint64_t committedBytes = 0;
        for (const uint64_t blockBytes : m_BlockCommittedBytes)
        {
            committedBytes += blockBytes;
        }
        return committedBytes;
    }

    GeometryPool::RegionLease MegaGeometryResourceStore::AllocateMeshRegion(uint64_t regionBytes, uint64_t reservedPageBytes)
    {
        // ページを流すメッシュは、ページを自分と同じ塊にしか置けない。塊ごとにメッシュの区画とページの置き場の見込みを数え、
        // このメッシュの分も収まる塊へ置く（根の区画だけで塊が埋まると、見えている所のページを書けなくなる）
        Container::VariableArray<uint64_t> committed;
        {
            Thread::ScopedLock lock(m_Mutex);
            committed = m_BlockCommittedBytes;
        }
        const uint64_t needBytes = regionBytes + reservedPageBytes;
        const uint32_t blockCount = m_Pool->GetBlockCount();
        // 分け置き（ResolvePoolSpread）: 塊が分け置く数に満たなければ塊を足し、そろったら見込みの最も少ない塊へ置く。
        // 置けなければ既定の選び方へ戻る
        const uint32_t spread = ResolvePoolSpread();
        if (spread > 1 && reservedPageBytes > 0)
        {
            if (blockCount < spread)
            {
                GeometryPool::RegionLease lease = m_Pool->AllocateInNewBlock(regionBytes, RegionAlignmentBytes);
                if (lease.IsValid())
                {
                    return lease;
                }
            }
            uint32_t leastBlock = blockCount;
            uint64_t leastCommitted = 0;
            for (uint32_t block = 0; block < blockCount; ++block)
            {
                const uint64_t blockCommitted = block < committed.size() ? committed[block] : 0;
                if (blockCommitted + needBytes <= m_Pool->GetBlockSizeBytes(block) &&
                    (leastBlock == blockCount || blockCommitted < leastCommitted))
                {
                    leastBlock = block;
                    leastCommitted = blockCommitted;
                }
            }
            if (leastBlock < blockCount)
            {
                GeometryPool::RegionLease lease = m_Pool->AllocateInBlock(leastBlock, regionBytes, RegionAlignmentBytes);
                if (lease.IsValid())
                {
                    return lease;
                }
            }
        }
        for (uint32_t block = 0; block < blockCount; ++block)
        {
            const uint64_t blockCommitted = block < committed.size() ? committed[block] : 0;
            if (blockCommitted + needBytes > m_Pool->GetBlockSizeBytes(block))
            {
                continue;
            }
            GeometryPool::RegionLease lease = m_Pool->AllocateInBlock(block, regionBytes, RegionAlignmentBytes);
            if (lease.IsValid())
            {
                return lease;
            }
        }
        // どの塊にも収まらなければ、VRAM の目標の範囲で塊を増やす
        GeometryPool::RegionLease lease = m_Pool->AllocateInNewBlock(regionBytes, RegionAlignmentBytes);
        if (lease.IsValid())
        {
            return lease;
        }
        // 目標まで増やしきったら、ページの置き場の見込みを諦めて空きのある塊へ置く（空きが無ければ塊を足す）
        return m_Pool->Allocate(regionBytes, RegionAlignmentBytes);
    }

    bool MegaGeometryResourceStore::ResolveRequest(uint32_t tableIndex, uint64_t tableVersion, uint64_t &outMeshId,
                                                   uint32_t &outPageId) const
    {
        if (!ResolvePageTableIndex(tableIndex, tableVersion, outMeshId, outPageId))
        {
            return false;
        }
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(outMeshId);
        return it != m_MegaMeshes.end() && it->second.Streamed &&
               outPageId < it->second.Streamed->Pages.size();
    }

    bool MegaGeometryResourceStore::IsMeshStreamed(uint64_t meshId) const
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        return it != m_MegaMeshes.end() && it->second.Streamed != nullptr;
    }

    bool MegaGeometryResourceStore::GetPageDescriptor(uint64_t meshId, uint32_t pageId, GeometryPageDescriptor &out) const
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size())
        {
            return false;
        }
        const StreamedMesh &streamed = *it->second.Streamed;
        const MegaGeometry::MeshPageInfo &page = streamed.Pages[pageId];
        out = GeometryPageDescriptor();
        out.bRoot = pageId < streamed.RootPageCount;
        out.Level = streamed.PageLevels[pageId];
        out.PlacementGroup = streamed.BlockIndex;
        const MegaGeometry::GeometryPageLayout::PageRegionLayout layout =
            MegaGeometry::GeometryPageLayout::ComputePageRegionLayout(page.VertexCount, page.IndexCount, streamed.bVertexExtra);
        // 区画の大きさはプールの粒度へ切り上がる（目標との比較は、実際に借りる量で数える）
        out.RegionBytes = MegaGeometry::GeometryPageLayout::AlignUp(layout.RegionBytes, GeometryPoolAllocator::GranularityBytes);
        out.DataBytes = layout.VertexBytes + layout.IndexBytes + layout.ExtraBytes;
        // 読みの量の上限は、実際に読むファイルの範囲（ヘッダ・クラスタの記録を含む）で数える
        out.ReadBytes = streamed.Source ? std::max(streamed.Source->GetPageReadBytes(pageId), out.DataBytes) : out.DataBytes;
        out.CopyBytes = layout.RegionBytes +
                        static_cast<uint64_t>(page.ClusterCount) * sizeof(MegaGeometry::GPUClusterData);
        // 根のページは常駐のままなので、親子の関係には入れない
        for (const uint32_t parent : streamed.Relations.Parents[pageId])
        {
            if (parent >= streamed.RootPageCount)
            {
                out.Parents.push_back(parent);
            }
        }
        for (const uint32_t child : streamed.Relations.Children[pageId])
        {
            if (child >= streamed.RootPageCount)
            {
                out.Children.push_back(child);
            }
        }
        return true;
    }

    bool MegaGeometryResourceStore::BeginRead(uint64_t meshId, uint32_t pageId)
    {
        Container::TSharedPtr<MegaGeometry::IGeometryPageSource> source;
        {
            Thread::ScopedLock lock(m_Mutex);
            const auto it = m_MegaMeshes.find(meshId);
            if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size() ||
                pageId < it->second.Streamed->RootPageCount)
            {
                return false;
            }
            source = it->second.Streamed->Source;
        }
        // 読み込みのジョブを積むだけで、ストアのロックの外で行う
        return source != nullptr && source->BeginRead(pageId);
    }

    void MegaGeometryResourceStore::CollectReads(Container::VariableArray<GeometryPageReadCompletion> &out)
    {
        struct SourceRef
        {
            uint64_t MeshId = 0;
            Container::TSharedPtr<MegaGeometry::IGeometryPageSource> Source;
        };
        Container::VariableArray<SourceRef> sources;
        {
            Thread::ScopedLock lock(m_Mutex);
            for (const auto &pair : m_MegaMeshes)
            {
                if (pair.second.Streamed && pair.second.Streamed->Source)
                {
                    sources.push_back(SourceRef{pair.first, pair.second.Streamed->Source});
                }
            }
        }
        Container::VariableArray<MegaGeometry::GeometryPageReadResult> results;
        for (const SourceRef &ref : sources)
        {
            results.clear();
            ref.Source->CollectCompleted(results);
            if (results.empty())
            {
                continue;
            }

            // 読み込み中にメッシュが解放されることがあるので、結果を受け取ってからページの範囲を引き直す。
            Thread::ScopedLock lock(m_Mutex);
            const auto it = m_MegaMeshes.find(ref.MeshId);
            if (it == m_MegaMeshes.end() || !it->second.Streamed)
            {
                continue;
            }
            const StreamedMesh &streamed = *it->second.Streamed;
            for (MegaGeometry::GeometryPageReadResult &result : results)
            {
                if (result.bSucceeded && result.PageId < streamed.Pages.size())
                {
                    const MegaGeometry::MeshPageInfo &page = streamed.Pages[result.PageId];
                    const uint64_t baseBytes = page.VertexCount * MegaGeometry::GeometryPageLayout::VertexStrideBytes +
                                               static_cast<uint64_t>(page.IndexCount) * sizeof(uint32_t);
                    const uint64_t extraBytes = static_cast<uint64_t>(page.VertexCount) * sizeof(MeshVertexExtra);
                    if (streamed.bVertexExtra && result.Data.size() == baseBytes)
                    {
                        result.bSucceeded = false;
                        result.Data.clear();
#if NORVES_BUILD_DEVELOPMENT
                        if (!m_bMissingPageExtraWarned)
                        {
                            m_bMissingPageExtraWarned = true;
                            NORVES_LOG_WARNING("MegaGeometryResources",
                                               "必要な拡張頂点がないため、ページを読み込めません mesh=%llu page=%u",
                                               static_cast<unsigned long long>(ref.MeshId), result.PageId);
                        }
#endif
                    }
                    else if (!streamed.bVertexExtra && result.Data.size() == baseBytes + extraBytes)
                    {
                        result.Data.resize(static_cast<size_t>(baseBytes));
                    }
                }
                GeometryPageReadCompletion completion;
                completion.MeshId = ref.MeshId;
                completion.PageId = result.PageId;
                completion.bSucceeded = result.bSucceeded;
                completion.Data = std::move(result.Data);
                out.push_back(std::move(completion));
            }
        }
    }

    GeometryPageUploadStart MegaGeometryResourceStore::BeginUpload(uint64_t meshId, uint32_t pageId,
                                                                   const Container::VariableArray<uint8_t> &data)
    {
        if (!m_Pool || !m_Uploader)
        {
            return GeometryPageUploadStart::Rejected;
        }
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size() ||
            pageId < it->second.Streamed->RootPageCount)
        {
            return GeometryPageUploadStart::Rejected;
        }
        MegaMeshEntry &entry = it->second;
        StreamedMesh &streamed = *entry.Streamed;
        StreamedPageState &state = streamed.PageStates[pageId];
        const MegaGeometry::MeshPageInfo &page = streamed.Pages[pageId];
        if (state.Value != StreamedPageState::Phase::NonResident)
        {
            return GeometryPageUploadStart::Rejected;
        }
        const MegaGeometry::GeometryPageLayout::PageRegionLayout layout =
            MegaGeometry::GeometryPageLayout::ComputePageRegionLayout(page.VertexCount, page.IndexCount, streamed.bVertexExtra);
        if (data.size() != layout.VertexBytes + layout.IndexBytes + layout.ExtraBytes)
        {
            return GeometryPageUploadStart::Rejected;
        }
        // メッシュの区画の最初の書き込みが終わる前に、クラスタの記録を書き換えると、あとから最初の内容で上書きされる
        if (!IsEntryGpuReadyLocked(entry))
        {
            return GeometryPageUploadStart::Blocked;
        }

        const uint64_t clusterPatchBytes = static_cast<uint64_t>(page.ClusterCount) * sizeof(MegaGeometry::GPUClusterData);
        if (layout.RegionBytes + clusterPatchBytes > m_Uploader->GetRecordableCopyBytes())
        {
            return GeometryPageUploadStart::Blocked;
        }
        GeometryPool::RegionLease lease = m_Pool->AllocateInBlock(streamed.BlockIndex, layout.RegionBytes, RegionAlignmentBytes);
        if (!lease.IsValid())
        {
            // ページはメッシュと同じ塊にしか置けない。塊が埋まっているので、同じ塊の常駐ページを外すまで空かない
            return GeometryPageUploadStart::NoSpace;
        }

        // 区画ではインデックスと拡張頂点の先頭をそれぞれの境界にそろえる
        Container::VariableArray<uint8_t> regionBytes(static_cast<size_t>(layout.RegionBytes), 0);
        std::memcpy(regionBytes.data(), data.data(), static_cast<size_t>(layout.VertexBytes));
        std::memcpy(regionBytes.data() + layout.IndexOffsetBytes, data.data() + layout.VertexBytes,
                    static_cast<size_t>(layout.IndexBytes));
        if (layout.ExtraBytes > 0)
        {
            std::memcpy(regionBytes.data() + layout.ExtraOffsetBytes, data.data() + layout.VertexBytes + layout.IndexBytes,
                        static_cast<size_t>(layout.ExtraBytes));
        }

        // クラスタの記録の頂点・インデックス・拡張頂点の位置を、ページの区画を指すように書き換える
        const MegaGeometry::GeometryPageLayout::RegionBases pageBases =
            MegaGeometry::GeometryPageLayout::ComputePageRegionBases(lease.GetOffsetBytes(), layout);
        Container::VariableArray<MegaGeometry::GPUClusterData> patched(page.ClusterCount);
        MegaGeometry::GeometryPageLayout::PatchClusterRecords(streamed.Clusters.data() + page.FirstCluster, page,
                                                              pageBases, streamed.MeshBases, streamed.bVertexExtra,
                                                              patched.data());

        const RHI::BufferPtr &pageBuffer = lease.GetBufferHandle();
        if (!m_Uploader->EnqueueBufferCopy(pageBuffer, lease.GetOffsetBytes(), regionBytes.data(), layout.RegionBytes))
        {
            return GeometryPageUploadStart::Blocked;
        }
        const uint64_t clusterPatchOffset =
            entry.Data.ClusterBufferOffsetBytes + static_cast<uint64_t>(page.FirstCluster) * sizeof(MegaGeometry::GPUClusterData);
        if (!m_Uploader->EnqueueBufferCopy(entry.Data.ClusterBuffer, clusterPatchOffset, patched.data(), clusterPatchBytes))
        {
            m_Uploader->DiscardLastEnqueued(1);
            return GeometryPageUploadStart::Blocked;
        }

        state.RegionOffsetBytes = lease.GetOffsetBytes();
        state.RegionBytes = layout.RegionBytes;
        state.ClusterPatchOffsetBytes = clusterPatchOffset;
        state.ClusterPatchBytes = clusterPatchBytes;
        state.Region = Container::MakeShared<MegaGeometryRegionHolder>(std::move(lease), m_RetireSink);
        state.Value = StreamedPageState::Phase::Uploading;
        return GeometryPageUploadStart::Queued;
    }

    GeometryPageUploadState MegaGeometryResourceStore::PollUpload(uint64_t meshId, uint32_t pageId) const
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size())
        {
            return GeometryPageUploadState::Lost;
        }
        const StreamedPageState &state = it->second.Streamed->PageStates[pageId];
        if (state.Value != StreamedPageState::Phase::Uploading || !state.Region || !m_Uploader)
        {
            return GeometryPageUploadState::Lost;
        }
        // ページの区画と、書き換えたクラスタの記録の両方の書き込みが GPU で完了してから公開する
        const RHI::BufferPtr &pageBuffer = state.Region->Lease.GetBufferHandle();
        if (m_Uploader->HasUnfinishedBufferCopies(pageBuffer, state.RegionOffsetBytes, state.RegionBytes) ||
            m_Uploader->HasUnfinishedBufferCopies(it->second.Data.ClusterBuffer, state.ClusterPatchOffsetBytes,
                                                  state.ClusterPatchBytes))
        {
            return GeometryPageUploadState::Pending;
        }
        return GeometryPageUploadState::Complete;
    }

    bool MegaGeometryResourceStore::Publish(uint64_t meshId, uint32_t pageId)
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size())
        {
            return false;
        }
        StreamedPageState &state = it->second.Streamed->PageStates[pageId];
        if (state.Value != StreamedPageState::Phase::Uploading)
        {
            return false;
        }
        // 区画の番号は、塊の中の位置（256 バイト単位）。描画は常駐かどうかだけを見る
        const uint32_t regionToken = static_cast<uint32_t>(state.RegionOffsetBytes / RegionAlignmentBytes);
        if (!m_PageTable.SetRegion(it->second.Data.PageTableBase, pageId, regionToken))
        {
            return false;
        }
        state.Value = StreamedPageState::Phase::Resident;
        return true;
    }

    bool MegaGeometryResourceStore::Evict(uint64_t meshId, uint32_t pageId)
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_MegaMeshes.find(meshId);
        if (it == m_MegaMeshes.end() || !it->second.Streamed || pageId >= it->second.Streamed->Pages.size() ||
            pageId < it->second.Streamed->RootPageCount)
        {
            return false;
        }
        StreamedPageState &state = it->second.Streamed->PageStates[pageId];
        if (state.Value != StreamedPageState::Phase::Resident)
        {
            return false;
        }
        // 先に表を非常駐にする（以後のフレームは、このページを描かない）。区画の持ち主を手放すと GpuRetireQueue へ渡り、
        // 使っていた提出が完了するまで再利用されない
        m_PageTable.SetRegion(it->second.Data.PageTableBase, pageId, MegaGeometry::PAGE_NON_RESIDENT);
        state.Region.reset();
        state.Value = StreamedPageState::Phase::NonResident;
        return true;
    }

    uint64_t MegaGeometryResourceStore::GetCopyBytesAvailable() const
    {
        return m_Uploader ? m_Uploader->GetRecordableCopyBytes() : 0;
    }

    uint64_t MegaGeometryResourceStore::GetReclaimPendingBytes(uint64_t meshId) const
    {
        uint32_t blockIndex = 0;
        {
            Thread::ScopedLock lock(m_Mutex);
            const auto it = m_MegaMeshes.find(meshId);
            if (it == m_MegaMeshes.end() || !it->second.Streamed)
            {
                return 0;
            }
            blockIndex = it->second.Streamed->BlockIndex;
        }
        return m_Pool ? m_Pool->GetRetiringBytes(blockIndex) : 0;
    }

    void MegaGeometryResourceStore::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Models.clear();
        for (auto &pair : m_MegaMeshes)
        {
            RetireEntryLocked(pair.second);
        }
        m_MegaMeshes.clear();
        m_GBufferProgramMeshCount = 0;
        m_PendingUploadIds.clear();
        m_MeshRegionBytes = 0;
        m_BlockCommittedBytes.clear();
    }

} // namespace NorvesLib::Core::Rendering
