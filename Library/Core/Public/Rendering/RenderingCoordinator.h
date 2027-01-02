#pragma once

#include "FrameCaptureTypes.h"
#include "RenderGPUTimingTypes.h"
#include "Screen.h"
#include "View.h"
#include "CanvasView.h"
#include "SceneView.h"
#include "SceneRenderer.h"
#include "DrawCommand.h"
#include "FramePacket.h"
#include "RenderExtension/RenderExtensionData.h"
#include "ViewRenderContext.h"
#include "Rendering/DDGIVolume.h"
#include "Rendering/QualitySettings.h"
#include "Rendering/AutoExposure.h"
#include "Rendering/VolumetricFog.h"
#include "Rendering/CloudShadow.h"
#include "Rendering/PaleFlatShading.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include "Rendering/Wind.h"
#include "Rendering/RainModel.h"
#include "Rendering/EnvironmentParameters.h"
#include "Rendering/SkyOcclusion.h"
#include "Rendering/SunShadowParameters.h"
#include "Rendering/WorldFieldTypes.h"
#include "Rendering/GridSimulationTypes.h"
#include "Rendering/GasSimulationTypes.h"
#include "Rendering/InstanceBufferRing.h"
#include "Rendering/RenderedObjectHistory.h"
#include "Rendering/MegaGeometryMirror.h"
#include "Rendering/ProxyArrayMirror.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/CompositePass.h"
#include "Rendering/PresentationPass.h"
#include "Rendering/RenderGraph/RenderGraph.h"
#include "ShaderManager.h"
#include "ShaderReloadReport.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Platform/NativeWindowHandle.h"
#include "RHI/TransientResourcePool.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"
#include "Debug/Stats.h"
#include <cstdint>
#if NORVES_BUILD_DEVELOPMENT
#include "Asset/FileChangeWatcher.h"
#include <chrono>
#endif

// 前方宣言
namespace NorvesLib::RHI
{
    class IDevice;
    class ICommandList;
    class ISwapChain;
    class IRenderPass;
    class IFramebuffer;
    class IPipeline;
    class IShader;
    class IBuffer;
    class ITexture;
    class IDescriptorSet;
    class ISampler;
    struct DeviceCapabilities;
}

namespace NorvesLib::Core::Rendering
{
    // 前方宣言
    class FrameCaptureReadbackHelper;

    // 0 は無効。解除済みのハンドルは再利用しない。
    using LocalFogVolumeHandle = uint32_t;
    using SkyOccluderHandle = uint32_t;

    /**
     * @brief カリングと描画順に依存しないシーン構成ハッシュを計算する
     *
     * FramePacketが所有する全MeshProxy/SkinnedMeshProxyと材質・環境設定だけを
     * 入力にし、カメラ依存の描画結果や物体の変換履歴は入力にしません。
     * 霧の値は含めません。将来、霧を GI の入力にするときは含め直します。
     */
    uint64_t ComputeSceneRevisionHash(const FramePacket& packet);

    /**
     * @brief メインSceneViewの描画方式。起動時にだけ選ぶ。
     */
    enum class RenderingMainViewRenderer : uint8_t
    {
        Raster,
        PathTracing
    };

    /**
     * @brief レンダリング調整設定
     */
    struct RenderingCoordinatorSettings
    {
        // RHIデバイス（RenderWorldから渡される）
        Container::TSharedPtr<RHI::IDevice> Device;

        Platform::NativeWindowHandle WindowHandle;
        uint32_t Width = 1280;
        uint32_t Height = 720;
        float RenderScale = 1.0f;
        uint32_t BackBufferCount = 2;
        bool bVSync = true;
        bool bEnableMultiThreadedRendering = true;
        uint32_t MaxDrawCallsPerFrame = 10000;
        bool bEnableValidation = false;
        RGDumpOptions RenderGraphDumpOptions;
        /**
         * @brief メインSceneViewの描画方式（既定はラスタ）。
         *
         * PathTracingはRT pipeline・BDA・非一様texture添字に対応するデバイスだけで有効になり、
         * 非対応ならラスタへ戻して警告する。
         */
        RenderingMainViewRenderer MainViewRenderer = RenderingMainViewRenderer::Raster;
        /** @brief パストレーサーが1フレームで累積する試料数 */
        uint32_t PathTracingSamplesPerFrame = 1;
        /** @brief パストレーサーが追う光輸送の範囲（既定は多重散乱をすべて追う） */
        PathTracingTransportScope PathTracingTransport = PathTracingTransportScope::Full;
        /** @brief パストレーサーの1次光線の画素内の標本位置（既定は画素内を一様にずらす） */
        PathTracingPixelSampling PathTracingPixelSamplingMode = PathTracingPixelSampling::Box;
        /** @brief パストレーサーの試料の組の番号（組ごとに独立した試料の列を引く。既定は0） */
        uint32_t PathTracingSampleBatch = 0u;
        /** @brief パストレーサーの検証出力（既定は放射輝度） */
        PathTracingDebugOutput PathTracingDebug = PathTracingDebugOutput::None;
        /** @brief ラスタの直接光のBRDF（既定は解析BRDF） */
        RasterDirectBrdf RasterDirectBrdfMode = RasterDirectBrdf::Analytic;
        /** @brief ビジビリティバッファの使い方（既定は On。装置が対応しないときは GBuffer の描画へ戻る） */
        VisibilityBufferMode VisibilityBuffer = VisibilityBufferMode::On;
        /** @brief ソフトウェアラスタの使い方（既定は On） */
        SwRasterMode SwRaster = SwRasterMode::On;
        /** @brief ソフトウェアラスタへ振り分けるクラスタの画面上の半径（画素）のしきい値 */
        float SwRasterMaxPixels = DefaultSwRasterMaxPixels;
        /** @brief 太陽の影の標本のパスを足す（--shadow-probe。統計が有効な構成だけで働く） */
        bool bShadowProbe = false;
        /** @brief 影の標本が太陽ではなく点光源だけを測る（--shadow-probe=point。bShadowProbe が false なら効かない） */
        bool bShadowProbePointOnly = false;
        /** @brief 撮影の AOV（GBuffer の生の値）を書くパスを足す（--capture-aov。統計が有効な構成だけで働く） */
        bool bCaptureAov = false;
        /** @brief 太陽の影の方式（--shadow-method。構造体の既定は CSM。Game の起動引数の既定は VSM） */
        ShadowMethod SunShadowMethod = ShadowMethod::Csm;
        /** @brief 点光源の影の方式（--point-shadow-method。既定は cube） */
        PointShadowMethod PointLightShadowMethod = PointShadowMethod::Cube;
        /** @brief VSM の物理ページのプールのページの数（--vsm-pool-pages。0 は既定） */
        uint32_t VsmPoolPages = 0;
        /** @brief 起動時の描画品質のティアの設定（既定は High = 今の描画） */
        QualityTierSettings InitialQualitySettings;
        HdrPresentationSettings HdrPresentation;
    };

    /// 描画の静止点でまとめて反映する画面の変更。bHas* が偽の項目は変えない。
    struct DisplayChangeRequest
    {
        bool bHasSize = false;        // 画面の大きさを指定する
        uint32_t Width = 0;           // 画面の幅（ピクセル）
        uint32_t Height = 0;          // 画面の高さ（ピクセル）
        bool bHasVSync = false;       // 垂直同期を指定する
        bool bVSync = true;           // 垂直同期を有効にする
        bool bHasRenderScale = false; // 内部解像度の倍率を指定する
        float RenderScale = 1.0f;     // 画面の大きさに対する倍率
        bool bHasHdrPresentation = false;
        HdrPresentationSettings HdrPresentation;
    };

    struct RenderingCoordinatorStatsSnapshot
    {
        uint32_t SkinnedGBufferRecordedDraws = 0;
        uint32_t SkinnedShadowRecordedDraws = 0;
        Debug::RenderingStats Stats;
        uint32_t GeneratedDrawCommandCount = 0;
        uint64_t PublicationSequence = 0;
        bool bRenderFrameCompleted = false;
        bool bGameThreadTimingsAvailable = false;
        bool bRenderFrameTimingAvailable = false;
        bool bGPUTimeAvailable = false;
        bool bTotalFrameTimeAvailable = false;

        // 起動画面などのデバッグ表示用。最後に読み戻せた自動露出の測定（無ければ bValid が false）
        AutoExposureMeasurement AutoExposure;
    };

    struct RenderGraphDebugDumpSnapshot
    {
        Container::String Text;
        Container::String UnavailableReason;
        uint64_t FrameNumber = 0;
        uint64_t PublicationSequence = 0;
        bool bAvailable = false;
        bool bTruncated = false;
    };

#if NORVES_BUILD_DEVELOPMENT
    /** @brief 提出されたフレームパケットのレイトレーシングと間接光の状態。 */
    struct RenderedRayTracingState
    {
        uint64_t FrameNumber = 0;
        uint64_t InstanceCount = 0;
        bool bRTGIEnabled = false;
        bool bDDGIEnabled = false;
        bool bTLASAvailable = false;
    };
#endif

    class RenderingCoordinatorDiagnostics;

    /**
     * @brief レンダリングコーディネーター
     *
     * レンダリングシステムの調整・統括を担当します。
     * RenderThreadからレンダリングロジックを分離し、
     * 描画フローの管理を行います。
     *
     * 責務:
     * - Screen/View/Viewportの管理
     * - DrawCommandの発行とサブミット
     * - リソースマネージャーとの連携
     * - フレームパケット管理
     * - 描画統計の収集
     *
     * RenderThreadとの関係:
     * - RenderThreadは純粋なスレッド管理のみ
     * - RenderingCoordinatorが実際の描画ロジックを持つ
     */
    class RenderingCoordinator
    {
        // CPUスナップショット試験は公開APIを増やさず、この専用アクセス型を使う。
        friend struct SkeletalFramePacketTestAccess;
    public:
        /**
         * @brief コンストラクタ
         */
        RenderingCoordinator();

        /**
         * @brief デストラクタ
         */
        ~RenderingCoordinator();

        // コピー・ムーブ禁止
        RenderingCoordinator(const RenderingCoordinator &) = delete;
        RenderingCoordinator &operator=(const RenderingCoordinator &) = delete;

        // ========================================
        // ライフサイクル
        // ========================================

        /**
         * @brief 初期化
         * @param settings 設定
         * @return 初期化成功時true
         */
        bool Initialize(const RenderingCoordinatorSettings &settings);

        /**
         * @brief 終了処理
         */
        void Shutdown();

        /**
         * @brief 初期化済みかどうか
         */
        bool IsInitialized() const { return m_bInitialized; }

        // ========================================
        // フレーム処理（GameThread）
        // ========================================

        /**
         * @brief フレーム開始
         *
         * 新しいフレームの描画データ収集を開始します。
         */
        void BeginFrame();

        /** @brief GameThread から次の BeginFrame へ、1 回だけ使う固定刻みの経過時間と累積秒を渡す */
        void SetFixedFrameTime(float deltaSeconds, double totalSeconds);

        /**
         * @brief GameThread 専用。シミュレーションを進めるフレームの World チャンネルの時間をゲームの時間へ積む。
         * 次の BeginFrame で、積算値とこのフレームの増分をパケットの GameTime と GameDeltaTime に写す。シミュレーションが進まないフレームの増分は 0。
         * この関数を呼ばない入口では、BeginFrame が TotalTime と DeltaTime を使う。
         * 決定的な撮影では、BeginFrame が固定刻みの TotalTime とその増分で上書きする。
         */
        void AdvanceGameTime(float worldDeltaSeconds, bool bAdvanceSimulation);

        /**
         * @brief シーン収集
         *
         * 全SceneViewからProxyを収集し、カリング・バッチングを行います。
         */
        void CollectScene();

        /**
         * @brief DrawCommandを生成
         *
         * バッチからDrawCommandを生成します。
         */
        void GenerateDrawCommands();

        /**
         * @brief フレーム終了（GameThread）
         *
         * FramePacketを確定（Writing→Ready）してポインタを返します。
         * Screen.EndFrame（submit/present）はRenderFrame内に移動済みです。
         *
         * @return 完成したFramePacket（BeginFrameでスロット取得失敗時はnullptr）
         */
        FramePacket* EndFrame();

        /**
         * @brief パイプラインを先に作らせるため、小さな場面を画面に出さずに描く。
         * @details GameThread と描画スレッドが止まっていて、手続きメッシュの同時登録がない間に呼ぶ。
         *          起動時は SetRunning(true) より前に主スレッドから呼ぶ。描画はその場で行う。
         *          通常のパケット（Ready を含む）が残っているときは始めない。
         *          箱のメッシュには既存の登録と重ならない空きのハンドルを使う。
         *          描画の記録・提出や GPU の待機で発生した例外は、パケットの解放、
         *          自分で登録したメッシュの解除、設定の復元を行ってから投げ直す。
         *          どのビューポートでも記録に失敗した場合（パスの初期化失敗やグラフの欠落を含む）や、
         *          最後の GPU の待機でデバイスの致命的なエラーを検出した場合も、
         *          同じ後始末を行ってから例外を投げ直す。
         *          呼び出し側は通常のフレームと同じく致命エラーとして扱うこと。
         * @param frameCount 描画を試みるフレーム数
         * @return 要求したフレームをすべて描き、後始末に成功したら true。
         *         有効なパスが無く主ビューの出力が空になるなど、描画を見送った場合は残りを回さず false。
         *         箱を用意できない場合なども false。
         */
        bool RunWarmupFrames(uint32_t frameCount);

        /**
         * @brief 描画品質のティアの設定を適用する（GameThread。描画スレッドと GPU の完了を待った後のフレームの境目で呼ぶ）
         * @return 資源の作り直しを伴う重い切り替えなら true。呼び出し側はその後に RunWarmupFrames を回す。
         *         主の SceneView に描けるビューポートがないときは、ほかの View が描くかを調べず、必ず false を返す。
         *         その場合もティアの値は各パスへ写す。足りない資源は各パスが最初の描画で作る。
         */
        bool ApplyQualityTier(const QualityTierSettings& settings);
        const QualityTierSettings& GetQualitySettings() const { return m_QualitySettings; }

        /**
         * @brief 最初の可視フレームの提出と提示が成功した直後のパイプライン作成呼び出し数を取得する。
         * @param outCounts 記録した作成呼び出し数の出力先
         * @return 記録を取得できた場合は true。未記録または開発ビルド以外では false。
         */
        bool TryGetPipelineCreationCountsAtFirstVisibleFrame(RHI::PipelineCreationCounts& outCounts) const;

        /**
         * @brief 次フレームの overlay パス集合を書き込み中パケットへ載せる（GameThread）
         *
         * BeginFrame で確保した書き込み中パケット(m_CurrentPacket)の OverlayPasses へ
         * 借用ポインタをコピーする。EndFrame(FinishWrite)より前に呼ぶこと。書き込み中
         * パケットが無い場合は何もしない。passes が空のときは OverlayPasses も空のままで
         * 描画シームは完全 no-op になる。非所有(寿命はモジュール側が所有)。
         */
        void SetOverlayPassesForNextFrame(Container::Span<IViewPass *> passes);

#if NORVES_ENABLE_STATS
        /**
         * @brief 名前つきテクスチャのデバッグ表示の選択を設定する（GameThread。統計が有効な構成だけ）
         *
         * 次の BeginFrame からパケットへ写し、SceneView の DebugOverlayPass が読む。名前が空なら選ばない
         * （パスをグラフに登録せず、描画の結果も時間も選ばないときと同じ）。前と違うときだけログを 1 行出す。
         */
        void SetDebugOverlaySelection(const DebugOverlaySelection& selection);

        /** @brief 今のデバッグ表示の選択（GameThread） */
        const DebugOverlaySelection& GetDebugOverlaySelection() const { return m_DebugOverlaySelection; }

        /**
         * @brief 描画のグラフの名前つきテクスチャの一覧を集めるかを設定する（GameThread）
         *
         * true の間だけ、RenderThread がフレームごとに一覧を板へ書く（ImGui の選択の欄が開いている間だけ使う）。
         */
        void SetDebugOverlayTextureNamesRequested(bool bRequested) { m_bDebugOverlayTextureNamesRequested = bRequested; }

        /**
         * @brief RenderThread が最後に書いた名前つきテクスチャの一覧を写す（GameThread）
         * @return 一覧を書いたフレームの番号。まだ一度も書かれていなければ 0
         */
        uint64_t CopyDebugOverlayTextureNames(Container::VariableArray<Container::String>& outNames) const
        {
            return m_DebugOverlayTextureNames.CopyTo(outNames);
        }
#endif

        /**
         * @brief 開発ビルドでキャッシュ内の全シェーダーの再読み込みを要求する（GameThread）。
         * @return この呼び出しで割り当てた要求番号。Release では 0 を返す。
         * @details ShaderReloadReport::Serial がこの番号以上になると、この要求は完了している。
         */
        uint64_t RequestShaderReload();

        /** @brief 開発ビルドで変更ファイルのフルパスを指定し、依存するシェーダーの再読み込みを要求する（GameThread）。 */
        void RequestShaderReloadForFiles(Container::Span<const Container::String> changedFiles);

        /** @brief 開発ビルドでシェーダーのファイル監視と変更時の自動再読み込みを切り替える（GameThread）。既定は無効。 */
        void SetShaderFileWatchEnabled(bool bEnabled);

        /** @brief 直近の結果を写す（GameThread）。結果がない場合と Release では false を返す。 */
        bool GetLastShaderReloadReport(ShaderReloadReport& outReport) const;

        FrameCaptureRequestResult RequestFrameCapture();
        FrameCaptureRequestResult RequestFrameCapture(const FrameCaptureRequest& request);
        bool TryConsumeCapturedFrame(CapturedFrame& outFrame);
        bool TryConsumeCompletedGPUTimings(
            Container::VariableArray<RenderPassGPUTiming>& outTimings,
            uint64_t& outDroppedFrameCount);

#if NORVES_ENABLE_STATS
        /**
         * @brief GameThread から呼び、完了した GPU 計測区間と捨てたフレームの情報をまとめて回収する。
         * @param outTimings 前回の回収後に届いた区間のうち、Mailbox に残っているもの。
         * @param outDroppedFrameCount 前回の回収後に捨てたフレームの総数。
         * @param outOverflowDrop Mailbox が区間数の上限を超えて外したフレームの数と、そのうち最も新しい番号。
         *                        この数は outDroppedFrameCount に含まれる。
         * @return 回収する区間も捨てたフレームもない場合は false を返す。
         */
        bool TryConsumeCompletedGPUTimings(
            Container::VariableArray<RenderPassGPUTiming>& outTimings,
            uint64_t& outDroppedFrameCount,
            GPUTimingOverflowDrop& outOverflowDrop)
        {
            return m_GPUTimingMailbox.Consume(outTimings, outDroppedFrameCount, outOverflowDrop);
        }
#endif

        /**
         * @brief GameThread から呼び、描画が完了したフレームの記録をまとめて回収する。
         * @param outTimings 未回収のフレーム番号、CPU 時間、描画呼び出し回数を描画順に格納する。
         * @param outDroppedCount 前回の回収以降に容量を超えて破棄したフレーム数。
         * @return 回収する値がない場合は false を返す。
         */
        bool TryConsumeCompletedRenderFrameCPUTimings(
            Container::VariableArray<RenderFrameCPUTiming>& outTimings,
            uint64_t& outDroppedCount);

        bool SupportsGPUTimings() const;

        /** @brief どのスレッドからでも GPU 時間の購読者を 1 つ追加する。 */
        void AddGPUTimingSubscriber();

        /** @brief どのスレッドからでも購読者を 1 つ外す。すでに 0 なら数を変えず、開発ビルドで一度だけ警告する。 */
        void RemoveGPUTimingSubscriber();

        /** @brief GPU 時間の購読者数を返す。 */
        uint32_t GetGPUTimingSubscriberCount() const;

        /** @brief --no-gpu-timing による購読時の計測停止を設定する。--trace の計測は続ける。 */
        void SetGPUTimingSubscriptionsDisabled(bool bDisabled);

        /** @brief 購読による GPU 計測が無効かどうかを返す。 */
        bool AreGPUTimingSubscriptionsDisabled() const;

        /** @brief トレースまたは購読による GPU 計測の要求を返す。統計が無効なビルドでは常に false。 */
        bool IsGPUTimingRequested() const;

        // ========================================
        // レンダリング実行（RenderThread）
        // ========================================

        /**
         * @brief 1フレームを描画（RenderThread または GameThread ST経路）
         *
         * Screen.BeginFrame（swapchain acquire）と
         * Screen.EndFrame（submit + present）をこの関数内で実行します。
         * @param packet フレームパケット。nullptrの場合は描画をスキップする。
         */
        void RenderFrame(FramePacket *packet);

        /**
         * @brief RenderThread側でのパケット解放（RenderThread用）
         *
         * パケットの状態をReading→Emptyにして再利用可能にします。
         * RenderFrame呼び出し後に必ず呼んでください。
         * @param packet 解放するパケット（nullptrは無視）
         */
        void ReleasePacket(FramePacket *packet);

        /**
         * @brief DrawCommandを実行
         * @param commands 実行するDrawCommand
         */
        void ExecuteDrawCommands(const Container::VariableArray<DrawCommand> &commands);

        /**
         * @brief GPUにコマンドをサブミット
         */
        void SubmitToGPU();

        /**
         * @brief Presentを実行
         */
        void Present();

        // ========================================
        // Screen/View管理
        // ========================================

        /**
         * @brief Screenを取得
         */
        Screen &GetScreen() { return m_Screen; }
        const Screen &GetScreen() const { return m_Screen; }

        /**
         * @brief メインSceneViewを作成
         * @param settings 設定
         * @return 作成されたSceneView
         */
        Container::TSharedPtr<SceneView> CreateSceneView(const SceneViewSettings &settings);

        /**
         * @brief CanvasViewを作成
         *
         * F1ではpre-frame専用。既定では作成されず、明示opt-in時のみ登録します。
         */
        Container::TSharedPtr<CanvasView> CreateCanvasView();

        /**
         * @brief Viewを削除
         * @param view 削除するView
         */
        void DestroyView(Container::TSharedPtr<View> view);

        /**
         * @brief メインカメラを設定
         * @param camera カメラ情報
         */
        void SetMainCamera(const CameraProxy &camera);

        /**
         * @brief 空パラメータを次のFramePacketへ公開する
         * @param parameters GameThread側で設定する空スナップショット
         */
        void SetSkyAtmosphere(const SkyAtmosphereParameters& parameters);

        /**
         * @brief シーンが要求する DDGI プローブボリュームを設定する。
         */
        void SetDDGIVolumeParameters(const DDGIVolumeParameters& parameters);
        /** @brief シーンの要求に描画品質のティアの許可とプローブ数の倍率を適用した値を返す。 */
        DDGIVolumeParameters GetDDGIVolumeParameters() const { return m_DDGIVolume; }
        /** @brief シーンが要求した値を返す。退避して後で SetDDGIVolumeParameters で戻すときはこちらを使う。 */
        DDGIVolumeParameters GetRequestedDDGIVolumeParameters() const { return m_RequestedDDGIVolume; }

        /** @brief シーンが RTGI を要求するかどうかを設定する。 */
        void SetRTGIEnabled(bool bEnabled);
        /** @brief シーンの要求に描画品質のティアの許可を適用した値を返す。 */
        bool IsRTGIEnabled() const { return m_bRTGIEnabled; }
        /** @brief シーンが要求した値を返す。退避して後で SetRTGIEnabled で戻すときはこちらを使う。 */
        bool IsRTGIRequested() const { return m_bRTGIRequested; }

#if NORVES_BUILD_DEVELOPMENT
        /**
         * @brief 描画へ提出された最新のパケットの状態を取得する（GameThread）。
         * @return まだ提出されていないか更新中なら false。
         */
        bool TryGetRenderedRayTracingState(RenderedRayTracingState& outState) const;

        /** @brief 次に確保するフレームパケットの番号を取得する（GameThread）。 */
        uint64_t GetNextFramePacketNumber() const
        {
            return m_PacketManager.GetCurrentFrameNumber() - m_WarmupPacketCount;
        }
#endif

        /**
         * @brief RTGIの拡散の光線が影を落とさない不透明物体にも当たるかを次のFramePacketへ公開する（既定は切）
         *
         * 影を落とすか（直接光の影・光源への影の光線）は変えず、拡散の間接光の遮りと照り返しだけに効く。
         * 影を落とさない小物を多く散らすシーンが、小物の根元の空の光の遮りを光線で得るために入れる。
         */
        void SetRTGINonShadowCasterOcclusion(bool bEnabled);
        bool IsRTGINonShadowCasterOcclusion() const { return m_bRTGINonShadowCasterOcclusion; }

        /**
         * @brief 高さフォグ設定を次のFramePacketへ公開する
         * @param parameters GameThread側で保持する高さフォグ設定
         */
        void SetVolumetricFogParameters(const VolumetricFogParameters& parameters);

        /** @brief PaleFlat の設定を GameThread で保持し、次の FramePacket へ値で渡す。 */
        void SetPaleFlatParameters(const PaleFlatParameters& parameters);

        /** @brief GameThread で利用者の描画設定を有効範囲に収め、次の FramePacket へ値で渡す。 */
        void SetAccessibilityRenderSettings(const AccessibilityRenderSettings& settings);

        /** @brief 世界共通の風を GameThread で保持し、次の FramePacket へ値で渡す。 */
        void SetWindParameters(const WindParameters& parameters);

        /** @brief 雨の調整の値を GameThread で無害化し、変更時だけ共有の値を差し替える。SceneRevision には入れない。 */
        void SetRainTuning(const RainTuning& tuning);

        /** @brief 天気と時刻の環境の値を GameThread で保持し、次の FramePacket へ値で渡す。 */
        void SetEnvironmentParameters(const EnvironmentParameters& parameters);

        /** @brief 試験だけで使う頂点アニメの正弦の揺れ(shadingParams.z が 0.5 以上の描画)を有効にする（GameThread）。 */
        void SetVertexAnimationTestDisplacementEnabled(bool bEnabled);
        bool IsVertexAnimationTestDisplacementEnabled() const { return m_bVertexAnimationTestDisplacement; }

        // 空の遮蔽の値と遮蔽物を GameThread で保持し、次のパケットへ値で渡す。
        void SetSkyOcclusionParameters(const SkyOcclusionParameters& parameters);
        SkyOcclusionParameters GetSkyOcclusionParameters() const { return m_SkyOcclusion; }
        SkyOccluderHandle RegisterSkyOccluder(const SkyOccluderProxy& proxy);
        // 無効な値への更新は解除として扱う。存在しないハンドルは何もしない。
        void UpdateSkyOccluder(SkyOccluderHandle handle, const SkyOccluderProxy& proxy);
        void UnregisterSkyOccluder(SkyOccluderHandle handle);
        uint32_t GetSkyOccluderCount() const { return static_cast<uint32_t>(m_SkyOccluders.size()); }
        /// GameThread 専用。出力を空にし、ワールド座標 (x, z) に掛かる遮蔽物を GameThread のデータから集める。
        /// 手置きは RegisterSkyOccluder で登録した物のうち、bBlocksRain が有効な物だけを集める。
        /// 散布の遮蔽物は GameThread の拡張データに最後に公開された配列から読む。
        /// ScatterSystem が公開する遮蔽物は、読み込み時の設定で影を落とす MegaGeometry の種だけが対象。
        /// Foliage の種、休眠中のチャンク、SetInstanceHidden で隠した個体は除く。
        /// GetMegaComponent で得た部品での表示や影の変更も、メッシュの材質が地形かどうかも判定に使わない。
        /// 雨の遮蔽マップとは対象となる遮蔽物が異なる。
        void CollectRainOccluders(float x, float z, Container::VariableArray<SkyOccluderProxy>& out) const;

        LocalFogVolumeHandle RegisterLocalFogVolume(const LocalFogVolumeProxy& proxy);
        void UpdateLocalFogVolume(LocalFogVolumeHandle handle, const LocalFogVolumeProxy& proxy);
        void UnregisterLocalFogVolume(LocalFogVolumeHandle handle);
        uint32_t GetLocalFogVolumeCount() const { return static_cast<uint32_t>(m_LocalFogVolumes.size()); }

        /**
         * @brief 空が無効なときの静的HDR環境（背景とIBL）の明るさの倍率を次のFramePacketへ公開する
         * @param scale 0以上の有限の倍率（1で従来どおり）。範囲外は1へ戻す
         */
        void SetStaticEnvironmentIntensityScale(float scale);
        float GetStaticEnvironmentIntensityScale() const { return m_StaticEnvironmentIntensityScale; }

        /**
         * @brief 静的HDR環境の鏡面の放射輝度の上限を設定する（GameThread）
         * @param maxRadiance 0以上の有限の値（0は上限なし）。次のFramePacketへ値コピーする
         */
        void SetStaticEnvironmentMaxRadiance(float maxRadiance);
        float GetStaticEnvironmentMaxRadiance() const { return m_StaticEnvironmentMaxRadiance; }

        /**
         * @brief 静的HDR環境を一様な放射輝度の環境に差し替える（GameThread。照明の尺度の検証用）
         * @param bEnabled true で差し替える。false で読み込んだ静的HDRへ戻す
         * @param radiance 全方向で同じ放射輝度（cd/m²、RGB）。負・非有限は0へ丸める。次のFramePacketへ値コピーする
         */
        void SetStaticEnvironmentUniformRadiance(bool bEnabled, const Math::Vector3& radiance);

        /**
         * @brief 太陽の影の距離と CSM の分割の λ を設定する（GameThread）
         * @param parameters 範囲を補正して保持し、次の FramePacket へ値コピーする。各値の 0 は ShadowMapPass の設定のまま
         */
        void SetSunShadowParameters(const SunShadowParameters& parameters);
        const SunShadowParameters& GetSunShadowParameters() const { return m_SunShadowParameters; }

        /**
         * @brief 太陽の影を受ける最大のカメラからの距離（m）だけを替える（GameThread。SplitLambda は保つ）
         * @param distance 0より大きい有限の値。0・範囲外はShadowMapPassの設定（既定80 m）へ戻す。次のFramePacketへ値コピーする
         */
        void SetSunShadowMaxDistance(float distance);
        float GetSunShadowMaxDistance() const { return m_SunShadowParameters.MaxDistance; }

        /** @brief 検証用にスキンの主カメラの視錐台による絞り込みを切り替え、次の FramePacket へ写す（既定 true） */
        void SetSkinnedViewCullingEnabled(bool bEnabled);

        /**
         * @brief 不透明物に掛ける空気遠近（遠景の霞）を設定する（GameThread）
         * @param parameters sanitize して保持し、次のFramePacketへ値コピーする
         */
        void SetAerialPerspective(const AerialPerspectiveParameters& parameters);
        const AerialPerspectiveParameters& GetAerialPerspective() const { return m_AerialPerspective; }

        /**
         * @brief 空に描く雲の層を設定する（GameThread）
         * @param parameters sanitize して保持し、次のFramePacketへ値コピーする
         */
        void SetCloudLayer(const CloudLayerParameters& parameters);
        const CloudLayerParameters& GetCloudLayer() const { return m_CloudLayer; }

        /**
         * @brief 雲の影を GameThread で無害化して保持し、次の FramePacket へ値コピーする。
         * 既定は無効。雲の層と空が有効なときだけ効き、SunGap は最大 4 個。SceneRevision には含めない。
         */
        void SetCloudShadow(const CloudShadowParameters& parameters);
        /// GameThread が最後に SetSkyAtmosphere・SetVolumetricFogParameters・SetWindParameters で渡した値（気象を場面の値から有効にするときに読む）。
        const SkyAtmosphereParameters& GetSkyAtmosphere() const { return m_SkyAtmosphere; }
        const VolumetricFogParameters& GetVolumetricFogParameters() const { return m_VolumetricFog; }
        const WindParameters& GetWindParameters() const { return m_Wind; }
        /// GameThread 専用。描画で風の時刻を求めるときに使うゲームの積算時間[s]を返す。
        double GetGameTimeSeconds() const { return m_GameTime; }

        /// GameThread で保持している利用者の描画設定を返す。
        const AccessibilityRenderSettings& GetAccessibilityRenderSettings() const { return m_Accessibility; }

        /**
         * @brief 草・低木の株の束と風を設定する（GameThread）
         * @param foliage 次の FramePacket から値コピーする（メッシュとインスタンスの配列は共有の参照を数えるだけ）
         */
        void SetFoliage(const FoliageScene& foliage);
        const FoliageScene& GetFoliage() const { return m_Foliage; }

        /** @brief 不変の草の場の描画データを設定する（GameThread） */
        void SetGrassField(Container::TSharedPtr<const GrassFieldRenderData> grassField);
        /** @brief 設定された草の場の描画データを取得する（GameThread） */
        const Container::TSharedPtr<const GrassFieldRenderData>& GetGrassField() const { return m_GrassField; }

        /** @brief このフレームの世界フィールド入力を無害化し、直前の入力を置き換える（GameThread） */
        void SetWorldFieldInteractors(Container::Span<const WorldFieldInteractor> interactors);

        /** @brief このフレームの枯れ度の源を無害化して置き換える（GameThread）。呼ばれなければ前の源を保つ。 */
        void SetWorldFieldDryness(Container::Span<const WorldFieldDrynessSource> sources);

        /**
         * @brief ゲームスレッドで 2 次元と 3 次元の気体の領域を設定する。次の指定まで保持し、やめるときは空の場面を渡す。
         * 領域の ResetSerial を変えると、その領域の計算を初期化する。
         * 領域の件数に上限はなく、毎フレームのコピーにかかる時間は領域・源・遮る物の総数に比例する。
         */
        void SetGasSimulationScene(const GasSimulationScene& scene);

        /** @brief 手置きの水たまりの源を設定する（GameThread）。呼ばれなければ前の源を保つ。 */
        void SetWorldFieldPuddles(Container::Span<const WorldFieldPuddleSource> sources);

        /**
         * @brief 格子の計算に使う設定と入力を領域ごとに指定する（GameThread）。
         *
         * 描画コマンドの生成前に毎フレーム呼ぶ。渡した一覧はそのフレームの FramePacket にだけ載る。
         * 呼ばなかったフレームは領域の登録時に指定した既定の設定を使い、主カメラの XZ 座標を中心に計算する。
         * 格子と計算の段は描画側の GridSimulation に登録する。
         */
        void SetGridSimulationInputs(Container::Span<const GridSimulationFrameInput> inputs);

        /**
         * @brief このフレームの帯の頂点と描画範囲を設定する（GameThread）
         * @param trails 描画コマンド生成前に設定し、FramePacket へ値コピーした後は保持を空にする
         */
        void SetRibbonTrails(const RibbonTrailScene& trails);
        /** @brief 箱で投影するデカールの一覧を設定する（GameThread） */
        void SetDecals(const DecalScene& decals);
        const DecalScene& GetDecals() const { return m_Decals; }

        /** @brief GPU の粒の写しを設定する。GameThread 専用。毎フレーム呼び、写しは次のパケットだけで使う。 */
        void SetGpuParticleFrame(const GpuParticleScene& frame);

        /** @brief 拡張データの保持を取得する（GameThread 専用、ロック無し）。 */
        RenderExtensionDataStore& GetExtensionDataStore() { return m_ExtensionData; }

        /** @brief 歪みの源の一覧を設定する（GameThread） */
        void SetDistortions(const DistortionScene& distortions);
        const DistortionScene& GetDistortions() const { return m_Distortions; }

        /** @brief 決定的な撮影にする（GameThread）。FramePacket の経過時間を 1/60 秒に固定する */
        void SetDeterministicCapture(bool bEnabled) { m_bDeterministicCapture = bEnabled; }

        /** @brief 決定的な撮影のエポックを始める（GameThread）。次の FramePacket が経過 0 番になる */
        void BeginDeterministicEpoch() { m_bDeterministicEpochPending = m_bDeterministicCapture; }

        /**
         * @brief メインカメラを取得
         */
        const CameraProxy &GetMainCamera() const { return m_MainCamera; }

        /**
         * @brief 描画の主シーンビューポートのカメラ、描画画素の矩形、描画解像度を取得する（GameThread）。
         *
         * mainCameraOverride があれば、主カメラの登録 ID と主シーンビューの代替カメラに使う。
         * 描画可能なシーンビューポートが無ければ false を返す。
         */
        bool ResolvePrimarySceneViewport(const CameraProxy *mainCameraOverride,
                                         CameraProxy &outCamera,
                                         ViewportRect &outPixelRect,
                                         uint32_t &outRenderWidth,
                                         uint32_t &outRenderHeight) const;

        /**
         * @brief GameThread owned camera tableへカメラを登録する
         * @return 1始まりのCameraId。0はinvalidとして予約。
         */
        uint64_t RegisterCamera(const CameraProxy &camera);

        /**
         * @brief GameThread owned camera tableのカメラを更新する
         * @return 指定CameraIdが存在して更新できた場合true
         */
        bool UpdateCamera(uint64_t cameraId, const CameraProxy &camera);

        /**
         * @brief GameThread owned camera tableからカメラを取得する
         *
         * 返るポインタはGameThread専用で、保持しないこと。FramePacketへは必ず値コピーする。
         */
        const CameraProxy *FindCamera(uint64_t cameraId) const;

        /**
         * @brief メインSceneViewを取得
         */
        Container::TSharedPtr<SceneView> GetMainSceneView() const { return m_MainSceneView; }

        /** @brief 初期化で実際に選んだメインSceneViewの描画方式 */
        RenderingMainViewRenderer GetMainViewRenderer() const { return m_MainViewRenderer; }

        /**
         * @brief CanvasViewを取得
         */
        Container::TSharedPtr<CanvasView> GetCanvasView() const { return m_CanvasView; }
        bool IsCanvasViewEnabled() const { return m_CanvasView && m_CanvasView->IsEnabled(); }
        void SetBoardInstanceBatchingEnabled(bool bEnabled);
        bool IsBoardInstanceBatchingEnabled() const { return m_bBoardInstanceBatchingEnabled; }

        // ========================================
        // リソースマネージャー
        // ========================================

        /**
         * @brief SceneRendererを取得
         */
        SceneRenderer &GetSceneRenderer() { return m_SceneRenderer; }
        const SceneRenderer &GetSceneRenderer() const { return m_SceneRenderer; }

        /**
         * @brief MegaGeometryパスが有効かどうか
         */
        bool IsMegaGeometryPassEnabled() const { return m_bMegaGeometryPassEnabled; }

        /**
         * @brief リソースマネージャーを設定
         */
        void SetRenderResources(RenderResources *resources) { m_RenderResources = resources; }

        // ========================================
        // RHIアクセス
        // ========================================

        /**
         * @brief RHIデバイスを取得
         */
        Container::TSharedPtr<RHI::IDevice> GetDevice() const { return m_Device; }

        /**
         * @brief コマンドリストを取得
         */
        Container::TSharedPtr<RHI::ICommandList> GetCommandList() const { return m_CommandList; }

        /**
         * @brief overlay 用の presentation load render pass を取得(借用)
         *
         * overlay モジュール(例: オーバーレイUIモジュール)が GameThread の初期化フェーズで
         * バックエンドのパイプラインを当該 render pass に対して生成するために使う。
         * legacy(PresentationLoad)と composite(GraphPresentationLoad)は構成同一
         * (color1 Load + depth1 Load)で render-pass 互換のため、本アクセサは legacy 側を
         * 返す(一方で生成したパイプラインが両経路で有効)。実行時の経路選択(どちらを Begin
         * するか)は seam が ViewRenderContext::OverlayLoadRenderPass で行う。
         * Initialize 前/解放後は nullptr。借用ポインタのため呼び出し側は delete しない。
         */
        RHI::IRenderPass *GetOverlayLoadRenderPass() const { return m_PresentationLoadRenderPass.get(); }

        // ========================================
        // 画面設定の変更
        // ========================================

        /**
         * @brief 画面の大きさ、垂直同期、HDR、内部解像度の倍率をまとめて反映する。
         * @note RenderWorld::BeginFrame で WaitForRender を終え、RenderThread と GPU が止まっている間だけ呼ぶ。
         */
        void ApplyDisplayChanges(const DisplayChangeRequest &request);

        /**
         * @brief 解像度を変更
         * @note RenderThread と GPU が止まっている間だけ呼ぶ。
         * @param width 新しい幅
         * @param height 新しい高さ
         */
        void Resize(uint32_t width, uint32_t height);

        /**
         * @brief 垂直同期を設定する。
         * @note RenderThread と GPU が止まっている間だけ呼ぶ。
         */
        void SetVSync(bool bEnabled);

        /// 垂直同期が有効かどうかを返す。
        bool IsVSyncEnabled() const { return m_bVSyncEnabled; }

        /// 反映済みの HDR 設定を返す。
        const HdrPresentationSettings &GetHdrPresentation() const { return m_HdrPresentation; }

        /**
         * @brief 内部描画スケールを設定
         * @note RenderThread と GPU が止まっている間だけ呼ぶ。
         * @param renderScale 0.5〜1.0 の描画スケール
         */
        void SetRenderScale(float renderScale);

        /**
         * @brief 設定の倍率に掛ける動的な倍率だけを変更する。画面と UI の解像度は変えない。
         * @note GameThread で BeginFrame の前に呼ぶ。RenderThread と GPU は動作中でもよい。
         */
        void SetDynamicRenderScale(float dynamicScale);

        /** @brief 設定の倍率と動的な倍率を掛け、0.5～1.0 に収めた実効倍率を返す。 */
        float GetRenderScale() const { return m_RenderScale; }
        float GetDisplayRenderScale() const { return m_DisplayRenderScale; }
        float GetDynamicRenderScale() const { return m_DynamicRenderScale; }

        /** @brief 次のパケットに書く番号を返す。GameThread で BeginFrame の前に読む。 */
        uint64_t GetNextFrameNumber() const { return m_GameThreadStats.FrameNumber; }

        // ========================================
        // 統計
        // ========================================

        /**
         * @brief レンダリングスタットを取得
         * @note Debug::RenderingStats を使用します
         */
        RenderingCoordinatorStatsSnapshot GetStatsSnapshot() const;
        Debug::RenderingStats GetStats() const;
        void RequestRenderGraphDebugDump();
        /**
         * @brief 最後に消費した公開連番より新しいRenderGraphダンプを値コピーで取得
         * @param knownPublicationSequence 0は未消費を表し、存在する最初の公開を取得する
         * @return 新しい公開が存在した場合true。outSnapshotはtrueの場合だけ更新する
         */
        bool TryGetRenderGraphDebugDumpSnapshot(uint64_t knownPublicationSequence,
                                                 RenderGraphDebugDumpSnapshot &outSnapshot) const;

    private:
        friend struct DDGISnapshotContractTestAccess;
        friend struct GrassFieldSnapshotContractTestAccess;
        friend struct FramePacketWorldFieldSnapshotContractTestAccess;
        friend struct SkyOcclusionSnapshotContractTestAccess;

        /** @brief 要求とティアから有効な RTGI・DDGI を作り直す（GameThread）。 */
        void RefreshEffectiveGISettings();

        struct EffectiveGIState
        {
            bool bPacketRTGIEnabled = false;
            bool bRTGIActive = false;
            DDGIVolumeParameters DDGIVolume;
        };

        EffectiveGIState ResolveEffectiveGIState(const RHI::DeviceCapabilities& capabilities) const;

        // CPUのpacket生成は実capability値を受け取る。GPU操作は行わない。
        void GenerateDrawCommands(const RHI::DeviceCapabilities& capabilities);
        void SnapshotSceneParameters(FramePacket& packet,
                                     const RHI::DeviceCapabilities& capabilities);
        void UpdateFrameRevisions(FramePacket& packet);
        /**
         * @brief Mesh・Skinned・Light の proxy を差分でパケットへ積み、構成の hash の集合と光源表を変わった位置だけで更新する
         *
         * 確認されていない送信の分も積み直す（MegaGeometry と同じ約束）。適用された世代が現在の世代でないあいだは、
         * パケットの Scene の配列へ全量（基準）を書く。
         */
        void BuildSceneProxyDeltas(FramePacket& packet);
        /** @brief パケットへ運ぶ光源表（SceneView の光源の後に空の太陽）を、変わった位置だけで更新する */
        void UpdatePacketLights(const Container::VariableArray<LightProxy>& sceneLights, bool bRebuild);

        // ========================================
        // 内部ヘルパー
        // ========================================

        /**
         * @brief スワップチェーンのフレームバッファを作成
         * @return 成功時true
         */
        bool CreateSwapChainFramebuffers();
        bool CreatePresentationParamsBuffer(const RHI::PresentationSurfaceDesc &surface);
        void UpdatePresentationParamsBuffer(const RHI::PresentationSurfaceDesc &surface);
        void InvalidateSwapChainPresentationResources();
        template <typename... Args>
        bool FailPresentationResources(const char* message, Args... args);

        /**
         * @brief スワップチェーン依存の描画リソースを再生成
         * @return 成功時true
         */
        bool RecreateSwapChainPresentationResources();

        /**
         * @brief 初期化済みリソースを解放
         *
         * m_bInitialized に依存せず、初期化途中の巻き戻しからも呼び出せる。
         */
        void ReleaseInitializedResources();
        void SyncFogTuning();
        void RegisterFogTuning();
        void UnregisterFogTuning();
        bool EnsureCompositeAlphaOverResources();

        // RHIリソース
        Container::TSharedPtr<RHI::IDevice> m_Device;
        Container::TSharedPtr<RHI::ICommandList> m_CommandList;
        // 仕事の番号ごとの記録のリスト（0 番は m_CommandList）。1 つのフレームで記録したものを、番号の順に 1 回で提出する
        Container::VariableArray<Container::TSharedPtr<RHI::ICommandList>> m_JobCommandLists;
        // Parallel のパスを区間ごとのリストへ記録するか（最初のフレームで NORVES_RENDER_PARALLEL_RECORD から決める）
        bool m_bParallelRecordResolved = false;
        bool m_bParallelRecordEnabled = false;
        uint32_t m_LastLoggedParallelRecordListCount = 0;
        // 前のフレームの終わりに読んだ、鍵で持ち続ける物の作成数（開発ビルドでフレームごとの作成をログへ出す）
        RHI::ObjectCacheStats m_LastLoggedObjectCacheStats;

        // レンダーパス・フレームバッファ（Screen SwapChain用）
        Container::TSharedPtr<RHI::IRenderPass> m_RenderPass;
        Container::TSharedPtr<RHI::IRenderPass> m_PresentationLoadRenderPass;
        Container::TSharedPtr<RHI::IRenderPass> m_GraphPresentationClearRenderPass;
        Container::TSharedPtr<RHI::IRenderPass> m_GraphPresentationLoadRenderPass;
        Container::VariableArray<Container::TSharedPtr<RHI::IFramebuffer>> m_SwapChainFramebuffers;
        Container::VariableArray<Container::TSharedPtr<RHI::IFramebuffer>> m_PresentationLoadFramebuffers;
        Container::VariableArray<Container::TSharedPtr<RHI::IFramebuffer>> m_GraphPresentationClearFramebuffers;
        Container::VariableArray<Container::TSharedPtr<RHI::IFramebuffer>> m_GraphPresentationLoadFramebuffers;
        enum class PresentationResourceState : uint8_t
        {
            Pending,
            Ready,
            Failed
        };
        PresentationResourceState m_PresentationResourceState = PresentationResourceState::Pending;
        RHI::Format m_SwapChainFormat = RHI::Format::UNKNOWN;

        // テスト三角形用リソース（将来的にマテリアルシステムに移行）
        Container::TSharedPtr<RHI::IPipeline> m_TrianglePipeline;
        Container::TSharedPtr<RHI::IShader> m_TriangleVertexShader;
        Container::TSharedPtr<RHI::IShader> m_TriangleFragmentShader;

        // Blit合成用リソース（ToneMappedColor → SwapChain最終出力）
        Container::TSharedPtr<RHI::IPipeline> m_BlitPipeline;
        Container::TSharedPtr<RHI::IShader> m_BlitVertexShader;
        Container::TSharedPtr<RHI::IShader> m_BlitFragmentShader;
        // Blit と表示の合成の記述子は毎フレーム束ね直すので、飛行中のスロットごとに 1 組持ち、ViewRenderContext::FrameIndex で引く
        // （前のフレームの GPU が読む組を書き換えない）
        Container::VariableArray<Container::TSharedPtr<RHI::IDescriptorSet>> m_BlitDescriptorSets;
        RHI::BufferPtr m_PresentationParamsBuffer;
        Container::TSharedPtr<RHI::ISampler> m_BlitSampler;
        Container::TSharedPtr<RHI::IShader> m_CompositeAlphaOverFragmentShader;
        Container::VariableArray<Container::TSharedPtr<RHI::IDescriptorSet>> m_CompositeAlphaOverDescriptorSets;

        // 深度バッファ（スワップチェーン用、将来的にForwardPass等で使用）
        Container::TSharedPtr<RHI::ITexture> m_DepthTexture;

        // メインカメラ（GameThreadから設定される）
        CameraProxy m_MainCamera;
        CameraProxy m_PreviousMainCamera;
        SkyAtmosphereParameters m_SkyAtmosphere;
        // シーンが要求した DDGI プローブボリュームを整えた値。
        DDGIVolumeParameters m_RequestedDDGIVolume;
        // シーンの要求と描画品質のティアを合成した DDGI の有効な値。
        DDGIVolumeParameters m_DDGIVolume;
        VolumetricFogParameters m_VolumetricFog;
        // 登録簿が借りる調整値は、環境の土台になるシーンの値と分ける（GameThread 専用）。
        struct FogTuning;
        Container::TUniquePtr<FogTuning> m_FogTuning;
        PaleFlatParameters m_PaleFlat = MakeDefaultPaleFlatParameters();
        AccessibilityRenderSettings m_Accessibility = MakeDefaultAccessibilityRenderSettings();
        WindParameters m_Wind = MakeDefaultWindParameters();
        /** @brief 次の FramePacket へポインタだけを写す、不変の雨の調整の値。既定値で初期化する。 */
        Container::TSharedPtr<const RainTuning> m_RainTuning = Container::MakeShared<RainTuning>(MakeDefaultRainTuning());
        EnvironmentParameters m_Environment = MakeDefaultEnvironmentParameters();
        bool m_bVertexAnimationTestDisplacement = false;
        SkyOcclusionParameters m_SkyOcclusion = MakeDefaultSkyOcclusionParameters();
        struct SkyOccluderEntry
        {
            SkyOccluderHandle Handle;
            SkyOccluderProxy Proxy;
        };
        Container::VariableArray<SkyOccluderEntry> m_SkyOccluders;
        // 連番が一周したら登録を拒否し、古いハンドルとの衝突を防ぐ。
        SkyOccluderHandle m_NextSkyOccluderHandle = 1u;
        uint64_t m_SkyOcclusionRevision = 0;
        struct LocalFogVolumeEntry
        {
            LocalFogVolumeHandle Handle;
            LocalFogVolumeProxy Proxy;
        };
        Container::VariableArray<LocalFogVolumeEntry> m_LocalFogVolumes;
        LocalFogVolumeHandle m_NextLocalFogVolumeHandle = 1u;
        Container::VariableArray<LocalFogVolumeProxy> m_LocalFogVolumeScratch;
        bool m_bLocalFogVolumeOverflowWarned = false;
        float m_StaticEnvironmentIntensityScale = 1.0f;
        float m_StaticEnvironmentMaxRadiance = 0.0f;
        bool m_bStaticEnvironmentUniform = false;
        Math::Vector3 m_StaticEnvironmentUniformRadiance = Math::Vector3::Zero;
        SunShadowParameters m_SunShadowParameters;
        bool m_bSkinnedViewCulling = true;
        AerialPerspectiveParameters m_AerialPerspective;
        CloudLayerParameters m_CloudLayer;
        CloudShadowParameters m_CloudShadow;
        FoliageScene m_Foliage;
        Container::TSharedPtr<const GrassFieldRenderData> m_GrassField;
        Container::VariableArray<WorldFieldInteractor> m_WorldFieldInteractors;
        Container::VariableArray<WorldFieldDrynessSource> m_WorldFieldDrynessSources;
        GasSimulationScene m_GasScene;
#if NORVES_ENABLE_LOGGING
        bool m_bGasInputWarned = false;
#endif
        Container::VariableArray<WorldFieldPuddleSource> m_WorldFieldPuddleSources;
        Container::VariableArray<GridSimulationFrameInput> m_GridSimulationInputs;
        RibbonTrailScene m_RibbonTrails;
        DecalScene m_Decals;
        GpuParticleScene m_GpuParticles;
        RenderExtensionDataStore m_ExtensionData;
        DistortionScene m_Distortions;
        // シーンが RTGI を要求しているかどうか。
        bool m_bRTGIRequested = true;
        // シーンの要求と描画品質のティアを合成した RTGI の有効な値。
        bool m_bRTGIEnabled = true;
        // 初期化時に確定し、描画スレッドの開始後は変更しない。
        bool m_bRayTracingForcedOff = false;
#if NORVES_BUILD_DEVELOPMENT
        RHI::PipelineCreationCounts m_PipelineCreationCountsAtFirstVisibleFrame;
        Thread::Atomic<bool> m_bFirstVisibleFrameCountsCaptured{false};

        // 奇数は更新中、0 は未提出。連番で前後を挟んで同じパケットの値を読む。
        Thread::Atomic<uint64_t> m_RenderedRayTracingSequence{0};
        Thread::Atomic<uint64_t> m_RenderedRayTracingFrameNumber{0};
        Thread::Atomic<uint64_t> m_RenderedRayTracingInstanceCount{0};
        Thread::Atomic<uint8_t> m_RenderedRayTracingFlags{0};
#endif
        bool m_bRTGINonShadowCasterOcclusion = false;
        uint64_t m_SceneRevision = 1u;
        uint64_t m_LightRevision = 1u;
        uint64_t m_LastSceneRevisionHash = 0u;
        uint64_t m_LastLightRevisionHash = 0u;
        bool m_bSceneRevisionHashValid = false;
        bool m_bLightRevisionHashValid = false;
        /** @brief 光源の revision を最後に進めた時点の各灯の明るさ（光源表の並び。明るさの大きな変化だけで revision を進める） */
        Container::VariableArray<float> m_LightRevisionIntensities;
        Container::UnorderedMap<uint64_t, CameraProxy> m_Cameras;
        uint64_t m_NextCameraId = 1;
        uint64_t m_MainCameraId = 0;
        uint64_t m_CanvasCameraId = 0;
        Thread::Atomic<bool> m_bCanvasCameraSyncPending{false};
        bool m_bCameraSet = false;
        bool m_bPreviousMainCameraValid = false;
        // m_PreviousMainCamera を書いたパケットのゲームのフレーム番号
        uint64_t m_PreviousMainCameraFrameNumber = 0;

        // 直前のゲームのフレームのパケットに書いた MegaGeometry の変換と、スキニングの変換・パレット
        // （MegaGeometry は ObjectId、スキニングは ComponentId ごと）。次のパケットの前の値（velocity 用）にする。
        Container::UnorderedMap<uint64_t, Math::Matrix4x4> m_PreviousMegaGeometryWorlds;
        SkinnedPoseHistory m_PreviousSkinnedStates;
        uint64_t m_PreviousObjectStateFrameNumber = 0;
        bool m_bPreviousObjectStateValid = false;
        // RenderThread が記録したフレームの通し番号（ViewRenderContext::RenderFrameSerial に渡す。GameThread のフレーム番号と
        // 違い、描画がパケットを飛ばしても、同じパケットを描き直しても、記録のたびに必ず増える）
        uint64_t m_RenderFrameSerial = 0;
        // 提出した描画フレームの通し番号と、その提出 serial の対（完了の通知が来るまで持つ）。
        // 提出 serial が完了済みになったら m_CompletedRenderFrameSerial へ進める（ViewRenderContext::CompletedRenderFrameSerial に渡す）
        struct SubmittedRenderFrame
        {
            uint64_t RenderFrameSerial = 0;
            uint64_t SubmissionSerial = 0;
        };
        Container::VariableArray<SubmittedRenderFrame> m_SubmittedRenderFrames;
        uint64_t m_CompletedRenderFrameSerial = 0;
        uint64_t m_LastCompletedSubmissionSerial = 0;
        void AdvanceCompletedRenderFrameSerial(uint64_t completedSubmissionSerial);
        // 飛行中のスロットごとのフレームの持ち主（ViewRenderContext::FrameResources に渡す）。
        // 開始は BeginFrame の成功の後、提出・中止は SubmitJobCommandLists の結果、回収は完了した提出の通し番号で決める
        FrameResourceOwners m_FrameResourceOwners;
        // フレームの持ち主の CPU から書ける領域のページを作る口（最初のフレームでデバイスから設定する）
        DeviceFrameUploadPageSource m_FrameUploadPageSource;
        void ConfigureFrameUploadArena();

        // RenderThread が最後に描いたフレームの物体の変換。描画がゲームのフレームを飛ばしたとき、TAA を選んだ
        // カメラなら、パケットの前の変換（velocity の基準）をそのフレームのものへ付け替える。
        RenderedObjectHistory m_RenderedObjectHistory;
        // 付け替えたフレーム数と、そのうち照合できないインスタンスがあったフレーム数（終了時にログへ出す）
        uint64_t m_RenderedObjectRebasedFrameCount = 0;
        uint64_t m_RenderedObjectIncompleteFrameCount = 0;

        /** @brief パケットの MegaGeometry・スキニングへ前の値を書き、このパケットの値を次の前の値として覚える。 */
        void ApplyPreviousObjectStates(FramePacket& packet);

        // Screen（最終出力先 - SwapChain所有）
        Screen m_Screen;

        // SceneRenderer（実際のRHI描画コマンド発行）
        SceneRenderer m_SceneRenderer;

        // フレーム内一時リソースプール
        RHI::TransientResourcePool m_TransientPool;
        // RenderThread で直前に描いたパケットの寸法と、一時資源の整理を続けるフレーム数。
        uint32_t m_LastPacketRenderWidth = 0;
        uint32_t m_LastPacketRenderHeight = 0;
        uint32_t m_TrimFramesRemaining = 0;

        // Viewパスチェーン用RenderGraph
        RenderGraph m_RenderGraph;

#if NORVES_ENABLE_STATS
        // 名前つきテクスチャのデバッグ表示の選択と、名前の一覧を求めるか（どちらも GameThread だけが触り、BeginFrame でパケットへ写す）
        DebugOverlaySelection m_DebugOverlaySelection;
        bool m_bDebugOverlayTextureNamesRequested = false;
        // RenderThread が書き GameThread が読む名前の一覧（排他つき）
        DebugOverlayTextureNameBoard m_DebugOverlayTextureNames;
        // RenderThread がフレームの全ビューのデバッグ表示の報告をまとめ、描けなかった理由を選択ごとに 1 回だけ出す。
        DebugOverlayProblemLog m_DebugOverlayProblemLog;
#endif

        // RenderGraph最終swapchain合成パス
        CompositePass m_CompositePass;
        PresentationPass m_PresentationPass;

        // フレーム別インスタンスデータSSBOリング
        InstanceBufferRing m_InstanceBufferRing;

        // シェーダーマネージャー（ランタイムコンパイル管理）
        ShaderManager m_ShaderManager;

#if NORVES_BUILD_DEVELOPMENT
        // 監視と経過時間の計測は GameThread だけで行う。
        Asset::FileChangeWatcher m_ShaderFileWatcher;
        std::chrono::steady_clock::time_point m_LastShaderFilePoll{};
        bool m_bShaderFileWatchEnabled = false;
        bool m_bShaderFileWatchUnavailableLogged = false;
        void PollShaderFileChanges();

        // GameThread は結果が届くまで要求を保持し、番号は保留を消した後も進める。
        uint64_t m_ShaderReloadRequestSerial = 0;
        ShaderReloadRequest m_PendingShaderReload;
        void ClearCompletedShaderReload();

        // RenderThread は同じ要求を含むパケットが続いても一度だけ処理する。
        uint64_t m_ProcessedShaderReloadSerial = 0;
        void ProcessShaderReload(const ShaderReloadRequest& request);
        void NotifyShaderReload(Container::Span<const Container::String> rebuilt, ShaderReloadReport& report);

        // 両スレッドで共有するのは公開済みの結果だけ。
        mutable Thread::Mutex m_ShaderReloadReportMutex;
        ShaderReloadReport m_LastShaderReloadReport;
#endif

        // 描画品質の設定は GameThread だけが読み書きする。
        QualityTierSettings m_QualitySettings;

        // View管理
        Container::TSharedPtr<SceneView> m_MainSceneView;
        RenderingMainViewRenderer m_MainViewRenderer = RenderingMainViewRenderer::Raster;
        Container::TSharedPtr<CanvasView> m_CanvasView;
        Container::VariableArray<Container::TSharedPtr<View>> m_Views;

        // レンダリングリソース（RenderWorld所有、フレーム実行中のみ参照）
        RenderResources *m_RenderResources = nullptr;

        // フレームキャプチャ読み戻し
        Container::TUniquePtr<FrameCaptureReadbackHelper> m_FrameCaptureReadbackHelper;

        // FramePacket管理
        FramePacketManager m_PacketManager;
        FramePacket *m_CurrentPacket = nullptr;
        uint64_t m_WarmupPacketCount = 0;
        uint32_t m_WarmupFramesDrawn = 0;
        bool m_bWarmupFrameInProgress = false;
        // 静止中に設定し、GT は最初のパケットに印を付け、RT は描画の見送りをまたいで合図を保持する。
        bool m_bWarmupEpochPending = false;
        bool m_bWarmupHistoryResetPending = false;

        // MegaGeometry の差分の同期。送り手と作業用の配列は GameThread、写しは RenderThread が触る。
        // 写しのない（--mega-scene-full-sync・手で組んだ）パケットは、Scene.MegaGeometryProxies を全量として読む
        MegaGeometryDeltaSender m_MegaSender;
        MegaGeometryMirror m_MegaMirror;
        Container::VariableArray<uint32_t> m_MegaChangedScratch;
        // 作ったパケットが差分を持つとき true（EndFrame で送り終えた番号を台帳へ記録する）
        bool m_bMegaDeltaPending = false;
        uint64_t m_MegaDeltaPendingGeneration = 0;
        // 開発ログ・検査 MEGA_SCENE_DELTA（GameThread）
        uint64_t m_MegaDeltaSentCount = 0;
        uint64_t m_MegaDeltaEntryTotal = 0;
        uint64_t m_MegaVerifyReportedChecked = 0;
        uint64_t m_MegaVerifyReportedMismatched = 0;
        // 検査 MEGA_HISTORY の食い違いを最後にログへ出したときの数（RenderThread）
        uint64_t m_MegaHistoryReportedMismatched = 0;

        // Mesh・Skinned・Light の差分の同期。送り手・作業用の配列・光源表・構成の hash の集合は GameThread、写しは RenderThread が触る。
        // 差分の無い（手で組んだ）パケットは、Scene の配列を全量として読む
        ProxyArrayDeltaSender<MeshProxy> m_MeshSender;
        ProxyArrayDeltaSender<SkinnedMeshProxy> m_SkinnedMeshSender;
        ProxyArrayDeltaSender<LightProxy> m_LightSender;
        ProxyArrayMirror<MeshProxy> m_MeshMirror;
        ProxyArrayMirror<SkinnedMeshProxy> m_SkinnedMeshMirror;
        ProxyArrayMirror<LightProxy> m_LightMirror;
        Container::VariableArray<uint32_t> m_MeshChangedScratch;
        Container::VariableArray<uint32_t> m_SkinnedMeshChangedScratch;
        Container::VariableArray<uint32_t> m_LightChangedScratch;
        // パケットへ運ぶ光源表（SceneView の光源と同じ位置の後に空の太陽）と、今回の更新で書いた位置
        Container::VariableArray<LightProxy> m_PacketLights;
        Container::VariableArray<uint32_t> m_PacketLightChanged;
        size_t m_PacketSceneLightCount = 0;
        LightProxy m_PacketSkySun;
        bool m_bPacketHasSkySun = false;
        // 構成の revision の hash のうち、Mesh・Skinned の集合（変わった位置だけで更新する）と、光源表の hash
        ProxyRevisionSet m_MeshRevisionSet;
        ProxyRevisionSet m_SkinnedMeshRevisionSet;
        uint64_t m_PacketLightRevisionHash = 0;
        bool m_bPacketLightRevisionDirty = true;
        // 上の保持を作った SceneView とシーンの世代（替わったら全部作り直す）
        const SceneView* m_ProxySyncSource = nullptr;
        uint64_t m_ProxySyncGeneration = 0;
        bool m_bProxySyncValid = false;
        // 作ったパケットが差分を持つとき true（EndFrame で送り終えた番号を台帳へ記録する）
        bool m_bProxyDeltaPending = false;
        uint64_t m_ProxyDeltaPendingGeneration = 0;
        // 開発ログ・検査 PACKET_DELTA（GameThread）
        uint64_t m_ProxyDeltaSentCount = 0;
        uint64_t m_MeshDeltaEntryTotal = 0;
        uint64_t m_SkinnedMeshDeltaEntryTotal = 0;
        uint64_t m_LightDeltaEntryTotal = 0;
        uint64_t m_SceneRevisionSetChecked = 0;
        uint64_t m_SceneRevisionSetMismatched = 0;
        uint64_t m_ProxyDeltaReportedChecked = 0;
        uint64_t m_ProxyDeltaReportedMismatched = 0;

        // 同期
        Thread::Mutex m_Mutex;
        Detail::GPUTimingMailbox m_GPUTimingMailbox;
        Detail::RenderFrameCPUTimingMailbox m_RenderFrameCPUTimingMailbox;
        Thread::Atomic<uint32_t> m_GPUTimingSubscriberCount{0u};
        Thread::Atomic<bool> m_bGPUTimingSubscriptionsDisabled{false};
#if NORVES_ENABLE_STATS
        Thread::Atomic<bool> m_bGPUTimingUnderflowWarned{false};
#endif

        // 設定
        // 提示面の幅と高さを一組で受け渡す。以下の画面寸法と内部解像度は GameThread 専用。
        struct PresentationSize
        {
            uint32_t Width;
            uint32_t Height;
        };
        Thread::Atomic<PresentationSize> m_PresentationSize{PresentationSize{1280, 720}};
        uint32_t m_Width = 1280;
        uint32_t m_Height = 720;
        uint32_t m_RenderWidth = 1280;
        uint32_t m_RenderHeight = 720;
        float m_DisplayRenderScale = 1.0f;
        float m_DynamicRenderScale = 1.0f;
        float m_RenderScale = 1.0f;
        bool m_bVSyncEnabled = true;
        HdrPresentationSettings m_HdrPresentation;
        bool m_bMultiThreadedRendering = true;
        bool m_bMegaGeometryPassEnabled = false;
        bool m_bBoardInstanceBatchingEnabled = true;
        uint32_t m_MaxDrawCallsPerFrame = 10000;

        Container::TUniquePtr<RenderingCoordinatorDiagnostics> m_Diagnostics;

        // 統計はGameThread専用。公開はm_Diagnosticsの値スナップショットだけを使う。
        Debug::RenderingStats m_GameThreadStats;

        // RenderThread専用の完了フレーム履歴。
        float m_PreviousCompletedTotalFrameTimeMs = 0.0f;
        float m_LatestCompletedGPUTimeMs = 0.0f;
        bool m_bLatestCompletedGPUTimeValid = false;
#if NORVES_ENABLE_STATS
        uint64_t m_MinimumGPUTimeFrameNumber = 0u;
        Detail::PendingGPUTimestampFrames m_PendingGPUTimestampFrames;
#endif
        // RenderThread専用。SceneView の自動露出のパスから最後に取れた測定。
        AutoExposureMeasurement m_LatestAutoExposure;

        // フレームタイミング
        double m_LastFrameTime = 0.0;
        double m_TotalTime = 0.0;
        // GameThread 専用。ゲームの時間の積算値。
        double m_GameTime = 0.0;
        // GameThread 専用。このフレームのシミュレーションでゲームの時間が進んだ秒。
        float m_PendingGameDeltaTime = 0.0f;
        // GameThread 専用。AdvanceGameTime が一度でも呼ばれたか。
        bool m_bGameTimeDriven = false;
        // GameThread 専用。次の BeginFrame で消費する固定刻みの時間。
        float m_FixedFrameDeltaSeconds = 0.0f;
        double m_FixedFrameTotalSeconds = 0.0;
        bool m_bFixedFrameTimePending = false;

        // 決定的な撮影（GameThread専用）。エポックの 0 番のフレームから数えたフレーム数を FramePacket へ載せる。
        bool m_bDeterministicCapture = false;
        bool m_bDeterministicEpochPending = false;
        bool m_bDeterministicEpochActive = false;
        uint64_t m_DeterministicEpochFrames = 0u;

        // 状態
        bool m_bInitialized = false;
        bool m_bFrameSubmissionStarted = false;

        void SyncPresentationSize();
        void UpdateRenderResolution();
        // キャンバス（UI）の描画先・正射影の大きさ。内部解像度（SetRenderScale）に依らず画面解像度。
        uint32_t GetCanvasWidth() const { return m_Width > 0 ? m_Width : 1u; }
        uint32_t GetCanvasHeight() const { return m_Height > 0 ? m_Height : 1u; }
        void RequestCanvasCameraSync();
        void ConsumePendingCanvasCameraSync();
        void UpdateCanvasCameraForRenderResolution();
#if NORVES_ENABLE_STATS
        void RegisterSubmittedGPUTimestamps(uint64_t frameNumber, uint64_t submissionSerial, bool bGPUTimingStarted);
        void PublishCompletedGPUTimestampResults(uint64_t currentFrameNumber);
#endif
    };

} // namespace NorvesLib::Core::Rendering
