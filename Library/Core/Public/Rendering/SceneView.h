#pragma once

#include "View.h"
#include "Viewport.h"
#include "ViewportSnapshot.h"
#include "SceneProxy.h"
#include "Rendering/ImpostorBatch.h"
#include "Rendering/LayerImpostor.h"
#include "Debug/DebugConfig.h"
#include "DrawCommand.h"
#include "PathTracingTransportScope.h"
#include "RasterDirectBrdf.h"
#include "VisibilityBufferMode.h"
#include "SwRasterMode.h"
#include "ShadowMethod.h"
#include "Rendering/AutoExposure.h"
#include "Rendering/RenderExtension/RenderExtension.h"
#include "Rendering/GBufferProgramRegistry.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedSet.h"
#include "Ecs/EcsSlotGate.h"
#include <cstdint>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    class SceneRenderer;
    class CanvasView;

    /** @brief CPU のメッシュのプロキシのカリングをチャンクに分けて並列に回す設定 */
    struct SceneViewCullParallelSettings
    {
        // メッシュのプロキシがこの数以上のときだけ並列に回す（既定は並列にしない）
        size_t MinProxyCount = std::numeric_limits<size_t>::max();
        // 1 チャンクのプロキシの数（0 は 1 として扱う）
        size_t ChunkSize = 1024;
    };

    /**
     * @brief SceneView設定
     */
    struct SceneViewSettings : public ViewSettings
    {
        bool bEnableFrustumCulling = true;    // 視錐台カリング
        bool bEnableOcclusionCulling = false; // オクルージョンカリング
        bool bEnableDistanceCulling = true;   // 距離カリング
        float MaxDrawDistance = 10000.0f;     // 最大描画距離
        bool bEnableInstancing = true;        // インスタンシング有効
        uint32_t MinInstanceCount = 2;        // インスタンシング最小数

        SceneViewCullParallelSettings CullParallel;

        SceneViewSettings()
        {
            Type = ViewType::Scene;
        }
    };

    // カリングで LOD の段とインポスターの切り替えを決めるためのカメラの値
    struct SceneViewScreenSizeContext
    {
        bool bOrthographic = false;
        float TanHalfFovY = 0.0f; // 透視のときの tan(縦の視野角/2)
        float OrthoHeight = 0.0f; // 正射影のときの画面の縦の世界の長さ
    };

    /**
     * @brief SceneView
     *
     * 3Dシーンの描画を担当するView。
     * Proxyを収集し、バッチングとDrawCommand発行を行います。
     *
     * 描画フロー:
     * 1. CollectProxies(): 登録されたオブジェクトからMeshProxyを収集
     * 2. CullProxies(): 視錐台カリング等でProxyをフィルタリング
     * 3. BatchProxies(): MeshBatcherでProxyをバッチ化
     * 4. GenerateCommands(): DrawCommandを生成
     * 5. RenderCommands(): Viewportごとに描画実行
     */
    class SceneView : public View
    {
    public:
        /**
         * @brief デフォルトコンストラクタ
         */
        SceneView()
            : m_RenderExtensions(this)
        {
        }

        /**
         * @brief デストラクタ
         */
        virtual ~SceneView() = default;

        /** @brief 拡張の登録表。Register/Unregister/SetEnabled は GameThread から、反映は RenderThread の Render の先頭。 */
        RenderExtensionRegistry& GetRenderExtensionRegistry()
        {
            return m_RenderExtensions;
        }

        /** @brief 拡張の登録表の読み取り。Register/Unregister/SetEnabled は GameThread から、反映は RenderThread の Render の先頭。 */
        const RenderExtensionRegistry& GetRenderExtensionRegistry() const
        {
            return m_RenderExtensions;
        }

        /** @brief GBuffer プログラムの登録簿。Register/Unregister は GameThread、Find は RenderThread から呼ぶ。 */
        GBufferProgramRegistry& GetGBufferProgramRegistry()
        {
            return m_GBufferPrograms;
        }

        /** @brief GBuffer プログラムの登録簿の読み取り。Register/Unregister は GameThread、Find は RenderThread から呼ぶ。 */
        const GBufferProgramRegistry& GetGBufferProgramRegistry() const
        {
            return m_GBufferPrograms;
        }

        // ========================================
        // ライフサイクル
        // ========================================

        /**
         * @brief 初期化
         * @param settings SceneView設定
         * @return 初期化成功時true
         */
        bool Initialize(const SceneViewSettings &settings);

        /**
         * @brief 終了処理
         */
        virtual void Shutdown() override;

        // ========================================
        // Proxy登録（WorldからSceneViewへ直接渡す）
        // ========================================

        /**
         * @brief MeshProxyを追加
         * @param proxy 追加するProxy
         *
         * WorldがMeshを生成した際に呼び出し、SceneViewに直接Proxyを渡します。
         */
        void AddMeshProxy(const MeshProxy &proxy);

        /**
         * @brief MeshProxyを削除
         * @param componentId 削除するMeshComponentId
         */
        void RemoveMeshProxy(uint64_t componentId);

        /**
         * @brief 生存ComponentIdに含まれないMeshProxyを削除
         * @param liveComponentIds 現在World側で有効なMeshComponentId
         */
        void RemoveStaleMeshProxies(const Container::UnorderedSet<uint64_t> &liveComponentIds);

        void AddSkinnedMeshProxy(const SkinnedMeshProxy& proxy);
        void RemoveSkinnedMeshProxy(uint64_t componentId);
        void RemoveStaleSkinnedMeshProxies(const Container::UnorderedSet<uint64_t>& liveComponentIds);
        void UpdateSkinnedMeshProxy(const SkinnedMeshProxy& proxy);

        /**
         * @brief LightProxyを追加
         * @param proxy 追加するProxy
         */
        void AddLightProxy(const LightProxy &proxy);

        /**
         * @brief MegaGeometryProxyを追加
         * @param proxy 追加するProxy
         */
        void AddMegaGeometryProxy(const MegaGeometryProxy &proxy);

        /// 散布の個体を遠方で描くインポスターを登録する。無効な記述では以前の登録を保つ。
        bool SetMegaMeshImpostor(MegaGeometry::MegaMeshHandle mesh, const MegaMeshImpostorDesc& desc);
        /// 登録を外し、次のカリングから対象の個体を Mega に戻す。
        void ClearMegaMeshImpostor(MegaGeometry::MegaMeshHandle mesh);
        void ClearMegaMeshImpostors();
        const MegaMeshImpostorDesc* FindMegaMeshImpostor(MegaGeometry::MegaMeshHandle mesh) const;

        /// このフレームに描く散布のインポスター。
        struct LayerImpostorInstance
        {
            uint64_t ObjectId = 0; // 散布の proxy の鍵
            uint32_t ProxyIndex = 0; // 同じフレームの GenerateCommands まで有効な番号
            float CrossfadeValue = 0.0f; // 板に渡す符号付きの遷移値。0 は遷移なし
            bool bVisible = false; // 板の境界球が視錐台にかかる
            bool bCastShadow = false; // 視錐台によらない太陽の影
        };
        const Container::VariableArray<LayerImpostorInstance>& GetLayerImpostorInstances() const
        {
            return m_LayerImpostorInstances;
        }

        /** @brief ComponentId ごとの TLAS への参加を設定し、保持中の proxy にも反映する。除外の印は proxy の全消去後も保持する。 */
        void SetMegaGeometryRayTracing(uint64_t componentId, bool bRayTracing);

        /** @brief ComponentId が TLAS の除外対象でなければ true を返す（既定は参加）。 */
        bool IsMegaGeometryRayTracing(uint64_t componentId) const;

        /**
         * @brief LightProxyを削除
         * @param lightId 削除するLightId（LightComponentId）
         */
        void RemoveLightProxy(uint64_t lightId);

        /**
         * @brief 生存LightIdに含まれないLightProxyを削除
         * @param liveLightIds 現在World側で有効なLightComponentId
         */
        void RemoveStaleLightProxies(const Container::UnorderedSet<uint64_t> &liveLightIds);

        /**
         * @brief MegaGeometryProxyを削除
         * @param objectId 削除対象ObjectId
         */
        void RemoveMegaGeometryProxy(uint64_t objectId);

        /**
         * @brief 生存ObjectIdに含まれないMegaGeometryProxyを削除
         * @param liveObjectIds 現在World側で有効なMegaGeometry所有ObjectId
         *
         * 散布の軽い行の proxy（IsMegaScatterProxyKey）は外さない。散布が自分で取り下げる
         */
        void RemoveStaleMegaGeometryProxies(const Container::UnorderedSet<uint64_t> &liveObjectIds);

        /**
         * @brief BoardProxyを更新
         * @param proxy 更新するProxy（ComponentIdで照合）
         */
        void UpdateBoardProxy(const BoardProxy &proxy);

        /**
         * @brief このフレームの有効なワールド空間の一時の板で置き換える
         */
        void SetTransientBoardProxies(const Container::VariableArray<BoardProxy>& proxies);

        /**
         * @brief BoardProxyを削除
         * @param componentId 削除するBoardComponentId
         */
        void RemoveBoardProxy(uint64_t componentId);

        /**
         * @brief 生存ComponentIdに含まれないBoardProxyを削除
         * @param liveComponentIds 現在World側で有効なWorldSpace BoardComponentId
         */
        void RemoveStaleBoardProxies(const Container::UnorderedSet<uint64_t> &liveComponentIds);

        /**
         * @brief MeshProxyを更新
         * @param proxy 更新するProxy（ComponentIdで照合）
         */
        void UpdateMeshProxy(const MeshProxy &proxy);

        /**
         * @brief LightProxyを更新
         * @param proxy 更新するProxy（LightIdで照合）
         */
        void UpdateLightProxy(const LightProxy &proxy);

        /**
         * @brief MegaGeometryProxyを更新
         * @param proxy 更新するProxy（ObjectIdで照合）
         *
         * 同一ObjectIdに複数Componentがある場合は最後に追加・更新されたProxyを使用します。
         */
        void UpdateMegaGeometryProxy(const MegaGeometryProxy &proxy);

        /**
         * @brief すべてのProxyをクリア
         */
        void ClearAllProxies();

        /**
         * @brief MegaGeometryProxyのみクリア
         */
        void ClearMegaGeometryProxies();

        /**
         * @brief シーンの世代を取得する
         *
         * Proxy を入れ替えた（全部クリアした）ときと、シーンを切り替えたとき（AdvanceSceneGeneration）に進む。
         * FramePacket::SceneGeneration の源になり、世代が替わると古い世代の差分は RenderThread が拒む。
         */
        uint64_t GetSceneGeneration() const { return m_SceneGeneration; }

        /**
         * @brief シーンの世代を 1 つ進める（シーンの切り替えなど、内容を入れ替えるとき）
         */
        void AdvanceSceneGeneration() { ++m_SceneGeneration; }

        /**
         * @brief 席の再利用の条件に使う、描画側の進み具合を書く
         *
         * 描画の調整役（RenderingCoordinator）がパケットを送り終えるたびに、確認・完了の公開値を写す。
         * World が毎フレーム読んで席の表へ渡す。書かれていない間は消費者がいないものとして、解放した席を直ちに再利用する。
         */
        void SetSlotGate(const Ecs::EcsSlotGate &gate) { m_SlotGate = gate; }

        /** @brief 席の再利用の条件に使う、描画側の進み具合 */
        const Ecs::EcsSlotGate &GetSlotGate() const { return m_SlotGate; }

        // ========================================
        // MegaGeometry の差分の同期（GameThread だけが触る）
        // ========================================

        /**
         * @brief MegaGeometry の同期を全量にするか（起動オプション --mega-scene-full-sync。比較と切り戻し用）
         *
         * true のときは、World が ECS の全行の MegaGeometry を毎フレーム公開し直して生存しない proxy を外し、
         * パケットは配列を全量で写して前の変換も毎回作り直す。既定の false は、変わった行と外した行だけを公開し、
         * 変わった位置だけをパケットの差分で運ぶ。
         */
        void SetMegaFullSync(bool bFullSync) { m_bMegaFullSync = bFullSync; }
        [[nodiscard]] bool IsMegaFullSync() const { return m_bMegaFullSync; }

        /**
         * @brief ObjectId の MegaGeometryProxy を探す（無ければ nullptr。次に配列を変える呼び出しまで有効）
         */
        const MegaGeometryProxy *FindMegaGeometryProxy(uint64_t objectId) const;

        /**
         * @brief MegaGeometryProxy を前の変換の履歴つきで公開する（差分の同期の公開口）
         *
         * 既にある proxy は、その変換（前回までに公開した変換）を前の変換にする。無ければ前の変換は今の変換。
         * 前の変換が今と違う proxy は、次の BeginMegaGeometrySync で前の変換を今の変換へ揃える。
         */
        void PublishMegaGeometryProxy(const MegaGeometryProxy &proxy);

        /**
         * @brief 同期の最初に呼ぶ。前回の同期で動いた proxy の前の変換を、今の変換へ揃える（速度を 0 に戻す）
         */
        void BeginMegaGeometrySync();

        /**
         * @brief 前回の呼び出し以降に書いた MegaGeometryProxy 配列の位置を取り出す（昇順・重複なし）
         *
         * 追加・更新はその位置、外した位置は末尾の proxy が入った位置。配列の大きさはパケットの差分が別に運ぶ。
         * 配列を空にしたとき（クリア）は世代が進み、記録は捨てる。
         */
        void TakeMegaGeometryChangedIndices(Container::VariableArray<uint32_t> &outIndices);

        // ========================================
        // Mesh・Skinned・Light の差分の同期（GameThread だけが触る）
        // ========================================

        /**
         * @brief 前回の呼び出し以降に書いた MeshProxy・SkinnedMeshProxy・LightProxy 配列の位置を取り出す（昇順・重複なし）
         *
         * 追加・更新はその位置、外した位置は末尾の proxy が入った位置と元の末尾の位置。配列の大きさはパケットの差分が別に運ぶ。
         * 配列を空にしたとき（クリア）は世代が進み、記録は捨てる。描画の準備（カリング）が書く SortDepth の変化は記録しない。
         */
        void TakeMeshProxyChangedIndices(Container::VariableArray<uint32_t> &outIndices);
        void TakeSkinnedMeshProxyChangedIndices(Container::VariableArray<uint32_t> &outIndices);
        void TakeLightProxyChangedIndices(Container::VariableArray<uint32_t> &outIndices);

        // ========================================
        // 描画フロー
        // ========================================

        /**
         * @brief Viewの描画を実行（オーバーライド）
         */
        virtual void Render() override;

        /**
         * @brief パスチェーン対応の描画（オーバーライド）
         * @param context 描画コンテキスト
         *
         * パスチェーンが設定されていれば、GBuffer→Lighting→PostProcess
         * の順にパスを実行します。未設定の場合はレガシーRender()に
         * フォールバックします。
         */
        virtual void Render(ViewRenderContext &context) override;

        /**
         * @brief 自動露出のパスが最後に読み戻した測定を取る（RenderThread から呼ぶ）
         * @param outMeasurement 測定の書き込み先
         * @return 有効な自動露出のパスがあり、有効な測定があるとき true
         */
        bool TryGetAutoExposureMeasurement(AutoExposureMeasurement &outMeasurement) const;

        /**
         * @brief カメラの選択にかかわらず TAA を掛けるかを設定する（描画が止まっている間に呼ぶ）
         *
         * ディファードのパイプラインを作るとき、環境変数 NORVES_TEMPORAL_AA=1 ならこれを true にする
         * （撮影で TAA の結果を確かめるため）。
         */
        void SetTemporalAAForced(bool bForced) { m_bTemporalAAForced = bForced; }
        bool IsTemporalAAForced() const { return m_bTemporalAAForced; }

        /** @brief 太陽の影の標本のパス（--shadow-probe）を足すか。SetupDeferredPipeline の前に決める。統計が無効な構成（Release）では何も足さない */
        void SetShadowProbeEnabled(bool bEnabled) { m_bShadowProbeEnabled = bEnabled; }
        bool IsShadowProbeEnabled() const { return m_bShadowProbeEnabled; }
        /** @brief 影の標本が太陽ではなく点光源だけを測る（--shadow-probe=point）。SetupDeferredPipeline の前に決める */
        void SetShadowProbePointOnly(bool bPointOnly) { m_bShadowProbePointOnly = bPointOnly; }
        bool IsShadowProbePointOnly() const { return m_bShadowProbePointOnly; }
        /** @brief 撮影の AOV のパス（--capture-aov）を足すか。SetupDeferredPipeline の前に決める。統計が無効な構成（Release）では何も足さない */
        void SetCaptureAovEnabled(bool bEnabled) { m_bCaptureAovEnabled = bEnabled; }
        bool IsCaptureAovEnabled() const { return m_bCaptureAovEnabled; }

        /** @brief 太陽の影の方式（--shadow-method）。SetupDeferredPipeline の前に決め、ShadowMapPass へ渡す。既定は CSM */
        void SetShadowMethod(ShadowMethod method) { m_ShadowMethod = method; }
        ShadowMethod GetShadowMethod() const { return m_ShadowMethod; }
        /** @brief 点光源の影の方式（--point-shadow-method）。SetupDeferredPipeline の前に決める。既定はキューブ。VSM は太陽が VSM のときだけ効く */
        void SetPointShadowMethod(PointShadowMethod method) { m_PointShadowMethod = method; }
        PointShadowMethod GetPointShadowMethod() const { return m_PointShadowMethod; }

        /** @brief VSM の物理ページのプールのページの数の要求（0 は既定）。SetupDeferredPipeline の前に決める */
        void SetVsmPoolPages(uint32_t pages) { m_VsmPoolPages = pages; }
        uint32_t GetVsmPoolPages() const { return m_VsmPoolPages; }

        // ========================================
        // パイプライン構築ヘルパー
        // ========================================

        /**
         * @brief ディファードレンダリングパイプラインをセットアップ
         * @param sceneRenderer SceneRenderer参照
         * @param directBrdf 直接光のBRDF（既定は学習済みのニューラルBRDF）
         * @param visibilityBuffer ビジビリティバッファの使い方（既定は On。On は不透明の描画を VisBuffer.Id へ描き、
         *        幾何の解決が GBuffer を書く。装置が対応しないときは今の GBuffer の描画へ戻る。Off は戻り先だけを使う。
         *        Debug は GBuffer の描画に加えて VisBuffer.Id へも描く）
         * @param swRaster ソフトウェアラスタの使い方（既定は On。On は画面上で小さい MegaGeometry のクラスタをソフトの一覧へ
         *        振り分ける。ビジビリティバッファが Off のときは振り分けない）
         * @param swRasterMaxPixels 振り分けるクラスタの画面上の半径（画素）のしきい値
         *
         * Shadow/GBuffer/Lightingの後に半透明ForwardPassを差し込み、
         * SSRを含むPostProcessStackの前でSceneColorへ合成します。
         */
        void SetupDeferredPipeline(SceneRenderer *sceneRenderer,
                                   RasterDirectBrdf directBrdf = RasterDirectBrdf::Analytic,
                                   VisibilityBufferMode visibilityBuffer = VisibilityBufferMode::On,
                                   SwRasterMode swRaster = SwRasterMode::On,
                                   float swRasterMaxPixels = DefaultSwRasterMaxPixels);

        /**
         * @brief 明示選択時だけ独立パストレーシングパイプラインを設定する。
         * @param samplesPerFrame 1回のdispatchで累積する試料数
         * @param transportScope 追う光輸送の範囲（既定は多重散乱をすべて追う）
         * @param pixelSampling 1次光線の画素内の標本位置（既定は画素内を一様にずらす）
         * @param debugOutput 検証出力（既定は放射輝度）
         * @param sampleBatch 試料の組の番号（組ごとに独立した試料の列を引く。既定は0）
         *
         * 空が無効なときの環境光は、ディファードのLightingPassと同じ環境マップ設定を使う。
         */
        void SetupPathTracingPipeline(
            uint32_t samplesPerFrame = 1u,
            PathTracingTransportScope transportScope = PathTracingTransportScope::Full,
            PathTracingPixelSampling pixelSampling = PathTracingPixelSampling::Box,
            PathTracingDebugOutput debugOutput = PathTracingDebugOutput::None,
            uint32_t sampleBatch = 0u);

        /**
         * @brief Proxyをカリング
         * @param viewport 対象Viewport
         *
         * 視錐台カリング、距離カリングでProxyをフィルタリングします。
         */
        void CullProxies(Viewport *viewport);

        /**
         * @brief Viewport snapshotを使ってProxyをカリング
         * @param viewport 対象Viewport snapshot
         */
        void CullProxies(const ViewportSnapshot &viewport);

        /**
         * @brief Proxyをバッチング
         *
         * MeshBatcherを使用してProxyをバッチ化します。
         */
        void BatchProxies();

        /**
         * @brief DrawCommandを生成
         *
         * バッチからDrawCommandを生成します。
         */
        void GenerateCommands();

        /**
         * @brief DrawCommandを実行
         * @param viewport 対象Viewport
         */
        void RenderCommands(Viewport *viewport);

        /**
         * @brief Viewport不要のDrawCommand準備
         *
         * カメラ依存のカリングをスキップし、
         * 全可視Proxyからバッチング→DrawCommand生成を行います。
         * Viewport/Camera未設定時のフォールバック用。
         */
        void PrepareDrawCommands();

        /** @brief 段の遷移を進める時計。描画のパケットのフレーム番号と前のフレームからの経過秒を渡す。呼ばれなければ遷移は即座に切り替える */
        void SetLODCrossfadeClock(uint64_t frameNumber, float deltaSeconds);

        /**
         * @brief Viewport snapshotに対応するDrawCommand準備
         *
         * GameThread上でViewportごとのCamera/Rectに基づいて
         * カリング、バッチング、DrawCommand生成を行います。
         *
         * @param viewport 対象Viewport snapshot
         */
        void PrepareDrawCommandsForViewport(const ViewportSnapshot &viewport);

        // ========================================
        // Proxy直接アクセス
        // ========================================

        /**
         * @brief 収集されたMeshProxyを取得
         */
        const Container::VariableArray<MeshProxy> &GetMeshProxies() const { return m_MeshProxies; }

        const Container::VariableArray<SkinnedMeshProxy>& GetSkinnedMeshProxies() const
        {
            return m_SkinnedMeshProxies;
        }

        /**
         * @brief 収集されたLightProxyを取得
         */
        const Container::VariableArray<LightProxy> &GetLightProxies() const { return m_LightProxies; }

        /**
         * @brief 収集されたMegaGeometryProxyを取得
         */
        const Container::VariableArray<MegaGeometryProxy> &GetMegaGeometryProxies() const { return m_MegaGeometryProxies; }

        /**
         * @brief 収集されたBoardProxyを取得
         */
        const Container::VariableArray<BoardProxy> &GetBoardProxies() const { return m_BoardProxies; }

        /**
         * @brief このフレームのワールド空間の一時の板を取得
         */
        const Container::VariableArray<BoardProxy>& GetTransientBoardProxies() const { return m_TransientBoardProxies; }

        /**
         * @brief 可視MeshProxyを取得
         */
        const Container::VariableArray<MeshProxy *> &GetVisibleMeshProxies() const { return m_VisibleMeshProxies; }

        /** @brief 直近のカリングで板が抑えたメッシュの ComponentId */
        const Container::UnorderedSet<uint64_t>& GetSuppressedMeshComponentIds() const { return m_SuppressedMeshComponentIds; }

        /**
         * @brief DrawCommandを取得
         */
        const Container::VariableArray<DrawCommand> &GetDrawCommands() const { return m_DrawCommands; }

        /**
         * @brief 不透明DrawCommandを取得
         */
        const Container::VariableArray<DrawCommand> &GetOpaqueCommands() const { return m_OpaqueCommands; }

        /**
         * @brief 半透明DrawCommandを取得
         */
        const Container::VariableArray<DrawCommand> &GetTransparentCommands() const { return m_TransparentCommands; }

        /**
         * @brief GPUシーンインスタンスデータを取得
         */
        const Container::VariableArray<GPUSceneInstanceData> &GetInstanceData() const { return m_InstanceData; }
#if NORVES_ENABLE_STATS
        const Container::VariableArray<uint64_t>& GetInstanceObjectIds() const { return m_InstanceObjectIds; }
#endif

        /** @brief 可視インポスターの束を取得 */
        const Container::VariableArray<ImpostorBatch> &GetImpostorBatches() const { return m_ImpostorBatches; }

        /** @brief 太陽の影へ落とす層のインポスターと、そのアトラスの表を取得 */
        const Container::VariableArray<ImpostorShadowCaster>& GetImpostorShadowCasters() const { return m_ImpostorShadowCasters; }
        const Container::VariableArray<ImpostorShadowAtlas>& GetImpostorShadowAtlases() const { return m_ImpostorShadowAtlases; }

        // ========================================
        // 設定
        // ========================================

        /**
         * @brief カリング設定
         */
        void SetFrustumCullingEnabled(bool bEnabled) { m_bEnableFrustumCulling = bEnabled; }
        void SetOcclusionCullingEnabled(bool bEnabled) { m_bEnableOcclusionCulling = bEnabled; }
        void SetDistanceCullingEnabled(bool bEnabled) { m_bEnableDistanceCulling = bEnabled; }
        void SetCullParallelSettings(const SceneViewCullParallelSettings& settings) { m_CullParallelSettings = settings; }
        const SceneViewCullParallelSettings& GetCullParallelSettings() const { return m_CullParallelSettings; }
        void SetMaxDrawDistance(float distance) { m_MaxDrawDistance = distance; }

        /**
         * @brief インスタンシング設定
         */
        void SetInstancingEnabled(bool bEnabled) { m_bEnableInstancing = bEnabled; }
        void SetMinInstanceCount(uint32_t count) { m_MinInstanceCount = count; }

        // ========================================
        // 統計
        // ========================================

        struct SceneViewStats
        {
            uint32_t TotalObjects = 0;       // 登録オブジェクト数
            uint32_t CollectedProxies = 0;   // 収集されたProxy数
            uint32_t VisibleProxies = 0;     // 可視Proxy数
            uint32_t CulledProxies = 0;      // カリングされたProxy数
            uint32_t BatchCount = 0;         // バッチ数
            uint32_t DrawCommandCount = 0;   // DrawCommand数
            uint32_t InstancedDrawCalls = 0; // インスタンシング描画数
            float CollectionTimeMs = 0.0f;   // 収集時間
            float CullingTimeMs = 0.0f;      // カリング時間
            float BatchingTimeMs = 0.0f;     // バッチング時間
            uint32_t SavedDrawCalls = 0;     // 削減された描画呼び出し数
        };

        const SceneViewStats &GetStats() const { return m_Stats; }

    private:
        // 同じメッシュと XZ セルに属する個体の境界。
        struct LayerImpostorCell
        {
            uint64_t MeshId = 0;
            Container::VariableArray<uint32_t> ProxyIndices;
            BoundingBox Bounds = BoundingBox::CreateInvalid();
            float MinRadius = std::numeric_limits<float>::max();
            float MaxRadius = 0.0f;
            bool bValidBounds = true;
        };

        struct LayerImpostorSelectionState
        {
            uint8_t Selection = 0;
            LODCrossfadeState Crossfade;
        };

#if NORVES_ENABLE_LOGGING
        struct LayerImpostorLogStats
        {
            uint32_t Groups = 0;
            uint32_t Mixed = 0;
            uint32_t Mesh = 0;
            uint32_t Impostor = 0;
            uint32_t Crossfading = 0;
            uint32_t Shadow = 0;
        };
        void LogLayerImpostorStats(const LayerImpostorLogStats& stats);
#endif

        // セルの索引を必要なときだけ作り直し、消えた個体の状態を捨てる。
        void RebuildLayerImpostorCells();
        void CullLayerImpostors(const Math::Vector3& cameraPosition,
                                const SceneViewScreenSizeContext& context,
                                const Math::Matrix4x4& viewProjection);

        /**
         * @brief 視錐台カリングを実行
         * @param proxy チェック対象のProxy
         * @param viewProjection ビュープロジェクション行列
         * @return 可視の場合true
         */
        bool FrustumCull(const MeshProxy &proxy, const Math::Matrix4x4 &viewProjection) const;
        bool FrustumCull(const BoardProxy &proxy, const Math::Matrix4x4 &viewProjection) const;

        /**
         * @brief 距離カリングを実行
         * @param proxy チェック対象のProxy
         * @param cameraPosition カメラ位置
         * @return 可視の場合true
         */
        bool DistanceCull(const MeshProxy &proxy, const Math::Vector3 &cameraPosition) const;
        bool DistanceCull(const BoardProxy &proxy, const Math::Vector3 &cameraPosition) const;

        // 板の段を選び、可視の板と抑える元を集める。
        void CullBoardProxy(BoardProxy& proxy,
                            const CameraProxy& camera,
                            const Math::Matrix4x4& viewProjection,
                            const Math::Vector3& cameraPosition,
                            const SceneViewScreenSizeContext& context,
                            Container::UnorderedSet<uint64_t>& suppressedMeshComponentIds,
                            bool& bRebuiltMegaIndex);
        // 散布を除く MegaGeometry の元を探し、必要なときだけ索引を作り直す。
        const MegaGeometryProxy* FindImpostorMegaProxy(const BoardProxy& board, bool& bRebuiltIndex);
        // 元の表示を切り替え、復帰の遅れを板で補う。
        void ApplyImpostorMegaSuppression();

        void CullMeshProxyRange(size_t begin, size_t end,
                                const Math::Matrix4x4& viewProjection,
                                const Math::Vector3& cameraPosition,
                                const SceneViewScreenSizeContext& context,
                                Container::VariableArray<MeshProxy*>& outVisible,
                                Container::VariableArray<MeshProxy>& outLODCopies);
        void CullMeshProxies(const Math::Matrix4x4& viewProjection,
                             const Math::Vector3& cameraPosition,
                             const SceneViewScreenSizeContext& context,
                             Container::VariableArray<MeshProxy>& outLODCopies);

        // 同じフレームの複数のビューでは時間を一度だけ進める。
        void PrepareLODCrossfadeCullClock();
        void AppendWorldBoardDrawCommands();
        void AppendLayerImpostorBatches();

        /**
         * @brief このフレームの Viewport に TAA を掛けるかでパスの有効・無効を切り替える
         *
         * 掛けるときは TAA のパスを有効にして FXAA を外し、掛けないときは TAA のパスを無効にして
         * 外した FXAA を戻す。履歴を書いた Viewport を TAA 無しで描くときは TAA の履歴を捨てる
         * （同じフレームの2つ目以降の Viewport は履歴に触れない）。
         */
        void SetTemporalAAApplied(bool bApplied, uint32_t viewportId);

    private:
        RenderExtensionRegistry m_RenderExtensions;
        GBufferProgramRegistry m_GBufferPrograms;

        // MeshProxy（WorldからSceneViewに直接渡される）
        // MeshProxyの索引はComponentIdで管理し、ObjectIdはソートや所有元の文脈に使います。
        Container::VariableArray<MeshProxy> m_MeshProxies;
        Container::VariableArray<SkinnedMeshProxy> m_SkinnedMeshProxies;
        Container::VariableArray<BoardProxy> m_BoardProxies;
        Container::VariableArray<BoardProxy> m_TransientBoardProxies;
        Container::VariableArray<MegaGeometryProxy> m_MegaGeometryProxies;
        Container::VariableArray<LightProxy> m_LightProxies;
        Container::UnorderedMap<uint64_t, uint32_t> m_MeshProxyIndex;
        Container::UnorderedMap<uint64_t, uint32_t> m_SkinnedMeshProxyIndex;
        Container::UnorderedMap<uint64_t, uint32_t> m_BoardProxyIndex;
        Container::UnorderedMap<uint64_t, uint32_t> m_LightProxyIndex;
        Container::UnorderedMap<uint64_t, uint32_t> m_MegaGeometryProxyIndex;
        // TLAS から外す ComponentId。proxy の有無とは独立し、所有元が設定を解除する。
        Container::UnorderedSet<uint64_t> m_RayTracingExcludedMegaComponentIds;
        // 散布を除く ComponentId から ObjectId への索引。
        Container::UnorderedMap<uint64_t, uint64_t> m_MegaComponentObjectIds;
        // 散布以外の追加・削除・ComponentId の変更で立ち、索引の作り直しで下ろす印。
        bool m_bMegaComponentIndexMayBeStale = false;
        // 前回と今回の抑制対象（ObjectId と板の ComponentId）。
        Container::UnorderedMap<uint64_t, uint64_t> m_SuppressedMegaBoardIds;
        Container::UnorderedMap<uint64_t, uint64_t> m_NextSuppressedMegaBoardIds;
        // 板の選択が終わってから並列のメッシュのカリングが読む。
        Container::UnorderedMap<uint64_t, float> m_ImpostorMeshCrossfadeValues;
        Container::UnorderedMap<uint64_t, float> m_ImpostorMegaCrossfadeValues;
        Container::UnorderedMap<uint64_t, float> m_NextImpostorMegaCrossfadeValues;

        // 散布は板と交わらない鍵・状態の表で管理する。
        Container::UnorderedMap<uint64_t, MegaMeshImpostorDesc> m_MegaMeshImpostors;
        Container::VariableArray<LayerImpostorCell> m_LayerImpostorCells;
        Container::UnorderedMap<uint64_t, LayerImpostorSelectionState> m_LayerImpostorStates;
        Container::UnorderedSet<uint64_t> m_SuppressedLayerMegaIds;
        Container::UnorderedSet<uint64_t> m_NextSuppressedLayerMegaIds;
        Container::UnorderedMap<uint64_t, float> m_LayerMegaCrossfadeValues;
        Container::UnorderedMap<uint64_t, float> m_NextLayerMegaCrossfadeValues;
        Container::VariableArray<LayerImpostorInstance> m_LayerImpostorInstances;
        bool m_bLayerImpostorCellsDirty = false;
#if NORVES_ENABLE_LOGGING
        LayerImpostorLogStats m_LastLayerImpostorLogStats;
#endif

        bool m_bHasLODCrossfadeClock = false;
        bool m_bHasAdvancedLODCrossfadeFrame = false;
        uint64_t m_LODCrossfadeFrameNumber = 0;
        uint64_t m_LastLODCrossfadeFrameNumber = 0;
        float m_LODCrossfadeDeltaSeconds = 0.0f;
        // カリングの入口で決め、並列のチャンクからは読むだけにする。
        float m_LODCrossfadeCullDeltaSeconds = 0.0f;
        bool m_bLODCrossfadeCullSnap = true;


        // 可視Proxy（カリング後）
        Container::VariableArray<MeshProxy *> m_VisibleMeshProxies;
        // 選んだ段の写しは、次のカリングまで可視一覧の参照先として保持する
        Container::VariableArray<MeshProxy> m_LODProxyCopies;
        Container::UnorderedSet<uint64_t> m_SuppressedMeshComponentIds;
        // チャンクごとの可視一覧の確保をフレーム間で使い回す
        Container::VariableArray<Container::VariableArray<MeshProxy*>> m_CullChunkVisible;
        Container::VariableArray<Container::VariableArray<MeshProxy>> m_CullChunkLODCopies;
        Container::VariableArray<BoardProxy *> m_VisibleBoardProxies;

        // バッチャー
        MeshBatcher m_Batcher;
        MeshBatcher m_LODCrossfadeBatcher;
        Container::VariableArray<MeshProxy*> m_LODCrossfadeProxies;
        Container::VariableArray<DrawCommand> m_LODCrossfadeCommands;
        Container::VariableArray<GPUSceneInstanceData> m_LODCrossfadeInstanceData;

        // DrawCommand
        Container::VariableArray<DrawCommand> m_DrawCommands;
        Container::VariableArray<DrawCommand> m_OpaqueCommands;
        Container::VariableArray<DrawCommand> m_TransparentCommands;
        Container::VariableArray<GPUSceneInstanceData> m_InstanceData;
#if NORVES_ENABLE_STATS
        Container::VariableArray<uint64_t> m_InstanceObjectIds;
#endif
        Container::VariableArray<ImpostorBatch> m_ImpostorBatches;
        Container::VariableArray<ImpostorShadowCaster> m_ImpostorShadowCasters;
        Container::VariableArray<ImpostorShadowAtlas> m_ImpostorShadowAtlases;

        // 設定
        bool m_bEnableFrustumCulling = true;
        bool m_bEnableOcclusionCulling = false;
        bool m_bEnableDistanceCulling = true;
        float m_MaxDrawDistance = 10000.0f;
        SceneViewCullParallelSettings m_CullParallelSettings;
        bool m_bEnableInstancing = true;
        uint32_t m_MinInstanceCount = 2;
        bool m_bTemporalAAForced = false;

        // Proxy の内容を入れ替えるたびに進む世代（GameThread だけが触る）
        uint64_t m_SceneGeneration = 1;
        // 席の再利用の条件（描画の調整役が書く。GameThread だけが触る）
        Ecs::EcsSlotGate m_SlotGate;

        // MegaGeometry の差分の同期（GameThread だけが触る）
        bool m_bMegaFullSync = false;
        // 前回の Take 以降に書いた m_MegaGeometryProxies の位置（重複あり。Take で整える）
        Container::VariableArray<uint32_t> m_MegaChangedIndices;
        // 前の変換が今の変換と違うまま公開した proxy の ObjectId（次の BeginMegaGeometrySync で揃える）
        Container::VariableArray<uint64_t> m_MegaUnsettledObjects;
        // 位置を記録する（全量の同期では記録しない。Take されないまま溜まったときは重複を畳んで大きさを抑える）
        void NoteMegaChanged(uint32_t index);
        // Mesh・Skinned・Light の差分の同期: 前回の Take 以降に書いた位置（重複あり。Take で整える。GameThread だけが触る）
        Container::VariableArray<uint32_t> m_MeshChangedIndices;
        Container::VariableArray<uint32_t> m_SkinnedMeshChangedIndices;
        Container::VariableArray<uint32_t> m_LightChangedIndices;
        // 位置を記録する（Take されないまま溜まったときは重複を畳んで大きさを抑える）
        static void NoteProxyChanged(Container::VariableArray<uint32_t> &changedIndices, uint32_t index, size_t arraySize);
        static void TakeProxyChangedIndices(Container::VariableArray<uint32_t> &changedIndices,
                                            Container::VariableArray<uint32_t> &outIndices);
        bool m_bShadowProbeEnabled = false;
        bool m_bShadowProbePointOnly = false;
        bool m_bCaptureAovEnabled = false;
        ShadowMethod m_ShadowMethod = ShadowMethod::Csm;
        PointShadowMethod m_PointShadowMethod = PointShadowMethod::Cube;
        uint32_t m_VsmPoolPages = 0;
        // TAA のために FXAA を外しているか（TAA を止めたとき戻す）
        bool m_bFXAASuppressedByTemporalAA = false;

        // 統計
        SceneViewStats m_Stats;
    };

    /**
     * @brief 一時の板を空間で分け、ワールド空間は SceneView、スクリーン空間は CanvasView に渡す
     *
     * 空の列も毎回渡して前フレームの板を消し、同じ板を両方のビューで描かない。
     */
    void DistributeTransientBoardProxies(const Container::VariableArray<BoardProxy>& frameProxies,
                                         SceneView* sceneView,
                                         CanvasView* canvasView);

} // namespace NorvesLib::Core::Rendering
