#pragma once

#include "CameraLateUpdate.h"
#include "Input/GameInputSettings.h"
#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Scene/PhysicsLayerTable.h"
#include <cstdint>

#if defined(NORVES_GAME_AUDIO)
#include "Audio/ISoundSystem.h"
#include "Gameplay/Audio/GameAudioInputs.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Gameplay/Audio/AudioSmokeScenario.h"
#endif
#endif

#include "Core/Public/Application/ApplicationHandlerBase.h"

#include "Bridge/BridgeRuntimeState.h"
#include "Bridge/BridgeServerHost.h"
#include "Bridge/NorvesLibBridgeAdapter.h"
#include "Cutscene/GameCutsceneBridge.h"
#include "Debug/CameraScriptCapture.h"
#include "Debug/GeometrySettleTrace.h"
#include "Debug/MapCapture.h"
#include "Debug/MultiViewCapture.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Rendering/CaptureSession.h"
#endif
#include "Debug/SequenceFrameCapture.h"
#include "GameModes/AssetPreview/AssetPreviewLayout.h"
#include "GameModes/Rendering3DTest/M9WorldAcceptance.h"
#include "Pause/PauseMenu.h"
#include "Save/ProgressSaveData.h"
#include "Scenes/FreeCameraRig.h"
#include "Scenes/SceneCatalog.h"
#include "Scenes/SceneCycleSmoke.h"
#include "Scenes/SceneViewSwitch.h"
#include "Scripting/M6ScriptSmokeController.h"
#include "Session/GameSession.h"
#include "UI/GameUiHost.h"
#include "UI/Map/MapRuntime.h"
#include "World/FastTravel/FastTravelRuntime.h"
#include "Debug/DebugCameraOverride.h"
#include "Debug/DebugToolInput.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Input/IInputController.h"
#endif

#if defined(NORVES_ENABLE_IMGUI)
#include "Debug/DebugVisImGuiView.h"
#include "Debug/EngineStatsImGuiView.h"
#include "Debug/TuningImGuiView.h"
#include "Gameplay/Level/LevelEditView.h"
#include "Pause/PauseMenuView.h"
#endif

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Core::GameMode
{
    class GameModeStateMachine;
} // namespace NorvesLib::Core::GameMode

namespace Game::Gameplay::Audio
{
    class GameAudioInputs;
} // 名前空間 Game::Gameplay::Audio

namespace Game
{

    /**
     * @brief ゲームアプリケーションハンドラ
     *
     * ゲーム固有のアプリケーションイベントを処理します。
     */
    class GameApplicationHandler : public NorvesLib::Core::Application::ApplicationHandlerBase
    {
    public:
        GameApplicationHandler() = default;
        virtual ~GameApplicationHandler() = default;

        // ライフサイクルイベント
        virtual bool OnPreInitialize(
            const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& args) override;
        virtual bool OnInitialize() override;
        virtual void OnPostInitialize() override;
        virtual void OnUpdate(float deltaTime) override;
        void OnLateUpdate(float deltaTime) override;
        virtual void OnPreRender() override;
        virtual void OnPostRender() override;
        virtual void OnPreShutdown() override;
        virtual void OnShutdown() override;
        NorvesLib::Core::Application::ECloseRequestResponse OnCloseRequested() override;

        // フォーカスイベント
        virtual void OnFocusGained() override;
        virtual void OnFocusLost() override;
        virtual NorvesLib::ECursorMode ResolveCursorMode(NorvesLib::ECursorMode requested) const override;

        // GameModeステートマシン作成
        virtual NorvesLib::Core::Container::TUniquePtr<NorvesLib::Core::GameMode::IStateMachine>
        CreateGameModeStateMachine() override;

        /**
         * @brief シミュレーション進行ゲート（Core の Tick から参照される）。
         *
         * Bridge の runtime 状態（Edit/Playing は進行、Paused/Stopped は停止）を反映する。
         * @return シミュレーションを進行してよいなら true。
         * @note Bridge 無効時は常に true（従来挙動）。ゲームスレッドから呼ばれる。
         */
        bool ShouldAdvanceSimulation() const override;

        /**
         * @brief Bridge runtime 状態のアクセサ（adapter がゲームスレッド上から呼ぶ）。
         * @return 現在の Bridge runtime 状態。
         * @note ゲームスレッド上からのみアクセスすること。
         */
        Game::Bridge::BridgeRuntimeState GetBridgeRuntimeState() const { return m_BridgeRuntimeState; }
        /**
         * @brief Bridge runtime 状態を設定する（adapter がゲームスレッド上から呼ぶ）。
         * @param state 設定する Bridge runtime 状態。
         * @note ゲームスレッド上からのみアクセスすること。
         */
        void SetBridgeRuntimeState(Game::Bridge::BridgeRuntimeState state) { m_BridgeRuntimeState = state; }

        /**
         * @brief テクスチャアセットルートのアクセサ（Bridge adapter がゲームスレッド上から呼ぶ）。
         * @return 設定済みのアセットルート（未設定なら空）。
         * @note ゲームスレッド上からのみアクセスすること。借用参照（adapter は保持しない）。
         */
        const NorvesLib::Core::Container::String &GetTextureAssetRoot() const { return m_TextureAssetRoot; }
        /**
         * @brief テクスチャアセット manifest パスのアクセサ（Bridge adapter がゲームスレッド上から呼ぶ）。
         * @return 設定済みの manifest パス（未設定なら空）。
         * @note ゲームスレッド上からのみアクセスすること。借用参照（adapter は保持しない）。
         */
        const NorvesLib::Core::Container::String &GetTextureAssetManifestPath() const { return m_TextureAssetManifestPath; }

        /**
         * @brief 起動時に構成された asset manifest を同期再読込する。
         * @return runtime が同一 immutable snapshot を受理した場合だけ true。
         * @note 失敗時は現在の snapshot を変更しない。ゲームスレッド上からのみ呼ぶこと。
         */
        bool ReloadConfiguredAssetManifest();

        /**
         * @brief クック済みのマニフェストを使えないとき、マニフェストの無い
         * AssetSystem を「クック済みを使う前提」で入れる。
         * @note ばらの元画像の
         * root（m_TextureLooseAssetRoot）を読み、読んだ各パスに
         * TEXTURE_COOKED_MISSING を1回ずつ警告する。
         */
        void InstallCookedManifestUnavailableAssetSystem();

        bool PrepareM9WorldAssets();

        /**
         * @brief --scene・--scene-view の指定をシーンの一覧と照合して確定する（OnPreInitialize の最後に呼ぶ）。
         * @return 起動を続けてよいなら true。未知の id・視点はエラーをログに出して既定へ落とし、true を返す。
         *         --ai-nav-smoke・--ai-scent-smoke との併用など、解決できない指定だけ false。
         */
        bool ResolveStartupScene();
        /**
         * @brief --capture-views の視点の列をシーンの視点と照合して決める（ResolveStartupScene から呼ぶ）。
         * @param pScene シーンの定義。ランチャーなら nullptr（撮れるのは既定の視点だけ）
         * @param sceneReport シーンの報告へ足す行（未知の視点・実行中に切り替えられないシーンなど）
         * @return 撮影を続けてよいなら true。未知の視点・重複・切り替えられないシーンでの複数の視点は false
         */
        bool ResolveCaptureViews(const Game::Scenes::SceneDescriptor *pScene, NorvesLib::Core::Container::String &sceneReport);
        /// --m9-world-smoke の資産の準備が、反映を待つ仕事を残しているか
        bool HasPendingM9WorldWork() const;
        bool HasPendingAssetConsumers() const override;
        Game::Input::GameInputSettings& GetInputSettings() { return m_InputSettings; }
        const Game::Input::GameInputSettings& GetInputSettings() const { return m_InputSettings; }

        /// 起動時に定義を読み込んだ足音と環境音の入力の持ち主を返す。音声を組み込まないビルドでは nullptr。
        /// 四足を出す GameMode は registerMode の生成関数でこのポインタを受け取り、四足を作った後に AttachQuadruped(World, GameModeScope, Entity) を呼ぶ。入力元と照会先はそのときに作られ、その GameMode の後始末で外れる。GameThread 専用。
        Game::Gameplay::Audio::GameAudioInputs* GetAudioInputs()
        {
#if defined(NORVES_GAME_AUDIO)
            return &m_AudioInputs;
#else
            return nullptr;
#endif
        }

        const Game::Gameplay::Audio::GameAudioInputs* GetAudioInputs() const
        {
#if defined(NORVES_GAME_AUDIO)
            return &m_AudioInputs;
#else
            return nullptr;
#endif
        }

        const NorvesLib::Core::Scene::PhysicsLayerTable& GetPhysicsLayers() const { return m_PhysicsLayers; }

        /**
         * @brief Bridge 読み取り用の immutable asset snapshot を取得する。
         * @return 現在保持中の snapshot。未構成または未受理なら null。
         * @note by-value で返し、呼び出し中の snapshot 寿命を保持する。
         */
        NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Asset::AssetSystem>
        GetAssetSystemSnapshot() const;

        /**
         * @brief クック済みのマニフェストに、テクスチャの論理パス（"Assets/..."
         * でもよい）の項目があるか。
         * @note マニフェストを読んでいない（クック済みを使わない）ときは常に
         * false。
         */
        bool IsTextureCooked(const NorvesLib::Core::Container::String &logicalPath) const;

    private:
        bool WriteStartupSceneReport(const char *sceneId, const NorvesLib::Core::Container::String &sceneReport) const;
        bool FinishPendingSceneAssetCheck();

        bool ProvideSaveSnapshot(NorvesLib::Core::Container::String& payloadUtf8);
        bool ConsumeSavePayload(NorvesLib::Core::Container::Span<const uint8_t> payloadUtf8);
        void ResetProgressForNewGame();
        void RestoreLoadedProgress();
        // 前のプレイの撃破の保留と遭遇領域の実行状態を消す。進行データを適用する前に呼ぶ。
        void ClearEncounterRuntime();
        bool ApplyProgressSaveData();
        void RequestQuitConfirm();
        void CaptureMapProgress(Game::Save::ProgressSaveData& out);
        void WriteBackMapProgress();
        void ApplyMapProgress();
        void AttachSceneMap();
        void UpdateSceneMap();
        void BeginFastTravelScene();
        bool IsInteractPressed() const;
        void FailAudioSmoke(const char* reason);
        void UpdateAudioSmoke();
#if NORVES_BUILD_DEVELOPMENT
        /// デバッグの道具（Debug の文脈のポーズ・1 歩・フリーカメラ）を読み、フリーカメラを進める（OnUpdate の始めで呼ぶ）
        void UpdateDebugTools(float deltaTime);
#endif

        enum class AudioSmokeStage : uint8_t
        {
            Disabled,
            Ready,
            Footsteps,
            Draining,
            Complete,
            Failed,
        };
        bool m_bAudioSmoke = false;
        AudioSmokeStage m_AudioSmokeStage = AudioSmokeStage::Disabled;
#if defined(NORVES_GAME_AUDIO)
        NorvesLib::Modules::Audio::SoundInstanceHandle m_AudioSmokeRain;
        Game::Gameplay::Audio::GameAudioInputs m_AudioInputs;
#if NORVES_BUILD_DEVELOPMENT
        Game::Gameplay::Audio::AudioSmokeOptions m_AudioSmokeOptions;
        Game::Gameplay::Audio::AudioSmokeScenarioPtr m_AudioSmokeScenario;
#endif
#endif
        int64_t m_AudioSmokeNextFootstepNs = 0;
        int64_t m_AudioSmokeDrainStartNs = 0;
        uint32_t m_AudioSmokeFootstepsPlayed = 0;
        uint32_t m_AudioSmokeFootstepsFailed = 0;

        bool m_bGameFlow = false;
        Game::Session::GameSession m_GameSession;
        Game::Session::GameFlowConfig m_GameFlowConfig;
        Game::UI::GameUiHost m_UiHost;
        // 地図のデストラクタからも書き戻せるように、進行データを地図より後に破棄する。
        Game::Save::ProgressSaveData m_ProgressSaveData;
        // 地図の切り替えによる書き戻しで、ロード時の発見状況が変わらないようにする。
        Game::Save::ProgressSaveData m_PendingLoadedProgress;
        bool m_bHasPendingLoadedProgress = false;
        /// 全画面の地図とミニマップ、発見済みの格子を管理する
        Game::UI::Map::MapRuntime m_MapRuntime;
        Game::FastTravel::FastTravelRuntime m_FastTravel;
        NorvesLib::Core::Container::String m_SceneMapRegion;    // 現在のシーンの地域。空ならダミーの地図を使う。
        NorvesLib::Core::Container::String m_AttachedMapRegion; // 最後に取り付けを試みた地域。
        Game::Input::GameInputSettings m_InputSettings;
        NorvesLib::Core::Scene::PhysicsLayerTable m_PhysicsLayers;
        NorvesLib::Core::Container::TSharedPtr<CameraLateUpdateSlot> m_CameraLateUpdateSlot =
            NorvesLib::Core::Container::MakeShared<CameraLateUpdateSlot>();
#if NORVES_BUILD_DEVELOPMENT
        NorvesLib::Core::Container::TSharedPtr<CameraLateUpdateSlot> m_PreRenderSlot =
            NorvesLib::Core::Container::MakeShared<CameraLateUpdateSlot>();
#endif
        /**
         * @brief --bridge-port を解析する（OnPreInitialize から呼ぶ）。無効値は
         *        m_bBridgeEnabled=false のまま（Bridge 無効）にして警告ログを出すのみで、
         *        クラッシュさせない。
         * @param args コマンドライン引数列（args[0]=実行ファイル）。
         */
        void ParseBridgePortOption(
            const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& args);

        /**
         * @brief
         * 非同期の読み込みが落ち着いた最初の描画の後に、テクスチャとバッファの確保量を
         * VRAM_LEDGER として1回ログへ出す。
         * @note
         * 読み込み中を一度も見ないまま一定フレームが過ぎたときも、その時点で1回出す。
         */
        void LogVramLedgerOnce();

        /**
         * @brief ポーズメニューの開閉をエンジンへ反映し、決定された項目を実行する（OnUpdate から呼ぶ）。
         * @note 開いた間は入力の文脈をメニューにしてカーソルを出し、閉じたら戻す。
         */
        void UpdatePauseMenu();

        // ゲーム固有のメンバー変数
        bool m_bIsPaused = false;
        bool m_bHasTextureAssetRuntimeConfig = false;
        bool m_bRendering3DTestUseCookedModel = false;
        // --no-cooked-textures: クック済みを使わず、ばらの元画像を無圧縮で読む（見た目の比較用）。
        bool m_bNoCookedTextures = false;
        // 既定の build/CookedAssets/ を root にしたとき、マニフェストに無いテクスチャをばらで読む場所（Assets/）。
        // 空のときは root と同じ場所を読む（--texture-asset-root で明示したときの従来の動き）。
        NorvesLib::Core::Container::String m_TextureLooseAssetRoot;
        // 既定のクック済みの設定が使えず（マニフェストが無い・読めない）、全テクスチャをばらの元画像で読むとき true。
        // 読み込む各パスに TEXTURE_COOKED_MISSING を警告するため、マニフェストの無い AssetSystem を入れ直す。
        bool m_bCookedManifestUnavailable = false;
        NorvesLib::Core::Container::String m_TextureAssetRoot;
        NorvesLib::Core::Container::String m_TextureAssetManifestPath;
        NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Asset::AssetSystem> m_AssetSystemSnapshot;
        NorvesLib::Core::Container::String m_Rendering3DTestModelPath;
        Game::Scripting::M6ScriptSmokeController m_M6ScriptSmokeController;
        // --capture-sequence で、1回の起動の中の複数の描画フレームを撮る。
        Game::Debug::SequenceFrameCapture m_SequenceFrameCapture;
        // --capture-views で、1回の起動の中でシーンの複数の名前付き視点を順に撮る。
        Game::Debug::MultiViewCapture m_MultiViewCapture;
#if NORVES_BUILD_DEVELOPMENT
        /// --capture-session の JSON を読み込んだ撮影計画。
        NorvesLib::Core::Rendering::CaptureSessionPlan m_CaptureSessionPlan;
#endif
        // --map-capture でシーンを真上からタイルごとに撮る。
        Game::Debug::MapCapture m_MapCapture;
#if NORVES_BUILD_DEVELOPMENT
        // SceneReady の遷移ごとに、描画済みパケットの状態を一度だけ記録する。
        bool m_bPreviousSceneReady = true;
        bool m_bRTGIStateLogPending = false;
        uint64_t m_RTGIStateMinimumFrameNumber = 0;
        // --geom-settle-trace で、ジオメトリのページの読み込みが落ち着いた後の推移をログへ書く（開発ビルドだけ）
        Game::Debug::GeometrySettleTrace m_GeometrySettleTrace;
#endif
        /// 撮影役がシーンの GameMode へ出す、視点の切り替えの依頼の窓口（GameMode には非所有のポインタで渡す）
        Game::Scenes::SceneViewSwitch m_SceneViewSwitch;
        /// カメラの台本の撮影の段取り（epoch・capture・wait-ready）の窓口（GameMode には非所有のポインタで渡す）
        Game::Debug::CameraScriptCapture m_CameraScriptCapture;
        /// --capture-views=<視点,...|all> の値。空なら使わない
        NorvesLib::Core::Container::String m_CaptureViewsRequest;
        /// ResolveCaptureViews が決めた、撮る順の視点の名前（先頭が起動時の視点）
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> m_CaptureViewNames;
        NorvesLib::Core::Container::TSharedPtr<Game::GameModes::M9WorldAcceptanceConfig> m_M9WorldAcceptance;

        // 起動画面の非同期の読み込みが終わった後に VRAM_LEDGER を1回だけログへ出すための状態。
        bool m_bVramLedgerLogged = false;
        bool m_bVramLedgerSawPending = false;
        uint32_t m_VramLedgerFrameCount = 0;

        // Bridge（NorvesEditor 連携）。adapter は host より長生きする必要があるため、
        // 宣言順を adapter → host にしてデストラクト順（host → adapter）を保証する。
        /** @brief Bridge（NorvesEditor 連携）が有効かどうか。 */
        bool m_bBridgeEnabled = false;
        /** @brief Bridge サーバーの待受ポート（1-65535、0 は無効）。 */
        uint16_t m_BridgePort = 0;
        /** @brief NorvesLib 用エンジンアダプタ。host より長生きする（宣言順で保証）。 */
        Game::Bridge::NorvesLibBridgeAdapter m_BridgeAdapter;
        /** @brief Bridge サーバーホスト（受信スレッドと送受信を所有）。 */
        Game::Bridge::BridgeServerHost m_BridgeHost;

        /**
         * @brief Bridge runtime（play/pause/stop）状態。既定は Edit（従来挙動）。
         * @note m_bIsPaused（フォーカス由来のポーズ）とは別概念なので流用しない。
         */
        Game::Bridge::BridgeRuntimeState m_BridgeRuntimeState = Game::Bridge::BridgeRuntimeState::Edit;

        bool m_bAnimationDebugRequested = false;
        bool m_bFurDebugRequested = false;
        uint32_t m_FurDebugShellCount = 0;
        float m_FurDebugWetness = -1.0f;
#if NORVES_BUILD_DEVELOPMENT
        float m_CoatShakeAtSeconds = -1.0f;
#endif
        bool m_bPoseModifiersOffRequested = false;
        bool m_bAINavSmoke = false;
        bool m_bAIPerceptionSmoke = false;
        bool m_bAIFollowSmoke = false;
        bool m_bAIScentSmoke = false;
        NorvesLib::Core::Container::String m_AIScentCapturePath;
        float m_AIScentFogDensity = 0.0f;
        NorvesLib::Core::Container::String m_SaveDirectoryOverride;
#if NORVES_BUILD_DEVELOPMENT
        NorvesLib::Core::Container::String m_CinematicShowcaseScene;
        /// --cutscene-edit=<path> で指定された、編集するカットシーンの JSON のパス。空なら編集の道具を開かない。
        NorvesLib::Core::Container::String m_CutsceneEditPath;
        double m_CinematicShowcaseSkipAtSeconds = -1.0;
        bool m_bCinematicShowcaseSkipAtSet = false;
#endif
        /// --scene=<id> で指定された起動シーンの id。空なら既定のシーン（ResolveStartupScene が決める）
        NorvesLib::Core::Container::String m_StartupSceneId;
        /// ランチャーから始めるか（--scene を省いた起動、--scene=launcher、--scene-cycle-smoke）。ResolveStartupScene が決める
        bool m_bLauncherStartup = false;
        /// --scene-view=<name> で指定された名前付き視点。空ならシーンの既定の視点
        NorvesLib::Core::Container::String m_StartupSceneView;
        /// --scene-report=<path> で指定された、シーンの解決結果（未知の id・視点、欠けた資産）の出力先。空なら書かない
        NorvesLib::Core::Container::String m_SceneReportPath;
        /// マニフェストの読み込みを待つシーンと、先に報告した視点などの行
        const Game::Scenes::SceneDescriptor *m_pPendingAssetCheckScene = nullptr;
        NorvesLib::Core::Container::String m_PendingSceneReport;
        /// --camera-script=<file>（開発ビルドだけ）で指定された、自由飛行カメラへ流す入力の台本。空なら流さない
        NorvesLib::Core::Container::String m_CameraScriptPath;
        /// --camera-path-time=<秒> で指定された、起動時にカメラパスの途中へ置く時刻。負なら置かない
        float m_CameraPathTime = -1.0f;
        /// --camera-path-play（開発ビルドだけ）: カメラパスを持つシーンで、組み立てが済んだところからパスを再生する
        bool m_bCameraPathPlay = false;
        /// asset-preview で使うモデル・骨格・クリップ・時刻の指定。
        Game::GameModes::AssetPreviewArguments m_AssetPreviewArguments;
#if NORVES_BUILD_DEVELOPMENT
        /// sandbox の合成スキンの体数（0 は配置しない）
        uint32_t m_SkinnedCrowdCount = 0;
        /// 姿勢の並列評価（-1 は指定なし、0 は無効、1 は有効）
        int8_t m_ParallelPose = -1;
        /// 並列にする最小数と 1 回の取り出し数（0 は指定なし）
        uint32_t m_ParallelPoseMinCount = 0;
        uint32_t m_ParallelPoseGrain = 0;
        /// --grassland-scatter-stress で指定された、合成する散布の本数（0 なら通常の散布）。
        uint32_t m_GrasslandScatterStressCount = 0;
        /// --grassland-forest で森の配置を切り替える。
        bool m_bGrasslandForest = true;
        bool m_bGrasslandForestSet = false;
        /// --grassland-streaming で草原をセル単位で出し入れする。
        bool m_bGrasslandStreaming = false;
        /// --streaming-snap-test=<x>,<z> で組み立て後にスナップロードと自由飛行カメラの移動を一度行う。
        bool m_bStreamingSnapTest = false;
        /// スナップロードの目的地のワールド X・Z 座標[m]。
        float m_StreamingSnapTestX = 0.0f;
        float m_StreamingSnapTestZ = 0.0f;
        /// --grassland-wither で円形の枯れ源を配置する。
        bool m_bGrasslandWither = false;
        /// 枯れ源の中心のワールド X 座標[m]。
        float m_GrasslandWitherX = 0.0f;
        /// 枯れ源の中心のワールド Z 座標[m]。
        float m_GrasslandWitherZ = 0.0f;
        /// 枯れ源の内側の半径[m]。
        float m_GrasslandWitherRadius = 0.0f;
        /// --grassland-wither-roundtrip で入場時に枯れ度マップを保存して復元する。
        bool m_bGrasslandWitherRoundtrip = false;
        /// 指定時刻の撮影。状態は rig と共有し、PNG は OnPostRender で保存する
        double m_CameraPathCaptureTime = -1.0;
        Game::Scenes::CameraPathCaptureState m_CameraPathCapture;
        NorvesLib::Core::Container::String m_CameraPathCapturePngPath;
        uint32_t m_CameraPathCaptureWaitedFrames = 0;
        /// --gpu-particle-stress=<n> で指定された GPU の粒の数（0 は配置しない）。
        uint32_t m_GpuParticleStressCount = 0;
#endif
        /// --banana-count=<n> で指定された、バナナのシーンの本数（指定が無ければ既定。mega-stress は指定したときだけ置く）
        uint32_t m_BananaCount = 10000;
        bool m_bBananaCountSet = false;
        /// --stress-entities=<n> で指定された、負荷シーン mega-stress の Entity の数（指定が無ければ既定）
        uint32_t m_StressEntityCount = 2000;
        bool m_bStressEntityCountSet = false;
        /// --stress-moving-percent=<p> で指定された、mega-stress で毎フレーム動かす Entity の割合[%]（0〜100。既定 0 = 動かさない）
        float m_StressMovingPercent = 0.0f;
        bool m_bStressMovingPercentSet = false;
        /// --stress-moving-time=<秒> で指定された、動く Entity の動きの開始時刻の底上げ（撮影で時刻を変えるため。既定 0）
        float m_StressMovingStartTime = 0.0f;
        /// --stress-stream-cell=<m> で指定された、mega-stress で読み込み・解放する区画の一辺[m]（0 = 行わない）
        float m_StressStreamCellMeters = 0.0f;
        bool m_bStressStreamCellSet = false;
        /// --stress-stream-period=<秒> で指定された、区画を 1 つ出入りさせる周期
        float m_StressStreamPeriod = 1.0f;
        /// --stress-batch-cells: mega-stress の区画の動かない Entity を区画ごとの散布 1 つにまとめる
        bool m_bStressBatchCells = false;
        /// --open-scene-info（開発ビルドだけ）: バナナのシーンを情報表示を出した状態で始める
        bool m_bOpenSceneInfo = false;
        /// --scene-cycle-smoke=<id,...> の検査（ランチャーとシーンの間を周回して、資源が増えないことを確かめる）
        Game::Scenes::SceneCycleSmoke m_SceneCycle;
        /// ポーズメニュー（ランチャー以外のシーンで Esc・Start で開く。ランチャーは入場でこれを無効にする）
        Game::Pause::PauseMenu m_PauseMenu;
#if NORVES_BUILD_DEVELOPMENT
        struct CollisionAuditInput final : NorvesLib::Core::Input::IInputController
        {
            bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
            const char* DebugName() const override { return "CollisionAuditInput"; }
            bool bRequested = false;
        };
        CollisionAuditInput m_CollisionAuditInput;
#endif
        /// ポーズメニューを使う起動か。ImGui が使え、撮影・自動実行（--capture-png・--exit-after-frames）でないとき。
        /// --open-pause-menu（開発ビルドだけ）の起動は撮影でも使う
        bool m_bPauseMenuWanted = false;
        /// ポーズメニューを入力ルーターと ImGui へ登録済みか
        bool m_bPauseMenuRegistered = false;
        /// ポーズメニューが開いた状態をエンジン（入力文脈・カーソル・撮影への重ね）へ反映済みか
        bool m_bPauseMenuApplied = false;
        /// 反映のためにメニュー用の入力文脈を積んだか（閉じるときに外す）
        bool m_bPauseMenuPushedContext = false;
        /// --open-pause-menu: 起動して数フレーム後に開く（開発ビルドだけ。撮影で開いた状態を確かめるのに使う）
        bool m_bOpenPauseMenuAtStartup = false;
        uint32_t m_PauseMenuTickCount = 0;
#if defined(NORVES_ENABLE_IMGUI)
        Game::Pause::PauseMenuView m_PauseMenuView{&m_PauseMenu};
#endif
        /// Engine がステートマシンを解放するまで、カットシーンのホストが借りる通知窓口を保持する。
        Game::Cutscene::GameCutsceneBridge m_CutsceneBridge;
        /// CreateGameModeStateMachine が作ったステートマシン（非所有。Engine が所有する。OnPreShutdown で外す）
        NorvesLib::Core::GameMode::GameModeStateMachine *m_pGameModeStateMachine = nullptr;
#if NORVES_BUILD_DEVELOPMENT
        /// どのシーンでも使えるデバッグのフリーカメラ（有効な間だけ主カメラを上書きする）
        Game::Debug::DebugCameraOverride m_DebugCameraOverride;
        /// デバッグの道具のキーを、Debug の文脈が上にない場面でも受け取る
        Game::Debug::DebugToolInput m_DebugToolInput;
#endif
#if defined(NORVES_ENABLE_IMGUI)
        bool m_bImGuiRequested = false;
        bool m_bEngineStatsImGuiViewRegistered = false;
        Game::Debug::EngineStatsImGuiView m_EngineStatsImGuiView;
#if NORVES_BUILD_DEVELOPMENT
        // 起動引数の解析時は作成の要求。初期化後は asset-preview 用に作成できた場合だけ真。
        bool m_bAssetPreviewCanvas = false;
        bool m_bDebugVisImGuiViewRegistered = false;
        Game::Debug::DebugVisImGuiView m_DebugVisImGuiView;
        bool m_bTuningImGuiViewRegistered = false;
        Game::Debug::TuningImGuiView m_TuningImGuiView;
#endif
        bool m_bLevelEditViewRegistered = false;
        Game::LevelEdit::LevelEditView m_LevelEditView;
#endif
    };

} // namespace Game
