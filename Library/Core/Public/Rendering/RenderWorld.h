#pragma once

#include "RenderTypes.h"
#include "WorldFieldTypes.h"
#include "GridSimulationTypes.h"
#include "GasSimulationTypes.h"
#include "FrameCaptureTypes.h"
#include "FoliageTypes.h"
#include "DDGIVolume.h"
#include "QualitySettings.h"
#include "SkyAtmosphere.h"
#include "CloudShadow.h"
#include "SunShadowParameters.h"
#include "VolumetricFog.h"
#include "PaleFlatShading.h"
#include "AccessibilityRenderSettings.h"
#include "Wind.h"
#include "RainModel.h"
#include "RenderingCoordinator.h"
#include "RenderThread.h"
#include "RenderResources.h"
#include "RenderExtension/RenderExtension.h"
#include "RenderExtension/RenderExtensionData.h"
#include "GBufferProgramRegistry.h"
#include "RHI/RHITypes.h"
#include "Platform/NativeWindowHandle.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#if NORVES_ENABLE_STATS
#include "Debug/FrameStatsHistory.h"
#include "Debug/HitchDetector.h"
#include "Debug/PerfBudget.h"
#endif
#include "Thread/Atomic.h"
#include <cstdint>

// 前方宣言
namespace NorvesLib::RHI
{
    class IDevice;
}

namespace NorvesLib::Core::Rendering
{
    class QualityManager;

#if NORVES_ENABLE_STATS
    struct AovObjectNameSnapshot;
#endif

    // ========================================
    // レンダリングシステム設定
    // ========================================

    /**
     * @brief レンダリングシステム初期化設定
     */
    struct RenderWorldSettings
    {
        // RHIデバイス（エンジン層で初期化済み）
        RHI::DevicePtr Device;

        // ウィンドウハンドル
        Platform::NativeWindowHandle WindowHandle;

        // 解像度
        uint32_t Width = 1280;
        uint32_t Height = 720;
        float RenderScale = 1.0f;

        // フレームバッファ設定
        uint32_t BackBufferCount = 2;
        bool bVSync = true;

        // レンダリング設定
        bool bEnableMultiThreadedRendering = true;
        uint32_t MaxDrawCallsPerFrame = 10000;

        // デバッグ設定
        bool bEnableValidation = false;
        bool bEnableGPUDebug = false;
        RGDumpOptions RenderGraphDumpOptions;

        // メインSceneViewの描画方式（起動時にだけ選ぶ。既定はラスタ）
        RenderingMainViewRenderer MainViewRenderer = RenderingMainViewRenderer::Raster;
        uint32_t PathTracingSamplesPerFrame = 1;
        PathTracingTransportScope PathTracingTransport = PathTracingTransportScope::Full;
        PathTracingPixelSampling PathTracingPixelSamplingMode = PathTracingPixelSampling::Box;
        uint32_t PathTracingSampleBatch = 0u;
        PathTracingDebugOutput PathTracingDebug = PathTracingDebugOutput::None;
        RasterDirectBrdf RasterDirectBrdfMode = RasterDirectBrdf::Analytic;
        VisibilityBufferMode VisibilityBuffer = VisibilityBufferMode::On;
        SwRasterMode SwRaster = SwRasterMode::On;
        float SwRasterMaxPixels = DefaultSwRasterMaxPixels;
        /** @brief 太陽の影の標本のパスを足す（--shadow-probe。統計が有効な構成だけで働く） */
        bool bShadowProbe = false;
        /** @brief 影の標本が太陽ではなく点光源だけを測る（--shadow-probe=point。bShadowProbe が false なら効かない） */
        bool bShadowProbePointOnly = false;
        /** @brief 撮影の AOV（GBuffer の生の値）を書くパスを足す（--capture-aov。統計が有効な構成だけで働く） */
        bool bCaptureAov = false;
        /** @brief 太陽の影の方式（--shadow-method=csm|vsm。構造体の既定は CSM。Game の起動引数の既定は VSM） */
        ShadowMethod SunShadowMethod = ShadowMethod::Csm;
        /** @brief 点光源の影の方式（--point-shadow-method=cube|vsm。既定は cube。vsm は SunShadowMethod が VSM のときだけ効く） */
        PointShadowMethod PointLightShadowMethod = PointShadowMethod::Cube;
        /** @brief VSM の物理ページのプールのページの数（--vsm-pool-pages。0 は既定の 5120。--shadow-method=vsm のときだけ使う） */
        uint32_t VsmPoolPages = 0;
        /** @brief 起動時の描画品質のティアの設定（既定は High = 今の描画） */
        QualityTierSettings InitialQualitySettings;
        HdrPresentationSettings HdrPresentation;
    };

#if NORVES_ENABLE_STATS
    /** @brief 描画パケットの番号と、フレーム全体の GPU 時間。 */
    struct FrameGPUTime
    {
        uint64_t FrameNumber = 0;
        float GpuMs = 0.0f;
    };

    /** @brief 起動時に指定する GPU 計測とヒッチ検出の設定。 */
    struct FrameDiagnosticsSettings
    {
        /** @brief --no-gpu-timing で購読による GPU 計測を止める。 */
        bool bDisableGPUTimingSubscriptions = false;
        /** @brief --perf-trace の指定により GPU 計測を購読する。 */
        bool bPerfTraceRequested = false;
        /** @brief --hitch-dump-dir で指定した出力先。空なら書き出さない。 */
        Container::String HitchDumpDirectory;
        /**
         * @brief --perf-report で指定した JSON の出力先。空なら記録しない。
         * 終了時に追加の計測結果は待たず、間隔が未確定の最終フレームと未公開の GPU 時間は集計から除く。
         */
        Container::String PerfReportPath;
        /** @brief 起動引数 --scene の指定値。指定がなければ空。 */
        Container::String Scene;
    };
#endif

    // ========================================
    // RenderWorld
    // ========================================

    /**
     * @brief レンダリングワールド
     *
     * レンダリングシステム全体を統括するメインクラス。
     * Game側からの唯一のエントリポイントとして機能します。
     *
     * 責務:
     * - RHIの初期化と管理
     * - リソースマネージャーの初期化
     * - FramePacket管理
     * - RenderThreadの制御
     * - SceneCollectorとの連携
     */
    class RenderWorld
    {
    public:
        /**
         * @brief コンストラクタ
         */
        /**
         * @brief コンストラクタ
         */
        RenderWorld() = default;

        /**
         * @brief デストラクタ
         */
        ~RenderWorld() = default;

        // ========================================
        // ライフサイクル
        // ========================================

        /**
         * @brief 初期化
         * @param settings 初期化設定
         * @return 初期化成功時true
         */
        bool Initialize(const RenderWorldSettings &settings);

        /**
         * @brief 終了処理
         */
        void Shutdown();

        /**
         * @brief 初期化済みかどうか
         */
        bool IsInitialized() const { return m_bInitialized; }

        /**
         * @brief ティアの切り替えの保留を取り出す管理役をつなぐ（持たない参照。nullptr で外す）
         * @details 主スレッドから、ゲームのループが走る前につなぎ、終了の前に外す。
         */
        void SetQualityManager(QualityManager* manager);

        // ========================================
        // フレーム処理
        // ========================================

        /**
         * @brief フレーム開始（GameThread）
         *
         * 新しいフレームの描画データ収集を開始します。
         * FramePacketを取得し、書き込み準備を行います。
         */
        void BeginFrame();

        /** @brief GameThread から次の BeginFrame へ、1 回だけ使う固定刻みの経過時間と累積秒を渡す */
        void SetFixedFrameTime(float deltaSeconds, double totalSeconds);

        /**
         * @brief 描画実行
         *
         * RenderingCoordinator経由でコマンドを録画します。
         * 現在はテスト三角形を描画。将来的にはDrawCommand経由に移行します。
         */
        void Render();

        /**
         * @brief シーン収集（GameThread）
         *
         * 登録されたオブジェクトからMeshProxy等を収集し、
         * 現在のFramePacketに書き込みます。
         */
        void CollectScene();

        /**
         * @brief カメラを設定（GameThread）
         * @param camera メインカメラ情報
         */
        void SetMainCamera(const CameraProxy &camera);
#if NORVES_BUILD_DEVELOPMENT
        /// 開発ビルドで SetMainCamera が呼ばれた回数を返す。同じ値の書き込みも数える。
        [[nodiscard]] uint64_t GetMainCameraWriteCount() const { return m_MainCameraWriteCount; }
#endif

        /**
         * @brief 空パラメータを設定（GameThread）
         * @param parameters 次のFramePacketへコピーする空スナップショット
         */
        void SetSkyAtmosphere(const SkyAtmosphereParameters& parameters);

        /**
         * @brief DDGIプローブボリュームを設定（GameThread）
         * @param parameters 次のFramePacketへ値コピーするプローブボリューム
         */
        void SetDDGIVolumeParameters(const DDGIVolumeParameters& parameters);

        /**
         * @brief 高さフォグ設定を次のFramePacketへ公開する（GameThread）
         * @param parameters GameThread側で保持し、FramePacketへ値コピーする設定
         */
        void SetVolumetricFogParameters(const VolumetricFogParameters& parameters);

        /** @brief GameThread から呼び出し、利用者の描画設定を次の FramePacket から反映する。 */
        void SetAccessibilityRenderSettings(const AccessibilityRenderSettings& settings);

        /**
         * @brief PaleFlat のシェーディングモデルの画素の見え方を設定する（GameThread）。
         * @param parameters FramePacket の値として照明へ渡る設定。
         */
        void SetPaleFlatParameters(const PaleFlatParameters& parameters);

        /** @brief 世界共通の風を次の FramePacket へ値で公開する（GameThread）。 */
        void SetWindParameters(const WindParameters& parameters);

        /**
         * @brief 雨の調整の値を設定する（GameThread）。シーンに入ったときに一度渡す。
         * 値が同じなら共有の値を使い回し、次の FramePacket からポインタで写る。
         * シーンの revision には入らない。
         */
        void SetRainTuning(const RainTuning& tuning);

        /** @brief 天気と時刻の環境の値を次の FramePacket へ値で公開する（GameThread）。 */
        void SetEnvironmentParameters(const EnvironmentParameters& parameters);

        /** @brief 試験だけで使う頂点アニメの正弦の揺れ(shadingParams.z が 0.5 以上の描画)を有効にする（GameThread）。 */
        void SetVertexAnimationTestDisplacementEnabled(bool bEnabled);
        bool IsVertexAnimationTestDisplacementEnabled() const
        {
            return m_RenderingCoordinator.IsVertexAnimationTestDisplacementEnabled();
        }

        // 空の遮蔽の値と遮蔽物を次の FramePacket へ値で公開する（GameThread）。
        void SetSkyOcclusionParameters(const SkyOcclusionParameters& parameters);
        SkyOccluderHandle RegisterSkyOccluder(const SkyOccluderProxy& proxy);
        void UpdateSkyOccluder(SkyOccluderHandle handle, const SkyOccluderProxy& proxy);
        void UnregisterSkyOccluder(SkyOccluderHandle handle);

        /**
         * @brief GameThread 専用。ワールド座標 (x, z) に掛かる遮蔽物を GameThread のデータから集める。
         * 手置きは RegisterSkyOccluder で登録した物のうち、bBlocksRain が有効な物だけを集める。
         * 散布の遮蔽物は GameThread の拡張データに最後に公開された配列から読む。
         * ScatterSystem が公開する遮蔽物は、読み込み時の設定で影を落とす MegaGeometry の種だけが対象。
         * Foliage の種、休眠中のチャンク、SetInstanceHidden で隠した個体は除く。
         * GetMegaComponent で得た部品での表示や影の変更も、メッシュの材質が地形かどうかも判定に使わない。
         * 雨の遮蔽マップとは対象となる遮蔽物が異なる。
         */
        void CollectRainOccluders(float x, float z, Container::VariableArray<SkyOccluderProxy>& out) const;

        LocalFogVolumeHandle RegisterLocalFogVolume(const LocalFogVolumeProxy& proxy);
        void UpdateLocalFogVolume(LocalFogVolumeHandle handle, const LocalFogVolumeProxy& proxy);
        void UnregisterLocalFogVolume(LocalFogVolumeHandle handle);

        /**
         * @brief 空が無効なときの静的HDR環境（背景とIBL）の明るさの倍率を設定する（GameThread）
         * @param scale 0以上の有限の倍率（1で従来どおり）。次のFramePacketへ値コピーする
         */
        void SetStaticEnvironmentIntensityScale(float scale);

        /**
         * @brief 静的HDR環境の鏡面（IBLの前計算の値と背景）の放射輝度の上限を設定する（GameThread）
         * @param maxRadiance 倍率を掛ける前の最大の成分の上限（0以上の有限の値。0は上限なしで既定）。範囲外は0へ戻す
         */
        void SetStaticEnvironmentMaxRadiance(float maxRadiance);

        /**
         * @brief 静的HDR環境を、全方向で同じ放射輝度（cd/m²、RGB）の一様な環境に差し替える（GameThread）
         *
         * 照明の尺度の検証用。空が無効なフレームだけ効き、背景・IBL・RTGI と DDGI の不交差がこの値になる。
         * 静的HDRの倍率と上限はそのまま掛かる。false で読み込んだ静的HDRへ戻す。
         */
        void SetStaticEnvironmentUniformRadiance(bool bEnabled, const Math::Vector3& radiance);

        /**
         * @brief シーンの太陽の影のパラメータを設定する（GameThread）
         *
         * MaxDistance は CSM の分割の奥と VSM のクリップマップの範囲、SplitLambda は CSM の分割の λ に効く。
         * 各値の 0 は ShadowMapPass の設定（既定 80 m・λ 0.5）のまま。次の FramePacket へ値コピーする。
         */
        void SetSunShadowParameters(const SunShadowParameters& parameters);

        /**
         * @brief シーンの太陽の影を受ける最大のカメラからの距離（m）を設定する（GameThread）
         *
         * SetSunShadowParameters の MaxDistance だけを替える。
         * CSM の分割の奥と、VSM のクリップマップの印付けの範囲（どの段まで使うか）の両方に効く。
         * 次の FramePacket へ値コピーし、RenderThread の ShadowMapPass がそのフレームで読む。
         * @param distance 0より大きい有限の値。0（既定）・範囲外は ShadowMapPass の設定（既定 80 m）のまま
         */
        void SetSunShadowMaxDistance(float distance);

        /**
         * @brief 検証用にスキンの主カメラの視錐台による絞り込みを切り替える（GameThread。既定 true）
         * @param bEnabled false なら視錐台でスキンの描画を省かない。次の FramePacket へ値コピーする
         */
        void SetSkinnedViewCullingEnabled(bool bEnabled);

        /**
         * @brief 不透明物に掛ける空気遠近（遠景の霞）を設定する（GameThread）
         *
         * 空（SetSkyAtmosphere）が有効なときだけ効く。次の FramePacket へ値コピーし、
         * RenderThread の VolumetricsPass が空の LUT から霞を求めて不透明物に掛ける。
         * @param parameters bEnabled が偽（既定）なら掛けない
         */
        void SetAerialPerspective(const AerialPerspectiveParameters& parameters);

        /**
         * @brief 空に描く雲の層を設定する（GameThread）
         *
         * 空（SetSkyAtmosphere）が有効なときだけ効く。次の FramePacket へ値コピーし、
         * RenderThread の CloudLayerPass が空の画素に雲を描く。
         * @param parameters bEnabled が偽（既定）なら描かない
         */
        void SetCloudLayer(const CloudLayerParameters& parameters);

        /**
         * @brief 雲の影を設定する（GameThread）。既定は無効で、雲の層と空が有効なときだけ効く。
         * SunGap は最大 4 個。無害化した値を次の FramePacket へコピーする。
         */
        void SetCloudShadow(const CloudShadowParameters& parameters);

        /**
         * @brief 草・低木の株の束を出どころごとに設定する（GameThread）
         *
         * Scene の束、Scatter の束の順に合成し、風は Scene の値を使う。
         * 空の一覧を渡すとその出どころの束が消える。範囲外の slot は無視する。
         */
        void SetFoliageSource(FoliageSourceSlot slot, const FoliageScene& foliage);

        /**
         * @brief 不変の草の場の描画データを設定する（GameThread 専用）
         * @param grassField 次の FramePacket へ共有する。設定後は内容を書き換えない
         */
        void SetGrassField(Container::TSharedPtr<const GrassFieldRenderData> grassField);

        /**
         * @brief このフレームで世界フィールドへ作用する入力を設定する（GameThread）
         *
         * 描画コマンド生成前に毎フレーム呼ぶ。呼ばれなければ次のパケットで空になり、
         * フィールドへの書き込みは止まる。
         */
        void SetWorldFieldInteractors(Container::Span<const WorldFieldInteractor> interactors);

        /**
         * @brief このフレームの枯れ度の源を設定する（GameThread）。
         * Vegetation が毎フレーム呼ぶ。呼ばれなければ前の源を保つ。
         */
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
         *
         * 描画コマンド生成前に呼び、FramePacket へコピーした後は保持を空にする。
         */
        void SetRibbonTrails(const RibbonTrailScene& trails);

        /**
         * @brief 箱で投影するデカールの一覧を設定する（GameThread）
         *
         * Particle::DecalPool::BuildScene() の結果を渡す。RenderThread の DecalPass が GBuffer の色と法線へ描く。
         * 空の一覧で描かなくなる。一覧は作った後に書き換えない共有の値で、写しは参照を数えるだけ。
         */
        void SetDecals(const DecalScene& decals);

        /** @brief GPU の粒の写しを設定する。GameThread 専用。毎フレーム呼び、写しは次のパケットだけで使う。 */
        void SetGpuParticleFrame(const GpuParticleScene& frame);

        /**
         * @brief 拡張の値を設定する（GameThread 専用、SetFoliageSource と同じ規約でロック無し）。
         *
         * 次の FramePacket へ共有ポインタで写す。前回とレイアウト・バイト列が一致する Set は、
         * 同じブロブと Revision を使い回す。GPU の資源は入れない。
         */
        template <typename T>
        void SetExtensionData(const RenderExtensionDataKey<T>& key, const T& value)
        {
            SetExtensionBytes(key.Name, ComputeRenderExtensionLayoutHash<T>(), static_cast<uint32_t>(sizeof(T)), 1u, &value);
        }

        /**
         * @brief 拡張の配列を設定する（GameThread 専用、SetFoliageSource と同じ規約でロック無し）。
         *
         * 次の FramePacket へ共有ポインタで写す。前回とレイアウト・バイト列が一致すれば同じブロブと
         * Revision を使い回す。MB 級の配列を毎フレーム Set しない。GPU の資源は入れない。
         */
        template <typename T>
        void SetExtensionArray(const RenderExtensionDataKey<T>& key, Container::Span<const T> values)
        {
            SetExtensionBytes(key.Name, ComputeRenderExtensionLayoutHash<T>(), static_cast<uint32_t>(sizeof(T)),
                              static_cast<uint32_t>(values.size()), values.data());
        }

        /**
         * @brief 拡張のバイト列を設定する（GameThread 専用、SetFoliageSource と同じ規約でロック無し）。
         *
         * 次の FramePacket へ共有ポインタで写す。前回とレイアウト・バイト列が一致すれば同じブロブと
         * Revision を使い回す。MB 級の配列を毎フレーム Set しない。GPU の資源は入れない。
         * @param data バイト数が 0 でない場合は読み取り可能な先頭アドレス。空配列なら nullptr でもよい。
         */
        void SetExtensionBytes(Identity name, uint64_t layoutHash, uint32_t elementSize, uint32_t count, const void* data);

        /** @brief 拡張データを削除する（GameThread 専用、ロック無し。次の FramePacket から反映）。 */
        void RemoveExtensionData(Identity name) { m_RenderingCoordinator.GetExtensionDataStore().Remove(name); }

        /**
         * @brief 歪みの源の一覧を設定する（GameThread）
         *
         * RenderThread の DistortionPass が半透明の後のシーンの色をずらす。
         * 一覧は作った後に書き換えない共有の値で、空の一覧では歪みを描かない。
         */
        void SetDistortions(const DistortionScene& distortions);

        /**
         * @brief 決定的な撮影（--capture-deterministic）にする（GameThread）
         *
         * 有効な間、FramePacket の経過時間を 1/60 秒に固定する。起動の初期化で一度だけ呼ぶ。
         */
        void SetDeterministicCapture(bool bEnabled);

        /**
         * @brief 決定的な撮影のエポックを始める（GameThread）
         *
         * 次の FramePacket を経過 0 番として、時間的な状態（TAA の揺らしと履歴・RTGI の乱数と履歴・
         * 自動露出）を捨てて数え直させる。SetDeterministicCapture(true) の後だけ意味を持つ。
         */
        void BeginDeterministicEpoch();

        /**
         * @brief フレーム終了（GameThread）
         *
         * FramePacketを完了状態にし、RenderThreadに通知します。
         */
        void EndFrame();

#if NORVES_ENABLE_STATS
        /** @brief Initialize の成功後に GameThread から一度呼び、計測、ヒッチ検出、予算判定を設定する。初期化前は何もしない。 */
        void ConfigureFrameDiagnostics(const FrameDiagnosticsSettings& settings);

        /** @brief GameThread でフレーム全体の GPU 時間の収集を切り替える。切り替え時に未取得分を消す。 */
        void SetFrameGPUTimeCollectionEnabled(bool bEnabled);
        /** @brief GameThread で回収済みの GPU 時間を古い順に取り出す。最大 256 件。 */
        void ConsumeCompletedFrameGPUTimes(Container::VariableArray<FrameGPUTime>& outTimes);

        /**
         * @brief Tick の入口で前フレームの時間を確定し、新しい記録を開く（GameThread 専用）。
         * @param frameNumber GameThread のフレーム番号。
         * @param nowTicks Tick の入口で取得した NorvesLib::Debug::FrameTimeline::NowTicks() の値。
         */
        void BeginFrameStats(uint64_t frameNumber, int64_t nowTicks);

        /** @brief GameThread で開いている記録に NorvesLib::Debug::FrameStatsFlags の除外の印やラベルを追加する。 */
        void AddFrameStatsFlags(uint32_t flags);

        /**
         * @brief Tick の終わりに GameThread の処理時間をミリ秒で記録する（GameThread 専用）。
         * @param flags NorvesLib::Debug::FrameStatsFlags の除外の印と原因のラベル。
         */
        void EndFrameStats(float gameThreadMs, uint32_t flags);

        /** @brief 時間が確定した直近 300 フレームの記録と計測値の分位点を返す（GameThread 専用）。 */
        NorvesLib::Debug::FrameStatsHistorySnapshot GetFrameStatsSnapshot() const;

        /** @brief ビデオメモリの使用量と予算の最新の内訳を返す（GameThread 専用）。 */
        const NorvesLib::Debug::VideoMemoryBreakdown& GetVideoMemoryBreakdown() const;

        /** @brief 初期化後にプールの配分と確保量を取得したか（GameThread 専用）。 */
        bool HasVideoMemoryPoolStats() const { return m_bHasVideoMemoryPoolStats; }

        /** @brief 性能の予算と違反の記録を参照する判定器を返す（GameThread 専用）。 */
        const NorvesLib::Debug::PerfBudgetChecker& GetPerfBudgetChecker() const;

        /** @brief 検出したヒッチの累計を返す（GameThread 専用）。 */
        uint64_t GetHitchCount() const;
#endif

        /**
         * @brief フレームの描画完了を待機
         */
        void WaitForRender();

        /**
         * @brief Closes async asset producer admission and waits for in-flight flush callbacks.
         *
         * GameThread only. Must not be called from an async asset completion callback.
         */
        void QuiesceAsyncAssetProducersAndWait();

        /**
         * @brief 読み込み中の資産（非同期の読み込み・ジオメトリの GPU への書き込み）が残っているか
         *
         * 読み込みの落ち着きの判定に使う。ジオメトリの書き込みは描画フレームが進むと終わるので、
         * 描画の GPU への反映の窓（FlushAndRender の判定）には含めない。
         */
        [[nodiscard]] bool HasPendingAsyncAssets() const;
        [[nodiscard]] uint64_t GetRenderedFrameCount() const;
        /** @brief GameThread と RenderThread の歩調の集計（渡したパケット・描いたパケット・捨てたパケットの数） */
        [[nodiscard]] RenderThread::FramePacingStats GetFramePacingStats() const
        {
            return m_RenderThread.GetFramePacingStats();
        }

        FrameCaptureRequestResult RequestFrameCapture();
        FrameCaptureRequestResult RequestFrameCapture(const FrameCaptureRequest& request);
        /// 撮影結果を受け取り、対応するパケットの確定時点の名前を AOV に反映する。
        bool TryConsumeCapturedFrame(CapturedFrame& outFrame);
        /**
         * @brief 未読の GPU 計測区間を届いた順に 1 回ずつ返す。GameThread から呼ぶ。
         * 統計が有効なときは履歴とは別に最大 4096 区間を保持し、無効な区間も同名の区間もそのまま返す。
         * 上限を超えたら最も古いフレームの区間をまとめて外し、捨てたフレーム数に 1 を加える。
         * Mailbox が上限を超えてフレームを外したときは、そのフレーム以前の未読区間も外し、
         * 外した未読フレームの数を捨てたフレーム数に加える。
         * outDroppedFrameCount には前回の取得後に捨てたフレーム数を Mailbox での破棄分も含めて返す。
         */
        bool TryConsumeCompletedGPUTimings(
            Container::VariableArray<RenderPassGPUTiming>& outTimings,
            uint64_t& outDroppedFrameCount);
        bool SupportsGPUTimings() const;

        // ========================================
        // pre-device-teardown フック
        // ========================================

        /**
         * @brief device 解放直前フックの型
         *
         * std::function は禁止のため NorvesLib 流の関数ポインタ + context で表す。
         */
        using PreDeviceTeardownHook = void (*)(void *context);

        /**
         * @brief device 解放直前に1回呼ばれるフックを登録する（モジュール RHI 解放用）
         *
         * Shutdown() 内部、RenderThread 停止直後・RenderResources/Coordinator 解放
         * および m_Device.reset() より前の地点で呼ばれる。この地点は RenderThread が
         * 停止済み(in-flight 参照なし)かつ device 生存中で、モジュールの RHI リソース
         * 解放が安全。RenderWorld→Module/GEngine 直接依存を避けるため、寿命を駆動する
         * 側(ApplicationProcessor)がコールバックを登録する設計。null 登録で無効化。
         */
        void SetPreDeviceTeardownHook(PreDeviceTeardownHook hook, void *context)
        {
            m_PreDeviceTeardownHook = hook;
            m_PreDeviceTeardownContext = context;
        }

        // ========================================
        // リソースアクセス
        // ========================================

        /**
         * @brief レンダリングリソースを取得
         */
        RenderResources &GetRenderResources()
        {
            return m_RenderResources;
        }

        const RenderResources &GetRenderResources() const
        {
            return m_RenderResources;
        }

        /**
         * @brief レンダリングコーディネーターを取得
         */
        RenderingCoordinator &GetRenderingCoordinator()
        {
            return m_RenderingCoordinator;
        }
        const RenderingCoordinator &GetRenderingCoordinator() const
        {
            return m_RenderingCoordinator;
        }

        /**
         * @brief 主の SceneView に描画拡張を登録する。SceneView が無ければ false。
         * @details GameThread から呼ぶ。反映は次のフレームの RenderThread の Render の先頭、初期化の窓では即時。
         */
        bool RegisterRenderExtension(const RenderExtensionDesc& desc, const RenderExtensionFactory& factory);

        /**
         * @brief 主の SceneView から描画拡張の登録を解除する。SceneView が無ければ false。
         * @details GameThread から呼ぶ。反映は次のフレームの RenderThread の Render の先頭、初期化の窓では即時。
         */
        bool UnregisterRenderExtension(const char* name);

        /**
         * @brief 主の SceneView の描画拡張の有効状態を設定する。SceneView が無ければ false。
         * @details GameThread から呼ぶ。反映は次のフレームの RenderThread の Render の先頭、初期化の窓では即時。
         */
        bool SetRenderExtensionEnabled(const char* name, bool bEnabled);

        /**
         * @brief 主の SceneView の描画拡張の登録表を借用する。SceneView が無ければ nullptr。
         * @details GameThread から呼ぶ。登録表の操作の反映は次のフレームの RenderThread の Render の先頭、初期化の窓では即時。
         */
        RenderExtensionRegistry* GetRenderExtensionRegistry();

        /**
         * @brief 主の SceneView に GBuffer プログラムを登録する。SceneView が無ければ false。
         * @details GameThread から呼ぶ。反映は次のフレームの RenderThread の Render の先頭（初期化の窓では即時）。
         * プログラムを指定した材質（MaterialCreateData::Program）は登録が反映されるまで標準で描かれる。
         */
        bool RegisterGBufferProgram(const GBufferProgramDesc& desc);

        /**
         * @brief 主の SceneView から GBuffer プログラムの登録を解除する。SceneView が無ければ false。
         * @details GameThread から呼ぶ。反映は次のフレームの RenderThread の Render の先頭（初期化の窓では即時）。
         * プログラムを指定した材質（MaterialCreateData::Program）は登録が反映されるまで標準で描かれる。
         */
        bool UnregisterGBufferProgram(const char* name);

        // ========================================
        // 解像度変更
        // ========================================

        /**
         * @brief 解像度を変更
         * @param width 新しい幅
         * @param height 新しい高さ
         *
         * 初期化前または同サイズの場合は無視します。
         * Render中に呼ばれた場合はBeginFrame時に安全に適用します。
         */
        void Resize(uint32_t width, uint32_t height);

        /**
         * @brief 現在の解像度を取得
         */
        void GetResolution(uint32_t &outWidth, uint32_t &outHeight) const
        {
            outWidth = m_PendingWidth.Load(std::memory_order_acquire);
            outHeight = m_PendingHeight.Load(std::memory_order_acquire);
        }

        /**
         * @brief 内部解像度の倍率を設定する。GameThread だけから呼ぶ。
         * @param renderScale 0.5〜1.0 に丸める。有限でない値は 1.0 とする。
         * @note 初期化後は同じフレームに何度呼んでも最後の値だけを保留する。
         *       次の BeginFrame で反映済みの値との差が 0.0001 未満なら、同じ値とみなし、描画の完了を待たずに何もしない。
         *       倍率を変更するときは RenderThread と GPU が止まった後に反映する。
         */
        void SetRenderScale(float renderScale);

        /**
         * @brief 内部解像度の倍率として最後に頼んだ値（丸めた後）を返す。
         */
        float GetRenderScale() const { return m_RenderScale; }

        // ========================================
        // 設定
        // ========================================

        /**
         * @brief 垂直同期を設定する。GameThread だけから呼ぶ。
         * @note 初期化後は値を保留し、次の BeginFrame で RenderThread と GPU が止まった後に反映する。
         *       最後に頼んだ値と同じなら何もしない。
         */
        void SetVSync(bool bEnabled);

        /**
         * @brief 垂直同期の設定として最後に頼んだ値を返す。
         */
        bool IsVSyncEnabled() const { return m_bVSyncEnabled; }

        /// ゲームスレッドで HDR 設定を予約する。最後の指定を初期化時か次の BeginFrame で反映する。
        void SetHdrPresentation(const HdrPresentationSettings &settings);

        /// 描画中もゲームスレッドから提示面の候補を取得できる。初期化前は空を返す。
        Container::VariableArray<RHI::PresentationSurfaceCandidate> QueryPresentationSurfaces() const;

        /// 描画中もゲームスレッドから表示形式の保留を確認できる。初期化前やスワップチェーンがない場合は false を返す。
        bool IsRequestedSurfacePending() const;

        // ========================================
        // 統計
        // ========================================

        /**
         * @brief レンダリング統計
         */
        struct RenderingStats
        {
            // フレーム情報
            uint64_t FrameNumber = 0;
            float DeltaTime = 0.0f;
            float FPS = 0.0f;

            // 描画統計
            uint32_t DrawCalls = 0;
            uint32_t TrianglesRendered = 0;
            uint32_t VisibleObjects = 0;

            // メモリ統計
            size_t GPUMemoryUsed = 0;
            size_t CPUMemoryUsed = 0;

            // タイミング
            float GameThreadTimeMs = 0.0f;
            float RenderThreadTimeMs = 0.0f;
            float GPUTimeMs = 0.0f;
        };

        /**
         * @brief 統計を取得
         */
        const RenderingStats &GetStats() const { return m_Stats; }

        // ========================================
        // デバッグ
        // ========================================

        /**
         * @brief メインViewportのデバッグ描画モードを設定
         */
        void SetDebugViewModeAll(DebugViewMode mode);
        DebugViewMode GetMainViewportDebugViewMode() const;
        DebugViewMode CycleDebugViewMode();

        /**
         * @brief バウンディングボックス表示切り替え
         */
        void SetShowBoundingBoxes(bool bEnabled) { m_bShowBoundingBoxes = bEnabled; }
        bool IsShowBoundingBoxes() const { return m_bShowBoundingBoxes; }

    private:
#if NORVES_ENABLE_STATS
        /** @brief 描画スレッドと GPU の計測結果を待っているヒッチ。 */
        struct PendingHitch
        {
            uint64_t FrameNumber;
            float FrameMs;
            float ThresholdMs;
            float BaselineMedianMs;
            uint32_t WaitedFrames = 0u;
        };

        /** @brief ヒッチの 2 フレーム前から最新のフレームまでを切り出す件数を、タイムラインの上限内で求める。 */
        static uint32_t ComputeHitchSnapshotFrames(uint64_t latestFrameNumber, uint64_t hitchFrameNumber);
        /** @brief ヒッチを報告する。タイムラインが有効なら直近 snapshotFrames フレームから上位区間を集計する。 */
        void ReportHitch(const PendingHitch& hitch, const NorvesLib::Debug::FrameStatsRecord* record,
                         uint32_t snapshotFrames, bool bWaitForDumpSpace = false);
        void ResetFrameStats();
        void CollectCompletedFrameTimings();
        void ProcessFrameBudgetSamples();
        void UpdateUnaccountedVideoMemory();
#endif

        // 非同期の読み込み（テクスチャ・モデル・glTF）が残っているか。ジオメトリの GPU への書き込みは含めない
        [[nodiscard]] bool HasPendingAssetLoads() const;

        // コピー・ムーブ禁止
        RenderWorld(const RenderWorld &) = delete;
        RenderWorld &operator=(const RenderWorld &) = delete;

        // ========================================
        // メンバ変数
        // ========================================

        // RHIデバイス（Engine層から受け取り）
        Container::TSharedPtr<RHI::IDevice> m_Device;

        // GEngine が所有する描画品質の管理役。RenderWorld は所有しない。
        QualityManager* m_QualityManager = nullptr;

        // レンダリングコーディネーター（描画フロー管理）
        RenderingCoordinator m_RenderingCoordinator;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t m_MainCameraWriteCount = 0;
#endif

#if NORVES_ENABLE_STATS
        NorvesLib::Debug::FrameStatsHistory m_FrameStatsHistory;
        NorvesLib::Debug::PerfBudgetChecker m_PerfBudgetChecker;
        NorvesLib::Debug::PerfReportRecorder m_PerfReportRecorder;
        Container::String m_PerfReportScene;
        NorvesLib::Debug::VideoMemoryBreakdown m_VideoMemoryBreakdown;
        int64_t m_PoolBudgetValidFromTicks = 0;
        bool m_bHasVideoMemoryPoolStats = false;
        Container::Deque<RenderPassGPUTiming> m_UnreadGPUTimings;
        Container::Deque<FrameGPUTime> m_CompletedFrameGPUTimes;
        bool m_bFrameGPUTimeCollectionEnabled = false;
        uint64_t m_UnreadDroppedGPUFrameCount = 0u;
        int64_t m_PreviousFrameStartTicks = 0;
        bool m_bFrameStatsOpen = false;
        uint64_t m_RecordedFrameCount = 0u;
        uint32_t m_StartupSuppressionFrameCount = 120u;

        NorvesLib::Debug::HitchDetector m_HitchDetector;
        NorvesLib::Debug::HitchDumpWriter m_HitchDumpWriter;
        Container::VariableArray<PendingHitch> m_PendingHitches;
        bool m_bHitchTimingSubscribed = false;
        bool m_bPerfTraceTimingSubscribed = false;
        bool m_bPerfReportTimingSubscribed = false;

        struct AovObjectNamesForFrame
        {
            uint64_t RequestId;
            uint64_t FrameNumber;
            Container::TSharedPtr<const AovObjectNameSnapshot> Snapshot;
        };

        // 撮影要求を載せたパケットを確定した時点の名前を、確定順に保持する（GameThread 専用）。
        Container::VariableArray<AovObjectNamesForFrame> m_AovObjectNamesByFrame;
#endif

        // 出どころごとの草・低木の束（GameThread 専用）
        FoliageScene m_FoliageSources[static_cast<uint32_t>(FoliageSourceSlot::Count)];

        // サブシステム（GEngine配下で実体保持）
        RenderResources m_RenderResources;
        RenderThread m_RenderThread;

        // 解像度
        uint32_t m_Width = 1280;
        uint32_t m_Height = 720;

        // 設定
        bool m_bVSyncEnabled = true;
        float m_RenderScale = 1.0f;
        bool m_bMultiThreadedRendering = true;

        // デバッグ設定
        bool m_bShowBoundingBoxes = false;

        // 統計
        RenderingStats m_Stats;

        // フレームタイミング
        double m_LastFrameTime = 0.0;
        double m_TotalTime = 0.0;

        // 初期化フラグ
        bool m_bInitialized = false;
        bool m_bAsyncAssetProducersQuiesced = false;

        // ========================================
        // 画面の大きさ・垂直同期・HDR・内部解像度の倍率の保留
        // ========================================

        // 各項目の最後の値を次の BeginFrame でまとめて反映する。
        Thread::Atomic<bool> m_bResizePending{false};
        Thread::Atomic<uint32_t> m_PendingWidth{0};
        Thread::Atomic<uint32_t> m_PendingHeight{0};
        Thread::Atomic<bool> m_bVSyncPending{false};
        Thread::Atomic<bool> m_bPendingVSync{true};
        Thread::Atomic<bool> m_bRenderScalePending{false};
        Thread::Atomic<float> m_PendingRenderScale{1.0f};

        // 予約と取り出しはゲームスレッドだけで行い、方式と輝度を一組で扱う。
        HdrPresentationSettings m_PendingHdrPresentation;
        bool m_bHdrPresentationPending = false;

        // ========================================
        // pre-device-teardown フック（device 解放直前・RenderThread 停止後に1回）
        // ========================================
        PreDeviceTeardownHook m_PreDeviceTeardownHook = nullptr;
        void *m_PreDeviceTeardownContext = nullptr;
    };

} // namespace NorvesLib::Core::Rendering
