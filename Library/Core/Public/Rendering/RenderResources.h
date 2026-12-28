#pragma once

#include "Container/PointerTypes.h"
#include "Delegate/Delegate.h"
#include "Rendering/GpuResourceTypes.h"
#include "Rendering/ITextureHandleRegistrar.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MegaGeometry/GeometryPageRequestSet.h"
#include "Rendering/MegaGeometry/GeometryPageTable.h"
#include "Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Rendering/MeshIndexChunks.h"
#include "Rendering/NeuralMaterialResource.h"
#include "Rendering/ProceduralMeshGPUData.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/ResourceChangeLog.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/SkinnedMeshTypes.h"
#include "Rendering/TextureAssetTypes.h"
#include "Rendering/TextureAsyncTypes.h"
#include "Rendering/VertexLayout.h"
#include "Rendering/VideoMemoryBudgetManager.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::RHI
{
    class IBuffer;
    class ICommandList;
    class IDevice;
    class IShader;
    class ITexture;
}

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Core::Rendering
{
    struct MeshCreateInfo;
    struct SubMesh;
    struct DrawCommand;
    struct SkinnedLodView;
    struct SkinnedPartDraw;
    struct AssetRuntimeSnapshotReloadTestAccess;
    struct TextureAssetRuntimeShutdownTestAccess;
    class ModelAssetRuntime;
    class TextureAssetRuntime;
    class RenderWorld;
    class GeometryPool;
    class SparsePagePool;
    class TileUploader;
    class VirtualTextureFeedbackRing;
    class VirtualTextureRequestSet;
    class VirtualTextureStreamer;

    class GpuResources
    {
    public:
        BufferHandle CreateBuffer(const BufferCreateInfo &createInfo);
        BufferHandle CreateBuffer(const BufferCreateInfo &createInfo,
                                  const void *data,
                                  size_t dataSize);
        bool UpdateBuffer(BufferHandle handle,
                          const void *data,
                          size_t dataSize,
                          size_t offset = 0);
        void ReleaseBuffer(BufferHandle handle);

        SamplerHandle GetDefaultSampler();
        SamplerHandle GetPointSampler();
        void ReleaseSampler(SamplerHandle handle);

        ShaderHandle CreateShader(const ShaderCreateInfo &createInfo);
        ShaderHandle LoadShader(const Container::String &path, ShaderStage stage);
        void ReleaseShader(ShaderHandle handle);

        VertexLayoutHandle RegisterVertexLayout(const VertexLayout &layout);
        const VertexLayout *GetVertexLayout(VertexLayoutHandle handle) const;

        RHI::IBuffer *GetRHIBuffer(BufferHandle handle) const;
        RHI::IShader *GetRHIShader(ShaderHandle handle) const;
        ResourceStats GetResourceStats() const;

        // VSM の物理ページのプール（VirtualShadowMapPass が確保する storage buffer）の確保量を、予算の計算へ伝える。
        // ヒープの使用量にはその全部が入っているので、予算の計算がプール以外の使用量から引くために使う（ShadowMap の枠）。
        // 0 は未確保。RenderThread が書き、GameThread の PollVideoMemoryBudget が読む。
        void SetShadowMapPoolBytes(uint64_t bytes);

    private:
        friend class RenderResources;

        explicit GpuResources(RenderResources *pOwner);

        RenderResources *m_pOwner = nullptr;
    };

    class TextureResources : public ITextureHandleRegistrar
    {
    public:
        TextureHandle CreateTexture(const TextureCreateInfo &createInfo);
        TextureHandle CreateTexture(const TextureCreateInfo &createInfo,
                                    const void *data,
                                    size_t dataSize);
        // 新しく作った匿名・非 VT テクスチャの登録を一度だけ引き取る。
        // 最後の所有者で登録を解放する。キャッシュが所有するハンドルには使用しない。
        Container::TSharedPtr<const void> AdoptAnonymousTexture(TextureHandle handle);
        TextureHandle LoadTexture(const Container::String &path);
        // colorEncoding が Srgb なら、クック済みの sRGB を sRGB の形式のまま上げる（既定と別のテクスチャとしてキャッシュする）
        uint32_t LoadTextureAsync(const Container::String &path,
                                  NorvesLib::Core::Delegate<void, TextureHandle> callback = {},
                                  TextureColorEncoding colorEncoding = TextureColorEncoding::Default);

        struct MaterialTextureRequest
        {
            Container::String Path;
            TextureColorEncoding ColorEncoding = TextureColorEncoding::Default;
            bool bPreferVirtualTexture = true;
            NorvesLib::Core::Delegate<bool> IsCancelled;
        };

        struct MaterialTextureResult
        {
            TextureHandle Handle;
            // 真なら受け手が ReleaseTexture で返す。全常駐の画像はキャッシュが所有する。
            bool bOwnedVirtualTexture = false;
        };

        // GameThread で論理パスを指定する。呼び出し中か FlushCompletedTextureLoads で 1 回通知する。
        // VT の常駐待ちが時間切れになったら、その時点の目録で全常駐の画像を読み直す。
        // 取消時は全常駐の読み直しを始めず無効なハンドルを渡す。資源の一括消去と終了時は待ちを破棄する。
        void LoadMaterialTextureAsync(MaterialTextureRequest request,
                                      NorvesLib::Core::Delegate<void, const MaterialTextureResult &> callback);

        // GameThread で呼ぶ。bUseVirtualTexture が真なら、同じ世代でその画像の VT を共有する。
        // VT を作れない場合や指定が偽の場合は全常駐の画像を返す。
        // outOwner はハンドルを使う間保持する（空ならキャッシュが所有）。
        // VT の常駐待ちは画像の取得が null になる。時間切れならハンドルの番号を保って全常駐へ切り替える。
        // 待つ間に世代が替わった場合は、準備済みの画像をキャッシュに入れず、固定ハンドルの登録が所有する。
        bool CreateMaterialTexture(const PreparedTextureAsset &prepared, bool bUseVirtualTexture,
                                   TextureHandle &outHandle, Container::TSharedPtr<const void> &outOwner,
                                   const char *role, uint32_t requestId);

        // 材質の VT は既定で有効。LoadModelAsync と LoadMaterialTextureAsync は呼び出し時の設定を使う。
        // 設定を切り替えても、受け付けた非同期要求の読み込み方式と作成済みの画像は変わらない。
        void SetMaterialVirtualTextureEnabled(bool bEnabled);
        bool IsMaterialVirtualTextureEnabled() const;

        /// LoadTexture または LoadTextureAsync で読んだテクスチャを手放す。
        /// キャッシュにない匿名テクスチャも、有効な handle を渡すと描画中のフレームが使い終わってから手放せる。
        /// path と colorEncoding には読み込み時と同じ値を渡す。LoadTexture の場合は Default を使う。
        /// 読み込み済みの有効な handle を渡すと、キャッシュの登録がそのハンドルと一致するときだけ登録を外す。
        /// 目録の読み直しなどで登録が消えたり別のハンドルに替わったりしても、渡したハンドルは手放す。
        /// 別のハンドルの登録と、同じキーで読み込み中の要求はそのまま残す。
        /// handle を省略するか無効な値を渡すと、現在の登録を外して手放し、読み込み中の要求も取り消す。
        /// その際、登録も読み込み中の要求もなければ何もしない。
        /// 取り消した要求の結果は GPU にもキャッシュにも残さず、待っていたコールバックに無効なハンドルを渡す。
        /// 登録を外すと次の LoadTextureAsync は画像を読み込み直す。別の登録が残っていれば、そのハンドルをコールバックに渡す。
        /// 同じ登録を使う全員がハンドルを共有する。参照数は数えないため、唯一の利用者だけが呼べる。
        /// 描画に渡したフレームが使い終わるまで、エンジンがハンドルとテクスチャを保持する。
        /// 呼び出し側は描画完了を待たなくてよい。呼び出し後に新しく積む描画にはこのハンドルを使わないこと。
        /// その後は ReleaseTexture と同じ経路で、GPU への提出が完了してからメモリを返す。
        /// 描画が進まない環境では ClearAllResources か Shutdown まで残る。
        /// FlushCompletedTextureLoads と同じ GameThread から呼ぶ。読み込みのコールバックの中から呼んでもよい。
        void ReleaseCachedTexture(const Container::String &path,
                                  TextureColorEncoding colorEncoding = TextureColorEncoding::Default,
                                  TextureHandle handle = TextureHandle::Invalid());
        /// CPU の画素からテクスチャを作る要求を積む。GameThread がアセットの GPU の窓の外で作成するのを防ぐ。
        /// 非圧縮の色形式の 2D（TextureType::Texture2D）で、レンダーターゲットや深度ステンシルには使わない。
        /// 部分常駐を使わず、ミップ 0 の画素だけを渡す。幅・高さは 1 以上、深さと配列の要素数は 1 とする。
        /// ミップ数は 1 以上、幅と高さの大きい方から作れる段数（floor(log2(max(Width, Height))) + 1）以下とする。
        /// 行と画像 1 枚のバイト数は uint32_t に収まり、画素列の長さは幅 × 高さ × 1 画素のバイト数に等しいこと。
        /// FlushCompletedTextureLoads が窓の中で作成し、onReady を 1 回呼ぶ。作成に失敗したときは無効なハンドルを渡す。
        /// 作成した匿名テクスチャは所有者が ReleaseTexture で手放す。描画に使ったものは ReleaseCachedTexture にハンドルを渡す。
        /// 保留中の要求は GetPendingAsyncLoadCount に数える。
        /// 受け付けなければ 0 を返す。受付拒否、シャットダウン、資源の消去で取り消した要求の onReady は呼ばない。
        uint32_t CreateTextureAsyncFromPixels(const TextureCreateInfo &createInfo,
                                              Container::VariableArray<uint8_t> pixels,
                                              NorvesLib::Core::Delegate<void, TextureHandle> onReady);
        /// 受付が閉じている間に呼び出し側が重い前処理を始めずに済むよう、現在の受付状態を返す。
        [[nodiscard]] bool IsAcceptingAsyncTextureRequests() const;
        /// 保留の要求を onReady なしで破棄しうる閉鎖（シャットダウン・資源の消去）のたびに増える。
        /// 要求を出した後に値が変わったら、まだ届いていない onReady は来ないものとして扱ってよい。
        [[nodiscard]] uint64_t GetAsyncTextureCancelSerial() const;
        /// ClearAllResources のたびに増える。登録時と今の値が違えば、そのテクスチャの登録は消えている。
        /// ハンドルの番号は使い回さないので、登録の消えたハンドルの ReleaseTexture は何もしない。
        [[nodiscard]] uint64_t GetTextureClearSerial() const;
        uint32_t FlushCompletedTextureLoads();
        uint32_t GetPendingAsyncLoadCount() const;

        bool SetTextureAssetRoot(const Container::String &assetRoot);
        bool LoadTextureAssetManifestFromJsonText(
            const Container::String &jsonText,
            const Container::String &sourceName = Container::String());
        bool ResetTextureAssetManifest();
        bool SetTextureAssetFallbackMode(TextureAssetFallbackMode mode);

        [[nodiscard]] PreparedTextureAsset PrepareTextureAssetForWorker(
            const Container::String &requestPath,
            const Container::String &resolvedFallbackPath = {},
            const char *role = "worker",
            uint32_t requestId = 0);
        [[nodiscard]] bool IsPreparedTextureAssetCurrent(const PreparedTextureAsset &prepared) const;
        [[nodiscard]] TextureHandle FinalizePreparedTextureAsset(
            const PreparedTextureAsset &prepared,
            const char *role = "main_render",
            uint32_t requestId = 0);
        [[nodiscard]] bool TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
            const PreparedTextureAsset &prepared,
            PreparedCookedTextureMip0RGBA8UNormLinearSplit &outSplit,
            Container::String *pOutReason = nullptr,
            const char *role = "worker",
            uint32_t requestId = 0) const;

        TextureHandle RegisterExternalTexture(
            Container::TSharedPtr<RHI::ITexture> rhiTexture,
            const Container::String &debugName = Container::String()) override;
        void ReleaseTexture(TextureHandle handle) override;

        RHI::ITexture *GetRHITexture(TextureHandle handle) const;
        Container::TSharedPtr<RHI::ITexture> GetRHITexturePtr(TextureHandle handle) const;

        // クック済み（NVTEX v0.2）の材質のテクスチャを、sparse の VT として作る。作成時にファイルのメタデータと
        // ミップテイルだけを範囲読みし、タイルは要求に応じてストリーマが読む。
        // ミップテイルは次の UpdateVirtualTextureStreaming で結ぶので、IsVirtualTextureReady が true になるまで
        // 材質でサンプルしてはいけない。sparse に対応しないデバイス・v0.2 でないテクスチャ・マニフェストに無いパスは
        // 無効なハンドルを返す。フィードバックを有効にできないときも、VT を解放して無効なハンドルを返す。
        // 作成中の例外では登録を解く。装置を喪失した場合は例外を投げ直す。
        // pOutVirtualTextureIndex には VT の表の添字（フィードバックの要求が指す番号）を返す。
        // colorEncoding が Srgb なら、クック済みの sRGB を sRGB の形式のまま作る。
        TextureHandle CreateVirtualTexture(const Container::String &path, uint32_t *pOutVirtualTextureIndex = nullptr,
                                           TextureColorEncoding colorEncoding = TextureColorEncoding::Default);
        // VT のミップテイルが常駐してサンプルできるか。VT でないハンドルは false
        bool IsVirtualTextureReady(TextureHandle handle) const;
        // デバイスが sparse の VT に対応していて、CreateVirtualTexture を試せるか
        // （材質のシェーダーが要求を書けるフィードバックの対応も含む。false のデバイスは全常駐で読む）
        bool SupportsVirtualTexture() const;
        // CreateVirtualTexture で作り、ミップテイルが常駐してサンプルできるようになったら callback をメインスレッドで呼ぶ
        // （FlushCompletedTextureLoads で呼ばれる。読み込み中は GetPendingAsyncLoadCount に数える）。
        // 作れなかったときは false を返し、callback は呼ばない（呼び出し側が全常駐の LoadTextureAsync へ戻す）。
        // 一定のフレームの間にミップテイルが常駐しなければ VT を解放し、無効なハンドルで callback を呼ぶ。
        bool CreateVirtualTextureAsync(const Container::String &path,
                                       NorvesLib::Core::Delegate<void, TextureHandle> callback,
                                       TextureColorEncoding colorEncoding = TextureColorEncoding::Default);
        // VT のストリーマが落ち着いているか（要求済み・読み込み中・結び待ちのタイルが無い）。VT が無いときは true。
        // 起動画面の決定的な撮影が、タイルがそろってから撮るために使う。
        bool IsVirtualTextureStreamingIdle() const;
        // RenderThread 専用。VT に結んだタイルの累計を返す。VT が無いときは 0。
        uint64_t GetVirtualTextureTilesBound() const;
        // VT の表の添字を取る。VT でないハンドルは false
        bool TryGetVirtualTextureIndex(TextureHandle handle, uint32_t &outIndex) const;

        // 材質のシェーダーが VT の要求（フィードバック）を書く先。このフレームの descriptor に束ねる（RenderThread）。
        struct VirtualTextureFeedbackTarget
        {
            // 束ねるバッファ。デバイスがフィードバックに対応していれば常に有効（今のフレームのバッファが無いときは、書かれない
            // 小さな代替）。対応しないデバイス（材質のシェーダーに binding が入らない）では null
            Container::TSharedPtr<RHI::IBuffer> Buffer;
            uint64_t Bytes = 0;
            // このフレームの要求のバッファを獲得できている（材質が要求を書いてよい）か
            bool bWriting = false;
            // 材質のパラメータの巡回の位相を決めるフレームの番号
            uint64_t Frame = 0;
        };
        VirtualTextureFeedbackTarget GetVirtualTextureFeedbackTarget() const;
        // 対応するデバイスなら、要求のバッファのリングを有効にする（最初の VT の作成で呼ばれる。何度呼んでもよい）。有効にできたら true
        bool EnableVirtualTextureFeedback();

    private:
        friend class RenderResources;

        explicit TextureResources(RenderResources *pOwner);

        TextureHandle SelectMaterialVirtualTexture(const Container::String &path, TextureColorEncoding colorEncoding,
                                                   const char *preparedLogicalPath = nullptr, bool bTailTimedOut = false);
        void ReleaseTextureStorage(TextureHandle handle);

        RenderResources *m_pOwner = nullptr;
    };

    class MaterialResources
    {
    public:
        MaterialHandle Create(const MaterialCreateData &createInfo);
        const MaterialResourceData *GetData(MaterialHandle handle) const;
        bool Update(MaterialHandle handle, const MaterialCreateData &createInfo);
        void Release(MaterialHandle handle);
        // 登録中の材質の数（観測用）
        size_t GetCount() const;

        // 材質の更新・解放を World へ知らせる記録（所有者が無ければ nullptr）
        ResourceChangeLog *GetChangeLog() const;

        MaterialHandle CreateNeural(const NeuralMaterialDesc &desc);
        Container::VariableArray<NeuralMaterialResource *> GetNeuralResources() const;

    private:
        friend class RenderResources;

        explicit MaterialResources(RenderResources *pOwner);

        RenderResources *m_pOwner = nullptr;
    };

    class MeshResources
    {
    public:
        using MeshGPUData = ProceduralMeshGPUData;

        bool Register(MeshDataHandle handle,
                      const void *vertices,
                      size_t vertexSize,
                      const uint32_t *indices,
                      uint32_t indexCount);
        bool Register(MeshDataHandle handle,
                      const void *vertices,
                      size_t vertexSize,
                      const uint32_t *indices,
                      uint32_t indexCount,
                      const SubMesh* subMeshes,
                      uint32_t subMeshCount);
        /** @brief 32 ビットのインデックスと任意の第 2 頂点ストリームを含むメッシュを登録する。 */
        bool Register(MeshDataHandle handle, const MeshCreateInfo& info);
        const MeshGPUData *GetGPUData(MeshDataHandle handle) const;
        bool TryGetSubMeshRanges(MeshDataHandle handle,
                                 Container::FixedArray<SubMeshRange, MAX_MATERIAL_SLOTS>& out,
                                 uint32_t& outCount) const;
        /**
         * @brief 登録した頂点の位置から求めたローカル空間のAABBを取得する
         * @return 登録済みで、頂点が Mesh3DVertex の並びだったメッシュなら true
         */
        bool TryGetLocalBounds(MeshDataHandle handle, BoundingBox &outBounds) const;
        void Unregister(MeshDataHandle handle);
        // 登録中のメッシュの数（観測用）
        size_t GetCount() const;
        // メッシュの登録・解除を World へ知らせる記録（所有者が無ければ nullptr）
        ResourceChangeLog *GetChangeLog() const;

    private:
        friend class RenderResources;

        explicit MeshResources(RenderResources *pOwner);

        RenderResources *m_pOwner = nullptr;
    };

    class SkinnedMeshResources
    {
    public:
        void BeginFrame(uint64_t completedSubmissionSerial);
        // パスの記録より前に、このフレームが参照するメッシュを転送する。
        void PreloadFrameLeases(
            const Container::VariableArray<Container::TSharedPtr<const SkinnedMeshFrameLease>>& frameLeases);
        bool PrepareDraw(const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
                         const Container::VariableArray<Math::Matrix4x4>& bonePalette,
                         const Math::Matrix4x4& worldTransform,
                         SkinnedMeshPreparedDraw& outPrepared,
                         const Container::VariableArray<Math::Matrix4x4>* previousBonePalette = nullptr,
                         const Math::Matrix4x4* previousWorldTransform = nullptr);
        // LOD 表の無い資産では false を返す。呼び出し側はサブメッシュ全体を描く。
        // LOD 表のある資産では true を返す。列が空なら描かない。
        // mainView は MakeSkinnedLodView(CameraViewConstants, context.GetActiveRenderHeight()) で作った主カメラの値。
        // shadowTexelWorldMeters は影の 1 テクセルのワールド空間での大きさ（m）。0 以下なら主カメラの LOD を使う。
        // outPartLods を渡すと、LOD 表の部位と同じ添字で描画に使う LOD を返す。指定のサブメッシュ以外の部位は 0。
        // options は描画範囲の絞り込みと並び順を指定する。outPartLods は省いた部位も返す。
        bool ResolvePartDraws(const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
                              const DrawCommand& command,
                              const SkinnedLodView& mainView,
                              float shadowTexelWorldMeters,
                              Container::VariableArray<SkinnedPartDraw>& outPartDraws,
                              Container::VariableArray<uint8_t>* outPartLods = nullptr,
                              const SkinnedPartDrawOptions& options = {});
        bool MarkLastUse(const SkinnedMeshPreparedDraw& prepared,
                         const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease);
        bool CommitSubmittedFrame(uint64_t submissionSerial);
        void AbortFrame();
        bool GetLifetimeSnapshot(SkinnedMeshHandle handle, SkinnedMeshGpuLifetimeSnapshot& outSnapshot) const;
        bool IsResident(SkinnedMeshHandle handle) const;
        // 登録時に分けた128三角形以下の塊（未登録、または塊の作成に失敗したメッシュは false で、out は空）
        bool TryGetChunks(SkinnedMeshHandle handle, Container::VariableArray<MeshIndexChunk>& out) const;
        // 登録済みの頂点と表面の標本。未登録なら false で、out は空。
        bool TryGetSurfaceSource(SkinnedMeshHandle handle, SkinnedSurfaceGpuSource& out) const;
        // 塊の作り方を差し替える（テスト用）
        void SetChunkBuilderForTesting(MeshIndexChunkBuilder builder);

    private:
        friend class RenderResources;
        explicit SkinnedMeshResources(RenderResources* pOwner);

        RenderResources* m_pOwner = nullptr;
    };

    // ジオメトリのページのストリーミングの、ある時点の数（撮影の推移の記録 --geom-settle-trace が読む）
    struct GeometryPageStreamingSnapshot
    {
        uint32_t WantedPages = 0;
        uint32_t ReadingPages = 0;
        uint32_t ReadyPages = 0;
        uint32_t UploadingPages = 0;
        uint32_t ResidentPages = 0;
        // 常駐と書き込み中のページの区画の合計（バイト）。ページの目標と比べる量
        uint64_t ResidentBytes = 0;
        // 追い出したページ・書き込みを始めたページの累計
        uint64_t EvictedPages = 0;
        uint64_t PagesUploaded = 0;
        // 目標に収まらず書き込みを見送ったフレームの累計
        uint64_t BudgetBlockedFrames = 0;
        // ページの常駐の目標（ジオメトリの枠から外せない区画を引いた残り）。bBudgetLimited が false なら目標なし
        bool bBudgetLimited = false;
        uint64_t BudgetBytes = 0;
        // 外せないメッシュの区画（根のページなど）の合計（バイト）
        uint64_t FixedBytes = 0;
        // ジオメトリのプールの区画の使用量と、塊として確保した量（バイト）
        uint64_t PoolUsedBytes = 0;
        uint64_t PoolCapacityBytes = 0;
        // 要求の列の溢れの累計（容量を超えて捨てた要求と使用の印）
        uint64_t RequestOverflowTotal = 0;
        // 段ごとの常駐（書き込み中を含む）と、要求されたまま常駐していないページの数。添字が段（0 が最も細かい）
        Container::VariableArray<uint32_t> ResidentPagesPerLevel;
        Container::VariableArray<uint32_t> PendingPagesPerLevel;
    };

    class MegaGeometryResources
    {
    public:
        MegaGeometry::MegaMeshHandle CreateMegaMesh(const MegaGeometry::MegaMeshCreateInfo &createInfo);
        // 登録済みのメッシュの GPU データ。頂点・インデックス・クラスタはジオメトリのプールの区画にあり、
        // 書き込みが GPU で完了したとは限らない（描画・影・レイトレーシングは GetReadyMegaMeshGPUData を使う）。
        const MegaGeometry::MegaMeshGPUData *GetMegaMeshGPUData(MegaGeometry::MegaMeshHandle handle) const;
        // 区画へのコピーが全て GPU で完了し、GPU から読めるメッシュだけの GPU データ。未完了・未登録は nullptr。
        const MegaGeometry::MegaMeshGPUData *GetReadyMegaMeshGPUData(MegaGeometry::MegaMeshHandle handle) const;
        // 登録済みで、まだ GPU から読める状態になっていないメッシュがあるか（読み込みの落ち着きの判定に使う）。
        bool HasPendingGpuUploads() const;
        void ReleaseMegaMesh(MegaGeometry::MegaMeshHandle handle);

        // ---- ジオメトリのページ（常駐の表と、カリングが書く要求） ----
        // ページの表の写し。表の版が inOutVersion と違うときだけ out へ複製して true を返し、版を更新する
        // （描画のパスが、フレームの前に GPU の表を書き直すのに使う）。
        bool CopyPageTableIfChanged(uint64_t &inOutVersion,
                                    Container::VariableArray<MegaGeometry::GeometryPageTable::Entry> &out) const;
        // ページの表のグローバルな位置から、メッシュ（ハンドルの番号）とメッシュの中のページの番号を引く。
        // tableVersion は要求を書いたフレームのシェーダーが見た表の版（GeometryPageRequestSet::Request::TableVersion）。
        // その版より後に割り当てられた範囲（解放の後に別のメッシュが再利用したもの）は、要求の持ち主ではないので false。
        bool ResolvePageTableIndex(uint32_t globalIndex, uint64_t tableVersion, uint64_t &outMeshId,
                                   uint32_t &outPageId) const;
        // メッシュのページを区画 region に常駐させる（PAGE_NON_RESIDENT なら非常駐にする）。ストリーマと試験が使う。
        bool SetMegaMeshPageRegion(MegaGeometry::MegaMeshHandle handle, uint32_t pageId, uint32_t region);
        // このフレームのカリングが要求を書くバッファと容量。獲得できなかったフレーム（無効・空きなし）は null と 0。
        RHI::BufferPtr GetCurrentPageRequestBuffer() const;
        uint32_t GetCurrentPageRequestCapacity() const;
        // このフレームのシェーダーが見るページの表の版を、要求のバッファへ結び付ける（SyncPageTable の後に1回）。
        void SetCurrentPageTableVersion(uint64_t tableVersion);
        // 要求のバッファへのシェーダーの書き込みを、ホストの読み取りへ見せるバリアを記録する（最後の書き込みの後に1回）。
        bool RecordPageRequestHostBarrier(RHI::ICommandList &commandList);
        // 数フレーム遅れで読み戻して溜めた要求を out へ渡す（ストリーマが読む）。無ければ false。
        bool TakePageRequests(MegaGeometry::GeometryPageRequestSet &out);

        // ページを持つメッシュ（NVMESH v1.1）を、根のページだけ常駐させて、残りを要求から読み込むか。既定は有効。
        // 起動引数 --geometry-streaming=off で無効にすると、全てのページを常駐させる（見た目・VRAM の比較用）。
        // 起動時（メッシュを作る前）に設定する。
        void SetPageStreamingEnabled(bool bEnabled);
        bool IsPageStreamingEnabled() const;
        // ページの読み込み・書き込みが進行中、または要求されたまま読み込んでいないページがあるか（読み込みの落ち着きの判定に使う）。
        bool HasPendingPageStreaming() const;
        // ページのストリーミングの今の数を out へ写す（GameThread から。ストリーマが無ければ false）。
        bool GetPageStreamingSnapshot(GeometryPageStreamingSnapshot &out) const;

        ModelHandle RegisterModel(MegaGeometry::MegaMeshHandle megaMeshHandle,
                                  const Container::String &debugName = "",
                                  const Container::String &sourcePath = "");
        ModelHandle LoadModel(const Asset::AssetSystem& assetSystem,
                              const Container::String& logicalPath);
        bool SetModelAssetSystem(Container::TSharedPtr<const Asset::AssetSystem> assetSystem);
        /// モデルの読み込みに使う AssetSystem を返す。未設定のときや要求を受け付けていないときは null を返す。
        [[nodiscard]] Container::TSharedPtr<const Asset::AssetSystem> GetModelAssetSystem() const;
        /// 要求時の材質の VT 設定で読み込み方式を決める。設定ごとにモデルのキャッシュと読み込み中の要求を分ける。
        /// コールバックで受け取った有効なモデルの参照は ReleaseModel で返す。コールバックの省略時は事前読み込みだけを行う。
        /// 現行世代の最後の参照を返すと、仮想テクスチャ（VT）を使うモデルは描画後に解放し、次の要求で読み直す。
        /// VT を使わないモデルはキャッシュに残す。
        uint32_t LoadModelAsync(const Container::String& logicalPath,
                                Delegate<void, ModelHandle> callback = {});
        uint32_t FlushCompletedModelLoads(uint32_t maxLoadsPerFrame = 1);
        void CancelModelLoad(uint32_t requestId);
        // Blocking cancellation and RenderResources clear/shutdown must not be called by a completion callback.
        bool CancelPendingModelLoadsAndWait();
        uint32_t GetPendingAsyncModelLoadCount() const;
        MegaGeometry::MegaMeshHandle GetModelMegaMeshHandle(ModelHandle handle) const;
        /** @brief RegisterModel に渡した元のパス（資産から読んだモデルは論理パス）。無ければ空文字列。 */
        Container::String GetModelSourcePath(ModelHandle handle) const;
        /// LoadModelAsync で取得した現行世代の最後の参照を返すと、VT を使うモデルはキャッシュから外し、
        /// 次の要求で読み直す。実体の解放は描画が終わるまで待つ。VT を使わないモデルはキャッシュに残す。
        void ReleaseModel(ModelHandle handle);
        // 登録中の Model の数（観測用）
        size_t GetModelCount() const;
        // 材質が独自の GBuffer プログラムを指定している登録中のメッシュの数
        uint32_t GetGBufferProgramMeshCount() const;

        // MegaGeometry の遮蔽カリング（2パス）を使うか。既定は有効。起動引数 --mega-occlusion=off で無効にすると、
        // 遮蔽の判定なしの従来の1回の判定で描く。起動時（最初のフレームの前）に設定する。
        void SetOcclusionCullingEnabled(bool bEnabled) { m_bOcclusionCullingEnabled = bEnabled; }
        bool IsOcclusionCullingEnabled() const { return m_bOcclusionCullingEnabled; }

    private:
        friend class RenderResources;
        friend class ModelAssetRuntime;

        explicit MegaGeometryResources(RenderResources *pOwner);
        void ReleaseModelUnmanaged(ModelHandle handle);

        RenderResources *m_pOwner = nullptr;
        bool m_bOcclusionCullingEnabled = true;
    };

    class RenderResources
    {
    public:
        RenderResources();
        ~RenderResources();

        RenderResources(const RenderResources &) = delete;
        RenderResources &operator=(const RenderResources &) = delete;

        bool Initialize(Container::TSharedPtr<RHI::IDevice> device);
        void Shutdown();
        bool IsInitialized() const;

        // VRAM の上限（MB。0 は上限なし）。起動引数 --vram-budget-mb から渡される。
        void SetVideoMemoryCapMb(uint64_t capMb);
        uint64_t GetVideoMemoryCapMb() const;

        // GameThread から毎フレーム呼ぶ。初回と、その後は約1秒ごとに予算を取得して、
        // プールへ割り振る量（VideoMemoryBudgetManager）を計算し、VT のプールの上限へ反映する。
        // 予算か使用量が 1% 以上変わったときだけ VRAM_BUDGET を、割り振りが変わったときだけ VRAM_POOLS をログへ出す。
        void PollVideoMemoryBudget();

        // 直近の PollVideoMemoryBudget の割り振り結果（GameThread から読む。まだ計算していなければ全て 0・上限なし）。
        // 後の段のジオメトリ・VSM のプールも、ここからそれぞれの目標の大きさを受け取る。
        const VideoMemoryBudgetResult &GetVideoMemoryBudgetResult() const;
        // プールの取り分の重みを決める（既定は VT が全て）。
        void SetVideoMemoryPoolShare(VideoMemoryPool pool, uint32_t weight);

        // GPU が使い終わるまで RHI 資源の破棄を待つ仕組み（ReleaseTexture・ReleaseBuffer が使う）。
        // RenderThread が、フレームの記録の開始（完了済みの提出 serial を渡す）・提出・中止の
        // それぞれで呼ぶ。BeginRetireFrame は、キャッシュから外したハンドルも描画待ちが済んだ分から手放す。
        // 一度も記録を開始しない環境では、ReleaseTexture・ReleaseBuffer に渡した資源は即座に破棄される。
        void BeginRetireFrame(uint64_t completedSubmissionSerial);
        void CommitRetireFrame(uint64_t submissionSerial);
        void AbortRetireFrame();
        // 破棄を待っている RHI 資源の数（観測用）。
        size_t GetPendingRetireCount() const;

        // sparse テクスチャへ結ぶ物理メモリのページのプール。sparse に対応しないデバイス・未初期化では nullptr。
        SparsePagePool *GetSparsePagePool() const;

        // ジオメトリ（頂点・インデックス・クラスタ）が共有する DeviceLocal の大きなバッファのプール。未初期化では nullptr。
        // 塊のバッファは最初の確保で作るので、使わなければ VRAM を取らない。
        GeometryPool *GetGeometryPool() const;
        // プールの1つの塊の大きさ（バイト。既定 256 MiB）。Initialize の前に呼ぶ（デバイスを持たない試験が小さな塊で動かすため）。
        void SetGeometryPoolBlockBytes(uint64_t blockBytes);

        // 積んであるタイル・ミップテイル・ジオメトリの区画のコピーを、フレームのコマンドの先頭へ記録する（RenderThread。
        // render pass の外で、BeginRetireFrame の後・コマンドを開いた直後に呼ぶ）。記録したコピーの数を返す。
        // 書き込み待ちのジオメトリの中身は、フレームごとの上限の範囲でここでリングへ積んでから記録する。未初期化では何もせず 0。
        uint32_t RecordTileUploads(RHI::ICommandList &commandList);
        // ステージングのリング経由でテクスチャの領域・バッファの区画へ書く経路。未初期化では nullptr。
        TileUploader *GetTileUploader() const;

        // VT の要求（材質のシェーダーが書くタイルの要求）を、3つのバッファのリングで数フレーム遅れて読み戻して集計する仕組み。
        // 提出が完了したバッファだけを GPU を待たずに読むので、RenderThread は止まらない。BeginRetireFrame・CommitRetireFrame・
        // AbortRetireFrame で一緒に進む。sparse に対応しないデバイス・未初期化では nullptr。初期状態は無効（SetEnabled で有効にする）。
        VirtualTextureFeedbackRing *GetVirtualTextureFeedback() const;
        // 溜まった要求の集計を out へ渡し、こちらは空に戻す（VT のストリーマが毎フレーム呼ぶ。どのスレッドからでもよい）。
        // 要求も溢れた件数も無いとき・リングが無いときは false で、out は変えない。
        bool TakeVirtualTextureRequests(VirtualTextureRequestSet &out);
        // このフレームの要求のバッファへの書き込みを、ホストの読み取りへ見せるバリアを記録する。最後の書き込みの後・
        // render pass の外・コマンドの終了より前に RenderThread が呼ぶ。バッファが無い（無効・空き無し）フレームでは何もしない。
        void RecordVirtualTextureFeedbackBarrier(RHI::ICommandList &commandList);

        // VT のストリーマ。タイルの読み込み・ページの結び付け・コピーの積み込みを進める。sparse に対応しないデバイス・
        // 未初期化では nullptr。
        VirtualTextureStreamer *GetVirtualTextureStreamer() const;
        // 溜まった要求を取り出して、ストリーマを1フレーム進める（RenderThread。BeginRetireFrame の後・コマンドを開く前に呼ぶ。
        // BindSparse はコマンドの送信と同じ直列化の下で呼ぶ必要がある）。VT が1枚も無いときは何もしない。
        void UpdateVirtualTextureStreaming();

        // ジオメトリのページのストリーマを1フレーム進める（RenderThread。BeginRetireFrame の後・コマンドを開く前に呼ぶ）。
        // カリングが書いて読み戻した要求を取り込み、ページの読み込み・区画への書き込み・ページの表への公開・追い出しを行う。
        void UpdateGeometryPageStreaming();

        bool ReloadAssetRuntimeSnapshot(
            const Container::String& assetRoot,
            Container::TSharedPtr<const Asset::AssetSystem> candidate);

        void CleanupUnusedResources();
        ResourceStats GetResourceStats() const;

        GpuResources &Gpu() { return m_Gpu; }
        const GpuResources &Gpu() const { return m_Gpu; }

        TextureResources &Textures() { return m_Textures; }
        const TextureResources &Textures() const { return m_Textures; }

        MaterialResources &Materials() { return m_Materials; }
        const MaterialResources &Materials() const { return m_Materials; }

        MeshResources &Meshes() { return m_Meshes; }
        SkinnedMeshResources& SkinnedMeshes() { return m_SkinnedMeshes; }
        const SkinnedMeshResources& SkinnedMeshes() const { return m_SkinnedMeshes; }

        const MeshResources &Meshes() const { return m_Meshes; }

        MegaGeometryResources &MegaGeometry() { return m_MegaGeometry; }
        const MegaGeometryResources &MegaGeometry() const { return m_MegaGeometry; }

        /// 資源の登録・更新・解放の記録。World が同期の前に取り出し、使っている行の proxy を作り直す
        ResourceChangeLog &ChangeLog() const { return m_ChangeLog; }

    private:
        friend class GpuResources;
        friend class TextureResources;
        friend class SkinnedMeshResources;
        friend class MaterialResources;
        friend class MeshResources;
        friend class MegaGeometryResources;
        friend class RenderWorld;
        friend struct AssetRuntimeSnapshotReloadTestAccess;
        friend struct TextureAssetRuntimeShutdownTestAccess;

        struct Impl;

        // 描画中に資源を消さないよう、RenderThread を停止した後の Shutdown だけが呼ぶ。
        void ClearAllResources();

        TextureAssetRuntime* GetTextureAssetRuntimeForTesting();
        ModelAssetRuntime* GetModelAssetRuntimeForTesting();
        void CloseAsyncAssetLoadAdmissionAndWait();

        Container::TUniquePtr<Impl> m_Impl;
        GpuResources m_Gpu;
        TextureResources m_Textures;
        SkinnedMeshResources m_SkinnedMeshes;
        MaterialResources m_Materials;
        MeshResources m_Meshes;
        mutable ResourceChangeLog m_ChangeLog;
        MegaGeometryResources m_MegaGeometry;
    };

} // namespace NorvesLib::Core::Rendering
