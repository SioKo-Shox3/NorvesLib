#include "GameApplicationHandler.h"
#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Application/IWindow.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Asset/CookedAudioFormat.h"
#include "Core/Public/Asset/CookedSkeletalFormat.h"
#include "Core/Public/Component/MeshComponent.h"
#include "Core/Public/Ecs/EcsWorld.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Input/InputMapper.h"
#include "Core/Public/Input/InputRouter.h"
#include "Core/Public/Input/InputSystem.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/PlatformPaths.h"
#include "Core/Public/Save/GameStateStore.h"
#include "Core/Public/Save/SaveService.h"
#include "Core/Public/Rendering/PathTracingExrOutput.h"
#include "Core/Public/Rendering/PostProcessStack.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "Core/Public/Rendering/FrameCaptureTypes.h"
#include "Core/Public/Rendering/FurTypes.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Debug/CapturedFramePng.h"
#include "Core/Public/Rendering/ToneMappingPass.h"
#include "Core/Public/Resource/SkinnedMeshResource.h"
#include "Cutscene/GameCutsceneHost.h"
#include "Cutscene/GameCutsceneLibrary.h"
#include "GameModes/AISmoke/AINavSmokeMode.h"
#include "GameModes/AISmoke/AIPerceptionSmokeMode.h"
#include "GameModes/AISmoke/AIFollowSmokeMode.h"
#include "GameModes/AISmoke/AIScentSmokeMode.h"
#include "GameModes/CutsceneVideo/CutsceneVideoMode.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Rendering/GpuParticle/GpuParticleFrame.h"
#include "GameModes/AssetPreview/AssetPreviewMode.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseMode.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseScenes.h"
#include "Scenes/UiGalleryMode.h"
#include "Scenes/UiGalleryOptions.h"
#endif
#include "Gameplay/Camera/FollowCameraComponent.h"
#include "Gameplay/Locomotion/QuadrupedLocomotionComponent.h"
#include "Gameplay/Scent/ScentGameplay.h"
#include "Gameplay/Physics/GamePhysicsLayers.h"
#include "Input/CursorPolicy.h"
#include "Input/GameHapticsSettings.h"
#include "Input/GameInputActions.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Engine/ApplicationProcessor.h"
#include "Debug/DebugToolActions.h"
#endif
#include "Save/ProgressionSaveBridge.h"
#include "Save/VegetationSaveBridge.h"
#include "Settings/AccessibilityController.h"
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>
#include <utility>

// GameMode関連
#include "Core/Public/GameMode/GameModeStateMachine.h"
#include "Core/Public/GameMode/GameModeId.h"
#include "Core/Public/GameMode/GameModeParams.h"
#include "GameModes/GameModeIds.h"
#include "GameModes/Flow/TitleMode.h"
#include "GameModes/Flow/InGameMode.h"
#include "GameModes/Flow/PauseMenuMode.h"
#include "GameModes/Flow/ConfirmQuitMode.h"
#include "GameModes/Flow/EndingMode.h"
#include "GameModes/Rendering3DTest/Rendering3DTestMode.h"
#include "GameModes/MemoryAgingTest/MemoryAgingTestMode.h"
#include "GameModes/Launcher/LauncherMode.h"
#include "GameModes/MegaBananas/MegaBananasMode.h"
#include "GameModes/MegaStress/MegaStressMode.h"
#include "GameModes/Sandbox/SandboxMode.h"
#include "GameModes/Grassland/GrasslandMode.h"
#include "GameModes/InteriorLight/InteriorLightMode.h"
#include "GameModes/MaterialGallery/MaterialGalleryMode.h"
#include "GameModes/Wasteland/WastelandMode.h"
#include "Scenes/SceneAssetAvailability.h"
#include "Scenes/SceneCatalog.h"

// モジュールシステム第1段1C-ii: --dummy-overlay ゲートで描画ダミーモジュールを登録する。
// 別 static lib(NorvesModule_Dummy)の自由関数を明示参照し、Core 在駐の ModuleRegistry へ
// 登録する(リンク引込も兼ねる)。フラグ無しでは一切登録せず seam は完全 no-op。
#include "Core/Public/Module/ModuleRegistry.h"
#include "DummyModule/DummyRenderModule.h"
#include "Physics/IPhysicsModule.h"
#include "Gameplay/IGameplayModule.h"
#include "AI/IAIModule.h"
#include "Gameplay/World/EncounterService.h"
#include "Gameplay/World/InteractionService.h"
#include "Gameplay/Progression/DefeatGate.h"

#if defined(NORVES_GAME_AUDIO)
#include "Audio/AudioClipResource.h"
#include "Audio/AudioGameModeOwner.h"
#include "Audio/IAudioModule.h"
#endif
#if defined(NORVES_GAME_STORE)
#include "Store/IStoreModule.h"
#endif
#include "Cinematic/CameraDirector.h"
#include "Cinematic/CutsceneGameMode.h"
#include "Cinematic/ICinematicModule.h"
#include "Cinematic/PostProcessLayers.h"
#include "Cinematic/PostProcessLocationGameMode.h"
#include "Cinematic/PostProcessWeatherMap.h"
#include "Video/IVideoModule.h"
#include "UI/Map/MapProgressSave.h"
#include "UI/Map/MapSceneEntryGameMode.h"
#include "World/FastTravel/ObservedGameMode.h"
#include "UI/Screens/SettingsModel.h"

// モジュールシステム第2段 B-i: --imgui ゲートで ImGui モジュールを登録する。
// 別 static lib(NorvesModule_ImGui)の自由関数を明示参照し、Core 在駐の ModuleRegistry
// へ登録する(リンク引込も兼ねる)。NORVES_ENABLE_IMGUI OFF ビルドでは本ヘッダも登録も
// 一切無く、--imgui は未処理=完全 no-op(素ビルド byte-for-byte 不変)。
#if defined(NORVES_ENABLE_IMGUI)
#include "ImGuiModule/ImGuiModule.h"
#include "ImGuiModule/IImGuiView.h"
#endif

using namespace NorvesLib::Core::Container;
using namespace NorvesLib::Core::Engine;
using namespace NorvesLib::Core::GameMode;
using namespace NorvesLib::Core;

namespace Game
{
    namespace
    {
#if defined(NORVES_GAME_AUDIO)
        void ApplyUserVolumes(const NorvesLib::Core::Save::UserSettings& settings)
        {
            if (auto* audio = NorvesLib::Modules::Audio::FindAudioModule(
                    NorvesLib::Core::Module::GetModuleRegistry()))
            {
                auto& sound = audio->GetSoundSystem();
                sound.SetMasterVolume(settings.MasterVolume);
                sound.SetCategoryVolume(NorvesLib::Modules::Audio::SoundCategory::Effect, settings.EffectVolume);
                sound.SetCategoryVolume(NorvesLib::Modules::Audio::SoundCategory::Ambience, settings.AmbienceVolume);
            }
        }
#endif

        constexpr const TCHAR *kTextureAssetRootOption = TEXT("--texture-asset-root");
        constexpr const TCHAR *kTextureAssetManifestOption = TEXT("--texture-asset-manifest");
        constexpr const TCHAR *kRendering3DTestModelOption = TEXT("--rendering3dtest-model");
        constexpr const TCHAR *kRendering3DTestUseCookedModelOption = TEXT("--rendering3dtest-use-cooked-model");
        // --rendering3dtest-model-source=cooked|gltf: 起動画面の岩・小屋をクック済み（NVMESH v1・BC・VT）で読むか、glTF の実行時の経路で読むか。
        // 既定は cooked（クック済みが無ければ glTF へ戻して警告する）。gltf は見た目・VRAM の比較用。
        constexpr const TCHAR *kRendering3DTestModelSourceOption = TEXT("--rendering3dtest-model-source=");
        // --rendering3dtest-big-sphere-source=cooked|runtime: 起動画面の大きな球をクック済み（NVMESH v1）で読むか、実行時に生成するか。
        // 既定は cooked（クック済みが無ければ実行時の生成へ戻して警告する）。runtime は見た目・起動時間の比較用。
        constexpr const TCHAR *kRendering3DTestBigSphereSourceOption = TEXT("--rendering3dtest-big-sphere-source=");
        constexpr const TCHAR *kRendering3DTestBoardSmokeCountOption = TEXT("--rendering3dtest-board-smoke-count");
        constexpr const TCHAR *kRendering3DTestBillboardSmokeCountOption = TEXT("--rendering3dtest-billboard-smoke-count");
        constexpr const TCHAR *kRendering3DTestImpostorSmokeCountOption = TEXT("--rendering3dtest-impostor-smoke-count");
        constexpr const TCHAR *kRendering3DTestInstancedMeshCountOption = TEXT("--rendering3dtest-instanced-mesh-count");
        constexpr const TCHAR *kRendering3DTestLayerCompositeSmokeOption = TEXT("--rendering3dtest-layer-composite-smoke");
        constexpr const TCHAR *kRendering3DTestPhysicsSmokeOption = TEXT("--rendering3dtest-physics-smoke");
        // --sky-occlusion: すべてのシーンで空の遮蔽を有効にする。
        constexpr const TCHAR *kSkyOcclusionOption = TEXT("--sky-occlusion");
        // --accessibility=<path> で撮影用の設定を読み込む。見本は Assets/Config/accessibility_{off,subtle,strong}.example.json。
        constexpr const TCHAR *kAccessibilityOption = TEXT("--accessibility=");
#if NORVES_BUILD_DEVELOPMENT
        // --sun-shadow-auto-disable-lux=<lux>: 太陽の地表照度が指定値を下回ると太陽の影を省く（0 は省かない）。
        constexpr const TCHAR *kSunShadowAutoDisableLuxOption = TEXT("--sun-shadow-auto-disable-lux=");
        constexpr const TCHAR *kForceInputDeviceOption = TEXT("--force-input-device=");
#endif
        // --sky-occluder-demo: Rendering3DTest に空の遮蔽物を配置する。
        constexpr const TCHAR *kSkyOccluderDemoOption = TEXT("--sky-occluder-demo");
        constexpr const TCHAR* kM9WorldSmokeOption = TEXT("--m9-world-smoke");
#if !defined(NORVES_GAME_AUDIO) || !NORVES_BUILD_DEVELOPMENT
        constexpr const TCHAR* kAudioSmokeOption = TEXT("--audio-smoke");
#endif
        constexpr const TCHAR* kBridgePortOption = TEXT("--bridge-port");
        // 値を取らない bare フラグ(--enable-canvas-view と同類)。指定時のみ描画ダミー
        // モジュールを登録する不変条件ゲート。
        constexpr const TCHAR *kDummyOverlayOption = TEXT("--dummy-overlay");
        // 値を取らない bare フラグ(第2段 B-i)。指定時のみ ImGui モジュールを登録する
        // 不変条件ゲート。NORVES_ENABLE_IMGUI ビルドでのみ有効に処理される。
        constexpr const TCHAR *kImGuiOption = TEXT("--imgui");
        // --open-pause-menu: 起動して数フレーム後にポーズメニューを開く（開発ビルドだけ。値を取らない）。
        // 撮影の起動はポーズメニューを出さないが、この指定があれば撮影でも使い、開いた状態を撮れる。
        constexpr const TCHAR *kOpenPauseMenuOption = TEXT("--open-pause-menu");
        // 撮影・自動実行の起動（--capture-png・--capture-sequence・--exit-after-frames）はポーズメニューを出さない。
        constexpr const TCHAR *kCapturePngOption = TEXT("--capture-png=");
        constexpr const TCHAR *kExitAfterFramesOption = TEXT("--exit-after-frames=");
        // --open-pause-menu で開くまでに待つ OnUpdate の回数（シーンの入場とフォントの用意を待つ）
        constexpr uint32_t kPauseMenuStartupOpenTick = 3;
        // ポーズメニューの入力の優先度。シーンの入力（PriorityGame とその上のピッキング）より上、
        // デバッグの入力マスク（PriorityDebugOverlayMask）より下
        constexpr int32_t kPauseMenuInputPriority = NorvesLib::Core::Input::InputRouter::PriorityGame + 100;
        constexpr const TCHAR *kDefaultRendering3DTestModelPath = TEXT("Assets/Models/boulder_01_4k.gltf/boulder_01_4k.gltf");
        constexpr uint32_t kRendering3DTestMaxInstancedMeshCount = 200u;
        uint32_t s_Rendering3DTestBoardSmokeCount = 0;
        uint32_t s_Rendering3DTestBillboardSmokeCount = 0;
        uint32_t s_Rendering3DTestImpostorSmokeCount = 0;
        uint32_t s_Rendering3DTestInstancedMeshCount = 0;
        bool s_bRendering3DTestLayerCompositeSmoke = false;
        bool s_bRendering3DTestPhysicsSmoke = false;
        bool s_bPostProcessProfileArgument = false;
        bool s_bSkyOcclusion = false;
        String s_AccessibilityOverridePath;
#if NORVES_BUILD_DEVELOPMENT
        float s_SunShadowAutoDisableLux = -1.0f;
        Game::Scenes::UiGalleryOptions s_UiGalleryOptions;
        String s_CinematicVideoId;
#endif
        bool s_bSkyOccluderDemo = false;
        // --scene=<id>: ランチャーを飛ばして直接入るシーン（Scenes/SceneCatalog.h の id。launcher でランチャー）。引数なしの起動はランチャー。
        // --scene-view=<name>: そのシーンの名前付き視点。どちらも未知の値はエラーをログに出して既定へ落ちる。
        constexpr const TCHAR *kSceneOption = TEXT("--scene=");
        // --load-scene=<論理パス,...>: Sandbox に直接入り、シーン・Prefab を指定順に加算する。
        // sandbox 以外の --scene と併用した場合は --scene を優先する。
        constexpr const TCHAR *kLoadSceneOption = TEXT("--load-scene=");
        Container::VariableArray<Container::String> s_LoadScenePaths;
        constexpr const TCHAR *kSceneViewOption = TEXT("--scene-view=");
        // --scene-report=<path>: シーンの解決結果（未知の id・視点、欠けた資産）をテキストで書き出す。
        // ログを書かない構成（Release）でも撮影スクリプトが資産の欠けを検査できるよう、ログとは別に出す。
        constexpr const TCHAR *kSceneReportOption = TEXT("--scene-report=");
        // --map-capture=<spec.json>: シーンを真上からタイルごとに撮る（Debug/MapCapture.h）。
        // --scene・--capture-png・--capture-deterministic が必要。--capture-png 自体は書かれない。
        // --window-size と --render-scale=1 でバックバッファを spec に合わせる。
        // 自由飛行カメラの無いシーンでは終了コード 1 で終了する。
        constexpr const TCHAR *kMapCaptureOption = TEXT("--map-capture=");
#if NORVES_BUILD_DEVELOPMENT
        // --map-smoke は --scene で指定したシーンで地図を開き、経路の発見を確認する。
        constexpr const TCHAR *kMapSmokeOption = TEXT("--map-smoke");
#endif
        // --capture-views=<視点,...|all>: 1回の起動で、シーンの名前付き視点を順に撮る（決定的な撮影と併せて使う）。
        // all は既定の視点（default）と残りの全視点。先頭が起動時の視点で、--scene-view とは併用しない。
        // 保存先は --capture-png のパスのフォルダの <視点>.png（HDR は .exr）（--capture-png 自身はこの撮影が書く。Debug/MultiViewCapture.h）。
        // 2つ以上の視点は、実行中に視点を置き直せるシーン（自由飛行カメラのシーン）だけで撮れる。
        constexpr const TCHAR *kCaptureViewsOption = TEXT("--capture-views=");
        // --capture-session=<json>: 名前付き視点かカメラ経路を、撮影セッションの JSON に従って撮る（開発ビルドだけ）。
        constexpr const TCHAR *kCaptureSessionOption = TEXT("--capture-session=");
        // --capture-session-output=<dir>: 撮影セッションの出力先を差し替える。
        constexpr const TCHAR *kCaptureSessionOutputOption = TEXT("--capture-session-output=");
        // --capture-views-settle-frames=<n>: --capture-views で視点を置き直してから、撮る手順（落ち着きの判定・エポック）を始めるまでに
        // 待つ描画フレーム数（既定 MultiViewCapture::kDefaultViewSettleRenderedFrames）
        constexpr const TCHAR *kCaptureViewsSettleFramesOption = TEXT("--capture-views-settle-frames=");
        // --capture-hdr: --capture-views の視点ごとに、同じフレームのブルーム前のシーンの色を HDR として PNG の横へ書く
        // （開発ビルドだけ。1 視点の --capture-png は ApplicationProcessor が同じ引数で書く）
        constexpr const TCHAR *kCaptureHdrOption = TEXT("--capture-hdr");
        // --capture-aov: --capture-views の視点ごとに、同じフレームの GBuffer の生の値を浮動小数の画像として PNG の横へ書く
        // （開発ビルドだけ。1 視点の --capture-png は ApplicationProcessor が同じ引数で書く）
        constexpr const TCHAR *kCaptureAovOption = TEXT("--capture-aov");
        // --atmosphere-dump: --capture-views の視点ごとに、同じフレームの空と霞の値（空の LUT・表・決めた視線の空気遠近と
        // 高さフォグ・地表の照度）を浮動小数のファイルとして PNG の横へ書く（開発ビルドだけ。--capture-views と併せて使う）。
        // 書き出しのパスは描画の初期化の前に環境変数 NORVES_ATMOSPHERE_DUMP=1 で頼む（Core の AtmosphereProbePass）
        constexpr const TCHAR *kAtmosphereDumpOption = TEXT("--atmosphere-dump");
        // --cloud-dump: --capture-views の視点ごとに、同じフレームの雲の密度場（3D ノイズの格子・世界の位置からの引き方・時刻・
        // 風のずれ）と照明の入力、決めた画素の視線の雲の透過率と散乱光を PNG の横へ書く（開発ビルドだけ。--capture-views と
        // 併せて使う）。書き出しのパスは描画の初期化の前に環境変数 NORVES_CLOUD_DUMP=1 で頼む（Core の CloudProbePass）
        constexpr const TCHAR *kCloudDumpOption = TEXT("--cloud-dump");
        // --wasteland-cloud-opacity: --cloud-dump の書き出しの横へ、同じフレーム・同じ定数で画面の全画素の雲だけの不透明度と
        // 地形のマスクを 32 bit 浮動小数の画像として書く（開発ビルドだけ。--cloud-dump と併せて使う）。
        // 描画の初期化の前に環境変数 NORVES_CLOUD_OPACITY=1 で CloudProbePass に頼む
        constexpr const TCHAR *kCloudOpacityOption = TEXT("--wasteland-cloud-opacity");
        // --geom-settle-trace=<秒>: ジオメトリのページの読み込みが落ち着いた後の推移を、1 秒ごとに GEOM_SETTLE_TRACE の行へ
        // 決めた秒数だけ書き、書き終えてから --capture-png で撮る（開発ビルドだけ。Debug/GeometrySettleTrace.h）
        constexpr const TCHAR *kGeomSettleTraceOption = TEXT("--geom-settle-trace=");
        constexpr uint32_t kGeomSettleTraceMaxSeconds = 600;
        // --exit-after-rendered-frames=<n>: ApplicationProcessor の、落ち着いてから撮るまでの描画フレーム数（--capture-views も同じ数で撮る）
        constexpr const TCHAR *kExitAfterRenderedFramesOption = TEXT("--exit-after-rendered-frames=");
        // ApplicationProcessor の --capture-png が、落ち着いてから撮るまでに描く既定のフレーム数（kCapturePngDefaultSettledRenderedFrames）
        constexpr uint64_t kCapturePngDefaultSettledRenderedFrames = 60;
        // --camera-script=<file>: 自由飛行カメラか Rendering3DTest の軌道カメラへ決まった入力を流す台本（開発ビルドだけ。
        // 書式は Input/CameraScript.h。軌道カメラへの写し方は GameModes/Rendering3DTest/Rendering3DTestCameraScript.h）。
        // 撮影で「この操作でここへ動く」を再現するのに使う。
        constexpr const TCHAR *kCameraScriptOption = TEXT("--camera-script=");
        // --camera-path-time=<秒>: カメラパスを持つシーンで、起動時の視点をパスのこの時刻の位置と向きにする（停止した状態。撮影用）。
        constexpr const TCHAR *kCameraPathTimeOption = TEXT("--camera-path-time=");
        // --camera-path-play: カメラパスを持つシーンで、組み立てが済んだところからパスを再生したままにする（開発ビルドだけ。
        // 値を取らない。開始の時刻は --camera-path-time、無ければ 0 秒。計測でパスを飛ぶ負荷を撮るのに使う）。
        constexpr const TCHAR *kCameraPathPlayOption = TEXT("--camera-path-play");
        // sandbox の合成スキンと姿勢の並列設定（開発ビルドだけ）
        constexpr const TCHAR *kSkinnedCrowdOption = TEXT("--skinned-crowd");
        constexpr const TCHAR *kParallelPoseOption = TEXT("--parallel-pose");
        constexpr const TCHAR *kParallelPoseMinOption = TEXT("--parallel-pose-min");
        constexpr const TCHAR *kParallelPoseGrainOption = TEXT("--parallel-pose-grain");
        // --camera-path-capture-time=<秒>: 再生を固定刻みで進め、指定時刻の画面を撮る（開発ビルドだけ）。
        constexpr const TCHAR *kCameraPathCaptureTimeOption = TEXT("--camera-path-capture-time=");
        // --banana-count=<n>: mega-bananas のバナナの本数（1〜kMaxBananaCount。既定 kDefaultBananaCount）。
        // mega-stress では、指定したときだけ同じ配置のバナナ n 本を個別の Entity と同時に置く（混在の負荷）。
        constexpr const TCHAR *kBananaCountOption = TEXT("--banana-count=");
#if NORVES_BUILD_DEVELOPMENT
        // --gpu-particle-stress=<n>: Rendering3DTest のカメラ前に置く GPU の粒の数（1〜262144）。
        constexpr const TCHAR *kGpuParticleStressOption = TEXT("--gpu-particle-stress=");
#endif
        // --stress-entities=<n>: mega-stress の Entity の数（1〜kMaxStressEntityCount。既定 kDefaultStressEntityCount）。
        constexpr const TCHAR *kStressEntitiesOption = TEXT("--stress-entities=");
        // --stress-moving-percent=<p>: mega-stress で毎フレーム動かす Entity の割合[%]（0〜100。既定 0）。
        // --stress-moving-time=<秒>: 動く Entity の動きの時刻の底上げ（撮影で時刻を変えるための指定。既定 0）。
        constexpr const TCHAR *kStressMovingPercentOption = TEXT("--stress-moving-percent=");
        constexpr const TCHAR *kStressMovingTimeOption = TEXT("--stress-moving-time=");
        // --stress-stream-cell=<m>: mega-stress で、この一辺[m]の区画ごとに Entity を読み込み・解放する（0 = 行わない。既定 0）。
        // --stress-stream-period=<秒>: 区画を 1 つ出入りさせる周期（既定 kDefaultStressStreamPeriod）。
        constexpr const TCHAR *kStressStreamCellOption = TEXT("--stress-stream-cell=");
        constexpr const TCHAR *kStressStreamPeriodOption = TEXT("--stress-stream-period=");
        // --stress-batch-cells: mega-stress の区画の動かない Entity を、区画ごとに散布（MegaGeometryScatterComponent）1 つにまとめて
        // 出し入れする（--stress-stream-cell と一緒に使う。値を取らない）。
        constexpr const TCHAR *kStressBatchCellsOption = TEXT("--stress-batch-cells");
        // --mass-budget-rows=<n>・--mass-budget-ms=<ms>: 散布の作成・反映・解放を 1 フレームに進める行の数と時間[ms]の予算
        // （既定 Ecs::kDefaultMassRowsPerFrame・kDefaultMassMillisecondsPerFrame。ms の 0 は時間で止めない）。
        constexpr const TCHAR *kMassBudgetRowsOption = TEXT("--mass-budget-rows=");
        constexpr const TCHAR *kMassBudgetMsOption = TEXT("--mass-budget-ms=");
        bool s_bMassBudgetSet = false;
        NorvesLib::Core::Ecs::EcsMassBudget s_MassBudget;
        // --mega-lod-error-px=<px>: MegaGeometry の LOD を選ぶ誤差の閾値（画素）を替える（開発ビルドだけ。計測用）。
        // 大きい値にすると全インスタンスが根の段で描かれる。環境変数 NORVES_MEGA_LOD_ERROR_PX と同じ効き方をする。
#if NORVES_BUILD_DEVELOPMENT
        constexpr const TCHAR *kMegaLodErrorPxOption = TEXT("--mega-lod-error-px=");
#endif
        // --geometry-request-capacity=<件数>: ジオメトリのページの要求の列の 1 枚の容量を替える（開発ビルドだけ。撮影用）。
        // 環境変数 NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY と同じ効き方をする（描画側が既定の容量〜1048576 に限る）。
#if NORVES_BUILD_DEVELOPMENT
        constexpr const TCHAR *kGeometryRequestCapacityOption = TEXT("--geometry-request-capacity=");
#endif
        // --render-parallel-record=on|off: 監査したパスを区間ごとのリストへ同時に記録するか（既定 on）。
        // off では全パスを 1 本のリストへ記録する。環境変数 NORVES_RENDER_PARALLEL_RECORD（1 で on）で描画側へ渡す。
        constexpr const TCHAR *kRenderParallelRecordOption = TEXT("--render-parallel-record=");
#if NORVES_BUILD_DEVELOPMENT
        // --gt-pacing=on|off: GameThread が前のパケットを RenderThread が受け取るまで待つか（既定 on。開発ビルドだけ）。
        // off では待たず、受け取られていないパケットを捨てて最新に差し替える。環境変数 NORVES_GT_PACING（0 で off）で描画側へ渡す。
        constexpr const TCHAR *kGameThreadPacingOption = TEXT("--gt-pacing=");
        // --frame-arena-initial-kb=<n>: フレームの持ち主の CPU から書ける領域の 1 ページの大きさ（KiB。開発ビルドだけ）。
        // 小さくするとページを足す道を通せる。環境変数 NORVES_FRAME_ARENA_INITIAL_KB で描画側へ渡す（最初のフレームで 1 回だけ読む）。
        constexpr const TCHAR *kFrameArenaInitialKbOption = TEXT("--frame-arena-initial-kb=");
        // --rg-transient-slots=<n>: RenderGraph の一時の資源のスロットの数（1 から 4。開発ビルドだけ）。飛行中のフレームの数より
        // 多くすると、描画先の texture がフレームごとに替わる形を作れる。環境変数 NORVES_RG_TRANSIENT_SLOTS で描画側へ渡す。
        constexpr const TCHAR *kRenderGraphTransientSlotsOption = TEXT("--rg-transient-slots=");
        // --frames-in-flight=<n>: 重ねて描くフレームの数（1 か 2。既定 2。開発ビルドだけ。Release は常に 2）。
        // 1 にすると、前のフレームの GPU の完了を待ってから次のフレームを記録する。環境変数 NORVES_FRAMES_IN_FLIGHT で描画側へ渡す。
        constexpr const TCHAR *kFramesInFlightOption = TEXT("--frames-in-flight=");
#endif
        // --engine-checks=<名前,...>: 開発ビルドの検査（Debug/EngineChecks.h）を名前で有効にする。結果は ENGINE_CHECK の行でログへ出る。
        // --engine-checks-selftest-fail: 配線の確認用の検査 ENGINE_CHECK_SELFTEST を fail で報告させる（落ちる出力の確認用）。
        constexpr const TCHAR *kEngineChecksOption = TEXT("--engine-checks=");
        constexpr const TCHAR *kEngineChecksSelfTestFailOption = TEXT("--engine-checks-selftest-fail");
        bool s_bEngineChecksSelfTestFail = false;
        bool s_bEngineChecksSelfTestReported = false;
        // --mega-scene-full-sync: MegaGeometry の同期を全量にする（ECS の全行を毎フレーム公開し直し、パケットは配列を全量で写す）。
        // 変わった行だけの同期（既定）との見比べと切り戻しに使う。値を取らない。
        constexpr const TCHAR *kMegaSceneFullSyncOption = TEXT("--mega-scene-full-sync");
        bool s_bMegaSceneFullSync = false;
        // --display-check=scene|ramp: 表示変換の照合の撮影（開発ビルドだけ。Scripts/Terrain/ReferenceCheck.py --display）。
        // どちらもブルーム（レンズダートを含む）と FXAA のパスを外し、撮影の PNG を、HDR に表示変換を掛けただけの値にする。
        // ramp はさらにトーンマップの入力を色の階段にする（ToneMappingPass::SetDisplayRampInput）。
        constexpr const TCHAR *kDisplayCheckOption = TEXT("--display-check=");
        enum class DisplayCheckMode
        {
            None,
            Scene,
            Ramp,
        };
        DisplayCheckMode s_DisplayCheckMode = DisplayCheckMode::None;
        // --wasteland-common-light・--common-light-case=sun|sky・--wasteland-gray-plate: 荒野の大気を切った共通の照明と灰色の板
        // （開発ビルドだけ。Game/GameModes/Wasteland/WastelandCommonLight.h、Scripts/Terrain/ReferenceCheck.py --plate）
        constexpr const TCHAR *kWastelandCommonLightOption = TEXT("--wasteland-common-light");
        constexpr const TCHAR *kCommonLightCaseOption = TEXT("--common-light-case=");
        constexpr const TCHAR *kWastelandGrayPlateOption = TEXT("--wasteland-gray-plate");
        // --wasteland-gray-material: 地形の材質を CommonLight.json の灰色に替える（Scripts/Terrain/ReferenceCheck.py --gray）
        constexpr const TCHAR *kWastelandGrayMaterialOption = TEXT("--wasteland-gray-material");
        Game::GameModes::WastelandCommonLight::Options s_WastelandCommonLight;
        // --wasteland-hide=<clouds+foliage+rocks+gravel+buildings+aerial+fog の組み合わせ、または all・all-but-building・
        // all-but-plant>: 荒野から比べるために外すもの（Game/GameModes/Wasteland/WastelandMode.h の WastelandHide）。
        // all-but-building は前哨地の建物 1 棟だけを残す（Scripts/Terrain/ReferenceCheck.py --building）。all-but-plant は草・低木の
        // 代わりに比べる低木 1 株だけを置く（ReferenceCheck.py --plant。株のメッシュの書き出しは開発ビルドだけ）。
        // シーンの設定なので Release でも効く
        constexpr const TCHAR *kWastelandHideOption = TEXT("--wasteland-hide=");
        uint32_t s_WastelandHideMask = 0;
        // --wasteland-finest-lod: 正解の絵との比較のため、仮想化ジオメトリの LOD を最も細かい段に固定する（開発ビルドだけ）。
        // LOD を選ぶ誤差の閾値を受け付ける最小（kFinestLodErrorPx 画素）にし、誤差 0 の段 0 以外を描かせない。
        // 見える範囲の段 0 のページが常駐しきるよう、VRAM の予算のジオメトリの取り分を kFinestLodGeometryShare（VT は 3）に上げ、
        // ページはメッシュと同じ塊にしか置けず、最も細かい段では 1 つのメッシュのページが 1 GB の塊を超えるので、塊を
        // kFinestLodGeometryBlockMb にし、メッシュを kFinestLodGeometryPoolSpread 個の塊へ見込みの少ない順に分け置いて、
        // 塊ごとのページの置き場を分け合わせる（塊ごとの置き場の見込みは既定のまま）。
        // 環境変数 NORVES_MEGA_LOD_ERROR_PX で描画側へ渡すので、--mega-lod-error-px と一緒に使わない（後に書いた方が効く）。
        // --wasteland-export-terrain=<フォルダ>: 地形の区画の LOD 0 を PLY で書き出す（開発ビルドだけ。WastelandTerrainExport.h）
        constexpr const TCHAR *kWastelandFinestLodOption = TEXT("--wasteland-finest-lod");
        constexpr const char *kFinestLodErrorPx = "1e-06";
        constexpr const char *kFinestLodGeometryShare = "255";
        // 最も細かい段の地形は 1 視点で 3 万ページ近くを使い、既定の容量（32768）では余裕が無いので、要求の列の容量
        // （NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY）を広げる
        constexpr const char *kFinestLodPageRequestCapacity = "131072";
        // ジオメトリのプールの塊の大きさ（MB。NORVES_GEOMETRY_POOL_BLOCK_MB。描画側が maxStorageBufferRange に抑える）
        constexpr const char *kFinestLodGeometryBlockMb = "4095";
        // 区画を分け置く塊の数（NORVES_GEOMETRY_POOL_SPREAD）。1 つの塊の置き場（約 3.5 GB）に収まらない視点の需要を 2 つの塊へ分ける
        constexpr const char *kFinestLodGeometryPoolSpread = "2";
        // 可視クラスタの列の容量と区間の描画コマンドの上限（NORVES_MEGA_VISIBLE_LIST_CAPACITY・NORVES_MEGA_MAX_DRAW_COUNT）。
        // 既定はどちらも 1 << 22 で、ref_cliff_02 は最も細かい段で約 663 万クラスタを描く
        constexpr const char *kFinestLodClusterCapacity = "8388608";
        constexpr const TCHAR *kWastelandExportTerrainOption = TEXT("--wasteland-export-terrain=");
        bool s_bWastelandFinestLod = false;
        // --wasteland-cliff-detail=off: 地形の形の切り分けの撮り比べのため、崖の細部（Tools/AssetCook/TerrainCliffDetail.cpp の
        // 細分と押し出し）を焼かなかった区画（Assets/AssetSets/WastelandTerrainCliffOff.json）に差し替える（開発ビルドだけ）。
        // =on は既定と同じ
        constexpr const TCHAR *kWastelandCliffDetailOption = TEXT("--wasteland-cliff-detail=");
        bool s_bWastelandCliffDetailOff = false;
        // --wasteland-talus-limit=off: 灰色の材質の撮影で崖錐の岩を視点の近くに限る制限を外し、既定の描画と同じく全部を置く
        // （開発ビルドだけ。地形の形の切り分けの撮り比べで崖錐の塊を残す）。=on は既定と同じ
        constexpr const TCHAR *kWastelandTalusLimitOption = TEXT("--wasteland-talus-limit=");
        bool s_bWastelandTalusLimitOff = false;
        String s_WastelandExportTerrainDir;
        // --wasteland-export-placement=<path>: 置いた物（崖錐の岩・草と低木・石と礫）の配置を JSON で書く（開発ビルドだけ。
        // WastelandPlacementExport.h）
        constexpr const TCHAR *kWastelandExportPlacementOption = TEXT("--wasteland-export-placement=");
        String s_WastelandExportPlacementPath;
        // --capture-png のパスのフォルダ（開発ビルドだけ）。低木 1 株の撮影（--wasteland-hide=all-but-plant）が比べる株のメッシュを
        // そこへ書く（Game/GameModes/Wasteland/WastelandMode.h の m_CaptureDirectory）
        String s_WastelandCaptureDir;
        // --wasteland-aa=fxaa|taa|none・--wasteland-render-scale=<0.5〜1>: 遠景のぼけの切り分けの撮影で、荒野のアンチエイリアシングと
        // 内部解像度を替える（開発ビルドだけ。Scripts/Terrain/ReferenceCheck.py --blur-static）。none は最初のフレームの前に
        // メインの SceneView のポストの FXAA のパスを止める（シーンを出ても戻さない）
        // --terrain-mip-bias=<-4〜4>・--terrain-anisotropy=<1〜16>: 地形の材質のサンプラーのミップの偏りと異方性の上限（開発ビルドだけ。
        // 環境変数 NORVES_TERRAIN_MIP_BIAS・NORVES_TERRAIN_MAX_ANISOTROPY で描画側へ渡す。Rendering/TerrainSamplerOverride.h）
        constexpr const TCHAR *kWastelandAntiAliasingOption = TEXT("--wasteland-aa=");
        constexpr const TCHAR *kWastelandRenderScaleOption = TEXT("--wasteland-render-scale=");
        constexpr const TCHAR *kTerrainMipBiasOption = TEXT("--terrain-mip-bias=");
        constexpr const TCHAR *kTerrainAnisotropyOption = TEXT("--terrain-anisotropy=");
        // --rtgi-bounce=on|off: RTGI の照り返し（光線が当たった面からの光）を切る（開発ビルドだけ）。off は当たりの色を 0 にし、
        // 外れた光線の空の光は残す（RTGI を切ると IBL・DDGI へ替わるので、照り返しの量は入・切の差で測る。
        // Scripts/Terrain/ReferenceCheck.py --bounce）。環境変数 NORVES_RTGI_BOUNCE で描画側（LightingPass）へ渡す
        constexpr const TCHAR *kRTGIBounceOption = TEXT("--rtgi-bounce=");
        // --rt-gi=on|off: 開発ビルドでレイトレーシングと DDGI をまとめて切り替える。
        constexpr const TCHAR *kRTGIOption = TEXT("--rt-gi=");
        // --rtgi-specular=on|off: off は鏡面の環境光を RTGI の光線で遮らない変更前の経路（空の前計算 × 反射率 × 画面空間の鏡面 AO）で
        // 描く（開発ビルドだけ。同じ Game.exe・同じ焼いた地形で鏡面の遮りの前後を撮り比べる。InteriorLightReference.md）。
        // 環境変数 NORVES_RTGI_SPECULAR で描画側（LightingPass）へ渡す
        constexpr const TCHAR *kRTGISpecularOption = TEXT("--rtgi-specular=");
        // --wasteland-rtgi-non-caster-occlusion=on|off: 荒野で RTGI の拡散の光線を影を落とさない崖錐の岩にも当てるか（開発ビルドだけ。
        // 既定 on。off は直す前の印で描き、GPU 時間の前後を同じビルドで測る。WastelandOcclusion.md の「直す原因」）
        constexpr const TCHAR *kWastelandRTGINonCasterOcclusionOption = TEXT("--wasteland-rtgi-non-caster-occlusion=");
        bool s_bWastelandRTGINonCasterOcclusion = true;
        // --taa-current-weight=<0.01〜1>・--taa-clip-gamma=<0.25〜8>・--taa-sharpen=<0〜1>: TAA の現在の色の割合・履歴をクリップする箱の
        // 半幅・書き戻しのシャープ化の強さ（開発ビルドだけ。遠景のエイリアスの撮り比べ。環境変数 NORVES_TAA_CURRENT_WEIGHT・
        // NORVES_TAA_CLIP_GAMMA・NORVES_TAA_SHARPEN で描画側へ渡す。Rendering/TemporalAAParamOverride.h）。
        // --taa-jitter-scale=<0〜1>: サブピクセルのジッタに掛ける倍率（開発ビルドだけ。0 はジッタを掛けずに履歴を貯める。
        // ジッタで描かれる中身が変わる経路の切り分け。環境変数 NORVES_TAA_JITTER_SCALE）
        // --taa-geometry-lod-scale=<0.125〜1>: TAA の View で MegaGeometry の LOD の誤差の閾値に掛ける倍率（開発ビルドだけ。
        // 1 は TAA の無い View と同じ段。変更前の段との撮り比べ。環境変数 NORVES_TAA_GEOMETRY_LOD_SCALE）
        // --taa-history-sharpness=<0〜1.5>・--taa-resample-current-weight=<0.01〜1>: 履歴を再投影して読む 3 次の補間の鋭さ（0.5 が
        // Catmull-Rom）と、補間で最もぼける画素の現在の色の割合（開発ビルドだけ。動いたときの細部の欠けの撮り比べ。環境変数
        // NORVES_TAA_HISTORY_SHARPNESS・NORVES_TAA_RESAMPLE_CURRENT_WEIGHT）
        struct TemporalAAParamOption
        {
            const TCHAR *Prefix;
            const char *EnvName;
            float Minimum;
            float Maximum;
        };
        constexpr TemporalAAParamOption kTemporalAAParamOptions[] = {
            {TEXT("--taa-current-weight="), "NORVES_TAA_CURRENT_WEIGHT", 0.01f, 1.0f},
            {TEXT("--taa-clip-gamma="), "NORVES_TAA_CLIP_GAMMA", 0.25f, 8.0f},
            {TEXT("--taa-sharpen="), "NORVES_TAA_SHARPEN", 0.0f, 1.0f},
            {TEXT("--taa-jitter-scale="), "NORVES_TAA_JITTER_SCALE", 0.0f, 1.0f},
            {TEXT("--taa-geometry-lod-scale="), "NORVES_TAA_GEOMETRY_LOD_SCALE", 0.125f, 1.0f},
            {TEXT("--taa-history-sharpness="), "NORVES_TAA_HISTORY_SHARPNESS", 0.0f, 1.5f},
            {TEXT("--taa-resample-current-weight="), "NORVES_TAA_RESAMPLE_CURRENT_WEIGHT", 0.01f, 1.0f},
        };
        // --vram-geometry-share=<1〜65535>: VRAM の予算のジオメトリの取り分（VT は 3。既定 1。開発ビルドだけ）。2 倍の解像度の撮影は
        // 描画先が大きく取り分の目標が縮み、ページの塊を足せずに要求が残るので広げる（何を描くかは変えない）。
        // 環境変数 NORVES_VRAM_GEOMETRY_SHARE で描画側へ渡す（--wasteland-finest-lod と一緒なら後に書いた方が効く）
        constexpr const TCHAR *kVramGeometryShareOption = TEXT("--vram-geometry-share=");
        Game::GameModes::WastelandAntiAliasing s_WastelandAntiAliasing = Game::GameModes::WastelandAntiAliasing::Default;
        float s_WastelandRenderScale = 1.0f;
        // --open-scene-info: mega-bananas を起動時から情報表示（H キーの表示）を出した状態にする（開発ビルドだけ。値を取らない）。
        // 撮影の起動は ImGui を使わないが、この指定があれば撮影でも使い、表示を撮れる。
        constexpr const TCHAR *kOpenSceneInfoOption = TEXT("--open-scene-info");
        // --scene-cycle-smoke=<id,...>: ランチャーと指定のシーンの間を周回し、資源の数が増えないことを確かめる。
        // --scene-cycle-count=<n>: その周回数（既定 3。2 以上で1周目と比べる）。
        constexpr const TCHAR *kSceneCycleSmokeOption = TEXT("--scene-cycle-smoke=");
        constexpr const TCHAR *kSceneCycleCountOption = TEXT("--scene-cycle-count=");
        // --startup-camera=<yaw>,<pitch>,<arm>: 起動時のカメラ（SpringArm の角度[度]と腕の長さ）。
        constexpr const TCHAR *kStartupCameraOption = TEXT("--startup-camera=");
        bool s_bRendering3DTestHasStartupCamera = false;
        float s_Rendering3DTestStartupCamera[3] = {0.0f, 0.0f, 0.0f};
        // --rain=<0〜1>: 雨の強さ。--wetness=<0〜1>: 地表の濡れ。
        // --cloud-cover=<0〜1>: 均一な曇天の度合い。--wind=<方位>,<速さ>,<突風>: 風（0〜360 度、0〜100 m/s、0〜1）。
        // --cloud-cover-sweep=<frames>: 開発ビルドで雲量を指定フレーム数で 0 から 1 へ動かす。
        // --sun-sweep=<開始の度>,<終わりの度>,<秒>: 開発ビルドで太陽の高度を連続して動かす。
        // --environment-preset=<name>: 気象のプリセット。明示の値をプリセットに重ねる。
        // どれかがあればシーンの準備の後に気象を有効にして当てる。無ければ気象は無効のまま。
        // --clock: 太陽をゲーム時刻から、天候を種の予定表から決める（既定は無効）。
        // 次の 3 つは --clock と一緒に使う。
        // --time-of-day=<0〜24>: 時計の開始時刻（時。既定 12）。24 は 0 に巻く。
        // --weather-seed=<0〜4294967295>: 天候の予定表の種（既定 0）。
        // --time-scale=<0〜3600>: 時計の倍率（既定 1）。
        constexpr const TCHAR* kClockOption = TEXT("--clock");
        constexpr const TCHAR* kTimeOfDayOption = TEXT("--time-of-day=");
        constexpr const TCHAR* kWeatherSeedOption = TEXT("--weather-seed=");
        constexpr const TCHAR* kTimeScaleOption = TEXT("--time-scale=");
        constexpr Environment::EnvironmentOverrideScope kGameArgumentsOverrideScope = 0x47414D45u;
        bool s_bClock = false;
        bool s_bHasTimeOfDay = false;
        float s_TimeOfDayHours = 12.0f;
        bool s_bHasWeatherSeed = false;
        uint32_t s_WeatherSeed = 0;
        bool s_bHasTimeScale = false;
        float s_TimeScale = 1.0f;
        constexpr const TCHAR* kRainOption = TEXT("--rain=");
        constexpr const TCHAR* kWetnessOption = TEXT("--wetness=");
        constexpr const TCHAR* kCloudCoverOption = TEXT("--cloud-cover=");
        constexpr const TCHAR* kWindOption = TEXT("--wind=");
        constexpr const TCHAR* kEnvironmentPresetOption = TEXT("--environment-preset=");
#if NORVES_BUILD_DEVELOPMENT
        // 撮影用。指定時だけ基盤のレイヤーに Assets/PostProcess/<name>.ppprofile.json を置く。
        constexpr const TCHAR* kPostProcessProfileOption = TEXT("--postprocess-profile=");
#endif
        bool s_bHasRain = false;
        bool s_bHasWetness = false;
        bool s_bHasCloudCover = false;
        bool s_bHasWind = false;
        bool s_bHasEnvironmentPreset = false;
        float s_Rain = 0.0f;
        float s_Wetness = 0.0f;
        float s_CloudCover = 0.0f;
        float s_Wind[3] = {};
        Environment::EnvironmentTarget s_EnvironmentPresetTarget;
        bool s_bEnvironmentApplyPending = false;
        bool s_bRendering3DTestHasSunElevation = false;
        bool s_bRendering3DTestHasSunAzimuth = false;
#if NORVES_BUILD_DEVELOPMENT
        constexpr const TCHAR* kCloudCoverSweepOption = TEXT("--cloud-cover-sweep=");
        bool s_bHasCloudCoverSweep = false;
        uint32_t s_CloudCoverSweepFrames = 0;
        bool s_bCloudCoverSweepActive = false;
        uint32_t s_CloudCoverSweepElapsedFrames = 0;
        bool s_bCloudCoverSweepConflictWarned = false;
        constexpr const TCHAR* kSunSweepOption = TEXT("--sun-sweep=");
        bool s_bHasSunSweep = false;
        float s_SunSweep[3] = {};
        bool s_bSunSweepActive = false;
        float s_SunSweepElapsedSeconds = 0.0f;
#endif

        Environment::EnvironmentDataLocation ResolveEnvironmentPresetRoot()
        {
            // 気象のプリセット・環境データは選んだ資産のルートから読む（資産のルートが決まらなければ作業ディレクトリの Assets/）。
            return Environment::EnvironmentDataLocation::FromRuntimePaths(NorvesLib::Core::GEngine.GetRuntimePaths());
        }

        bool HasEnvironmentArguments()
        {
#if NORVES_BUILD_DEVELOPMENT
            if (s_bHasCloudCoverSweep || s_bHasSunSweep)
            {
                return true;
            }
#endif
            return s_bClock || s_bHasRain || s_bHasWetness || s_bHasCloudCover || s_bHasWind || s_bHasEnvironmentPreset;
        }

        void PrepareEnvironmentForGameMode(GameModeId id)
        {
            if (!HasEnvironmentArguments())
            {
                return;
            }
            // 遷移は Leave → 生成 → Enter で同じフレームの PublishTo より前に行われる。
            // 生成時に無効にし、新しいシーンが Enter で書く空・霧などを前の気象で潰さない。
            // プッシュで重ねるモードでも無効にして準備後に当て直すため、下のモードの気象は保持しない。
            if (NorvesLib::Core::Engine::GEngine != nullptr)
            {
                NorvesLib::Core::Engine::GEngine->GetEnvironment().Disable();
            }
#if NORVES_BUILD_DEVELOPMENT
            s_bCloudCoverSweepActive = false;
            s_bSunSweepActive = false;
#endif
            s_bEnvironmentApplyPending = (id != Game::GameModes::Launcher);
        }

        void ApplyPendingEnvironment()
        {
            if (!s_bEnvironmentApplyPending || NorvesLib::Core::Engine::GEngine == nullptr)
            {
                return;
            }
            auto& engine = *NorvesLib::Core::Engine::GEngine;
            if (!engine.GetDeterministicCapture().IsSceneReady())
            {
                return;
            }
            s_bEnvironmentApplyPending = false;
            auto& coordinator = engine.GetRenderWorld().GetRenderingCoordinator();
            const auto& sky = coordinator.GetSkyAtmosphere();
            const auto& fog = coordinator.GetVolumetricFogParameters();
            const auto& cloudLayer = coordinator.GetCloudLayer();
            const auto& wind = coordinator.GetWindParameters();
            auto& environment = engine.GetEnvironment();
#if NORVES_BUILD_DEVELOPMENT
            // 太陽の掃引の間は、空のパスに SKY_SWEEP の行を出させる。
            auto sceneSky = sky;
            sceneSky.bDebugLogSunSweep = s_bHasSunSweep;
#else
            const auto& sceneSky = sky;
#endif
            auto initial = Environment::MakeEnvironmentStateFromScene(sceneSky, fog, cloudLayer, wind);
            if (s_bClock)
            {
                initial.SunMode = Environment::EEnvironmentSunMode::Clock;
                initial.Seed = s_WeatherSeed;
                initial.GameTimeSeconds = s_TimeOfDayHours * 3600.0;
                initial.ClockTimeScale = s_TimeScale;
            }
            environment.Enable(initial, Environment::MakeEnvironmentSceneBase(sceneSky, fog, cloudLayer, wind));

            Environment::EnvironmentTarget target;
            if (s_bHasEnvironmentPreset)
            {
                target = s_EnvironmentPresetTarget;
            }
            else
            {
                target.Mask = 0;
                target.Values = environment.GetBaseState();
            }
            if (s_bHasRain)
            {
                target.Values.RainIntensity = s_Rain;
                target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::RainIntensity);
            }
            if (s_bHasWetness)
            {
                target.Values.Wetness = s_Wetness;
                target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::Wetness);
            }
            if (s_bHasCloudCover)
            {
                target.Values.CloudCover = s_CloudCover;
                target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::CloudCover);
            }
            if (s_bHasWind)
            {
                target.Values.WindDirectionYawDegrees = s_Wind[0];
                target.Values.WindBaseSpeed = s_Wind[1];
                target.Values.WindGustStrength = s_Wind[2];
                target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindDirectionYaw) |
                               Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindBaseSpeed) |
                               Environment::EnvironmentFieldBit(Environment::EEnvironmentField::WindGustStrength);
            }
#if NORVES_BUILD_DEVELOPMENT
            if (s_bHasCloudCoverSweep)
            {
                if (s_bClock)
                {
                    // 時計は雲量を毎フレーム予定表の値で書くので、スイープの目標と競合する。時計を優先する。
                    if (!s_bCloudCoverSweepConflictWarned)
                    {
                        LOG_WARNING("--cloud-cover-sweep は --clock と併用できないため無視します");
                        s_bCloudCoverSweepConflictWarned = true;
                    }
                }
                else
                {
                    if (s_bHasCloudCover && !s_bCloudCoverSweepConflictWarned)
                    {
                        LOG_WARNING("--cloud-cover-sweep と --cloud-cover の両方が指定されたため、スイープを優先します");
                        s_bCloudCoverSweepConflictWarned = true;
                    }
                    target.Values.CloudCover = 0.0f;
                    target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::CloudCover);
                    s_CloudCoverSweepElapsedFrames = 0;
                    s_bCloudCoverSweepActive = true;
                    LOG_INFO("CLOUD_COVER_SWEEP start frames=%u", s_CloudCoverSweepFrames);
                }
            }
            if (s_bHasSunSweep)
            {
                target.Values.SunAltitudeDegrees = s_SunSweep[0];
                target.Mask |= Environment::EnvironmentFieldBit(Environment::EEnvironmentField::SunAltitude);
                s_SunSweepElapsedSeconds = 0.0f;
                s_bSunSweepActive = true;
                LOG_INFO("SUN_SWEEP start from=%.3f to=%.3f seconds=%.3f", s_SunSweep[0], s_SunSweep[1], s_SunSweep[2]);
            }
#endif
            if (s_bClock)
            {
                if (target.Mask != 0)
                {
                    environment.PushOverride(kGameArgumentsOverrideScope, target);
                }
                if (s_bRendering3DTestHasSunElevation || s_bRendering3DTestHasSunAzimuth)
                {
                    environment.SetManualSunOverride(sky.SunAltitudeDegrees, sky.SunAzimuthDegrees);
                }
            }
            else
            {
                environment.SetImmediate(target);
            }
            const auto resolved = environment.Resolve();
            LOG_INFO("ENVIRONMENT_RESOLVED rain=%.3f wetness=%.3f cloud=%.3f wind=%.1f,%.2f,%.2f fog=%.5f discontinuity=%u",
                     resolved.Environment.RainIntensity, resolved.Environment.Wetness, resolved.Environment.CloudCover,
                     resolved.Wind.DirectionYawDegrees, resolved.Wind.BaseSpeed, resolved.Wind.GustStrength,
                     resolved.Fog.DensityAtBaseHeight, resolved.Environment.DiscontinuityId);
        }

        // --sun-elevation=<deg> / --sun-azimuth=<deg>: 起動時の空の太陽の仰角（-20〜90）と方位（-180〜180）。
        // --exposure-ev100=<ev>: 起動時の手動露出（EV100、-6〜24）。
        constexpr const TCHAR *kSunElevationOption = TEXT("--sun-elevation=");
        constexpr const TCHAR *kSunAzimuthOption = TEXT("--sun-azimuth=");
        constexpr const TCHAR *kExposureEV100Option = TEXT("--exposure-ev100=");
        // --height-fog-density=<1/m>: 起動画面の高さフォグの地面での密度（0で無効、0〜1）。見比べと調整に使う。
        constexpr const TCHAR *kHeightFogDensityOption = TEXT("--height-fog-density=");
        // --height-fog-falloff=<1/m>: 起動画面の高さフォグの高さ方向の減衰（0〜1）。見比べと調整に使う。
        constexpr const TCHAR *kHeightFogFalloffOption = TEXT("--height-fog-falloff=");
        // --orbit-degrees-per-second=<deg/s>: カメラを一定の速さで回す（-360〜360、撮影で動くカメラを確かめる）。
        constexpr const TCHAR *kOrbitDegreesPerSecondOption = TEXT("--orbit-degrees-per-second=");
        float s_Rendering3DTestOrbitDegreesPerSecond = 0.0f;
        // --camera-shutter-angle=<度>: 起動画面のカメラのシャッター角（0〜360、開発ビルドだけ。露出は変えず動きぼけだけに効く。既定 0 は動きぼけなし）。
        constexpr const TCHAR *kCameraShutterAngleOption = TEXT("--camera-shutter-angle=");
        float s_Rendering3DTestCameraShutterAngleDegrees = 0.0f;
        // --anti-aliasing=<taa|fxaa>: 起動画面のアンチエイリアシング（既定は taa）。
        constexpr const TCHAR *kAntiAliasingOption = TEXT("--anti-aliasing=");
        bool s_bRendering3DTestTemporalAA = true;
        // --render-scale=<0.5〜1>: 起動画面を内部解像度（画面解像度×倍率）で描いて拡大する（既定は1）。
        constexpr const TCHAR *kRenderScaleOption = TEXT("--render-scale=");
        float s_Rendering3DTestRenderScale = 1.0f;
        // --debug-draw-test-lines: 起動画面の大きな球を囲む箱をデバッグの線で毎フレーム描く（値を取らない）。
        // デバッグ描画が最終解像度でジッタ無しに描かれることを撮影で確かめるのに使う。
        constexpr const TCHAR *kDebugDrawTestLinesOption = TEXT("--debug-draw-test-lines");
        bool s_bRendering3DTestDebugDrawTestLines = false;
#if defined(NORVES_ENABLE_IMGUI)
        bool s_bRendering3DTestExplicitImGui = false;
#endif
        // --startup-skinned-probe: 検証用の骨付きのパネルを地面の上へ 1 枚置く（値を取らない。既定は置かない）。
        // ビジビリティバッファの経路でスキニングの塊が描かれることの撮影（-SkinnedProbe）に使う。
        constexpr const TCHAR *kStartupSkinnedProbeOption = TEXT("--startup-skinned-probe");
        bool s_bRendering3DTestSkinnedProbe = false;
        // --startup-skinned-probe-materials=<1|2>: 骨付きパネルの材質スロット数（既定 1）。
        constexpr const TCHAR *kStartupSkinnedProbeMaterialsOption = TEXT("--startup-skinned-probe-materials=");
        uint32_t s_Rendering3DTestSkinnedProbeMaterialCount = 1u;
        // --startup-scan-props=on|off: 起動画面の地面の外周に並べる高ポリのスキャン資産（Poly Haven）を置くか（既定は on）。
        // off は、スキャン資産を足す前と同じ描画量を撮って、足した分を差し引くための基準に使う。
        constexpr const TCHAR *kStartupScanPropsOption = TEXT("--startup-scan-props=");
        bool s_bRendering3DTestScanProps = true;
        // --stress-mega-instances=<N>: 置いたスキャン資産のメッシュを N 個、地面の奥へ格子に複製して置く（0 は置かない）。
        // MegaGeometry のインスタンスを増やしたときの GPU・CPU の時間を測るための一時の負荷（ジオメトリの負荷モードの前段）。
        constexpr const TCHAR *kStressMegaInstancesOption = TEXT("--stress-mega-instances=");
        uint32_t s_Rendering3DTestStressMegaInstances = 0;
        // --stress-geometry[=<N>]: ジオメトリの負荷モード。スキャン資産・岩・小屋・大きな球を、変換を変えて地面の外側へ
        // N 個（既定 300）並べ、カメラの軸をその中心へ移す。ジオメトリのページのストリーミングと追い出しを、
        // 絞った --vram-budget-mb で確かめるのに使う。0 は無効。
        constexpr const TCHAR *kStressGeometryOption = TEXT("--stress-geometry");
        constexpr const TCHAR *kStressGeometryValueOption = TEXT("--stress-geometry=");
        constexpr uint32_t kStressGeometryDefaultCount = 300u;
        uint32_t s_Rendering3DTestStressGeometryCount = 0;
        // --capture-sequence=<接頭辞> と --capture-sequence-rendered-frames=<n1,n2,...>: 1回の起動の中で、
        // アセットが落ち着いてから n 枚目の描画フレームの最終出力を <接頭辞><n>.png（HDR は .exr）に保存する。
        constexpr const TCHAR *kCaptureSequenceOption = TEXT("--capture-sequence=");
        constexpr const TCHAR *kCaptureSequenceRenderedFramesOption = TEXT("--capture-sequence-rendered-frames=");
        // --vram-budget-mb=<MB>: VRAM の上限（0 は上限なし）。RenderResources へ渡し、VRAM_BUDGET のログに出す。
        constexpr const TCHAR *kVramBudgetOption = TEXT("--vram-budget-mb=");
        uint32_t s_VramBudgetCapMb = 0;
        // --no-cooked-textures: クック済みのテクスチャ（build/CookedAssets/）を使わず、ばらの元画像を読む。
        constexpr const TCHAR *kNoCookedTexturesOption = TEXT("--no-cooked-textures");
        // --night: 起動画面を夜にする（空と空の太陽を消し、静的HDRの環境光を月明かり程度へ落とす。値を取らない）。
        constexpr const TCHAR *kNightOption = TEXT("--night");
        bool s_bRendering3DTestNight = false;
        // --debug-view=normal|clusters|lod|wireframe: 起動時のデバッグの表示（F3・F4・F5 で切り替えるものと同じ。既定は normal）。
        // MegaGeometry のクラスタの色・LOD の段・ワイヤーフレームを、--visibility-buffer の on と off で撮り比べる用。
        constexpr const TCHAR *kDebugViewOption = TEXT("--debug-view=");
        NorvesLib::Core::Rendering::DebugViewMode s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::Normal;
        // --virtual-texture=on|off: 起動画面の材質のアルベド・法線・ORM・高さを VT（sparse）で描くか。既定は on（sparse に対応しない GPU は全常駐へ戻る）。
        // off は VT を使わず、段1の全常駐で描く（見た目・VRAM の比較用）。
        constexpr const TCHAR *kVirtualTextureOption = TEXT("--virtual-texture=");
        bool s_bRendering3DTestVirtualTexture = true;
        // --rendering3dtest-model-source=gltf のとき true（岩・小屋を glTF の実行時の経路で読む）。
        bool s_bRendering3DTestModelSourceGltf = false;
        // --rendering3dtest-big-sphere-source=runtime のとき true（大きな球を実行時に生成する）。
        bool s_bRendering3DTestBigSphereRuntime = false;
        // --mega-occlusion=on|off: MegaGeometry（岩・小屋など）の遮蔽カリング（2パス）を使うか。既定は on。
        // off は遮蔽の判定なしの従来の1回の判定で描く（見た目・描画数の比較用）。
        constexpr const TCHAR *kMegaOcclusionOption = TEXT("--mega-occlusion=");
        bool s_bMegaOcclusion = true;
        // --geometry-streaming=on|off: ページを持つメッシュ（NVMESH v1.1。岩・小屋・スキャン資産・大きな球）を、根のページだけ常駐させて
        // 残りを要求から読み込むか。既定は on。off は全てのページを常駐させる（見た目・VRAM の比較用）。
        constexpr const TCHAR *kGeometryStreamingOption = TEXT("--geometry-streaming=");
        bool s_bGeometryStreaming = true;
        // --stress-textures: テクスチャの負荷モード。起動画面の地面の外側へ、負荷用の材質（4K、24 種）を貼った板を格子に並べ、
        // カメラの軸を格子の中心へ移す。--vram-budget-mb と併せて、VT が目標の中で描けることを確かめる。
        constexpr const TCHAR *kStressTexturesOption = TEXT("--stress-textures");
        bool s_bRendering3DTestStressTextures = false;
        bool s_bRendering3DTestHasHeightFogDensity = false;
        float s_Rendering3DTestHeightFogDensity = 0.0f;
        bool s_bRendering3DTestHasHeightFogFalloff = false;
        float s_Rendering3DTestHeightFogFalloff = 0.0f;
        bool s_bRendering3DTestHasExposureEV100 = false;
        float s_Rendering3DTestSunElevation = 0.0f;
        float s_Rendering3DTestSunAzimuth = 0.0f;
        float s_Rendering3DTestExposureEV100 = 0.0f;

        /**
         * @brief 1つの有限の小数を読み、[minimum, maximum] に入っていれば成功とする。
         */
        bool TryParseBoundedFloat(const String &text, float minimum, float maximum, float &outValue)
        {
            char buffer[64] = {};
            if (text.empty() || text.size() >= sizeof(buffer))
            {
                return false;
            }
            for (size_t i = 0; i < text.size(); ++i)
            {
                const TCHAR ch = text[i];
                if (ch < 0x20 || ch > 0x7E)
                {
                    return false;
                }
                buffer[i] = static_cast<char>(ch);
            }

            char *pEnd = nullptr;
            const float value = std::strtof(buffer, &pEnd);
            if (pEnd == buffer || *pEnd != '\0' || !std::isfinite(value) || value < minimum || value > maximum)
            {
                return false;
            }
            outValue = value;
            return true;
        }

        // ApplicationProcessor が受け付ける小数・分数のうち、値がゼロのものを確かめる。
        bool IsZeroFilmGrainValue(const String& text)
        {
            bool bDigits = false;
            bool bDecimal = false;
            bool bDenominator = false;
            bool bDenominatorNonZero = false;
            for (const TCHAR character : text)
            {
                if (character >= TEXT('0') && character <= TEXT('9'))
                {
                    if (!bDenominator && character != TEXT('0'))
                    {
                        return false;
                    }
                    if (bDenominator && character != TEXT('0'))
                    {
                        bDenominatorNonZero = true;
                    }
                    bDigits = true;
                }
                else if (character == TEXT('.') && !bDecimal && bDigits)
                {
                    bDecimal = true;
                }
                else if (character == TEXT('/') && !bDenominator && bDigits)
                {
                    bDenominator = true;
                    bDigits = false;
                    bDecimal = false;
                }
                else
                {
                    return false;
                }
            }
            return bDigits && (!bDenominator || bDenominatorNonZero);
        }

#if NORVES_BUILD_DEVELOPMENT
        // 固定刻みの Tick 数を計算するときは、引数の秒数を float に丸める前の精度で使う。
        bool TryParsePathCaptureTime(const String &text, double &outValue)
        {
            char buffer[64] = {};
            if (text.empty() || text.size() >= sizeof(buffer))
            {
                return false;
            }
            for (size_t i = 0; i < text.size(); ++i)
            {
                const TCHAR ch = text[i];
                if (ch < 0x20 || ch > 0x7E)
                {
                    return false;
                }
                buffer[i] = static_cast<char>(ch);
            }
            char *pEnd = nullptr;
            const double value = std::strtod(buffer, &pEnd);
            if (pEnd == buffer || *pEnd != '\0' || !std::isfinite(value) || value < 0.0 ||
                value > static_cast<double>(std::numeric_limits<float>::max()))
            {
                return false;
            }
            outValue = value;
            return true;
        }

        bool TryParseCinematicShowcaseSkipAt(const String& text, double& outSeconds)
        {
            constexpr StringView decimalCharacters(TEXT("0123456789+-.eE"));
            TString<char> buffer;
            buffer.reserve(text.size());
            for (const TCHAR character : text)
            {
                if (decimalCharacters.find(character) == StringView::npos)
                {
                    return false;
                }
                buffer.push_back(static_cast<char>(character));
            }

            const char* begin = buffer.c_str();
            char* end = nullptr;
            errno = 0;
            const double seconds = std::strtod(begin, &end);
            if (end == begin || *end != '\0' || !std::isfinite(seconds) || seconds < 0.0 ||
                (errno == ERANGE && std::signbit(seconds)))
            {
                return false;
            }
            outSeconds = seconds;
            return true;
        }
#endif

        /**
         * @brief "<yaw>,<pitch>,<arm>" を3つの有限の小数として読む。腕の長さは正でなければならない。
         */
        bool TryParseStartupCamera(const String &text, float (&outValues)[3])
        {
            char buffer[128] = {};
            if (text.empty() || text.size() >= sizeof(buffer))
            {
                return false;
            }
            for (size_t i = 0; i < text.size(); ++i)
            {
                const TCHAR ch = text[i];
                if (ch < 0x20 || ch > 0x7E)
                {
                    return false;
                }
                buffer[i] = static_cast<char>(ch);
            }

            const char *pCursor = buffer;
            for (uint32_t component = 0; component < 3u; ++component)
            {
                char *pEnd = nullptr;
                const float value = std::strtof(pCursor, &pEnd);
                if (pEnd == pCursor || !std::isfinite(value))
                {
                    return false;
                }
                outValues[component] = value;
                pCursor = pEnd;
                if (component < 2u)
                {
                    if (*pCursor != ',')
                    {
                        return false;
                    }
                    ++pCursor;
                }
            }
            return *pCursor == '\0' && outValues[2] > 0.0f;
        }

        /**
         * @brief 文字列を符号なし 16bit ポートとして解析する。先頭末尾に空白がない 10 進数のみ
         *        を受理し、0 / 範囲外 / 非数字は失敗（bValid=false）として返す。
         * @param text 解析対象の文字列。
         * @param outPort 解析に成功した場合のポート値。失敗時は 0。
         * @return 解析に成功したら true、失敗したら false。
         */
        bool TryParseBridgePort(const String& text, uint16_t& outPort)
        {
            outPort = 0;
            if (text.empty())
            {
                return false;
            }

            uint32_t value = 0;
            for (size_t i = 0; i < text.size(); ++i)
            {
                const TCHAR ch = text[i];
                if (ch < TEXT('0') || ch > TEXT('9'))
                {
                    return false;
                }
                value = value * 10 + static_cast<uint32_t>(ch - TEXT('0'));
                if (value > 65535u)
                {
                    return false;
                }
            }

            if (value == 0)
            {
                return false;
            }

            outPort = static_cast<uint16_t>(value);
            return true;
        }

        bool TryParseUInt32(const String &text, uint32_t &outValue)
        {
            outValue = 0;
            if (text.empty())
            {
                return false;
            }

            uint64_t value = 0;
            for (size_t i = 0; i < text.size(); ++i)
            {
                const TCHAR ch = text[i];
                if (ch < TEXT('0') || ch > TEXT('9'))
                {
                    return false;
                }

                value = value * 10u + static_cast<uint64_t>(ch - TEXT('0'));
                if (value > std::numeric_limits<uint32_t>::max())
                {
                    return false;
                }
            }

            outValue = static_cast<uint32_t>(value);
            return true;
        }

        std::basic_string<TCHAR> ToStdString(const String &value)
        {
            if (value.empty())
            {
                return {};
            }

            return std::basic_string<TCHAR>(value.data(), value.size());
        }

        bool StartsWith(const std::basic_string<TCHAR> &value, const TCHAR *prefix)
        {
            const std::basic_string<TCHAR> prefixString(prefix);
            return value.size() >= prefixString.size() &&
                   value.compare(0, prefixString.size(), prefixString) == 0;
        }

        /**
         * @brief argument が prefix で始まるとき、残りを outRest へ入れて true を返す。
         */
        bool TryStripPrefix(const String &argument, const TCHAR *prefix, String &outRest)
        {
            size_t prefixLength = 0;
            while (prefix[prefixLength] != 0)
            {
                if (prefixLength >= argument.size() || argument[prefixLength] != prefix[prefixLength])
                {
                    return false;
                }
                ++prefixLength;
            }
            outRest = argument.substr(prefixLength);
            return true;
        }

        // 名前が共通する引数も、名前の直後が終端か = の場合だけ一致させる。
        bool TryMatchSandboxOption(const String &argument, const TCHAR *option, String &outValue, bool &bInlineValue)
        {
            String suffix;
            if (!TryStripPrefix(argument, option, suffix))
            {
                return false;
            }
            if (suffix.empty())
            {
                outValue = {};
                bInlineValue = false;
                return true;
            }
            if (suffix[0] != TEXT('='))
            {
                return false;
            }
            outValue = suffix.substr(1);
            bInlineValue = true;
            return true;
        }

        bool IsCommandLineOption(const String &argument)
        {
            return StartsWith(ToStdString(argument), TEXT("--"));
        }

        bool TryMatchTextureAssetOption(const String &argument,
                                        const TCHAR *option,
                                        bool &outMatched,
                                        bool &outHasInlineValue,
                                        String &outInlineValue,
                                        String &outError)
        {
            outMatched = false;
            outHasInlineValue = false;
            outInlineValue = {};

            const std::basic_string<TCHAR> text = ToStdString(argument);
            const std::basic_string<TCHAR> optionText(option);
            if (!StartsWith(text, option))
            {
                return true;
            }

            if (text.size() == optionText.size())
            {
                outMatched = true;
                return true;
            }

            if (text[optionText.size()] != TEXT('='))
            {
                outError = String("unknown texture asset option format: ");
                outError += argument;
                return false;
            }

            outMatched = true;
            outHasInlineValue = true;
            const std::basic_string<TCHAR> inlineValue = text.substr(optionText.size() + 1);
            outInlineValue = String(inlineValue);
            if (outInlineValue.empty())
            {
                outError = String("missing value for texture asset option: ");
                outError += option;
                return false;
            }

            return true;
        }

        bool ReadTextureAssetOptionValue(const VariableArray<String> &args,
                                         size_t &index,
                                         const TCHAR *option,
                                         bool bHasInlineValue,
                                         const String &inlineValue,
                                         String &outValue,
                                         String &outError)
        {
            if (bHasInlineValue)
            {
                outValue = inlineValue;
                return true;
            }

            if (index + 1 >= args.size())
            {
                outError = String("missing value for texture asset option: ");
                outError += option;
                return false;
            }

            const String &nextArgument = args[index + 1];
            if (nextArgument.empty() || IsCommandLineOption(nextArgument))
            {
                outError = String("missing value for texture asset option: ");
                outError += option;
                return false;
            }

            outValue = nextArgument;
            ++index;
            return true;
        }

        String MakeStringFromUtf8Bytes(const std::string &bytes)
        {
            std::basic_string<TCHAR> converted;
            converted.reserve(bytes.size());
            for (unsigned char character : bytes)
            {
                converted.push_back(static_cast<TCHAR>(character));
            }
            return String(converted);
        }

    }

    bool GameApplicationHandler::OnPreInitialize(const VariableArray<String>& args)
    {
        LOG_INFO("GameApplicationHandler::OnPreInitialize()");

        if (NorvesLib::Modules::Physics::RegisterPhysicsModule(
                NorvesLib::Core::Module::GetModuleRegistry()) == nullptr)
        {
            LOG_ERROR("Physics module registration failed");
            return false;
        }

        if (NorvesLib::Modules::Gameplay::RegisterGameplayModule(
                NorvesLib::Core::Module::GetModuleRegistry()) == nullptr)
        {
            LOG_ERROR("Gameplay module registration failed");
            return false;
        }

        if (NorvesLib::Modules::AI::RegisterAIModule(
                NorvesLib::Core::Module::GetModuleRegistry()) == nullptr)
        {
            LOG_ERROR("AI モジュールの登録に失敗しました");
            return false;
        }

        m_M6ScriptSmokeController.Configure(args);

        m_bHasTextureAssetRuntimeConfig = false;
        m_bAnimationDebugRequested = false;
        m_bFurDebugRequested = false;
        m_FurDebugShellCount = 0;
        m_FurDebugWetness = -1.0f;
#if NORVES_BUILD_DEVELOPMENT
        m_CoatShakeAtSeconds = -1.0f;
#endif
        m_bPoseModifiersOffRequested = false;
        m_bAINavSmoke = false;
        m_bAIPerceptionSmoke = false;
        m_bAIFollowSmoke = false;
        m_bAIScentSmoke = false;
        m_AIScentCapturePath.clear();
        m_AIScentFogDensity = 0.0f;
        m_SaveDirectoryOverride = {};
#if NORVES_BUILD_DEVELOPMENT
        m_CinematicShowcaseScene = {};
        s_CinematicVideoId.clear();
        m_CutsceneEditPath = {};
        m_CinematicShowcaseSkipAtSeconds = -1.0;
        m_bCinematicShowcaseSkipAtSet = false;
#endif
        m_StartupSceneId = {};
        s_LoadScenePaths.clear();
        m_StartupSceneView = {};
        m_SceneReportPath = {};
        m_pPendingAssetCheckScene = nullptr;
        m_PendingSceneReport = {};
        m_AssetPreviewArguments = {};
        m_CameraScriptPath = {};
        m_CameraPathTime = -1.0f;
        m_bCameraPathPlay = false;
#if NORVES_BUILD_DEVELOPMENT
        m_SkinnedCrowdCount = 0;
        m_ParallelPose = -1;
        m_ParallelPoseMinCount = 0;
        m_ParallelPoseGrain = 0;
        m_GrasslandScatterStressCount = 0;
        m_bGrasslandForest = true;
        m_bGrasslandForestSet = false;
        m_bGrasslandStreaming = false;
        m_bStreamingSnapTest = false;
        m_StreamingSnapTestX = 0.0f;
        m_StreamingSnapTestZ = 0.0f;
        m_bGrasslandWither = false;
        m_GrasslandWitherX = 0.0f;
        m_GrasslandWitherZ = 0.0f;
        m_GrasslandWitherRadius = 0.0f;
        m_bGrasslandWitherRoundtrip = false;
        m_CameraPathCaptureTime = -1.0;
        m_CameraPathCapture = {};
        m_CameraPathCapturePngPath = {};
        m_CameraPathCaptureWaitedFrames = 0;
        m_GpuParticleStressCount = 0;
#endif
        m_BananaCount = Game::GameModes::kDefaultBananaCount;
        m_bBananaCountSet = false;
        m_StressEntityCount = Game::GameModes::kDefaultStressEntityCount;
        m_bStressEntityCountSet = false;
        m_StressMovingPercent = 0.0f;
        m_bStressMovingPercentSet = false;
        m_StressMovingStartTime = 0.0f;
        s_bEngineChecksSelfTestFail = false;
        s_bEngineChecksSelfTestReported = false;
        s_bMegaSceneFullSync = false;
        s_DisplayCheckMode = DisplayCheckMode::None;
        s_WastelandCommonLight = Game::GameModes::WastelandCommonLight::Options{};
        s_bWastelandFinestLod = false;
        s_bWastelandCliffDetailOff = false;
        s_bWastelandTalusLimitOff = false;
        s_WastelandExportTerrainDir.clear();
        s_WastelandExportPlacementPath.clear();
        s_WastelandCaptureDir.clear();
        s_WastelandAntiAliasing = Game::GameModes::WastelandAntiAliasing::Default;
        s_WastelandRenderScale = 1.0f;
        s_bWastelandRTGINonCasterOcclusion = true;
        m_StressStreamCellMeters = 0.0f;
        m_bStressStreamCellSet = false;
        m_StressStreamPeriod = Game::GameModes::kDefaultStressStreamPeriod;
        m_bStressBatchCells = false;
        s_bMassBudgetSet = false;
        s_MassBudget = NorvesLib::Core::Ecs::EcsMassBudget{};
        m_bOpenSceneInfo = false;
        m_bRendering3DTestUseCookedModel = false;
        m_bNoCookedTextures = false;
        m_TextureLooseAssetRoot = {};
        m_bGameFlow = false;
        m_bLauncherStartup = false;
        m_bPauseMenuWanted = false;
        m_bOpenPauseMenuAtStartup = false;
#if defined(NORVES_ENABLE_IMGUI)
        m_bImGuiRequested = false;
#endif
        m_TextureAssetRoot = {};
        m_TextureAssetManifestPath = {};
        m_Rendering3DTestModelPath = {};
        s_Rendering3DTestBoardSmokeCount = 0;
        s_Rendering3DTestBillboardSmokeCount = 0;
        s_Rendering3DTestImpostorSmokeCount = 0;
        s_Rendering3DTestInstancedMeshCount = 0;
        s_bRendering3DTestLayerCompositeSmoke = false;
        s_bRendering3DTestPhysicsSmoke = false;
        s_bPostProcessProfileArgument = false;
        s_bSkyOcclusion = false;
        s_AccessibilityOverridePath.clear();
#if NORVES_BUILD_DEVELOPMENT
        s_SunShadowAutoDisableLux = -1.0f;
#endif
        s_bSkyOccluderDemo = false;
        s_bRendering3DTestHasStartupCamera = false;
        s_bClock = false;
        s_bHasTimeOfDay = false;
        s_TimeOfDayHours = 12.0f;
        s_bHasWeatherSeed = false;
        s_WeatherSeed = 0;
        s_bHasTimeScale = false;
        s_TimeScale = 1.0f;
        s_bHasRain = false;
        s_bHasWetness = false;
        s_bHasCloudCover = false;
        s_bHasWind = false;
        s_bHasEnvironmentPreset = false;
        s_Rain = 0.0f;
        s_Wetness = 0.0f;
        s_CloudCover = 0.0f;
        s_Wind[0] = 0.0f;
        s_Wind[1] = 0.0f;
        s_Wind[2] = 0.0f;
        s_EnvironmentPresetTarget = {};
        s_bEnvironmentApplyPending = false;
#if NORVES_BUILD_DEVELOPMENT
        s_bHasCloudCoverSweep = false;
        s_CloudCoverSweepFrames = 0;
        s_bCloudCoverSweepActive = false;
        s_CloudCoverSweepElapsedFrames = 0;
        s_bCloudCoverSweepConflictWarned = false;
        s_bHasSunSweep = false;
        s_SunSweep[0] = 0.0f;
        s_SunSweep[1] = 0.0f;
        s_SunSweep[2] = 0.0f;
        s_bSunSweepActive = false;
        s_SunSweepElapsedSeconds = 0.0f;
#endif
        s_bRendering3DTestHasSunElevation = false;
        s_bRendering3DTestHasSunAzimuth = false;
        s_bRendering3DTestHasExposureEV100 = false;
        s_bRendering3DTestHasHeightFogDensity = false;
        s_bRendering3DTestHasHeightFogFalloff = false;
        s_Rendering3DTestOrbitDegreesPerSecond = 0.0f;
        s_Rendering3DTestCameraShutterAngleDegrees = 0.0f;
        s_bRendering3DTestTemporalAA = true;
        s_Rendering3DTestRenderScale = 1.0f;
        s_VramBudgetCapMb = 0;
        s_bRendering3DTestDebugDrawTestLines = false;
#if defined(NORVES_ENABLE_IMGUI)
        s_bRendering3DTestExplicitImGui = false;
#endif
        s_bRendering3DTestSkinnedProbe = false;
        s_Rendering3DTestSkinnedProbeMaterialCount = 1u;
        s_bRendering3DTestScanProps = true;
        s_Rendering3DTestStressMegaInstances = 0;
        s_Rendering3DTestStressGeometryCount = 0;
        s_bRendering3DTestNight = false;
        s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::Normal;
        s_bRendering3DTestVirtualTexture = true;
        s_bRendering3DTestModelSourceGltf = false;
        s_bRendering3DTestBigSphereRuntime = false;
        s_bMegaOcclusion = true;
        s_bGeometryStreaming = true;
        String captureSequencePrefix;
        VariableArray<uint64_t> captureSequenceRenderedFrames;
        bool bHasRendering3DTestBoardSmokeCount = false;
        bool bHasRendering3DTestBillboardSmokeCount = false;
        bool bHasRendering3DTestImpostorSmokeCount = false;
        bool bHasRendering3DTestInstancedMeshCount = false;
        bool bHasRendering3DTestPhysicsSmoke = false;
        bool bHasSkyOcclusion = false;
        bool bHasSkyOccluderDemo = false;

        // Bridge（NorvesEditor 連携）の起動オプションを解析する。無効値は Bridge 無効の
        // まま警告を出すだけでクラッシュさせない（通常の NorvesLib 起動を妨げない）。
        ParseBridgePortOption(args);

        String assetPreviewError;
        if (!Game::GameModes::ParseAssetPreviewArguments(args, m_AssetPreviewArguments, assetPreviewError))
        {
            LOG_ERROR_F("ASSET_PREVIEW_ARGS_INVALID %s", assetPreviewError.c_str());
            return false;
        }

#if NORVES_BUILD_DEVELOPMENT
        String uiGalleryError;
        if (!Scenes::ParseUiGalleryArguments(args, s_UiGalleryOptions, uiGalleryError))
        {
            LOG_ERROR_F("UI_GALLERY_ARGS_INVALID %s", uiGalleryError.c_str());
            return false;
        }

        Game::Cutscene::CutsceneSequenceOptions sequenceOptions;
        String sequenceError;
        const auto sequenceResult = Game::Cutscene::ParseCutsceneSequenceArguments(args, sequenceOptions, sequenceError);
        if (sequenceResult == Game::Cutscene::CutsceneSequenceArgumentResult::Invalid)
        {
            LOG_ERROR("%s", sequenceError.c_str());
            return false;
        }
        if (sequenceResult == Game::Cutscene::CutsceneSequenceArgumentResult::Requested)
        {
            constexpr const TCHAR* incompatibleOptions[] = {
                TEXT("--cinematic-showcase"), TEXT("--cinematic-showcase-skip-at"), TEXT("--cinematic-video"),
                TEXT("--capture-session"),
                TEXT("--capture-deterministic"), TEXT("--map-capture"), TEXT("--m9-world-compare"),
                TEXT("--capture-png"), TEXT("--capture-views"), TEXT("--capture-sequence"), TEXT("--camera-script"),
                TEXT("--camera-path-capture-time"), TEXT("--capture-hdr"), TEXT("--capture-aov"),
            };
            for (const auto& argument : args)
            {
                String suffix;
                for (const TCHAR* option : incompatibleOptions)
                {
                    if (TryStripPrefix(argument, option, suffix) && (suffix.empty() || suffix[0] == TEXT('=')))
                    {
                        const char* entry = sequenceOptions.Mode == Game::Cutscene::CutsceneSequenceMode::Legacy
                                                ? "--render-cutscene" : "--cutscene-export";
                        LOG_ERROR("%s は %s と併用できません", entry, option);
                        return false;
                    }
                }
            }
            m_CutsceneBridge.GetSequenceDriver().Configure(sequenceOptions);
            m_CinematicShowcaseScene = sequenceOptions.SceneName;
        }
#else
        for (const auto& argument : args)
        {
            String suffix;
            const bool bExport = TryStripPrefix(argument, TEXT("--cutscene-export"), suffix);
            if ((bExport || TryStripPrefix(argument, TEXT("--render-cutscene"), suffix)) &&
                (suffix.empty() || suffix[0] == TEXT('=') || suffix[0] == TEXT('-')))
            {
                std::fprintf(stderr, "%s は開発ビルドだけで使えます。無視します\n",
                             bExport ? "--cutscene-export" : "--render-cutscene");
                break;
            }
        }
#endif

        // コマンドライン引数の処理
        for (size_t i = 0; i < args.size(); ++i)
        {
            // コマンドライン引数のログ出力
            LOG_INFO_F("Arg[%zu]=%s", i, args[i].c_str());
#if NORVES_BUILD_DEVELOPMENT
            if (args[i] == TEXT("--allow-loose-skeletal"))
            {
                const auto status = NorvesLib::Core::GEngine.GetSkeletalAssetSession().SetAllowLooseSkeletal(true);
                if (status == SkeletalRuntimeStatus::Success || status == SkeletalRuntimeStatus::Unchanged)
                {
                    LOG_INFO("SKELETAL_ASSETS allow_loose=1 骨格の資産を loose からも読みます");
                }
                else
                {
                    LOG_WARNING_F("SKELETAL_ASSETS allow_loose=failed status=%u 骨格の loose 読み込みを許可できません",
                                  static_cast<uint32_t>(status));
                }
                continue;
            }
            // --capture-aov（1 視点の撮影でも複数視点の撮影でも）は、描画の初期化の前に RTGI の遮蔽の診断を頼む。LightingPass が
            // RTGI の出力の a へ空の分と読み飛ばしの分類を詰め、GBufferAovPass が AOV の照明の g・b に写す
            if (args[i] == TEXT("--capture-aov"))
            {
                _putenv_s("NORVES_RTGI_OCCLUSION_DIAG", "1");
            }
#endif

            if (args[i] == kRendering3DTestPhysicsSmokeOption)
            {
                if (bHasRendering3DTestPhysicsSmoke)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-physics-smoke");
                    return false;
                }

                s_bRendering3DTestPhysicsSmoke = true;
                bHasRendering3DTestPhysicsSmoke = true;
                continue;
            }

            if (args[i] == kSkyOcclusionOption)
            {
                if (bHasSkyOcclusion)
                {
                    LOG_ERROR("コマンドライン引数が重複しています: --sky-occlusion");
                    return false;
                }
                s_bSkyOcclusion = true;
                bHasSkyOcclusion = true;
                continue;
            }

            if (args[i] == kSkyOccluderDemoOption)
            {
                if (bHasSkyOccluderDemo)
                {
                    LOG_ERROR("コマンドライン引数が重複しています: --sky-occluder-demo");
                    return false;
                }
                s_bSkyOccluderDemo = true;
                bHasSkyOccluderDemo = true;
                continue;
            }

            String startupCameraValue;
            if (TryStripPrefix(args[i], kStartupCameraOption, startupCameraValue))
            {
                if (!TryParseStartupCamera(startupCameraValue, s_Rendering3DTestStartupCamera))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --startup-camera は <yaw>,<pitch>,<arm>（arm > 0）で指定する");
                    return false;
                }
                s_bRendering3DTestHasStartupCamera = true;
                LOG_INFO("Rendering3DTest startup camera yaw=%g pitch=%g arm=%g",
                         static_cast<double>(s_Rendering3DTestStartupCamera[0]),
                         static_cast<double>(s_Rendering3DTestStartupCamera[1]),
                         static_cast<double>(s_Rendering3DTestStartupCamera[2]));
                continue;
            }

            if (args[i] == kClockOption)
            {
                s_bClock = true;
                continue;
            }
            String environmentValue;
            if (TryStripPrefix(args[i], kTimeOfDayOption, environmentValue))
            {
                if (!TryParseBoundedFloat(environmentValue, 0.0f, 24.0f, s_TimeOfDayHours))
                {
                    LOG_ERROR("--time-of-day は 0〜24 の数（時）で指定してください");
                    return false;
                }
                if (s_TimeOfDayHours == 24.0f)
                {
                    s_TimeOfDayHours = 0.0f;
                }
                s_bHasTimeOfDay = true;
                continue;
            }
            if (TryStripPrefix(args[i], kWeatherSeedOption, environmentValue))
            {
                if (!TryParseUInt32(environmentValue, s_WeatherSeed))
                {
                    LOG_ERROR("--weather-seed は 0〜4294967295 の整数で指定してください");
                    return false;
                }
                s_bHasWeatherSeed = true;
                continue;
            }
            if (TryStripPrefix(args[i], kTimeScaleOption, environmentValue))
            {
                if (!TryParseBoundedFloat(environmentValue, 0.0f, 3600.0f, s_TimeScale))
                {
                    LOG_ERROR("--time-scale は 0〜3600 の数で指定してください");
                    return false;
                }
                s_bHasTimeScale = true;
                continue;
            }
            if (TryStripPrefix(args[i], kRainOption, environmentValue))
            {
                if (!TryParseBoundedFloat(environmentValue, 0.0f, 1.0f, s_Rain))
                {
                    LOG_ERROR("--rain は 0〜1 の数で指定してください");
                    return false;
                }
                s_bHasRain = true;
                continue;
            }
            if (TryStripPrefix(args[i], kWetnessOption, environmentValue))
            {
                if (!TryParseBoundedFloat(environmentValue, 0.0f, 1.0f, s_Wetness))
                {
                    LOG_ERROR("--wetness は 0〜1 の数で指定してください");
                    return false;
                }
                s_bHasWetness = true;
                continue;
            }
            if (TryStripPrefix(args[i], kCloudCoverOption, environmentValue))
            {
                if (!TryParseBoundedFloat(environmentValue, 0.0f, 1.0f, s_CloudCover))
                {
                    LOG_ERROR("--cloud-cover は 0〜1 の数で指定してください");
                    return false;
                }
                s_bHasCloudCover = true;
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (TryStripPrefix(args[i], kCloudCoverSweepOption, environmentValue))
            {
                uint32_t frames = 0;
                if (!TryParseUInt32(environmentValue, frames) || frames == 0 || frames > 100000u)
                {
                    LOG_ERROR("--cloud-cover-sweep は 1〜100000 の整数で指定してください");
                    continue;
                }
                s_bHasCloudCoverSweep = true;
                s_CloudCoverSweepFrames = frames;
                continue;
            }
            if (TryStripPrefix(args[i], kSunSweepOption, environmentValue))
            {
                const auto firstComma = environmentValue.find(TEXT(','));
                const auto secondComma = firstComma == String::npos ? String::npos :
                    environmentValue.find(TEXT(','), firstComma + 1);
                if (firstComma == String::npos || secondComma == String::npos ||
                    environmentValue.find(TEXT(','), secondComma + 1) != String::npos ||
                    !TryParseBoundedFloat(environmentValue.substr(0, firstComma), -90.0f, 90.0f, s_SunSweep[0]) ||
                    !TryParseBoundedFloat(environmentValue.substr(firstComma + 1, secondComma - firstComma - 1), -90.0f, 90.0f, s_SunSweep[1]) ||
                    !TryParseBoundedFloat(environmentValue.substr(secondComma + 1), 0.0f, 3600.0f, s_SunSweep[2]) ||
                    s_SunSweep[2] <= 0.0f)
                {
                    LOG_ERROR("--sun-sweep は <開始の度>,<終わりの度>,<秒>（-90〜90 度、-90〜90 度、0 より大きく 3600 秒以下）の 3 つの数で指定してください");
                    return false;
                }
                s_bHasSunSweep = true;
                continue;
            }
#endif
            if (TryStripPrefix(args[i], kWindOption, environmentValue))
            {
                const auto firstComma = environmentValue.find(TEXT(','));
                const auto secondComma = firstComma == String::npos ? String::npos :
                    environmentValue.find(TEXT(','), firstComma + 1);
                if (firstComma == String::npos || secondComma == String::npos ||
                    environmentValue.find(TEXT(','), secondComma + 1) != String::npos ||
                    !TryParseBoundedFloat(environmentValue.substr(0, firstComma), 0.0f, 360.0f, s_Wind[0]) ||
                    !TryParseBoundedFloat(environmentValue.substr(firstComma + 1, secondComma - firstComma - 1), 0.0f, 100.0f, s_Wind[1]) ||
                    !TryParseBoundedFloat(environmentValue.substr(secondComma + 1), 0.0f, 1.0f, s_Wind[2]))
                {
                    LOG_ERROR("--wind は <方位>,<速さ>,<突風>（0〜360 度、0〜100 m/s、0〜1）の 3 つの数で指定してください");
                    return false;
                }
                s_bHasWind = true;
                continue;
            }
            if (TryStripPrefix(args[i], kEnvironmentPresetOption, environmentValue))
            {
                String error;
                if (!Environment::LoadEnvironmentPresetFrom(ResolveEnvironmentPresetRoot(), environmentValue,
                                                            s_EnvironmentPresetTarget, &error))
                {
                    LOG_ERROR("--environment-preset の読み込みに失敗しました: %s", error.c_str());
                    return false;
                }
                s_bHasEnvironmentPreset = true;
                continue;
            }

            String sunElevationValue;
            if (TryStripPrefix(args[i], kSunElevationOption, sunElevationValue))
            {
                if (!TryParseBoundedFloat(sunElevationValue, -20.0f, 90.0f, s_Rendering3DTestSunElevation))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --sun-elevation は -20〜90 の度で指定する");
                    return false;
                }
                s_bRendering3DTestHasSunElevation = true;
                continue;
            }

            String sunAzimuthValue;
            if (TryStripPrefix(args[i], kSunAzimuthOption, sunAzimuthValue))
            {
                if (!TryParseBoundedFloat(sunAzimuthValue, -180.0f, 180.0f, s_Rendering3DTestSunAzimuth))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --sun-azimuth は -180〜180 の度で指定する");
                    return false;
                }
                s_bRendering3DTestHasSunAzimuth = true;
                continue;
            }

            String exposureValue;
            if (TryStripPrefix(args[i], kExposureEV100Option, exposureValue))
            {
                if (!TryParseBoundedFloat(exposureValue, -6.0f, 24.0f, s_Rendering3DTestExposureEV100))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --exposure-ev100 は -6〜24 で指定する");
                    return false;
                }
                s_bRendering3DTestHasExposureEV100 = true;
                continue;
            }

            String orbitValue;
            if (TryStripPrefix(args[i], kOrbitDegreesPerSecondOption, orbitValue))
            {
                if (!TryParseBoundedFloat(orbitValue, -360.0f, 360.0f, s_Rendering3DTestOrbitDegreesPerSecond))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --orbit-degrees-per-second は -360〜360 の度/秒で指定する");
                    return false;
                }
                continue;
            }

#if NORVES_BUILD_DEVELOPMENT
            String inputDeviceValue;
            if (TryStripPrefix(args[i], kForceInputDeviceOption, inputDeviceValue))
            {
                using NorvesLib::Core::Input::EInputDeviceKind;
                if (inputDeviceValue == String(TEXT("keyboard")))
                {
                    m_UiHost.SetForcedInputDevice(EInputDeviceKind::KeyboardMouse);
                }
                else if (inputDeviceValue == String(TEXT("gamepad")))
                {
                    m_UiHost.SetForcedInputDevice(EInputDeviceKind::Gamepad);
                }
                else
                {
                    LOG_ERROR("--force-input-device には keyboard または gamepad を指定してください");
                    return false;
                }
                continue;
            }

            String shutterAngleValue;
            if (TryStripPrefix(args[i], kCameraShutterAngleOption, shutterAngleValue))
            {
                if (!TryParseBoundedFloat(shutterAngleValue, 0.0f, 360.0f, s_Rendering3DTestCameraShutterAngleDegrees))
                {
                    LOG_ERROR("Rendering3DTest の起動引数を解釈できない: --camera-shutter-angle は 0〜360 の度で指定する");
                    return false;
                }
                continue;
            }
#endif

            String antiAliasingValue;
            if (TryStripPrefix(args[i], kAntiAliasingOption, antiAliasingValue))
            {
                if (antiAliasingValue == String(TEXT("taa")))
                {
                    s_bRendering3DTestTemporalAA = true;
                }
                else if (antiAliasingValue == String(TEXT("fxaa")))
                {
                    s_bRendering3DTestTemporalAA = false;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --anti-aliasing は taa か fxaa で指定する");
                    return false;
                }
                continue;
            }

            String heightFogDensityValue;
            if (TryStripPrefix(args[i], kHeightFogDensityOption, heightFogDensityValue))
            {
                if (!TryParseBoundedFloat(heightFogDensityValue, 0.0f, 1.0f, s_Rendering3DTestHeightFogDensity))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: --height-fog-density は 0〜1 で指定する");
                    return false;
                }
                s_bRendering3DTestHasHeightFogDensity = true;
                continue;
            }

            String heightFogFalloffValue;
            if (TryStripPrefix(args[i], kHeightFogFalloffOption, heightFogFalloffValue))
            {
                if (!TryParseBoundedFloat(heightFogFalloffValue, 0.0f, 1.0f, s_Rendering3DTestHeightFogFalloff))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: "
                              "--height-fog-falloff は 0〜1 で指定する");
                    return false;
                }
                s_bRendering3DTestHasHeightFogFalloff = true;
                continue;
            }

            if (args[i] == kNightOption)
            {
                s_bRendering3DTestNight = true;
                continue;
            }

            if (args[i] == kStressTexturesOption)
            {
                s_bRendering3DTestStressTextures = true;
                continue;
            }

            String debugViewValue;
            if (TryStripPrefix(args[i], kDebugViewOption, debugViewValue))
            {
                if (debugViewValue == String(TEXT("normal")))
                {
                    s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::Normal;
                }
                else if (debugViewValue == String(TEXT("clusters")))
                {
                    s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::MegaGeometryClusters;
                }
                else if (debugViewValue == String(TEXT("lod")))
                {
                    s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::LODLevel;
                }
                else if (debugViewValue == String(TEXT("wireframe")))
                {
                    s_Rendering3DTestDebugViewMode = NorvesLib::Core::Rendering::DebugViewMode::Wireframe;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: --debug-view は "
                              "normal・clusters・lod・wireframe のどれかで指定する");
                    return false;
                }
                continue;
            }

            String virtualTextureValue;
            if (TryStripPrefix(args[i], kVirtualTextureOption, virtualTextureValue))
            {
                if (virtualTextureValue == String(TEXT("on")))
                {
                    s_bRendering3DTestVirtualTexture = true;
                }
                else if (virtualTextureValue == String(TEXT("off")))
                {
                    s_bRendering3DTestVirtualTexture = false;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: "
                              "--virtual-texture は on か off で指定する");
                    return false;
                }
                continue;
            }

            String modelSourceValue;
            if (TryStripPrefix(args[i], kRendering3DTestModelSourceOption, modelSourceValue))
            {
                if (modelSourceValue == String(TEXT("cooked")))
                {
                    s_bRendering3DTestModelSourceGltf = false;
                }
                else if (modelSourceValue == String(TEXT("gltf")))
                {
                    s_bRendering3DTestModelSourceGltf = true;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: "
                              "--rendering3dtest-model-source は cooked か gltf "
                              "で指定する");
                    return false;
                }
                continue;
            }

            String bigSphereSourceValue;
            if (TryStripPrefix(args[i], kRendering3DTestBigSphereSourceOption, bigSphereSourceValue))
            {
                if (bigSphereSourceValue == String(TEXT("cooked")))
                {
                    s_bRendering3DTestBigSphereRuntime = false;
                }
                else if (bigSphereSourceValue == String(TEXT("runtime")))
                {
                    s_bRendering3DTestBigSphereRuntime = true;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: "
                              "--rendering3dtest-big-sphere-source は cooked か "
                              "runtime で指定する");
                    return false;
                }
                continue;
            }

            String megaOcclusionValue;
            if (TryStripPrefix(args[i], kMegaOcclusionOption, megaOcclusionValue))
            {
                if (megaOcclusionValue == String(TEXT("on")))
                {
                    s_bMegaOcclusion = true;
                }
                else if (megaOcclusionValue == String(TEXT("off")))
                {
                    s_bMegaOcclusion = false;
                }
                else
                {
                    LOG_ERROR("Game command line parse failed: --mega-occlusion は "
                              "on か off で指定する");
                    return false;
                }
                continue;
            }

            String geometryStreamingValue;
            if (TryStripPrefix(args[i], kGeometryStreamingOption, geometryStreamingValue))
            {
                if (geometryStreamingValue == String(TEXT("on")))
                {
                    s_bGeometryStreaming = true;
                }
                else if (geometryStreamingValue == String(TEXT("off")))
                {
                    s_bGeometryStreaming = false;
                }
                else
                {
                    LOG_ERROR("Game command line parse failed: "
                              "--geometry-streaming は on か off で指定する");
                    return false;
                }
                continue;
            }

            String renderScaleValue;
            if (TryStripPrefix(args[i], kRenderScaleOption, renderScaleValue))
            {
                if (!TryParseBoundedFloat(renderScaleValue, 0.5f, 1.0f, s_Rendering3DTestRenderScale))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: "
                              "--render-scale は 0.5〜1 で指定する");
                    return false;
                }
                continue;
            }

            String vramBudgetValue;
            if (TryStripPrefix(args[i], kVramBudgetOption, vramBudgetValue))
            {
                // 予算の上書きは検証用なので開発ビルドだけで効かせる。Release では受け取って無視する
#if NORVES_BUILD_DEVELOPMENT
                if (!TryParseUInt32(vramBudgetValue, s_VramBudgetCapMb))
                {
                    LOG_ERROR("Game command line parse failed: --vram-budget-mb は "
                              "0 以上の整数（MB）で指定する");
                    return false;
                }
#else
                LOG_WARNING("--vram-budget-mb は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }

            if (args[i] == kNoCookedTexturesOption)
            {
                m_bNoCookedTextures = true;
                continue;
            }

            if (args[i] == TEXT("--ai-nav-smoke"))
            {
                if (m_bAINavSmoke)
                {
                    LOG_ERROR("--ai-nav-smoke が重複しています");
                    return false;
                }
                m_bAINavSmoke = true;
                continue;
            }
            if (args[i] == TEXT("--ai-perception-smoke"))
            {
                if (m_bAIPerceptionSmoke)
                {
                    LOG_ERROR("--ai-perception-smoke が重複しています");
                    return false;
                }
                m_bAIPerceptionSmoke = true;
                continue;
            }
            if (args[i] == TEXT("--ai-follow-smoke"))
            {
                if (m_bAIFollowSmoke)
                {
                    LOG_ERROR("--ai-follow-smoke が重複しています");
                    return false;
                }
                m_bAIFollowSmoke = true;
                continue;
            }
            if (args[i] == TEXT("--ai-scent-smoke"))
            {
                if (m_bAIScentSmoke)
                {
                    LOG_ERROR("--ai-scent-smoke が重複しています");
                    return false;
                }
                m_bAIScentSmoke = true;
                continue;
            }
            String scentValue;
            if (args[i] == TEXT("--ai-scent-capture") ||
                TryStripPrefix(args[i], TEXT("--ai-scent-capture="), scentValue))
            {
                if (!m_AIScentCapturePath.empty() || !Platform::IsAbsolutePath(scentValue))
                {
                    LOG_ERROR("--ai-scent-capture には PNG の絶対パスを一度だけ指定してください");
                    return false;
                }
                m_AIScentCapturePath = scentValue;
                continue;
            }
            if (args[i] == TEXT("--ai-scent-fog") || TryStripPrefix(args[i], TEXT("--ai-scent-fog="), scentValue))
            {
                if (m_AIScentFogDensity > 0.0f ||
                    !TryParseBoundedFloat(scentValue, 0.0f, std::numeric_limits<float>::max(), m_AIScentFogDensity) ||
                    m_AIScentFogDensity <= 0.0f)
                {
                    LOG_ERROR("--ai-scent-fog には正の有限の密度を一度だけ指定してください");
                    return false;
                }
                continue;
            }
            String saveDirectoryOverride;
            if (TryStripPrefix(args[i], TEXT("--save-dir="), saveDirectoryOverride))
            {
                if (!m_SaveDirectoryOverride.empty())
                {
                    LOG_ERROR("--save-dir が重複しています");
                    return false;
                }
                if (saveDirectoryOverride.empty())
                {
                    LOG_ERROR("--save-dir にはセーブを置く根のディレクトリを指定してください");
                    return false;
                }
                m_SaveDirectoryOverride = saveDirectoryOverride;
                continue;
            }
            String cinematicValue;
            if (args[i] == TEXT("--cutscene-edit") ||
                TryStripPrefix(args[i], TEXT("--cutscene-edit="), cinematicValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (!m_CutsceneEditPath.empty())
                {
                    LOG_ERROR("--cutscene-edit が重複しています");
                    return false;
                }
                if (cinematicValue.empty())
                {
                    LOG_ERROR("--cutscene-edit には編集するカットシーンのパスを指定してください");
                    return false;
                }
                m_CutsceneEditPath = cinematicValue;
#else
                LOG_ERROR("--cutscene-edit は開発ビルドだけで使えます");
                return false;
#endif
                continue;
            }
            if (args[i] == TEXT("--cinematic-showcase") ||
                TryStripPrefix(args[i], TEXT("--cinematic-showcase="), cinematicValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (!m_CinematicShowcaseScene.empty())
                {
                    LOG_ERROR("--cinematic-showcase が重複しています");
                    return false;
                }
                if (cinematicValue.empty())
                {
                    LOG_ERROR("--cinematic-showcase には場面の名前を指定してください");
                    return false;
                }
                if (Game::GameModes::FindCinematicShowcaseScene(cinematicValue.c_str()) == nullptr)
                {
                    String sceneNames;
                    for (size_t index = 0; index < Game::GameModes::GetCinematicShowcaseSceneCount(); ++index)
                    {
                        if (index > 0)
                        {
                            sceneNames += ", ";
                        }
                        sceneNames += Game::GameModes::GetCinematicShowcaseScene(index)->Name;
                    }
                    LOG_ERROR("--cinematic-showcase の場面 %s は存在しません。指定できる場面: %s",
                              cinematicValue.c_str(), sceneNames.c_str());
                    return false;
                }
                m_CinematicShowcaseScene = cinematicValue;
#else
                LOG_ERROR("--cinematic-showcase は開発ビルドだけで使えます");
                return false;
#endif
                continue;
            }
            if (args[i] == TEXT("--cinematic-video") ||
                TryStripPrefix(args[i], TEXT("--cinematic-video="), cinematicValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (!s_CinematicVideoId.empty())
                {
                    LOG_ERROR("--cinematic-video が重複しています");
                    return false;
                }
                if (cinematicValue.empty())
                {
                    LOG_ERROR("--cinematic-video には動画の論理 ID を指定してください");
                    return false;
                }
                s_CinematicVideoId = cinematicValue;
#else
                LOG_ERROR("--cinematic-video は開発ビルドだけで使えます");
                return false;
#endif
                continue;
            }
            if (args[i] == TEXT("--cinematic-showcase-skip-at") ||
                TryStripPrefix(args[i], TEXT("--cinematic-showcase-skip-at="), cinematicValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (m_bCinematicShowcaseSkipAtSet)
                {
                    LOG_ERROR("--cinematic-showcase-skip-at が重複しています");
                    return false;
                }
                if (!TryParseCinematicShowcaseSkipAt(cinematicValue, m_CinematicShowcaseSkipAtSeconds))
                {
                    LOG_ERROR("--cinematic-showcase-skip-at には 0 以上の有限の秒数を 10 進数で指定してください");
                    return false;
                }
                m_bCinematicShowcaseSkipAtSet = true;
#else
                LOG_ERROR("--cinematic-showcase-skip-at は開発ビルドだけで使えます");
                return false;
#endif
                continue;
            }
            String sceneValue;
            if (TryStripPrefix(args[i], kLoadSceneOption, sceneValue) || args[i] == TEXT("--load-scene"))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (!s_LoadScenePaths.empty())
                {
                    LOG_ERROR("--load-scene が重複しています。後の指定を無視します");
                    continue;
                }
                size_t start = 0;
                while (start < sceneValue.size())
                {
                    const size_t comma = sceneValue.find(',', start);
                    const size_t end = comma == String::npos ? sceneValue.size() : comma;
                    if (end > start)
                    {
                        s_LoadScenePaths.push_back(sceneValue.substr(start, end - start));
                    }
                    start = end + 1;
                }
                if (s_LoadScenePaths.empty())
                {
                    LOG_ERROR("--load-scene にはシーン・Prefab の論理パスを指定してください。空の指定を無視します");
                }
#else
                LOG_ERROR("--load-scene は Sandbox のある開発ビルドだけで使えます。指定を無視します");
#endif
                continue;
            }
            if (args[i] == TEXT("--game-flow"))
            {
                m_bGameFlow = true;
                continue;
            }
            if (TryStripPrefix(args[i], kSceneOption, sceneValue))
            {
                if (!m_StartupSceneId.empty())
                {
                    LOG_ERROR("--scene が重複しています");
                    return false;
                }
                if (sceneValue.empty())
                {
                    LOG_ERROR("--scene にはシーンの id を指定してください");
                    return false;
                }
                m_StartupSceneId = sceneValue;
                continue;
            }
            if (TryStripPrefix(args[i], kSceneViewOption, sceneValue))
            {
                if (!m_StartupSceneView.empty())
                {
                    LOG_ERROR("--scene-view が重複しています");
                    return false;
                }
                if (sceneValue.empty())
                {
                    LOG_ERROR("--scene-view には視点の名前を指定してください");
                    return false;
                }
                m_StartupSceneView = sceneValue;
                continue;
            }
            if (TryStripPrefix(args[i], kSceneReportOption, sceneValue))
            {
                if (!m_SceneReportPath.empty())
                {
                    LOG_ERROR("--scene-report が重複しています");
                    return false;
                }
                if (sceneValue.empty())
                {
                    LOG_ERROR("--scene-report には出力先のパスを指定してください");
                    return false;
                }
                m_SceneReportPath = sceneValue;
                continue;
            }
            if (TryStripPrefix(args[i], kCameraPathTimeOption, sceneValue))
            {
                float pathTime = 0.0f;
                if (m_CameraPathTime >= 0.0f)
                {
                    LOG_ERROR("--camera-path-time が重複しています");
                    return false;
                }
                if (!TryParseBoundedFloat(sceneValue, 0.0f, 100000.0f, pathTime))
                {
                    LOG_ERROR("--camera-path-time は 0 以上の秒数で指定してください");
                    return false;
                }
                m_CameraPathTime = pathTime;
#if NORVES_BUILD_DEVELOPMENT
                if (!TryParsePathCaptureTime(sceneValue, m_CameraPathCapture.StartTimeSeconds))
                {
                    LOG_ERROR("--camera-path-time の秒数を読み取れません");
                    return false;
                }
#endif
                continue;
            }
            enum class SandboxOption { None, SkinnedCrowd, ParallelPose, ParallelPoseMin, ParallelPoseGrain };
            SandboxOption sandboxOption = SandboxOption::None;
            const TCHAR *sandboxOptionName = nullptr;
            bool bSandboxInlineValue = false;
            if (TryMatchSandboxOption(args[i], kSkinnedCrowdOption, sceneValue, bSandboxInlineValue))
            {
                sandboxOption = SandboxOption::SkinnedCrowd;
                sandboxOptionName = kSkinnedCrowdOption;
            }
            else if (TryMatchSandboxOption(args[i], kParallelPoseOption, sceneValue, bSandboxInlineValue))
            {
                sandboxOption = SandboxOption::ParallelPose;
                sandboxOptionName = kParallelPoseOption;
            }
            else if (TryMatchSandboxOption(args[i], kParallelPoseMinOption, sceneValue, bSandboxInlineValue))
            {
                sandboxOption = SandboxOption::ParallelPoseMin;
                sandboxOptionName = kParallelPoseMinOption;
            }
            else if (TryMatchSandboxOption(args[i], kParallelPoseGrainOption, sceneValue, bSandboxInlineValue))
            {
                sandboxOption = SandboxOption::ParallelPoseGrain;
                sandboxOptionName = kParallelPoseGrainOption;
            }
            if (sandboxOption != SandboxOption::None)
            {
#if NORVES_BUILD_DEVELOPMENT
                const bool bDuplicate =
                    (sandboxOption == SandboxOption::SkinnedCrowd && m_SkinnedCrowdCount != 0) ||
                    (sandboxOption == SandboxOption::ParallelPose && m_ParallelPose != -1) ||
                    (sandboxOption == SandboxOption::ParallelPoseMin && m_ParallelPoseMinCount != 0) ||
                    (sandboxOption == SandboxOption::ParallelPoseGrain && m_ParallelPoseGrain != 0);
                if (bDuplicate)
                {
                    LOG_ERROR("%s が重複しています", sandboxOptionName);
                    return false;
                }
                if (!bSandboxInlineValue)
                {
                    if (i + 1 >= args.size() || args[i + 1].empty() || IsCommandLineOption(args[i + 1]))
                    {
                        LOG_ERROR("%s には値を指定してください", sandboxOptionName);
                        return false;
                    }
                    sceneValue = args[++i];
                }
                if (sandboxOption == SandboxOption::ParallelPose)
                {
                    if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                    {
                        LOG_ERROR("--parallel-pose は on または off で指定してください");
                        return false;
                    }
                    m_ParallelPose = sceneValue == TEXT("on") ? 1 : 0;
                }
                else
                {
                    uint32_t value = 0;
                    if (!TryParseUInt32(sceneValue, value) || value == 0 ||
                        (sandboxOption == SandboxOption::SkinnedCrowd && value > 10000u))
                    {
                        if (sandboxOption == SandboxOption::SkinnedCrowd)
                        {
                            LOG_ERROR("--skinned-crowd は 1〜10000 の整数で指定してください");
                        }
                        else
                        {
                            LOG_ERROR("%s は 1 以上の整数で指定してください", sandboxOptionName);
                        }
                        return false;
                    }
                    if (sandboxOption == SandboxOption::SkinnedCrowd)
                    {
                        m_SkinnedCrowdCount = value;
                    }
                    else if (sandboxOption == SandboxOption::ParallelPoseMin)
                    {
                        m_ParallelPoseMinCount = value;
                    }
                    else
                    {
                        m_ParallelPoseGrain = value;
                    }
                }
#else
                LOG_WARNING("%s は開発ビルドだけで使えます。無視します", sandboxOptionName);
                if (!bSandboxInlineValue && i + 1 < args.size() && !IsCommandLineOption(args[i + 1]))
                {
                    ++i;
                }
#endif
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (TryStripPrefix(args[i], kGpuParticleStressOption, sceneValue))
            {
                uint32_t particleCount = 0;
                if (m_GpuParticleStressCount != 0)
                {
                    LOG_ERROR_F("%s が重複しています", "--gpu-particle-stress");
                    return false;
                }
                if (!TryParseUInt32(sceneValue, particleCount) || particleCount == 0 ||
                    particleCount > NorvesLib::Core::Rendering::kGpuParticlePoolCapacity)
                {
                    LOG_ERROR_F("--gpu-particle-stress は 1〜%u の整数で指定してください",
                                NorvesLib::Core::Rendering::kGpuParticlePoolCapacity);
                    return false;
                }
                m_GpuParticleStressCount = particleCount;
                continue;
            }
#endif
            if (TryStripPrefix(args[i], kBananaCountOption, sceneValue))
            {
                uint32_t bananaCount = 0;
                if (m_bBananaCountSet)
                {
                    LOG_ERROR("--banana-count が重複しています");
                    return false;
                }
                if (!TryParseUInt32(sceneValue, bananaCount) || bananaCount == 0 ||
                    bananaCount > Game::GameModes::kMaxBananaCount)
                {
                    LOG_ERROR_F("--banana-count は 1〜%u の整数で指定してください", Game::GameModes::kMaxBananaCount);
                    return false;
                }
                m_BananaCount = bananaCount;
                m_bBananaCountSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], kStressMovingPercentOption, sceneValue))
            {
                float movingPercent = 0.0f;
                if (m_bStressMovingPercentSet)
                {
                    LOG_ERROR("--stress-moving-percent が重複しています");
                    return false;
                }
                if (!TryParseBoundedFloat(sceneValue, 0.0f, 100.0f, movingPercent))
                {
                    LOG_ERROR("--stress-moving-percent は 0〜100 の数で指定してください");
                    return false;
                }
                m_StressMovingPercent = movingPercent;
                m_bStressMovingPercentSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], kStressMovingTimeOption, sceneValue))
            {
                float movingStartTime = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, 0.0f, 1.0e6f, movingStartTime))
                {
                    LOG_ERROR("--stress-moving-time は 0〜1000000 の秒数で指定してください");
                    return false;
                }
                m_StressMovingStartTime = movingStartTime;
                continue;
            }
            if (TryStripPrefix(args[i], kStressStreamCellOption, sceneValue))
            {
                float streamCell = 0.0f;
                if (m_bStressStreamCellSet)
                {
                    LOG_ERROR("--stress-stream-cell が重複しています");
                    return false;
                }
                if (!TryParseBoundedFloat(sceneValue, Game::GameModes::kMinStressStreamCellMeters,
                                          Game::GameModes::kMaxStressStreamCellMeters, streamCell))
                {
                    LOG_ERROR_F("--stress-stream-cell は %.0f〜%.0f の数（m）で指定してください",
                                static_cast<double>(Game::GameModes::kMinStressStreamCellMeters),
                                static_cast<double>(Game::GameModes::kMaxStressStreamCellMeters));
                    return false;
                }
                m_StressStreamCellMeters = streamCell;
                m_bStressStreamCellSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], kStressStreamPeriodOption, sceneValue))
            {
                float streamPeriod = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, Game::GameModes::kMinStressStreamPeriod, 3600.0f, streamPeriod))
                {
                    LOG_ERROR_F("--stress-stream-period は %.2f〜3600 の秒数で指定してください",
                                static_cast<double>(Game::GameModes::kMinStressStreamPeriod));
                    return false;
                }
                m_StressStreamPeriod = streamPeriod;
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (args[i] == TEXT("--grassland-streaming"))
            {
                if (m_bGrasslandStreaming)
                {
                    LOG_ERROR("--grassland-streaming が重複しています");
                    return false;
                }
                if (m_GrasslandScatterStressCount != 0)
                {
                    LOG_ERROR("--grassland-streaming と --grassland-scatter-stress は同時に指定できません");
                    return false;
                }
                m_bGrasslandStreaming = true;
                continue;
            }
            if (TryStripPrefix(args[i], TEXT("--streaming-snap-test="), sceneValue) ||
                args[i] == TEXT("--streaming-snap-test"))
            {
                if (m_bStreamingSnapTest)
                {
                    LOG_ERROR("--streaming-snap-test が重複しています");
                    return false;
                }
                size_t comma = 0;
                while (comma < sceneValue.size() && sceneValue[comma] != TEXT(','))
                {
                    ++comma;
                }
                float x = 0.0f;
                float z = 0.0f;
                constexpr float maxCoordinate = std::numeric_limits<float>::max();
                if (args[i] == TEXT("--streaming-snap-test") || comma == sceneValue.size() ||
                    !TryParseBoundedFloat(sceneValue.substr(0, comma), -maxCoordinate, maxCoordinate, x) ||
                    !TryParseBoundedFloat(sceneValue.substr(comma + 1), -maxCoordinate, maxCoordinate, z))
                {
                    LOG_ERROR("--streaming-snap-test は <x>,<z> の形で有限の小数を2つ指定してください");
                    return false;
                }
                if (m_GrasslandScatterStressCount != 0)
                {
                    LOG_ERROR("--streaming-snap-test と --grassland-scatter-stress は同時に指定できません");
                    return false;
                }
                m_bStreamingSnapTest = true;
                m_StreamingSnapTestX = x;
                m_StreamingSnapTestZ = z;
                continue;
            }
            if (TryStripPrefix(args[i], TEXT("--grassland-wither="), sceneValue) ||
                args[i] == TEXT("--grassland-wither"))
            {
                if (m_bGrasslandWither)
                {
                    LOG_ERROR("--grassland-wither が重複しています");
                    return false;
                }
                size_t firstComma = 0;
                while (firstComma < sceneValue.size() && sceneValue[firstComma] != TEXT(','))
                {
                    ++firstComma;
                }
                size_t secondComma = firstComma < sceneValue.size() ? firstComma + 1 : sceneValue.size();
                while (secondComma < sceneValue.size() && sceneValue[secondComma] != TEXT(','))
                {
                    ++secondComma;
                }
                float x = 0.0f;
                float z = 0.0f;
                float radius = 0.0f;
                constexpr float maxValue = std::numeric_limits<float>::max();
                if (args[i] == TEXT("--grassland-wither") || secondComma == sceneValue.size() ||
                    !TryParseBoundedFloat(sceneValue.substr(0, firstComma), -maxValue, maxValue, x) ||
                    !TryParseBoundedFloat(sceneValue.substr(firstComma + 1, secondComma - firstComma - 1), -maxValue, maxValue, z) ||
                    !TryParseBoundedFloat(sceneValue.substr(secondComma + 1), 0.0f, maxValue, radius) || radius <= 0.0f)
                {
                    LOG_ERROR("--grassland-wither は <x>,<z>,<半径> の形で有限の小数を3つ指定し、半径は正にしてください");
                    return false;
                }
                m_bGrasslandWither = true;
                m_GrasslandWitherX = x;
                m_GrasslandWitherZ = z;
                m_GrasslandWitherRadius = radius;
                continue;
            }
            if (args[i] == TEXT("--grassland-wither-roundtrip") ||
                TryStripPrefix(args[i], TEXT("--grassland-wither-roundtrip="), sceneValue))
            {
                if (m_bGrasslandWitherRoundtrip)
                {
                    LOG_ERROR("--grassland-wither-roundtrip が重複しています");
                    return false;
                }
                if (args[i] != TEXT("--grassland-wither-roundtrip"))
                {
                    LOG_ERROR("--grassland-wither-roundtrip は値を付けずに指定してください");
                    return false;
                }
                m_bGrasslandWitherRoundtrip = true;
                continue;
            }
            if (TryStripPrefix(args[i], TEXT("--grassland-forest="), sceneValue))
            {
                if (m_bGrasslandForestSet)
                {
                    LOG_ERROR("--grassland-forest が重複しています");
                    return false;
                }
                if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                {
                    LOG_ERROR("--grassland-forest は on または off で指定してください");
                    return false;
                }
                m_bGrasslandForest = sceneValue == TEXT("on");
                m_bGrasslandForestSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], TEXT("--grassland-scatter-stress="), sceneValue))
            {
                uint32_t count = 0;
                if (m_GrasslandScatterStressCount != 0)
                {
                    LOG_ERROR("--grassland-scatter-stress が重複しています");
                    return false;
                }
                if (!TryParseUInt32(sceneValue, count) || count == 0 || count > 2000000u)
                {
                    LOG_ERROR("--grassland-scatter-stress は 1〜2000000 の整数で指定してください");
                    return false;
                }
                if (m_bGrasslandStreaming || m_bStreamingSnapTest)
                {
                    LOG_ERROR("--grassland-streaming または --streaming-snap-test と --grassland-scatter-stress は同時に指定できません");
                    return false;
                }
                m_GrasslandScatterStressCount = count;
                continue;
            }
#endif
            if (TryStripPrefix(args[i], kStressEntitiesOption, sceneValue))
            {
                uint32_t stressEntityCount = 0;
                if (m_bStressEntityCountSet)
                {
                    LOG_ERROR("--stress-entities が重複しています");
                    return false;
                }
                if (!TryParseUInt32(sceneValue, stressEntityCount) || stressEntityCount == 0 ||
                    stressEntityCount > Game::GameModes::kMaxStressEntityCount)
                {
                    LOG_ERROR_F("--stress-entities は 1〜%u の整数で指定してください", Game::GameModes::kMaxStressEntityCount);
                    return false;
                }
                m_StressEntityCount = stressEntityCount;
                m_bStressEntityCountSet = true;
#if NORVES_BUILD_DEVELOPMENT
                // MegaGeometry の区間ごとの描画コマンドの上限を 100 万に抑える（環境変数が無いときだけ）。既定の 419 万のままだと、
                // メッシュの種類 × Entity が増えたとき（約 3000 個から）コマンドのバッファの容量が 2^26 件（1.3 GB）へ跳ねて、
                // 何も描かれなくなる。MegaGeometryPass が最初に作られる前に環境変数へ渡す。
                {
                    char *existingMaxDraw = nullptr;
                    size_t existingLength = 0;
                    _dupenv_s(&existingMaxDraw, &existingLength, "NORVES_MEGA_MAX_DRAW_COUNT");
                    if (existingMaxDraw == nullptr)
                    {
                        _putenv_s("NORVES_MEGA_MAX_DRAW_COUNT", "1000000");
                    }
                    std::free(existingMaxDraw);
                }
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kAccessibilityOption, sceneValue))
            {
                if (!s_AccessibilityOverridePath.empty())
                {
                    LOG_ERROR("--accessibility が重複しています");
                    return false;
                }
                if (sceneValue.empty())
                {
                    LOG_ERROR("--accessibility には設定の JSON ファイルのパスを指定してください");
                    return false;
                }
                s_AccessibilityOverridePath = sceneValue;
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (TryStripPrefix(args[i], kSunShadowAutoDisableLuxOption, sceneValue))
            {
                if (s_SunShadowAutoDisableLux >= 0.0f)
                {
                    LOG_ERROR("--sun-shadow-auto-disable-lux が重複しています");
                    return false;
                }
                float lux = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, 0.0f, 1.0e9f, lux))
                {
                    LOG_ERROR("--sun-shadow-auto-disable-lux は 0 以上の数（lux）で指定してください");
                    return false;
                }
                s_SunShadowAutoDisableLux = lux;
                continue;
            }
            if (TryStripPrefix(args[i], kMegaLodErrorPxOption, sceneValue))
            {
                // 画素の閾値は正の有限な数。MegaGeometryPass が最初に作られる前に環境変数へ渡す。
                float threshold = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, 1.0e-6f, 1.0e9f, threshold))
                {
                    LOG_ERROR("--mega-lod-error-px は 0 より大きい数で指定してください");
                    return false;
                }
                char thresholdText[32] = {};
                std::snprintf(thresholdText, sizeof(thresholdText), "%.9g", static_cast<double>(threshold));
                _putenv_s("NORVES_MEGA_LOD_ERROR_PX", thresholdText);
                continue;
            }
            if (TryStripPrefix(args[i], kGeometryRequestCapacityOption, sceneValue))
            {
                // 描画側の初期化（要求のバッファを作る）より前に環境変数へ渡す
                uint32_t capacity = 0;
                if (!TryParseUInt32(sceneValue, capacity) || capacity == 0)
                {
                    LOG_ERROR("--geometry-request-capacity は正の整数で指定してください");
                    return false;
                }
                char capacityText[16] = {};
                std::snprintf(capacityText, sizeof(capacityText), "%u", capacity);
                _putenv_s("NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY", capacityText);
                continue;
            }
#endif
            if (TryStripPrefix(args[i], kRenderParallelRecordOption, sceneValue))
            {
                // 描画の最初のフレームより前に環境変数へ渡す（描画側は最初のフレームで 1 回だけ読む）。
                if (sceneValue == TEXT("on"))
                {
                    _putenv_s("NORVES_RENDER_PARALLEL_RECORD", "1");
                }
                else if (sceneValue == TEXT("off"))
                {
                    _putenv_s("NORVES_RENDER_PARALLEL_RECORD", "0");
                }
                else
                {
                    LOG_ERROR("--render-parallel-record は on か off で指定してください");
                    return false;
                }
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (TryStripPrefix(args[i], kGameThreadPacingOption, sceneValue))
            {
                // 最初のパケットを渡す前に環境変数へ渡す（描画側は最初のパケットで 1 回だけ読む）。
                if (sceneValue == TEXT("on"))
                {
                    _putenv_s("NORVES_GT_PACING", "1");
                }
                else if (sceneValue == TEXT("off"))
                {
                    _putenv_s("NORVES_GT_PACING", "0");
                }
                else
                {
                    LOG_ERROR("--gt-pacing は on か off で指定してください");
                    return false;
                }
                continue;
            }
            if (TryStripPrefix(args[i], kFrameArenaInitialKbOption, sceneValue))
            {
                // 描画の最初のフレームより前に環境変数へ渡す
                uint32_t kilobytes = 0;
                if (!TryParseUInt32(sceneValue, kilobytes) || kilobytes == 0 || kilobytes > 1024u * 1024u)
                {
                    LOG_ERROR("--frame-arena-initial-kb は 1 から 1048576 までの整数で指定してください");
                    return false;
                }
                char kilobytesText[16] = {};
                std::snprintf(kilobytesText, sizeof(kilobytesText), "%u", kilobytes);
                _putenv_s("NORVES_FRAME_ARENA_INITIAL_KB", kilobytesText);
                continue;
            }
            if (TryStripPrefix(args[i], kRenderGraphTransientSlotsOption, sceneValue))
            {
                // 描画の初期化より前に環境変数へ渡す
                uint32_t slots = 0;
                if (!TryParseUInt32(sceneValue, slots) || slots == 0 || slots > 4u)
                {
                    LOG_ERROR("--rg-transient-slots は 1 から 4 までの整数で指定してください");
                    return false;
                }
                char slotsText[16] = {};
                std::snprintf(slotsText, sizeof(slotsText), "%u", slots);
                _putenv_s("NORVES_RG_TRANSIENT_SLOTS", slotsText);
                continue;
            }
            if (TryStripPrefix(args[i], kFramesInFlightOption, sceneValue))
            {
                // スワップチェーンの作成（RHI の初期化）より前に環境変数へ渡す
                uint32_t framesInFlight = 0;
                if (!TryParseUInt32(sceneValue, framesInFlight) || framesInFlight == 0 || framesInFlight > 2u)
                {
                    LOG_ERROR("--frames-in-flight は 1 か 2 で指定してください");
                    return false;
                }
                char framesText[16] = {};
                std::snprintf(framesText, sizeof(framesText), "%u", framesInFlight);
                _putenv_s("NORVES_FRAMES_IN_FLIGHT", framesText);
                continue;
            }
#endif
            if (TryStripPrefix(args[i], kEngineChecksOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                auto *checksEngine = NorvesLib::Core::Engine::GEngine;
                if (checksEngine == nullptr || !checksEngine->GetEngineChecks().EnableList(sceneValue.c_str()))
                {
                    LOG_ERROR("--engine-checks は大文字・数字・下線の名前をカンマで区切って指定してください");
                    return false;
                }
#else
                LOG_WARNING("--engine-checks は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (args[i] == kEngineChecksSelfTestFailOption)
            {
                s_bEngineChecksSelfTestFail = true;
                continue;
            }
            if (args[i] == kMegaSceneFullSyncOption)
            {
                s_bMegaSceneFullSync = true;
                continue;
            }
            if (TryStripPrefix(args[i], kDisplayCheckOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue == TEXT("scene"))
                {
                    s_DisplayCheckMode = DisplayCheckMode::Scene;
                }
                else if (sceneValue == TEXT("ramp"))
                {
                    s_DisplayCheckMode = DisplayCheckMode::Ramp;
                }
                else
                {
                    LOG_ERROR("--display-check は scene か ramp で指定してください");
                    return false;
                }
#else
                LOG_WARNING("--display-check は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (args[i] == kWastelandCommonLightOption || args[i] == kWastelandGrayPlateOption ||
                args[i] == kWastelandGrayMaterialOption)
            {
#if NORVES_BUILD_DEVELOPMENT
                if (args[i] == kWastelandCommonLightOption)
                {
                    s_WastelandCommonLight.bEnabled = true;
                }
                else if (args[i] == kWastelandGrayPlateOption)
                {
                    s_WastelandCommonLight.bGrayPlate = true;
                }
                else
                {
                    s_WastelandCommonLight.bGrayMaterial = true;
                }
#else
                LOG_WARNING("--wasteland-common-light・--wasteland-gray-plate・--wasteland-gray-material は開発ビルドだけで"
                            "使えます。無視します");
#endif
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            // --capture-png のフォルダを覚える（--capture-png はほかの処理も読むので、ここでは消費せずに次の判定へ進む）
            if (TryStripPrefix(args[i], kCapturePngOption, sceneValue))
            {
                size_t directoryLength = 0;
                for (size_t c = 0; c < sceneValue.size(); ++c)
                {
                    if (sceneValue[c] == '/' || sceneValue[c] == '\\')
                    {
                        directoryLength = c;
                    }
                }
                s_WastelandCaptureDir = directoryLength > 0 ? sceneValue.substr(0, directoryLength) : String(".");
            }
#endif
            if (TryStripPrefix(args[i], kWastelandHideOption, sceneValue))
            {
                String unknownName;
                if (!Game::GameModes::WastelandHide::Parse(sceneValue, s_WastelandHideMask, unknownName))
                {
                    LOG_ERROR_F("--wasteland-hide の名前「%s」は使えません（clouds・foliage・rocks・gravel・buildings・aerial・fog を + で"
                                "つなぐか all・all-but-building・all-but-plant）",
                                unknownName.c_str());
                    return false;
                }
                continue;
            }
            if (args[i] == kWastelandFinestLodOption)
            {
#if NORVES_BUILD_DEVELOPMENT
                // MegaGeometryPass が最初に作られる前に環境変数へ渡す（--mega-lod-error-px と同じ道）
                s_bWastelandFinestLod = true;
                _putenv_s("NORVES_MEGA_LOD_ERROR_PX", kFinestLodErrorPx);
                // 見える地形を全部最も細かい段で持てるよう、VRAM の予算のジオメトリの取り分を大きくする（荒野は VT を使わない）
                _putenv_s("NORVES_VRAM_GEOMETRY_SHARE", kFinestLodGeometryShare);
                // ページはメッシュと同じ塊にしか置けないので、塊を大きくして全部のメッシュのページに置き場を分け合わせる
                _putenv_s("NORVES_GEOMETRY_POOL_BLOCK_MB", kFinestLodGeometryBlockMb);
                _putenv_s("NORVES_GEOMETRY_POOL_SPREAD", kFinestLodGeometryPoolSpread);
                // 1 フレームに使うページが要求の列の既定の容量を超えても、使用の印が LRU に届くよう容量を広げる
                _putenv_s("NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY", kFinestLodPageRequestCapacity);
                // 崖の視点は 1 フレームに 600 万クラスタを超えて描くので、可視クラスタの列と区間の描画コマンドの上限を広げる
                _putenv_s("NORVES_MEGA_VISIBLE_LIST_CAPACITY", kFinestLodClusterCapacity);
                _putenv_s("NORVES_MEGA_MAX_DRAW_COUNT", kFinestLodClusterCapacity);
#else
                LOG_WARNING("--wasteland-finest-lod は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandCliffDetailOption, sceneValue))
            {
                if (sceneValue != TEXT("off") && sceneValue != TEXT("on"))
                {
                    LOG_ERROR("--wasteland-cliff-detail には off か on を指定してください");
                    return false;
                }
#if NORVES_BUILD_DEVELOPMENT
                s_bWastelandCliffDetailOff = sceneValue == TEXT("off");
#else
                LOG_WARNING("--wasteland-cliff-detail は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandTalusLimitOption, sceneValue))
            {
                if (sceneValue != TEXT("off") && sceneValue != TEXT("on"))
                {
                    LOG_ERROR("--wasteland-talus-limit には off か on を指定してください");
                    return false;
                }
#if NORVES_BUILD_DEVELOPMENT
                s_bWastelandTalusLimitOff = sceneValue == TEXT("off");
#else
                LOG_WARNING("--wasteland-talus-limit は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandExportTerrainOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue.empty())
                {
                    LOG_ERROR("--wasteland-export-terrain には書き出すフォルダを指定してください");
                    return false;
                }
                s_WastelandExportTerrainDir = sceneValue;
#else
                LOG_WARNING("--wasteland-export-terrain は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandExportPlacementOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue.empty())
                {
                    LOG_ERROR("--wasteland-export-placement には書き出す JSON のパスを指定してください");
                    return false;
                }
                s_WastelandExportPlacementPath = sceneValue;
#else
                LOG_WARNING("--wasteland-export-placement は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandAntiAliasingOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue == TEXT("fxaa"))
                {
                    s_WastelandAntiAliasing = Game::GameModes::WastelandAntiAliasing::Fxaa;
                }
                else if (sceneValue == TEXT("taa"))
                {
                    s_WastelandAntiAliasing = Game::GameModes::WastelandAntiAliasing::TemporalAA;
                }
                else if (sceneValue == TEXT("none"))
                {
                    s_WastelandAntiAliasing = Game::GameModes::WastelandAntiAliasing::None;
                }
                else
                {
                    LOG_ERROR("--wasteland-aa は fxaa か taa か none で指定してください");
                    return false;
                }
#else
                LOG_WARNING("--wasteland-aa は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandRenderScaleOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (!TryParseBoundedFloat(sceneValue, 0.5f, 1.0f, s_WastelandRenderScale))
                {
                    LOG_ERROR("--wasteland-render-scale は 0.5〜1 で指定してください");
                    return false;
                }
#else
                LOG_WARNING("--wasteland-render-scale は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kTerrainMipBiasOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                // 地形のサンプラーが最初に作られる前に環境変数へ渡す
                float bias = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, -4.0f, 4.0f, bias))
                {
                    LOG_ERROR("--terrain-mip-bias は -4〜4 で指定してください");
                    return false;
                }
                char biasText[32] = {};
                std::snprintf(biasText, sizeof(biasText), "%.9g", static_cast<double>(bias));
                _putenv_s("NORVES_TERRAIN_MIP_BIAS", biasText);
#else
                LOG_WARNING("--terrain-mip-bias は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kTerrainAnisotropyOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                uint32_t anisotropy = 0;
                if (!TryParseUInt32(sceneValue, anisotropy) || anisotropy < 1u || anisotropy > 16u)
                {
                    LOG_ERROR("--terrain-anisotropy は 1〜16 の整数で指定してください");
                    return false;
                }
                char anisotropyText[16] = {};
                std::snprintf(anisotropyText, sizeof(anisotropyText), "%u", anisotropy);
                _putenv_s("NORVES_TERRAIN_MAX_ANISOTROPY", anisotropyText);
#else
                LOG_WARNING("--terrain-anisotropy は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kRTGIOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                {
                    LOG_ERROR("--rt-gi は on か off で指定してください");
                    return false;
                }
                _putenv_s("NORVES_RT_GI", sceneValue == TEXT("off") ? "0" : "1");
#else
                LOG_WARNING("--rt-gi は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kRTGIBounceOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                // RTGI が最初に定数を作る前に環境変数へ渡す
                if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                {
                    LOG_ERROR("--rtgi-bounce は on か off で指定してください");
                    return false;
                }
                _putenv_s("NORVES_RTGI_BOUNCE", sceneValue == TEXT("off") ? "0" : "1");
#else
                LOG_WARNING("--rtgi-bounce は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kRTGISpecularOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                // 照明が最初に定数を作る前に環境変数へ渡す
                if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                {
                    LOG_ERROR("--rtgi-specular は on か off で指定してください");
                    return false;
                }
                _putenv_s("NORVES_RTGI_SPECULAR", sceneValue == TEXT("off") ? "0" : "1");
#else
                LOG_WARNING("--rtgi-specular は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kWastelandRTGINonCasterOcclusionOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue != TEXT("on") && sceneValue != TEXT("off"))
                {
                    LOG_ERROR("--wasteland-rtgi-non-caster-occlusion は on か off で指定してください");
                    return false;
                }
                s_bWastelandRTGINonCasterOcclusion = sceneValue == TEXT("on");
#else
                LOG_WARNING("--wasteland-rtgi-non-caster-occlusion は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            {
                bool bTemporalAAParam = false;
                bool bTemporalAAParamValid = true;
                for (const TemporalAAParamOption &option : kTemporalAAParamOptions)
                {
                    if (!TryStripPrefix(args[i], option.Prefix, sceneValue))
                    {
                        continue;
                    }
                    bTemporalAAParam = true;
#if NORVES_BUILD_DEVELOPMENT
                    // TAA のパスが最初に定数を読む前に環境変数へ渡す
                    float value = 0.0f;
                    if (!TryParseBoundedFloat(sceneValue, option.Minimum, option.Maximum, value))
                    {
                        LOG_ERROR_F("TAA の差し替え（%s）は %.2f〜%.2f で指定してください", option.EnvName,
                                    static_cast<double>(option.Minimum), static_cast<double>(option.Maximum));
                        bTemporalAAParamValid = false;
                        break;
                    }
                    char valueText[32] = {};
                    std::snprintf(valueText, sizeof(valueText), "%.9g", static_cast<double>(value));
                    _putenv_s(option.EnvName, valueText);
#else
                    LOG_WARNING("--taa-current-weight・--taa-clip-gamma・--taa-sharpen・--taa-jitter-scale・--taa-geometry-lod-scale・"
                                "--taa-history-sharpness・--taa-resample-current-weight は開発ビルドだけで使えます。無視します");
#endif
                    break;
                }
                if (!bTemporalAAParamValid)
                {
                    return false;
                }
                if (bTemporalAAParam)
                {
                    continue;
                }
            }
            if (TryStripPrefix(args[i], kVramGeometryShareOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                uint32_t share = 0;
                if (!TryParseUInt32(sceneValue, share) || share < 1u || share > 65535u)
                {
                    LOG_ERROR("--vram-geometry-share は 1〜65535 の整数で指定してください");
                    return false;
                }
                char shareText[16] = {};
                std::snprintf(shareText, sizeof(shareText), "%u", share);
                _putenv_s("NORVES_VRAM_GEOMETRY_SHARE", shareText);
#else
                LOG_WARNING("--vram-geometry-share は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kCommonLightCaseOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (sceneValue == TEXT("sun"))
                {
                    s_WastelandCommonLight.Case = Game::GameModes::WastelandCommonLight::LightCase::SunOnly;
                }
                else if (sceneValue == TEXT("sky"))
                {
                    s_WastelandCommonLight.Case = Game::GameModes::WastelandCommonLight::LightCase::SkyOnly;
                }
                else
                {
                    LOG_ERROR("--common-light-case は sun か sky で指定してください");
                    return false;
                }
#else
                LOG_WARNING("--common-light-case は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (args[i] == kStressBatchCellsOption)
            {
                m_bStressBatchCells = true;
                continue;
            }
            if (args[i] == TEXT("--camera-path-capture-time"))
            {
#if NORVES_BUILD_DEVELOPMENT
                LOG_ERROR("--camera-path-capture-time は = に続けて秒数を指定してください");
                return false;
#else
                LOG_WARNING("--camera-path-capture-time は開発ビルドだけで使えます。無視します");
                continue;
#endif
            }
            if (TryStripPrefix(args[i], kCameraPathCaptureTimeOption, sceneValue))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (m_CameraPathCaptureTime >= 0.0)
                {
                    LOG_ERROR("--camera-path-capture-time が重複しています");
                    return false;
                }
                if (!TryParsePathCaptureTime(sceneValue, m_CameraPathCaptureTime))
                {
                    LOG_ERROR("--camera-path-capture-time は 0 以上の有限の秒数で指定してください");
                    return false;
                }
#else
                LOG_WARNING("--camera-path-capture-time は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (args[i] == kCameraPathPlayOption)
            {
#if NORVES_BUILD_DEVELOPMENT
                m_bCameraPathPlay = true;
#else
                LOG_WARNING("--camera-path-play は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kMassBudgetRowsOption, sceneValue))
            {
                uint32_t rows = 0;
                if (!TryParseUInt32(sceneValue, rows) || rows == 0)
                {
                    LOG_ERROR("--mass-budget-rows は 1 以上の整数で指定してください");
                    return false;
                }
                s_MassBudget.RowsPerFrame = rows;
                s_bMassBudgetSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], kMassBudgetMsOption, sceneValue))
            {
                float milliseconds = 0.0f;
                if (!TryParseBoundedFloat(sceneValue, 0.0f, 1000.0f, milliseconds))
                {
                    LOG_ERROR("--mass-budget-ms は 0〜1000 の数（ms。0 は時間で止めない）で指定してください");
                    return false;
                }
                s_MassBudget.MillisecondsPerFrame = milliseconds;
                s_bMassBudgetSet = true;
                continue;
            }
            if (TryStripPrefix(args[i], kCameraScriptOption, sceneValue))
            {
                if (!m_CameraScriptPath.empty())
                {
                    LOG_ERROR("--camera-script が重複しています");
                    return false;
                }
                if (sceneValue.empty())
                {
                    LOG_ERROR("--camera-script には台本のパスを指定してください");
                    return false;
                }
#if NORVES_BUILD_DEVELOPMENT
                m_CameraScriptPath = sceneValue;
                {
                    // 作業ディレクトリは実行ファイルのディレクトリなので、相対パスで見つからなければ内容のルートを基準に探す。
                    if (!Platform::IsAbsolutePath(sceneValue) && !Platform::PathExists(sceneValue))
                    {
                        const String fromContentRoot = NorvesLib::Core::GEngine.GetRuntimePaths().ResolveContentPath(sceneValue);
                        if (fromContentRoot != sceneValue && Platform::PathExists(fromContentRoot))
                        {
                            m_CameraScriptPath = fromContentRoot;
                        }
                    }
                }
#else
                LOG_WARNING("--camera-script は開発ビルドだけで使えます。無視します");
#endif
                continue;
            }
            if (TryStripPrefix(args[i], kSceneCycleSmokeOption, sceneValue))
            {
                if (m_SceneCycle.IsEnabled())
                {
                    LOG_ERROR("--scene-cycle-smoke が重複しています");
                    return false;
                }
                if (!m_SceneCycle.ParseScenes(sceneValue.c_str()))
                {
                    return false;
                }
                continue;
            }
            if (TryStripPrefix(args[i], kSceneCycleCountOption, sceneValue))
            {
                uint32_t cycleCount = 0;
                if (!TryParseUInt32(sceneValue, cycleCount) || cycleCount == 0 || cycleCount > 1000)
                {
                    LOG_ERROR("--scene-cycle-count には 1〜1000 の整数を指定してください");
                    return false;
                }
                m_SceneCycle.SetCycleCount(cycleCount);
                continue;
            }
            if (args[i] == TEXT("--animation-debug"))
            {
                m_bAnimationDebugRequested = true;
                continue;
            }
            if (args[i] == TEXT("--fur-debug"))
            {
                m_bFurDebugRequested = true;
                continue;
            }
            const bool bMissingFurShellCount = args[i] == TEXT("--fur-shell-count");
            if (bMissingFurShellCount || TryStripPrefix(args[i], TEXT("--fur-shell-count="), sceneValue))
            {
                using namespace NorvesLib::Core::Rendering;
                if (bMissingFurShellCount || !TryParseUInt32(sceneValue, m_FurDebugShellCount) ||
                    m_FurDebugShellCount < FurMinLayerCount || m_FurDebugShellCount > FurMaxLayerCount)
                {
                    LOG_ERROR("--fur-shell-count は %u から %u までの整数で指定してください", FurMinLayerCount, FurMaxLayerCount);
                    return false;
                }
                continue;
            }
            const bool bMissingFurWetness = args[i] == TEXT("--fur-wetness");
            if (bMissingFurWetness || TryStripPrefix(args[i], TEXT("--fur-wetness="), sceneValue))
            {
                if (bMissingFurWetness || !TryParseBoundedFloat(sceneValue, 0.0f, 1.0f, m_FurDebugWetness))
                {
                    LOG_ERROR("--fur-wetness は 0 から 1 までの数値で指定してください");
                    return false;
                }
                continue;
            }
#if NORVES_BUILD_DEVELOPMENT
            const bool bMissingCoatShakeAt = args[i] == TEXT("--coat-shake-at");
            if (bMissingCoatShakeAt || TryStripPrefix(args[i], TEXT("--coat-shake-at="), sceneValue))
            {
                if (bMissingCoatShakeAt || !TryParseBoundedFloat(sceneValue, 0.0f, 86400.0f, m_CoatShakeAtSeconds))
                {
                    LOG_ERROR("--coat-shake-at は 0 から 86400 までの数値で指定してください");
                    return false;
                }
                continue;
            }
#endif
            if (args[i] == TEXT("--pose-modifiers-off"))
            {
                m_bPoseModifiersOffRequested = true;
                continue;
            }
            if (args[i] == kStartupSkinnedProbeOption)
            {
                s_bRendering3DTestSkinnedProbe = true;
                continue;
            }
            if (TryStripPrefix(args[i], kStartupSkinnedProbeMaterialsOption, sceneValue))
            {
                uint32_t materialCount = 1u;
                if (!TryParseUInt32(sceneValue, materialCount) || (materialCount != 1u && materialCount != 2u))
                {
                    LOG_WARNING("--startup-skinned-probe-materials は 1 または 2 で指定してください。1 を使います");
                    materialCount = 1u;
                }
                s_Rendering3DTestSkinnedProbeMaterialCount = materialCount;
                continue;
            }
            if (args[i] == kDebugDrawTestLinesOption)
            {
                s_bRendering3DTestDebugDrawTestLines = true;
                continue;
            }

            if (args[i] == kStressGeometryOption)
            {
                s_Rendering3DTestStressGeometryCount = kStressGeometryDefaultCount;
                continue;
            }

            String stressGeometryValue;
            if (TryStripPrefix(args[i], kStressGeometryValueOption, stressGeometryValue))
            {
                if (!TryParseUInt32(stressGeometryValue, s_Rendering3DTestStressGeometryCount) ||
                    s_Rendering3DTestStressGeometryCount == 0u || s_Rendering3DTestStressGeometryCount > 4096u)
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: --stress-geometry "
                              "は個数を付けるなら 1〜4096 の整数で指定する");
                    return false;
                }
                continue;
            }

            String stressMegaInstancesValue;
            if (TryStripPrefix(args[i], kStressMegaInstancesOption, stressMegaInstancesValue))
            {
                if (!TryParseUInt32(stressMegaInstancesValue, s_Rendering3DTestStressMegaInstances) ||
                    s_Rendering3DTestStressMegaInstances > 4096u)
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: "
                              "--stress-mega-instances は 0〜4096 の整数で指定する");
                    return false;
                }
                continue;
            }

            String startupScanPropsValue;
            if (TryStripPrefix(args[i], kStartupScanPropsOption, startupScanPropsValue))
            {
                if (startupScanPropsValue == String(TEXT("on")))
                {
                    s_bRendering3DTestScanProps = true;
                }
                else if (startupScanPropsValue == String(TEXT("off")))
                {
                    s_bRendering3DTestScanProps = false;
                }
                else
                {
                    LOG_ERROR("Rendering3DTest の引数の解析に失敗: "
                              "--startup-scan-props は on か off で指定する");
                    return false;
                }
                continue;
            }

            String captureSequenceRenderedFramesValue;
            if (TryStripPrefix(args[i], kCaptureSequenceRenderedFramesOption, captureSequenceRenderedFramesValue))
            {
                // 「60,75,90」の形。各値は1以上の描画フレーム数。
                captureSequenceRenderedFrames.clear();
                size_t begin = 0;
                while (begin <= captureSequenceRenderedFramesValue.size())
                {
                    size_t end = begin;
                    while (end < captureSequenceRenderedFramesValue.size() &&
                           captureSequenceRenderedFramesValue[end] != TEXT(','))
                    {
                        ++end;
                    }
                    uint32_t frames = 0;
                    if (!TryParseUInt32(captureSequenceRenderedFramesValue.substr(begin, end - begin), frames) ||
                        frames == 0)
                    {
                        LOG_ERROR("Game command line parse failed: "
                                  "--capture-sequence-rendered-frames は 1 "
                                  "以上の整数をカンマで区切って指定する");
                        return false;
                    }
                    captureSequenceRenderedFrames.push_back(frames);
                    begin = end + 1;
                }
                continue;
            }

            String captureSequenceValue;
            if (TryStripPrefix(args[i], kCaptureSequenceOption, captureSequenceValue))
            {
                if (captureSequenceValue.empty())
                {
                    LOG_ERROR("Game command line parse failed: --capture-sequence "
                              "の接頭辞が空");
                    return false;
                }
                captureSequencePrefix = captureSequenceValue;
                continue;
            }

            if (ToStdString(args[i]) == std::basic_string<TCHAR>(kRendering3DTestLayerCompositeSmokeOption))
            {
                s_bRendering3DTestLayerCompositeSmoke = true;
                continue;
            }

            if (ToStdString(args[i]) == std::basic_string<TCHAR>(kRendering3DTestUseCookedModelOption))
            {
                if (m_bRendering3DTestUseCookedModel)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-use-cooked-model");
                    return false;
                }

                m_bRendering3DTestUseCookedModel = true;
                continue;
            }

            bool bMatchedRoot = false;
            bool bRootHasInlineValue = false;
            String rootInlineValue;
            String parseError;
            if (!TryMatchTextureAssetOption(args[i],
                                            kTextureAssetRootOption,
                                            bMatchedRoot,
                                            bRootHasInlineValue,
                                            rootInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Texture asset command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedRoot)
            {
                if (!m_TextureAssetRoot.empty())
                {
                    LOG_ERROR("Texture asset command line parse failed: duplicate --texture-asset-root");
                    return false;
                }

                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kTextureAssetRootOption,
                                                 bRootHasInlineValue,
                                                 rootInlineValue,
                                                 m_TextureAssetRoot,
                                                 parseError))
                {
                    LOG_ERROR_F("Texture asset command line parse failed: %s", parseError.c_str());
                    return false;
                }
                continue;
            }

            bool bMatchedManifest = false;
            bool bManifestHasInlineValue = false;
            String manifestInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kTextureAssetManifestOption,
                                            bMatchedManifest,
                                            bManifestHasInlineValue,
                                            manifestInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Texture asset command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedManifest)
            {
                if (!m_TextureAssetManifestPath.empty())
                {
                    LOG_ERROR("Texture asset command line parse failed: duplicate --texture-asset-manifest");
                    return false;
                }

                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kTextureAssetManifestOption,
                                                 bManifestHasInlineValue,
                                                 manifestInlineValue,
                                                 m_TextureAssetManifestPath,
                                                 parseError))
                {
                    LOG_ERROR_F("Texture asset command line parse failed: %s", parseError.c_str());
                    return false;
                }
                continue;
            }

            bool bMatchedModel = false;
            bool bModelHasInlineValue = false;
            String modelInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kRendering3DTestModelOption,
                                            bMatchedModel,
                                            bModelHasInlineValue,
                                            modelInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedModel)
            {
                if (!m_Rendering3DTestModelPath.empty())
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-model");
                    return false;
                }

                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kRendering3DTestModelOption,
                                                 bModelHasInlineValue,
                                                 modelInlineValue,
                                                 m_Rendering3DTestModelPath,
                                                 parseError))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                    return false;
                }
                continue;
            }

            bool bMatchedBoardSmokeCount = false;
            bool bBoardSmokeCountHasInlineValue = false;
            String boardSmokeCountInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kRendering3DTestBoardSmokeCountOption,
                                            bMatchedBoardSmokeCount,
                                            bBoardSmokeCountHasInlineValue,
                                            boardSmokeCountInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedBoardSmokeCount)
            {
                if (bHasRendering3DTestBoardSmokeCount)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-board-smoke-count");
                    return false;
                }

                String boardSmokeCountText;
                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kRendering3DTestBoardSmokeCountOption,
                                                 bBoardSmokeCountHasInlineValue,
                                                 boardSmokeCountInlineValue,
                                                 boardSmokeCountText,
                                                 parseError))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                    return false;
                }

                uint32_t parsedBoardSmokeCount = 0;
                if (!TryParseUInt32(boardSmokeCountText, parsedBoardSmokeCount))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: invalid --rendering3dtest-board-smoke-count value \"%s\"",
                                boardSmokeCountText.c_str());
                    return false;
                }

                s_Rendering3DTestBoardSmokeCount = parsedBoardSmokeCount;
                bHasRendering3DTestBoardSmokeCount = true;
            }

            bool bMatchedBillboardSmokeCount = false;
            bool bBillboardSmokeCountHasInlineValue = false;
            String billboardSmokeCountInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kRendering3DTestBillboardSmokeCountOption,
                                            bMatchedBillboardSmokeCount,
                                            bBillboardSmokeCountHasInlineValue,
                                            billboardSmokeCountInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedBillboardSmokeCount)
            {
                if (bHasRendering3DTestBillboardSmokeCount)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-billboard-smoke-count");
                    return false;
                }

                String billboardSmokeCountText;
                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kRendering3DTestBillboardSmokeCountOption,
                                                 bBillboardSmokeCountHasInlineValue,
                                                 billboardSmokeCountInlineValue,
                                                 billboardSmokeCountText,
                                                 parseError))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                    return false;
                }

                uint32_t parsedBillboardSmokeCount = 0;
                if (!TryParseUInt32(billboardSmokeCountText, parsedBillboardSmokeCount))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: invalid --rendering3dtest-billboard-smoke-count value \"%s\"",
                                billboardSmokeCountText.c_str());
                    return false;
                }

                s_Rendering3DTestBillboardSmokeCount = parsedBillboardSmokeCount;
                bHasRendering3DTestBillboardSmokeCount = true;
            }

            bool bMatchedImpostorSmokeCount = false;
            bool bImpostorSmokeCountHasInlineValue = false;
            String impostorSmokeCountInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kRendering3DTestImpostorSmokeCountOption,
                                            bMatchedImpostorSmokeCount,
                                            bImpostorSmokeCountHasInlineValue,
                                            impostorSmokeCountInlineValue,
                                            parseError))
            {
                LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedImpostorSmokeCount)
            {
                if (bHasRendering3DTestImpostorSmokeCount)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-impostor-smoke-count");
                    return false;
                }

                String impostorSmokeCountText;
                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kRendering3DTestImpostorSmokeCountOption,
                                                 bImpostorSmokeCountHasInlineValue,
                                                 impostorSmokeCountInlineValue,
                                                 impostorSmokeCountText,
                                                 parseError))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: %s", parseError.c_str());
                    return false;
                }

                uint32_t parsedImpostorSmokeCount = 0;
                if (!TryParseUInt32(impostorSmokeCountText, parsedImpostorSmokeCount))
                {
                    LOG_ERROR_F("Rendering3DTest command line parse failed: invalid --rendering3dtest-impostor-smoke-count value \"%s\"",
                                impostorSmokeCountText.c_str());
                    return false;
                }

                s_Rendering3DTestImpostorSmokeCount = parsedImpostorSmokeCount;
                bHasRendering3DTestImpostorSmokeCount = true;
            }

            bool bMatchedInstancedMeshCount = false;
            bool bInstancedMeshCountHasInlineValue = false;
            String instancedMeshCountInlineValue;
            if (!TryMatchTextureAssetOption(args[i],
                                            kRendering3DTestInstancedMeshCountOption,
                                            bMatchedInstancedMeshCount,
                                            bInstancedMeshCountHasInlineValue,
                                            instancedMeshCountInlineValue,
                                            parseError))
            {
                LOG_ERROR("Rendering3DTest command line parse failed: %s", parseError.c_str());
                return false;
            }

            if (bMatchedInstancedMeshCount)
            {
                if (bHasRendering3DTestInstancedMeshCount)
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: duplicate --rendering3dtest-instanced-mesh-count");
                    return false;
                }

                String instancedMeshCountText;
                if (!ReadTextureAssetOptionValue(args,
                                                 i,
                                                 kRendering3DTestInstancedMeshCountOption,
                                                 bInstancedMeshCountHasInlineValue,
                                                 instancedMeshCountInlineValue,
                                                 instancedMeshCountText,
                                                 parseError))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: %s", parseError.c_str());
                    return false;
                }

                uint32_t parsedInstancedMeshCount = 0;
                if (!TryParseUInt32(instancedMeshCountText, parsedInstancedMeshCount))
                {
                    LOG_ERROR("Rendering3DTest command line parse failed: invalid --rendering3dtest-instanced-mesh-count value \"%s\"",
                              instancedMeshCountText.c_str());
                    return false;
                }

                if (parsedInstancedMeshCount > kRendering3DTestMaxInstancedMeshCount)
                {
                    LOG_WARNING("Rendering3DTest instanced mesh count clamped requested=%u clamped=%u",
                                parsedInstancedMeshCount,
                                kRendering3DTestMaxInstancedMeshCount);
                    parsedInstancedMeshCount = kRendering3DTestMaxInstancedMeshCount;
                }

                s_Rendering3DTestInstancedMeshCount = parsedInstancedMeshCount;
                bHasRendering3DTestInstancedMeshCount = true;
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        if (!m_CutsceneEditPath.empty() && m_CinematicShowcaseScene.empty())
        {
            m_CinematicShowcaseScene = TEXT("basic");
        }
#endif

        const bool bHasRoot = !m_TextureAssetRoot.empty();
        const bool bHasManifest = !m_TextureAssetManifestPath.empty();

        // 相対パスは実行ファイルのディレクトリから解決する（AssetFileReader は絶対のルートしか受けない）。
        const Platform::RuntimePaths& runtimePaths = NorvesLib::Core::GEngine.GetRuntimePaths();
        if (bHasRoot)
        {
            m_TextureAssetRoot = runtimePaths.ResolveExecutableRelativePath(m_TextureAssetRoot);
        }
        if (bHasManifest)
        {
            m_TextureAssetManifestPath = runtimePaths.ResolveExecutableRelativePath(m_TextureAssetManifestPath);
        }

        if (!bHasRoot && bHasManifest)
        {
            // マニフェストだけの指定は、クック済みの置き場を既定（RuntimePaths の cook のルート）で補う。
            // 既定と同じく、マニフェストに無い項目はばらの元画像で読む。
            m_TextureAssetRoot = runtimePaths.GetCookedAssetRoot();
            if (m_TextureAssetRoot.empty())
            {
                LOG_ERROR("テクスチャ資産の引数を解析できません: --texture-asset-manifest=\"%s\" の"
                          "クック済みの置き場が決まりません（マニフェストが無いか、実行ファイルの隣に Assets がありません。"
                          "--texture-asset-root を指定してください）",
                          m_TextureAssetManifestPath.c_str());
                return false;
            }
            if (!m_bNoCookedTextures && !runtimePaths.GetAssetRoot().empty())
            {
                m_TextureLooseAssetRoot = runtimePaths.GetAssetRoot();
            }
        }

        if (bHasRoot && !bHasManifest)
        {
            // root だけの指定は、クック済みの置き場の差し替えとして扱う（マニフェストは <root>/manifest.json）。
            // 既定と同じく、足りない項目はばらの元画像で読み、クック済みの色は元画像と同じ標本値で描く。
            String rootPrefix = m_TextureAssetRoot;
            while (!rootPrefix.empty() &&
                   (rootPrefix[rootPrefix.size() - 1] == '/' || rootPrefix[rootPrefix.size() - 1] == '\\'))
            {
                rootPrefix = rootPrefix.substr(0, rootPrefix.size() - 1);
            }
            m_TextureAssetManifestPath = rootPrefix + "/manifest.json";
            if (!m_bNoCookedTextures && !runtimePaths.GetAssetRoot().empty())
            {
                m_TextureLooseAssetRoot = runtimePaths.GetAssetRoot();
            }
        }

        m_bHasTextureAssetRuntimeConfig = !m_TextureAssetRoot.empty() && !m_TextureAssetManifestPath.empty();
        if (!m_bHasTextureAssetRuntimeConfig && !m_bNoCookedTextures)
        {
            // 既定は実行時の cook の置き場（開発では build/CookedAssets/。CookAssets 対象が焼く）。マニフェストが無ければばらの元画像を読む。
            // マニフェストにない項目は資産のルートのばらの元画像を無圧縮で読む。
            const String& cookedRoot = runtimePaths.GetCookedAssetRoot();
            const String& cookedManifest = runtimePaths.GetCookedManifestPath();
            const String& looseRoot = runtimePaths.GetAssetRoot();
            if (!cookedRoot.empty() && !cookedManifest.empty() && Platform::FileExists(cookedManifest))
            {
                m_TextureAssetRoot = cookedRoot;
                m_TextureAssetManifestPath = cookedManifest;
                m_TextureLooseAssetRoot = looseRoot;
                m_bHasTextureAssetRuntimeConfig = true;
            }
            else
            {
                LOG_WARNING_F("COOKED_ASSETS_MISSING manifest=\"%s\" "
                              "%s"
                              "（ビルド対象 CookAssets でクック済みを作れます）",
                              cookedManifest.empty() ? "(none)" : cookedManifest.c_str(),
                              Asset::IsCookedOnly(NorvesLib::Core::GEngine.GetAssetFallbackPolicy(), Asset::AssetKind::Texture)
                                  ? "クック済みだけを読む設定のため、元画像は開きません"
                                  : "ばらの元画像を無圧縮で読みます");
                // 読む各パスに TEXTURE_COOKED_MISSING を出すため、ばらの元画像の root を持ち、起動後に入れ直す。
                if (!looseRoot.empty())
                {
                    m_TextureLooseAssetRoot = looseRoot;
                    m_bCookedManifestUnavailable = true;
                }
            }
        }
        if (m_bRendering3DTestUseCookedModel &&
            (!m_bHasTextureAssetRuntimeConfig || m_Rendering3DTestModelPath.empty()))
        {
            LOG_ERROR("--rendering3dtest-use-cooked-model にはクック済みの置き場（--texture-asset-root か既定の CookedAssets）と "
                      "--rendering3dtest-model が要ります");
            return false;
        }
        if (m_bHasTextureAssetRuntimeConfig)
        {
            LOG_INFO_F("Texture asset runtime config parsed root=\"%s\" manifest=\"%s\"",
                       m_TextureAssetRoot.c_str(),
                       m_TextureAssetManifestPath.c_str());
        }
        if (!m_Rendering3DTestModelPath.empty())
        {
            LOG_INFO_F("Rendering3DTest model path parsed path=\"%s\"",
                       m_Rendering3DTestModelPath.c_str());
        }
        if (bHasRendering3DTestBoardSmokeCount)
        {
            LOG_INFO("Rendering3DTest board smoke count parsed count=%u",
                     s_Rendering3DTestBoardSmokeCount);
        }
        if (bHasRendering3DTestBillboardSmokeCount)
        {
            LOG_INFO("Rendering3DTest billboard smoke count parsed count=%u",
                     s_Rendering3DTestBillboardSmokeCount);
        }
        if (bHasRendering3DTestImpostorSmokeCount)
        {
            LOG_INFO("Rendering3DTest impostor smoke count parsed count=%u",
                     s_Rendering3DTestImpostorSmokeCount);
        }
        if (bHasRendering3DTestInstancedMeshCount)
        {
            LOG_INFO("Rendering3DTest instanced mesh count parsed count=%u",
                     s_Rendering3DTestInstancedMeshCount);
        }
        if (s_bRendering3DTestLayerCompositeSmoke)
        {
            LOG_INFO("Rendering3DTest layer composite smoke parsed enabled=true");
        }
        if (bHasRendering3DTestPhysicsSmoke)
        {
            LOG_INFO("Rendering3DTest physics smoke parsed enabled=true");
        }

        // モジュールシステム第1段1C-ii: --dummy-overlay 不変条件ゲート。
        // 値を取らない bare フラグの厳密一致を走査し、指定時のみ描画ダミーモジュールを
        // ModuleRegistry へ登録する。フラグ無しでは一切登録せず、overlay seam は完全
        // no-op(F1 描画 baseline 不変)を保つ。OnPreInitialize は ApplicationProcessor の
        // InstallAll より前に走るため、ここで登録すれば InstallAll が寿命を駆動する。
        bool bDummyOverlay = false;
        for (size_t i = 0; i < args.size(); ++i)
        {
            if (ToStdString(args[i]) == std::basic_string<TCHAR>(kDummyOverlayOption))
            {
                bDummyOverlay = true;
                break;
            }
        }
        if (bDummyOverlay)
        {
            NorvesLib::Core::Module::RegisterDummyRenderModule(
                NorvesLib::Core::Module::GetModuleRegistry());
            LOG_INFO("Module runtime option --dummy-overlay: DummyRenderModule registered");
        }

        bool bM9WorldCompare = false;
        String m9ComparePngPath;
#if NORVES_BUILD_DEVELOPMENT
        bool bM9CompareAov = false;
        bool bM9CompareDeterministic = false;
        for (const auto& argument : args)
        {
            bM9WorldCompare = bM9WorldCompare || argument == TEXT("--m9-world-compare");
            bM9CompareAov = bM9CompareAov || argument == TEXT("--capture-aov");
            bM9CompareDeterministic = bM9CompareDeterministic || argument == TEXT("--capture-deterministic");
            String value;
            if (TryStripPrefix(argument, kCapturePngOption, value))
            {
                m9ComparePngPath = value;
            }
        }
        if (bM9WorldCompare)
        {
            const auto dot = m9ComparePngPath.FindLast(TEXT('.'));
            const auto metadata = dot == String::npos ? String{} :
                m9ComparePngPath.substr(0, dot) + String(TEXT(".aov.json"));
            if (!bM9CompareAov || !bM9CompareDeterministic || m9ComparePngPath.empty() || metadata.empty() ||
                (Platform::FileExists(m9ComparePngPath) || Platform::DirectoryExists(m9ComparePngPath)) ||
                (Platform::FileExists(metadata) || Platform::DirectoryExists(metadata)))
            {
                LOG_ERROR("M9 の比較には未使用の --capture-png と --capture-aov・--capture-deterministic が必要です");
                return false;
            }
        }
#endif
#if defined(NORVES_GAME_AUDIO) && NORVES_BUILD_DEVELOPMENT
        String audioSmokeError;
        if (!Game::Gameplay::Audio::ParseAudioSmokeArguments(args, m_AudioSmokeOptions, audioSmokeError))
        {
            LOG_ERROR("%s", audioSmokeError.c_str());
            return false;
        }
        m_bAudioSmoke = m_AudioSmokeOptions.bRequested;
#else
        for (const auto& arg : args)
        {
            if (arg == kAudioSmokeOption)
            {
                m_bAudioSmoke = true;
            }
        }
#endif
        bool bM9WorldSmoke = false;
        for (size_t i = 0; i < args.size(); ++i)
        {
            if (args[i] == kM9WorldSmokeOption)
            {
                bM9WorldSmoke = true;
                break;
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        if (!m_CinematicShowcaseScene.empty() &&
            (m_bAudioSmoke || bM9WorldSmoke || bM9WorldCompare || m_M6ScriptSmokeController.IsEnabled() ||
             bHasRendering3DTestBoardSmokeCount || bHasRendering3DTestBillboardSmokeCount ||
             bHasRendering3DTestImpostorSmokeCount || s_bRendering3DTestLayerCompositeSmoke ||
             bHasRendering3DTestPhysicsSmoke))
        {
            LOG_ERROR("スモーク用・M9 比較用の引数は --cinematic-showcase と併用できません");
            return false;
        }
#endif
        if (m_bAudioSmoke && (bM9WorldSmoke || bM9WorldCompare))
        {
            FailAudioSmoke("incompatible_options");
            return false;
        }
        if (bM9WorldSmoke || bM9WorldCompare)
        {
            m_M9WorldAcceptance = MakeShared<Game::GameModes::M9WorldAcceptanceConfig>();
            m_M9WorldAcceptance->bRequested = true;
            m_M9WorldAcceptance->bCompare = bM9WorldCompare;
            m_M9WorldAcceptance->ComparePngPath = m9ComparePngPath;
#if defined(NORVES_GAME_AUDIO)
            if (!bM9WorldCompare && NorvesLib::Modules::Audio::RegisterAudioModule(
                    NorvesLib::Core::Module::GetModuleRegistry()) == nullptr)
            {
                LOG_ERROR("M9 world smoke failed to register the XAudio2 module");
                return false;
            }
#else
            LOG_ERROR("M9 world smoke is unavailable because Game was built without audio support");
            return false;
#endif
            if (bM9WorldCompare)
            {
                LOG_INFO("M9_WORLD_COMPARE stage=registered pose_time=0");
            }
            else
            {
                LOG_INFO("M9_WORLD_SMOKE stage=registered");
#if defined(NORVES_GAME_AUDIO)
                Game::GameModes::EmitM9WorldSmokeMarker("M9_WORLD_SMOKE stage=registered");
#endif
            }
        }

        if (m_bAudioSmoke)
        {
#if defined(NORVES_GAME_AUDIO)
            NorvesLib::Modules::Audio::AudioModuleOptions options;
            options.bAllowNullBackendFallback = false;
            if (NorvesLib::Modules::Audio::RegisterAudioModule(
                    NorvesLib::Core::Module::GetModuleRegistry(), options) == nullptr)
            {
                FailAudioSmoke("register");
                return false;
            }
            LOG_INFO("AUDIO_SMOKE stage=registered");
#else
            LOG_ERROR("--audio-smoke には音声対応の Game が必要です");
            FailAudioSmoke("register");
            return false;
#endif
        }
#if defined(NORVES_GAME_AUDIO)
        if (!m_bAudioSmoke && !bM9WorldSmoke && !bM9WorldCompare)
        {
            NorvesLib::Modules::Audio::AudioModuleOptions options;
            options.bAllowNullBackendFallback = true;
            if (NorvesLib::Modules::Audio::RegisterAudioModule(
                    NorvesLib::Core::Module::GetModuleRegistry(), options) == nullptr)
            {
                LOG_WARNING("AUDIO_MODULE register=failed");
            }
            else
            {
                LOG_INFO("AUDIO_MODULE register=ok fallback_allowed=1");
            }
        }
#endif
#if defined(NORVES_GAME_STORE)
        {
            // 頒布先のストア(実績・統計・オーバーレイ・言語)。今は何もしない実装。
            // 終了は他のモジュールと同じく RenderThread の停止の後に ModuleRegistry が逆順に行う。
            NorvesLib::Modules::Store::StoreModuleOptions storeOptions;
            storeOptions.bPauseWorldWhileOverlayActive = true;
            if (NorvesLib::Modules::Store::RegisterStoreModule(
                    NorvesLib::Core::Module::GetModuleRegistry(), storeOptions) == nullptr)
            {
                LOG_WARNING("STORE_MODULE register=failed");
            }
            else
            {
                LOG_INFO("STORE_MODULE register=ok");
            }
        }
#endif

        {
            if (NorvesLib::Modules::Video::RegisterVideoModule(NorvesLib::Core::Module::GetModuleRegistry()) == nullptr)
            {
                LOG_WARNING("VIDEO_MODULE register=failed");
            }
            else
            {
                LOG_INFO("VIDEO_MODULE register=ok");
            }
        }

        auto* cinematic = NorvesLib::Modules::Cinematic::RegisterCinematicModule(
            NorvesLib::Core::Module::GetModuleRegistry());
        if (cinematic == nullptr)
        {
            LOG_WARNING("CINEMATIC_MODULE register=failed");
        }
        else
        {
            LOG_INFO("CINEMATIC_MODULE register=ok");
#if NORVES_BUILD_DEVELOPMENT
            for (const auto& argument : args)
            {
                String value;
                if (!TryStripPrefix(argument, kPostProcessProfileOption, value) && argument != TEXT("--postprocess-profile"))
                {
                    continue;
                }
                if (value.empty())
                {
                    LOG_ERROR("--postprocess-profile には = に続けてプロファイル名を指定してください");
                    return false;
                }
                const AnsiString name(value.c_str());
                if (!cinematic->GetPostProcessLayers().SetBaseProfile(name, 0.0f))
                {
                    LOG_ERROR("--postprocess-profile のプロファイル %s を読み込めません", name.c_str());
                    return false;
                }
                s_bPostProcessProfileArgument = true;
                LOG_INFO("POSTPROCESS_PROFILE base=%s", name.c_str());
            }
#endif
        }

        // 第2段 B-i: --imgui 不変条件ゲート。値を取らない bare フラグの厳密一致を走査し、
        // NORVES_ENABLE_IMGUI ビルドで指定された場合のみ ImGui モジュールを登録する。
        // フラグ無し or OFF ビルドでは一切登録せず、overlay seam は完全 no-op を保つ。
        // --capture-views と、その保存先・撮るまでのフレーム数を決める --capture-png・--exit-after-rendered-frames
        String capturePngPath;
        String mapCaptureSpecPath;
        bool bCaptureSession = false;
        bool bHasCaptureSessionOutput = false;
#if NORVES_BUILD_DEVELOPMENT
        bool bMapSmoke = false;
        String captureSessionPath;
        String captureSessionOutput;
        bool bSessionPathTracing = false;
        auto sessionPathTracingDebugOutput = Rendering::PathTracingDebugOutput::None;
        m_CaptureSessionPlan = {};
#endif
        bool bCaptureDeterministic = false;
        uint64_t captureSettledRenderedFrames = kCapturePngDefaultSettledRenderedFrames;
        uint64_t captureViewSettleRenderedFrames = Game::Debug::MultiViewCapture::kDefaultViewSettleRenderedFrames;
        bool bCaptureHdr = false;
        bool bCaptureAov = false;
        NorvesLib::Core::Rendering::AovExportOptions aovExportOptions;
        bool bAtmosphereDump = false;
        bool bCloudDump = false;
        bool bCloudOpacity = false;
        uint32_t geomSettleTraceSeconds = 0;
        for (size_t i = 0; i < args.size(); ++i)
        {
            String value;
            bCaptureDeterministic = bCaptureDeterministic || args[i] == TEXT("--capture-deterministic");
            if (ToStdString(args[i]) == std::basic_string<TCHAR>(kCaptureHdrOption))
            {
                bCaptureHdr = true;
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kAtmosphereDumpOption))
            {
                bAtmosphereDump = true;
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kCloudDumpOption))
            {
                bCloudDump = true;
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kCloudOpacityOption))
            {
                bCloudOpacity = true;
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kCaptureAovOption))
            {
                bCaptureAov = true;
            }
#if NORVES_BUILD_DEVELOPMENT
            else if (args[i] == kMapSmokeOption)
            {
                if (bMapSmoke)
                {
                    LOG_ERROR("--map-smoke が重複しています");
                    return false;
                }
                bMapSmoke = true;
            }
            else if (NorvesLib::Core::Rendering::TryParseAovExportArgument(args[i], aovExportOptions))
            {
                // --aov-export= などは --capture-aov と併せた複数視点の撮影で使う（値の誤りは設定の bValid に残る）
            }
#endif
            else if (args[i] == TEXT("--map-capture"))
            {
                LOG_ERROR("--map-capture には = に続けて設定ファイルのパスを指定してください");
                return false;
            }
            else if (TryStripPrefix(args[i], kMapCaptureOption, value))
            {
                if (!mapCaptureSpecPath.empty() || value.empty())
                {
                    LOG_ERROR("--map-capture は1回だけ、空でない設定ファイルのパスを指定してください");
                    return false;
                }
                mapCaptureSpecPath = value;
            }
            else if (TryStripPrefix(args[i], kCaptureViewsOption, value))
            {
                if (!m_CaptureViewsRequest.empty() || value.empty())
                {
                    LOG_ERROR("--capture-views は1回だけ、視点の名前（カンマ区切り）か all を指定する");
                    return false;
                }
                m_CaptureViewsRequest = value;
            }
            else if (TryStripPrefix(args[i], kCaptureSessionOption, value) || args[i] == TEXT("--capture-session"))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (bCaptureSession || value.empty())
                {
                    LOG_ERROR("--capture-session は1回だけ、空でない JSON のパスを指定してください");
                    return false;
                }
                captureSessionPath = value;
#endif
                bCaptureSession = true;
            }
            else if (TryStripPrefix(args[i], kCaptureSessionOutputOption, value) ||
                     args[i] == TEXT("--capture-session-output"))
            {
#if NORVES_BUILD_DEVELOPMENT
                if (bHasCaptureSessionOutput || value.empty())
                {
                    LOG_ERROR("--capture-session-output は1回だけ、空でない出力先を指定してください");
                    return false;
                }
                captureSessionOutput = value;
#endif
                bHasCaptureSessionOutput = true;
            }
            else if (TryStripPrefix(args[i], kCapturePngOption, value))
            {
                capturePngPath = value;
            }
            else if (TryStripPrefix(args[i], kExitAfterRenderedFramesOption, value))
            {
                uint32_t frames = 0;
                if (TryParseUInt32(value, frames) && frames > 0)
                {
                    captureSettledRenderedFrames = frames;
                }
            }
            else if (TryStripPrefix(args[i], kCaptureViewsSettleFramesOption, value))
            {
                uint32_t frames = 0;
                if (!TryParseUInt32(value, frames))
                {
                    LOG_ERROR("--capture-views-settle-frames には 0 以上の整数を指定する");
                    return false;
                }
                captureViewSettleRenderedFrames = frames;
            }
            else if (TryStripPrefix(args[i], kGeomSettleTraceOption, value))
            {
                if (!TryParseUInt32(value, geomSettleTraceSeconds) || geomSettleTraceSeconds == 0 ||
                    geomSettleTraceSeconds > kGeomSettleTraceMaxSeconds)
                {
                    LOG_ERROR("--geom-settle-trace には 1〜600 の秒数を指定する");
                    return false;
                }
            }
        }
        if (!bCaptureSession && bHasCaptureSessionOutput)
        {
#if NORVES_ENABLE_LOGGING
            LOG_ERROR("--capture-session-output は --capture-session と併せて指定してください");
#else
            std::fputs("--capture-session-output は --capture-session と併せて指定してください\n", stderr);
#endif
            return false;
        }
#if NORVES_BUILD_DEVELOPMENT
        if (bMapSmoke)
        {
            if (m_StartupSceneId.empty() || Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kLauncherSceneId))
            {
                LOG_ERROR("--map-smoke にはランチャー以外の --scene=<id> が必要です");
                return false;
            }
            if (!mapCaptureSpecPath.empty() || m_CameraPathCaptureTime >= 0.0)
            {
                LOG_ERROR("--map-smoke は --map-capture・--camera-path-capture-time と併用できません");
                return false;
            }
            m_MapRuntime.ConfigureSmoke({true, capturePngPath.empty() && !bCaptureSession});
        }
        if (bCaptureSession)
        {
            constexpr const TCHAR* incompatibleOptions[] = {
                TEXT("--capture-png"), TEXT("--capture-views"), TEXT("--capture-sequence"), TEXT("--map-capture"),
                TEXT("--camera-script"), TEXT("--camera-path-capture-time"), TEXT("--exit-after-rendered-frames"),
                TEXT("--capture-views-settle-frames"), TEXT("--capture-hdr"), TEXT("--capture-aov"),
                TEXT("--atmosphere-dump"), TEXT("--cloud-dump"), TEXT("--scene-view"),
            };
            for (const auto& argument : args)
            {
                String suffix;
                if (TryStripPrefix(argument, TEXT("--renderer="), suffix) &&
                    (suffix == TEXT("path-tracing") || suffix == TEXT("raster")))
                {
                    bSessionPathTracing = suffix == TEXT("path-tracing");
                }
                else if (TryStripPrefix(argument, TEXT("--path-tracing-debug-output="), suffix))
                {
                    using Rendering::PathTracingDebugOutput;
                    if (suffix == TEXT("hit-distance"))
                    {
                        sessionPathTracingDebugOutput = PathTracingDebugOutput::HitDistance;
                    }
                    else if (suffix == TEXT("shading-normal"))
                    {
                        sessionPathTracingDebugOutput = PathTracingDebugOutput::ShadingNormal;
                    }
                    else if (suffix == TEXT("none") || suffix == TEXT("albedo") ||
                             suffix == TEXT("metallic-roughness") || suffix == TEXT("sun-visibility"))
                    {
                        sessionPathTracingDebugOutput = PathTracingDebugOutput::None;
                    }
                }
                for (const TCHAR* option : incompatibleOptions)
                {
                    if (TryStripPrefix(argument, option, suffix) && (suffix.empty() || suffix[0] == TEXT('=')))
                    {
                        LOG_ERROR("--capture-session は %s と併用できません", option);
                        return false;
                    }
                }
            }

            String error;
            if (!Rendering::LoadCaptureSessionFile(captureSessionPath, m_CaptureSessionPlan, error))
            {
                LOG_ERROR("--capture-session を読めません: %s", error.c_str());
                return false;
            }
            if (bSessionPathTracing)
            {
                if (m_CaptureSessionPlan.MinimumPathTracingSamples == 0)
                {
                    LOG_ERROR("--capture-session でパストレーサーを使う場合は pathTracing.minSamples を指定してください");
                    return false;
                }
                if (Rendering::MakeCaptureSessionAovExportOptions(m_CaptureSessionPlan).IsAnyRequested())
                {
                    LOG_ERROR("--capture-session ではパストレーサーでラスタの AOV の pass を使えません");
                    return false;
                }
                if (sessionPathTracingDebugOutput == Rendering::PathTracingDebugOutput::None)
                {
                    LOG_WARNING("--capture-session のパストレーサーでは hit-distance または shading-normal を指定すると EXR も保存できます。今回は色だけを撮ります");
                }
            }
            if (bHasCaptureSessionOutput)
            {
                m_CaptureSessionPlan.OutputDirectory = captureSessionOutput;
            }

            m_CaptureViewsRequest.clear();
            if (!m_CaptureSessionPlan.bCameraPath)
            {
                for (const auto& frame : m_CaptureSessionPlan.Frames)
                {
                    if (frame.ViewName.find(TEXT(',')) != String::npos ||
                        frame.ViewName.find(TEXT('\0')) != String::npos)
                    {
                        LOG_ERROR("--capture-session の視点名にカンマやヌル文字は指定できません");
                        return false;
                    }
                    if (!m_CaptureViewsRequest.empty())
                    {
                        m_CaptureViewsRequest += TEXT(',');
                    }
                    m_CaptureViewsRequest += frame.ViewName;
                }
            }
        }
#else
        if (bCaptureSession)
        {
            // Release ではログが無効なので、起動引数の警告を標準エラーに出す。
            std::fputs("--capture-session は開発ビルドだけで使えます。無視します\n", stderr);
            bCaptureSession = false;
        }
#endif
        if (!s_LoadScenePaths.empty())
        {
            if (!m_StartupSceneId.empty() &&
                !Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kSandboxSceneId))
            {
                LOG_ERROR("--load-scene は sandbox 以外の --scene と併用できません。--load-scene を無視します");
                s_LoadScenePaths.clear();
            }
            else
            {
                m_StartupSceneId = String(Scenes::kSandboxSceneId);
            }
        }
        if (!mapCaptureSpecPath.empty())
        {
            if (capturePngPath.empty() || !bCaptureDeterministic || m_StartupSceneId.empty())
            {
                LOG_ERROR("--map-capture には --scene・--capture-png・--capture-deterministic が必要です");
                return false;
            }
            for (const auto& argument : args)
            {
                String value;
                if (argument == TEXT("--capture-views") || argument == TEXT("--capture-sequence") ||
                    argument == TEXT("--camera-script") || argument == TEXT("--camera-path-capture-time") ||
                    argument == TEXT("--geom-settle-trace") ||
                    TryStripPrefix(argument, kCaptureViewsOption, value) ||
                    TryStripPrefix(argument, kCaptureSequenceOption, value) ||
                    TryStripPrefix(argument, kCameraScriptOption, value) ||
                    TryStripPrefix(argument, kCameraPathCaptureTimeOption, value) ||
                    TryStripPrefix(argument, kGeomSettleTraceOption, value))
                {
                    LOG_ERROR("--map-capture は --capture-views・--capture-sequence・--camera-script・"
                              "--camera-path-capture-time・--geom-settle-trace と併用できません");
                    return false;
                }
                if (TryStripPrefix(argument, TEXT("--film-grain="), value) && !IsZeroFilmGrainValue(value))
                {
                    LOG_ERROR("--map-capture では --film-grain を 0 にしてください");
                    return false;
                }
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        if (m_CameraPathCaptureTime >= 0.0)
        {
            if (bCaptureHdr || bCaptureAov || !m_CaptureViewsRequest.empty() || !captureSequencePrefix.empty())
            {
                LOG_ERROR("--camera-path-capture-time は --capture-hdr・--capture-aov・--capture-views・--capture-sequence と併用できません");
                return false;
            }
            if (!m_bCameraPathPlay || capturePngPath.empty())
            {
                LOG_WARNING("--camera-path-capture-time は --camera-path-play と --capture-png が必要です。無視します");
                m_CameraPathCaptureTime = -1.0;
            }
            else if (m_CameraPathCaptureTime < m_CameraPathCapture.StartTimeSeconds)
            {
                LOG_ERROR("--camera-path-capture-time は --camera-path-time 以上にしてください");
                return false;
            }
            else
            {
                m_CameraPathCapturePngPath = capturePngPath;
            }
        }
#endif
        if (!bCaptureSession && !m_CaptureViewsRequest.empty())
        {
            if (capturePngPath.empty())
            {
                LOG_ERROR("--capture-views は --capture-png と併せて指定する（保存先のフォルダは --capture-png のパスのフォルダ）");
                return false;
            }
            if (!captureSequencePrefix.empty())
            {
                LOG_ERROR("--capture-views は --capture-sequence と併用できません");
                return false;
            }
        }
        if (m_FurDebugShellCount != 0 && !m_bFurDebugRequested)
        {
            LOG_ERROR("--fur-shell-count には --fur-debug が必要です");
            return false;
        }
        if (m_FurDebugWetness >= 0.0f && !m_bFurDebugRequested)
        {
            LOG_ERROR("--fur-wetness には --fur-debug が必要です");
            return false;
        }
#if NORVES_BUILD_DEVELOPMENT
        if (m_CoatShakeAtSeconds >= 0.0f && !m_bFurDebugRequested)
        {
            LOG_ERROR("--coat-shake-at には --fur-debug が必要です");
            return false;
        }
#endif
        if (!ResolveStartupScene())
        {
            return false;
        }
        if (!mapCaptureSpecPath.empty())
        {
            String error;
            if (!m_MapCapture.Configure(mapCaptureSpecPath, captureSettledRenderedFrames, &error))
            {
                LOG_ERROR("--map-capture の設定に失敗しました: %s", error.c_str());
                return false;
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        if (m_CameraPathCaptureTime >= 0.0 &&
            !Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kMegaBananasSceneId))
        {
            LOG_WARNING("--camera-path-capture-time は mega-bananas で使えます。このシーンでは無視します");
            m_CameraPathCaptureTime = -1.0;
            m_CameraPathCapturePngPath = {};
        }
        if (bCaptureSession)
        {
            const String sceneId = m_bLauncherStartup ? String(Scenes::kLauncherSceneId) : m_StartupSceneId;
            if (!m_MultiViewCapture.ConfigureSession(m_CaptureSessionPlan, sceneId, captureSessionPath,
                                                     args, &m_SceneViewSwitch))
            {
                return false;
            }
            if (bSessionPathTracing)
            {
                m_MultiViewCapture.SetSessionPathTracing(sessionPathTracingDebugOutput);
            }
            LOG_INFO_F("CAPTURE_SESSION configured scene=%s frames=%zu mode=%s dir=%s",
                       sceneId.c_str(), m_CaptureSessionPlan.Frames.size(),
                       m_CaptureSessionPlan.bCameraPath ? "camera_path" : "views",
                       m_CaptureSessionPlan.OutputDirectory.c_str());
        }
#endif
        if (!bCaptureSession && !m_CaptureViewNames.empty())
        {
            // 保存先は --capture-png のパスのフォルダ（区切りが無ければ作業ディレクトリ）
            String captureDirectory = TEXT(".");
            for (size_t index = capturePngPath.size(); index > 0; --index)
            {
                if (capturePngPath[index - 1] == TEXT('/') || capturePngPath[index - 1] == TEXT('\\'))
                {
                    captureDirectory = capturePngPath.substr(0, index - 1);
                    break;
                }
            }
            m_MultiViewCapture.Configure(m_CaptureViewNames, captureDirectory, captureSettledRenderedFrames,
                                         captureViewSettleRenderedFrames, &m_SceneViewSwitch);
            // カメラの台本の撮影（capture=<名前>）は、同じフォルダの <先頭の視点>.<名前>.png（HDR は .exr）へ書く
            m_CameraScriptCapture.Configure(captureDirectory, m_CaptureViewNames[0]);
#if NORVES_BUILD_DEVELOPMENT
            m_MultiViewCapture.SetCaptureHdr(bCaptureHdr);
            m_CameraScriptCapture.SetCaptureHdr(bCaptureHdr);
            m_MultiViewCapture.SetCaptureAov(bCaptureAov);
            if (bCaptureAov)
            {
                m_MultiViewCapture.SetAovExport(aovExportOptions);
            }
            m_MultiViewCapture.SetCaptureAtmosphere(bAtmosphereDump);
            if (bAtmosphereDump)
            {
                // 描画の初期化（OnPreInitialize の後）で SceneView が AtmosphereProbePass を足す
                _putenv_s("NORVES_ATMOSPHERE_DUMP", "1");
            }
            m_MultiViewCapture.SetCaptureClouds(bCloudDump);
            if (bCloudDump)
            {
                // 描画の初期化（OnPreInitialize の後）で SceneView が CloudProbePass を足す
                _putenv_s("NORVES_CLOUD_DUMP", "1");
            }
            m_MultiViewCapture.SetCaptureCloudOpacity(bCloudDump && bCloudOpacity);
            if (bCloudDump && bCloudOpacity)
            {
                // 同じく CloudProbePass が全画素の雲の不透明度の画像も書く
                _putenv_s("NORVES_CLOUD_OPACITY", "1");
            }
#else
            (void)bCaptureHdr;
            (void)bCaptureAov;
            (void)aovExportOptions;
#endif
            LOG_INFO_F("CAPTURE_VIEWS configured views=%zu settled_rendered_frames=%llu view_settle_frames=%llu dir=%s",
                       m_CaptureViewNames.size(), static_cast<unsigned long long>(captureSettledRenderedFrames),
                       static_cast<unsigned long long>(captureViewSettleRenderedFrames), captureDirectory.c_str());
        }
#if NORVES_BUILD_DEVELOPMENT
        if (bAtmosphereDump && m_CaptureViewNames.empty())
        {
            LOG_ERROR("--atmosphere-dump は --capture-views と併せて指定する（視点ごとの撮影の横へ書く）");
            return false;
        }
        if (bCloudDump && m_CaptureViewNames.empty())
        {
            LOG_ERROR("--cloud-dump は --capture-views と併せて指定する（視点ごとの撮影の横へ書く）");
            return false;
        }
        if (bCloudOpacity && !bCloudDump)
        {
            LOG_ERROR("--wasteland-cloud-opacity は --cloud-dump と併せて指定する（雲の書き出しの横へ書く）");
            return false;
        }
#else
        if (bAtmosphereDump)
        {
            LOG_WARNING("--atmosphere-dump は開発ビルドだけで使えます。無視します");
        }
        if (bCloudDump)
        {
            LOG_WARNING("--cloud-dump は開発ビルドだけで使えます。無視します");
        }
        if (bCloudOpacity)
        {
            LOG_WARNING("--wasteland-cloud-opacity は開発ビルドだけで使えます。無視します");
        }
#endif
#if NORVES_BUILD_DEVELOPMENT
        if (geomSettleTraceSeconds > 0)
        {
            // 記録の間は --capture-png の撮影を止める。--capture-views の撮影は止められないので併用しない
            if (!m_CaptureViewNames.empty())
            {
                LOG_ERROR("--geom-settle-trace は --capture-views と併用できません（1 視点の --capture-png と使う）");
                return false;
            }
            m_GeometrySettleTrace.Configure(geomSettleTraceSeconds);
            LOG_INFO_F("GEOM_SETTLE_TRACE configured seconds=%u", geomSettleTraceSeconds);
        }
#else
        if (geomSettleTraceSeconds > 0)
        {
            LOG_WARNING("--geom-settle-trace は開発ビルドだけで使えます。無視します");
        }
#endif
        if (!m_bAIScentSmoke && (!m_AIScentCapturePath.empty() || m_AIScentFogDensity > 0.0f))
        {
            LOG_ERROR("--ai-scent-capture と --ai-scent-fog を使うには --ai-scent-smoke が必要です");
            return false;
        }
        if (m_bAINavSmoke && m_bAIScentSmoke)
        {
            LOG_ERROR("--ai-nav-smoke と --ai-scent-smoke は併用できません");
            return false;
        }
        if (m_bAINavSmoke && m_bAIPerceptionSmoke)
        {
            LOG_ERROR("--ai-nav-smoke は --ai-perception-smoke と併用できません");
            return false;
        }
        if (m_bAIPerceptionSmoke && m_bAIScentSmoke)
        {
            LOG_ERROR("--ai-perception-smoke と --ai-scent-smoke は併用できません");
            return false;
        }
        const char* otherSmokeOption = m_bAIScentSmoke ? "--ai-scent-smoke" :
                                       m_bAIPerceptionSmoke ? "--ai-perception-smoke" :
                                       m_bAINavSmoke ? "--ai-nav-smoke" : nullptr;
        if (m_bAIFollowSmoke && otherSmokeOption)
        {
            LOG_ERROR("--ai-follow-smoke と %s は併用できません", otherSmokeOption);
            return false;
        }
        if ((m_bAIFollowSmoke || otherSmokeOption) && m_bAnimationDebugRequested)
        {
            LOG_ERROR("%s は --animation-debug と併用できません",
                      m_bAIFollowSmoke ? "--ai-follow-smoke" : otherSmokeOption);
            return false;
        }
#if NORVES_BUILD_DEVELOPMENT
        const bool bVideoScene = m_CinematicShowcaseScene == TEXT("video");
        const bool bHasVideoId = !s_CinematicVideoId.empty();
        if (bVideoScene != bHasVideoId)
        {
            LOG_ERROR("--cinematic-showcase=video と --cinematic-video は一緒に指定してください");
            return false;
        }
        if (bVideoScene && !m_CutsceneEditPath.empty())
        {
            LOG_ERROR("--cutscene-edit は --cinematic-showcase=video と併用できません");
            return false;
        }
        if (m_bCinematicShowcaseSkipAtSet && m_CinematicShowcaseScene.empty())
        {
            LOG_ERROR("--cinematic-showcase-skip-at には --cinematic-showcase が必要です");
            return false;
        }
        if (!m_CutsceneEditPath.empty() && m_bCinematicShowcaseSkipAtSet)
        {
            LOG_ERROR("--cutscene-edit は --cinematic-showcase-skip-at と併用できません");
            return false;
        }
#if !defined(NORVES_ENABLE_IMGUI)
        if (!m_CutsceneEditPath.empty())
        {
            LOG_ERROR("--cutscene-edit は NORVES_ENABLE_IMGUI=ON のビルドが必要です");
            return false;
        }
#endif
#endif
        if (m_bPoseModifiersOffRequested && !m_bAnimationDebugRequested)
        {
            LOG_ERROR("--pose-modifiers-off には --animation-debug が必要です");
            return false;
        }
#if !defined(NORVES_ENABLE_IMGUI)
        if (m_bAnimationDebugRequested)
        {
            LOG_ERROR("--animation-debug は NORVES_ENABLE_IMGUI=ON のビルドが必要です");
            return false;
        }
#endif
        bool bImGui = m_bAnimationDebugRequested;
        bool bAutomatedRun = !captureSequencePrefix.empty();
#if NORVES_BUILD_DEVELOPMENT
        bAutomatedRun = bAutomatedRun || m_CutsceneBridge.GetSequenceDriver().IsEnabled();
#endif
        bool bOpenPauseMenu = false;
        bool bOpenSceneInfo = false;
        for (size_t i = 0; i < args.size(); ++i)
        {
            String ignoredValue;
            if (ToStdString(args[i]) == std::basic_string<TCHAR>(kImGuiOption))
            {
                bImGui = true;
#if defined(NORVES_ENABLE_IMGUI)
                s_bRendering3DTestExplicitImGui = true;
#endif
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kOpenPauseMenuOption))
            {
                bOpenPauseMenu = true;
            }
            else if (ToStdString(args[i]) == std::basic_string<TCHAR>(kOpenSceneInfoOption))
            {
                bOpenSceneInfo = true;
            }
            else if (TryStripPrefix(args[i], kCapturePngOption, ignoredValue) ||
                     TryStripPrefix(args[i], kExitAfterFramesOption, ignoredValue))
            {
                bAutomatedRun = true;
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        if (!m_CutsceneEditPath.empty() && !bImGui)
        {
            LOG_ERROR("--cutscene-edit には --imgui が必要です");
            return false;
        }
#else
        if (bOpenPauseMenu)
        {
            LOG_WARNING("起動オプション --open-pause-menu は開発ビルドでのみ有効なので無視しました");
            bOpenPauseMenu = false;
        }
        if (bOpenSceneInfo)
        {
            LOG_WARNING("起動オプション --open-scene-info は開発ビルドでのみ有効なので無視しました");
            bOpenSceneInfo = false;
        }
#endif
        m_bOpenSceneInfo = bOpenSceneInfo;
        // ImGui モジュールは、デバッグ用の窓（--imgui）のほかに、ランチャーのメニューのためにも登録する。
        // デバッグ用の窓（EngineStats など）は m_bImGuiRequested のときだけ出す。
#if defined(NORVES_ENABLE_IMGUI)
        // ポーズメニュー（Esc）のためにも登録する。撮影・自動実行の起動は、描画やキー割り当てを変えないよう使わない。
        m_bPauseMenuWanted = !bAutomatedRun || bOpenPauseMenu;
        m_bOpenPauseMenuAtStartup = bOpenPauseMenu;
        // 材質ギャラリーの名札は ImGui で描き、撮影にも載せるので、そのシーンへ直接入る起動でも登録する
        const bool bGalleryLabels = Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kMaterialGallerySceneId);
        if (bImGui || m_bLauncherStartup || m_bPauseMenuWanted || bOpenSceneInfo || bGalleryLabels)
        {
            NorvesLib::Core::Module::RegisterImGuiModule(
                NorvesLib::Core::Module::GetModuleRegistry());
            // バナナのシーンの情報表示（H キー）の文字。シーンは ImGui モジュールがあるときだけ表示を登録する
            Game::GameModes::RegisterBananasInfoDisplayText();
            if (m_bLauncherStartup || m_bPauseMenuWanted)
            {
                // ポーズメニューから戻る起動も含め、ランチャーの文字と見本画像を Initialize より前に渡す。
                Game::GameModes::RegisterLauncherDisplayText();
                Game::GameModes::RegisterLauncherThumbnails();
            }
            if (m_bPauseMenuWanted)
            {
                Game::Pause::RegisterPauseMenuDisplayText();
            }
            LOG_INFO_F("ImGuiModule registered debug=%d launcher=%d pause=%d", bImGui ? 1 : 0,
                       m_bLauncherStartup ? 1 : 0, m_bPauseMenuWanted ? 1 : 0);
        }
#else
        if (bImGui)
        {
            LOG_WARNING("Module runtime option --imgui ignored: build without NORVES_ENABLE_IMGUI");
        }
#endif
#if defined(NORVES_ENABLE_IMGUI)
        m_bImGuiRequested = bImGui;
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            engine->SetImGuiDebugEnabled(m_bImGuiRequested);
        }
#if NORVES_BUILD_DEVELOPMENT
        // 初回描画後は Canvas を作れないため、資産の引数を指定してランチャーから入る場合も先に用意する。
        m_bAssetPreviewCanvas = m_bImGuiRequested && !bAutomatedRun &&
            (Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kAssetPreviewSceneId) ||
             (m_bLauncherStartup && !m_SceneCycle.IsEnabled() && m_AssetPreviewArguments.HasAny()));
#endif
#else
        m_bPauseMenuWanted = false;
        m_bOpenPauseMenuAtStartup = false;
#endif

        if (captureSequencePrefix.empty() != captureSequenceRenderedFrames.empty())
        {
            LOG_ERROR("Game command line parse failed: --capture-sequence と "
                      "--capture-sequence-rendered-frames は併せて指定する");
            return false;
        }
        if (!s_bClock && (s_bHasTimeOfDay || s_bHasWeatherSeed || s_bHasTimeScale))
        {
            LOG_WARNING("--time-of-day・--weather-seed・--time-scale は --clock がないため無視します");
        }
        m_SequenceFrameCapture.Configure(captureSequencePrefix, captureSequenceRenderedFrames);
        if (m_SequenceFrameCapture.IsEnabled())
        {
            LOG_INFO_F("SEQUENCE_CAPTURE configured frames=%zu", captureSequenceRenderedFrames.size());
        }
        return true;
    }

    bool GameApplicationHandler::IsInteractPressed() const
    {
        const auto* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return false;
        }
        const auto interact = engine->GetInputMapper().GetAction(
            Game::InputActions::GameplayContext, Game::InputActions::Interact);
        return interact.Active && interact.Button.Pressed;
    }

    bool GameApplicationHandler::OnInitialize()
    {
        LOG_INFO("GameApplicationHandler::OnInitialize()");

        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            engine->GetEnvironment().SetPresetLocation(ResolveEnvironmentPresetRoot());
            engine->GetTuningRegistry().SetDirectory(NorvesLib::Core::GEngine.GetRuntimePaths().ResolveAssetPath("Assets/Tuning"));
            // RenderWorld の設定はシーン切り替えを通して保持される。
            if (s_bSkyOcclusion)
            {
                auto& renderWorld = engine->GetRenderWorld();
                auto parameters = renderWorld.GetRenderingCoordinator().GetSkyOcclusionParameters();
                parameters.bEnabled = true;
                renderWorld.SetSkyOcclusionParameters(parameters);
            }
#if NORVES_BUILD_DEVELOPMENT
#if defined(NORVES_ENABLE_IMGUI)
            if (m_bAssetPreviewCanvas)
            {
                auto& coordinator = engine->GetRenderWorld().GetRenderingCoordinator();
                m_bAssetPreviewCanvas = false;
                if (!coordinator.GetCanvasView())
                {
                    if (auto canvas = coordinator.CreateCanvasView())
                    {
                        // 入場に失敗した場合もほかのシーンに描画が残らないよう、Enter で有効にする。
                        canvas->SetEnabled(false);
                        m_bAssetPreviewCanvas = true;
                    }
                    else
                    {
                        LOG_WARNING("asset-preview の Canvas を作成できませんでした。テクスチャの表示を省きます");
                    }
                }
            }
#endif
            if (s_SunShadowAutoDisableLux >= 0.0f)
            {
                auto& renderWorld = engine->GetRenderWorld();
                auto parameters = renderWorld.GetRenderingCoordinator().GetSunShadowParameters();
                parameters.AutoDisableBelowSunIlluminanceLux = s_SunShadowAutoDisableLux;
                renderWorld.SetSunShadowParameters(parameters);
            }
#endif

            // Game の Component の毎フレームの処理を World の順序付きの系へ登録する（シーンが作る前に済ませる）
            Game::Gameplay::FollowCameraComponent::RegisterTick(engine->GetWorld());
            Game::Gameplay::QuadrupedLocomotionComponent::RegisterTick(engine->GetWorld());
#if defined(NORVES_GAME_AUDIO)
            Game::Gameplay::Audio::QuadrupedFootstepComponent::RegisterTick(engine->GetWorld());
#endif
            Game::Gameplay::Scent::RegisterScentTicks(engine->GetWorld());

            NorvesLib::Core::Container::String hapticsError;
            if (!Game::Input::InitializeGameHaptics(engine->GetHapticsService(), hapticsError))
            {
                LOG_WARNING_F("振動効果を適用できません。既存設定で続行します: %s",
                    hapticsError.empty() ? "" : hapticsError.c_str());
            }
            NorvesLib::Core::Container::String physicsLayersError;
            if (!Game::Gameplay::InitializeGamePhysicsLayers(m_PhysicsLayers, physicsLayersError))
            {
                LOG_WARNING_F("コリジョンレイヤーの表を読めません。Default だけの表で続行します: %s",
                    physicsLayersError.empty() ? "" : physicsLayersError.c_str());
            }
            const auto surfaceResult = engine->GetSurfaceRegistry().LoadFromAssetFile("Data/Surfaces.json");
            if (!surfaceResult.Succeeded())
            {
                LOG_WARNING_F("表面の語彙を読めません。Default だけで続行します: %s", surfaceResult.Detail.c_str());
            }
            const auto acousticsResult = engine->GetAcoustics().LoadSettingsFromAssetFile("Data/Acoustics.json");
            if (!acousticsResult.Succeeded())
            {
                LOG_WARNING_F("音の通りにくさの設定を読めません。既定値で続行します: %s", acousticsResult.Detail.c_str());
            }
            if (!m_InputSettings.Initialize(engine->GetInputMapper()))
            {
                const auto& error = m_InputSettings.GetLastError();
                LOG_WARNING_F("入力設定を適用できません。既存camera操作で続行します: %s", error.empty() ? "" : error.c_str());
            }
            else
            {
                const auto& configuration = m_InputSettings.GetConfiguration();
                if (configuration.UserStatus == NorvesLib::Core::Input::EInputBindingUserStatus::Invalid)
                {
                    const auto& error = configuration.UserReport.Error;
                    LOG_WARNING_F("user入力設定が不正なため既定を使います: %s", error.empty() ? "" : error.c_str());
                }
                else if (configuration.UserStatus == NorvesLib::Core::Input::EInputBindingUserStatus::ReadError)
                {
                    const auto& error = configuration.StoreError;
                    LOG_WARNING_F("user入力設定を読めないため既定を使います: %s", error.empty() ? "" : error.c_str());
                }
            }
#if NORVES_BUILD_DEVELOPMENT
            // デバッグの道具のキー（Debug の文脈の割り当て）を、どの文脈が上でも受け取る
            m_DebugToolInput.Register(*engine, &m_InputSettings.GetConfiguration().Current);
            m_DebugCameraOverride.SetPreservedToolInput(&m_DebugToolInput);
            engine->GetRenderWorld().GetRenderingCoordinator().SetShaderFileWatchEnabled(true);
#endif
            if (m_InputSettings.GetUserSettings())
            {
                const auto& load = m_InputSettings.GetUserSettingsLoadResult();
                switch (load.Status)
                {
                case NorvesLib::Core::Save::SettingsLoadStatus::LoadedFromBackup:
                    LOG_WARNING_F("SETTINGS load=backup バックアップから設定を読み込みました: %s", load.Message.c_str());
                    break;
                case NorvesLib::Core::Save::SettingsLoadStatus::RejectedNewerVersion:
                    LOG_WARNING_F("SETTINGS load=newer_version 新しい形式の設定を読み込めません: %s", load.Message.c_str());
                    break;
                case NorvesLib::Core::Save::SettingsLoadStatus::IoError:
                    LOG_WARNING_F("SETTINGS load=io_error 設定の読み込みに失敗しました: %s", load.Message.c_str());
                    break;
                default:
                    break;
                }

                const auto& migration = m_InputSettings.GetLegacyMigrationResult();
                if (migration.Status == NorvesLib::Core::Input::ELegacyInputBindingMigration::Migrated)
                {
                    LOG_INFO_F("SETTINGS migration=%s 旧入力設定を移行しました", "migrated");
                }
                else if (migration.Status == NorvesLib::Core::Input::ELegacyInputBindingMigration::Failed)
                {
                    LOG_WARNING_F("SETTINGS migration=failed 旧入力設定を移行できません: %s", migration.Error.c_str());
                }
            }
            else
            {
                LOG_WARNING_F("SETTINGS storage=%s ユーザーデータの領域を作れないため設定ファイルを使いません", "unavailable");
            }
            Game::Settings::InstallAccessibilitySettings(m_InputSettings.GetUserSettings(), s_AccessibilityOverridePath);
            Game::UI::ApplySavedLanguage(m_InputSettings.GetUserSettings(), engine->GetStringTable());
        }

        // ========================================
        // ライトコントローラーの初期化
        // ========================================
        // メインディレクショナルライトはRendering3DTestModeのEnterで
        // LightComponent経由で作成されるため、ここでは初期化しない

        LOG_INFO("LightController initialization skipped (managed by GameMode)");

        // テストオブジェクトの作成はRendering3DTestModeのEnterで行われる

        // Bridge サーバーを起動する（GEngine 有効後のここで bind し READY を出す）。
        // 失敗しても通常起動は継続する（Bridge は無効化するのみ）。
        if (m_bBridgeEnabled)
        {
#if defined(NORVES_BRIDGE_ENABLED)
            // adapter に実エンジン状態へのアクセスと、サーバー発イベント発火用の host を
            // 与えてから host を起動する。SetHost は Start の前に行う（イベント経路の配線）。
            m_BridgeAdapter.SetHandler(*this);
            m_BridgeAdapter.SetHost(m_BridgeHost);
            if (!m_BridgeHost.Start(m_BridgePort, m_BridgeAdapter))
            {
                LOG_WARNING_F("Bridge server failed to start on port %u; continuing without Bridge",
                              static_cast<unsigned>(m_BridgePort));
                m_bBridgeEnabled = false;
            }
#else
            // 非 SDK ビルドでは Bridge engine SDK が無く、m_BridgeAdapter / m_BridgeHost は
            // 不活性スタブ。--bridge-port は解析されるがサーバーは起動しないため、
            // m_bBridgeEnabled を false に倒して以降の経路（OnUpdate の DrainInbound、
            // ShouldAdvanceSimulation など）を従来挙動に保つ。
            m_bBridgeEnabled = false;
#endif
        }

        m_M6ScriptSmokeController.Initialize();
        if (NorvesLib::Core::Engine::GEngine != nullptr)
        {
            if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(
                    NorvesLib::Core::Module::GetModuleRegistry()))
            {
                gameplay->GetInteractionService().SetInteractPressedSource(
                    NorvesLib::Core::MakeDelegate(this, &GameApplicationHandler::IsInteractPressed));
            }
        }

        NorvesLib::Core::GEngine.GetGameStateStore().LoadKeyLedgerFile("Assets/Data/state_keys.json");
        auto& saveService = NorvesLib::Core::GEngine.GetSaveService();
        String saveDirectory;
        if (!m_SaveDirectoryOverride.empty())
        {
            // 指定した根の下の NorvesLib/Game に保存し、ユーザーのセーブと分ける。
            saveDirectory = Platform::GetUserDataDirectoryUnder(m_SaveDirectoryOverride, "Game");
            if (saveDirectory.empty())
            {
                LOG_ERROR("セーブの保存先を作成できません: %s", m_SaveDirectoryOverride.c_str());
            }
            else
            {
                LOG_INFO("SAVE_DIR override=%s", saveDirectory.c_str());
            }
        }
        else
        {
            saveDirectory = NorvesLib::Core::GEngine.GetRuntimePaths().GetUserDataDirectory();
        }
        if (!saveDirectory.empty())
        {
            saveService.Configure(saveDirectory);
        }
        else
        {
            LOG_WARNING("ユーザーデータの保存先を作成できないため、セーブの保存先を設定しません。");
        }
        m_GameSession.SetSaveDirectory(saveDirectory);
        m_GameSession.SetNewGameReset(Delegate<void>(this, &GameApplicationHandler::ResetProgressForNewGame));
        saveService.SetSnapshotProvider(Delegate<bool, String&>(this, &GameApplicationHandler::ProvideSaveSnapshot));
        saveService.SetLoadConsumer(
            Delegate<bool, Span<const uint8_t>>(this, &GameApplicationHandler::ConsumeSavePayload));
        return true;
    }

    void GameApplicationHandler::CaptureMapProgress(Game::Save::ProgressSaveData& out)
    {
        if (!m_MapRuntime.HasSavableProgress())
        {
            return;
        }

        String error;
        if (!Game::UI::Map::WriteMapProgress(m_MapRuntime.GetGrid(), m_MapRuntime.GetMarkers(), out, &error))
        {
            LOG_WARNING("地図の発見状況を進行データに書き込めませんでした。%s", error.c_str());
        }
    }

    void GameApplicationHandler::WriteBackMapProgress()
    {
        CaptureMapProgress(m_ProgressSaveData);
    }

    void GameApplicationHandler::ApplyMapProgress()
    {
        if (m_MapRuntime.HasSavableProgress())
        {
            String error;
            if (!Game::UI::Map::ReadMapProgress(m_ProgressSaveData, m_MapRuntime.GetGrid(),
                                                m_MapRuntime.GetMarkers(), &error))
            {
                LOG_WARNING("地図の発見状況を進行データから読み込めませんでした。%s", error.c_str());
            }
        }
        else if (m_MapRuntime.IsAttached())
        {
            m_MapRuntime.GetGrid().Clear();
            m_MapRuntime.GetMarkers().ClearProgress();
        }
    }

    void GameApplicationHandler::AttachSceneMap()
    {
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            m_AttachedMapRegion = m_SceneMapRegion;
            if (m_MapRuntime.Attach(*engine, m_AttachedMapRegion))
            {
                ApplyMapProgress();
            }
        }
    }

    void GameApplicationHandler::UpdateSceneMap()
    {
        if (m_SceneMapRegion != m_AttachedMapRegion)
        {
            AttachSceneMap();
        }
    }

    void GameApplicationHandler::BeginFastTravelScene()
    {
        m_FastTravel.BeginScene(m_SceneMapRegion);
    }

    bool GameApplicationHandler::ProvideSaveSnapshot(String& payloadUtf8)
    {
        Game::Save::ProgressSaveData snapshot = m_ProgressSaveData;
        snapshot.AppVersion = NorvesLib::Core::GEngine.GetVersion();
        snapshot.SavedAtUnix = static_cast<int64_t>(std::time(nullptr));
        Game::Save::CaptureStateStore(NorvesLib::Core::GEngine.GetGameStateStore(), snapshot);
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            Game::Save::CaptureDryness(engine->GetVegetation().GetDrynessMap(), snapshot);
        }
        CaptureMapProgress(snapshot);
        if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(Module::GetModuleRegistry()))
        {
            if (!Game::Save::CaptureProgression(gameplay->GetProgressionState(), snapshot))
            {
                LOG_WARNING("撃破状態をセーブへ写せませんでした。保持している撃破状態で保存を続けます");
            }
        }
        m_FastTravel.WriteReached(snapshot);
        payloadUtf8 = Game::Save::ToJson(snapshot);
        return !payloadUtf8.empty();
    }

    bool GameApplicationHandler::ConsumeSavePayload(Span<const uint8_t> payloadUtf8)
    {
        Game::Save::ProgressSaveData loaded;
        String error;
        if (!Game::Save::FromJson(payloadUtf8, loaded, &error))
        {
            LOG_ERROR("進行データの読み込みに失敗しました: %s", error.c_str());
            m_GameSession.NotifySavePayloadApplied(false);
            return false;
        }
        if (!Session::CanApplyProgressSaveData(loaded, NorvesLib::Core::GEngine.GetGameStateStore()))
        {
            LOG_ERROR("セーブの撃破状態か保存値を適用できないため、進行データを読み込みません");
            m_GameSession.NotifySavePayloadApplied(false);
            return false;
        }
        m_ProgressSaveData = std::move(loaded);
        const bool bApplied = ApplyProgressSaveData();
        if (bApplied)
        {
            m_PendingLoadedProgress = m_ProgressSaveData;
            m_bHasPendingLoadedProgress = true;
        }
        m_GameSession.NotifySavePayloadApplied(bApplied);
        return bApplied;
    }

    void GameApplicationHandler::ResetProgressForNewGame()
    {
        ClearEncounterRuntime();

        m_PendingLoadedProgress = Game::Save::ProgressSaveData{};
        m_bHasPendingLoadedProgress = false;
        m_ProgressSaveData = Game::Save::ProgressSaveData{};
        // 保存対象の値は ApplyToStateStore が戻す。新規開始時はプレイ中だけの値も戻す。
        NorvesLib::Core::GEngine.GetGameStateStore().ResetScope(NorvesLib::Core::Save::GameStateScope::Session);
        ApplyProgressSaveData();
    }

    void GameApplicationHandler::RestoreLoadedProgress()
    {
        if (!m_bHasPendingLoadedProgress)
        {
            return;
        }

        ClearEncounterRuntime();

        m_ProgressSaveData = std::move(m_PendingLoadedProgress);
        m_bHasPendingLoadedProgress = false;

        // 地図のデータを読めなくても、前のプレイの発見を残さない。
        if (m_MapRuntime.IsAttached())
        {
            m_MapRuntime.GetGrid().Clear();
            m_MapRuntime.GetMarkers().ClearProgress();
        }
        NorvesLib::Core::GEngine.GetGameStateStore().ResetScope(NorvesLib::Core::Save::GameStateScope::Session);
        if (!ApplyProgressSaveData())
        {
            LOG_WARNING("ロードした進行データを再適用できませんでした");
        }
    }

    void GameApplicationHandler::ClearEncounterRuntime()
    {
        // 前のプレイの撃破完了が次の進行に加わらないよう、進行データを適用する前に保留をすべて解く。
        if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(Module::GetModuleRegistry()))
        {
            gameplay->GetDefeatGate().Update([](EntityHandle) { return false; });

            // 撃破通知で追加された記録も消す。Reset では環境プロファイルの解除が通知されないため、先に評価する。
            auto& encounters = gameplay->GetEncounterService();
            if (auto* engine = NorvesLib::Core::Engine::GEngine)
            {
                encounters.Evaluate(engine->GetWorld(), 0.0f);
            }
            encounters.Reset();
        }
    }

    bool GameApplicationHandler::ApplyProgressSaveData()
    {
        Game::Save::ApplyToStateStore(m_ProgressSaveData, NorvesLib::Core::GEngine.GetGameStateStore());
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            Game::Save::ApplyDryness(m_ProgressSaveData, engine->GetVegetation().GetDrynessMap());
        }
        ApplyMapProgress();
        // 地図の印は保存値で置き換わるため、到達済みの地点の印は地図の後に付け直す。
        m_FastTravel.ReadReached(m_ProgressSaveData);
        if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(Module::GetModuleRegistry()))
        {
            if (!Game::Save::ApplyProgression(m_ProgressSaveData, gameplay->GetProgressionState()))
            {
                LOG_WARNING("セーブの撃破状態を進行へ反映できませんでした");
                return false;
            }
        }
        return true;
    }

#if NORVES_BUILD_DEVELOPMENT
    bool GameApplicationHandler::CollisionAuditInput::OnKey(const NorvesLib::Core::Input::KeyEvent& event)
    {
        using namespace NorvesLib::Core::Input;
        if (event.Code == KeyCode::F9 && event.Action == InputAction::Pressed)
        {
            bRequested = true;
        }
        return false;
    }
#endif

    void GameApplicationHandler::OnPostInitialize()
    {
        LOG_INFO("GameApplicationHandler::OnPostInitialize()");

        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            m_UiHost.Attach(*engine, m_InputSettings);
            engine->GetUiSystem().GetScreenStack().SetHost(&m_UiHost);
        }

        // --vram-budget-mb の上限を RenderResources へ渡す（0 は上限なし。開発ビルドだけ）。
        if (NorvesLib::Core::Engine::GEngine)
        {
#if NORVES_BUILD_DEVELOPMENT
            NorvesLib::Core::Engine::GEngine->GetRenderResources().SetVideoMemoryCapMb(s_VramBudgetCapMb);
#endif
            // --mega-occlusion の指定（既定は有効）を MegaGeometry へ渡す
            NorvesLib::Core::Engine::GEngine->GetRenderResources().MegaGeometry().SetOcclusionCullingEnabled(s_bMegaOcclusion);
            // --geometry-streaming の指定（既定は有効）。メッシュを作る前に決める
            NorvesLib::Core::Engine::GEngine->GetRenderResources().MegaGeometry().SetPageStreamingEnabled(s_bGeometryStreaming);

            // --mass-budget-rows・--mass-budget-ms: 散布の仕事の列の予算（World の EcsWorld へ渡す）
            {
                auto &massWork = NorvesLib::Core::Engine::GEngine->GetWorld().GetEcsWorld().GetMassWork();
                if (s_bMassBudgetSet)
                {
                    massWork.SetBudget(s_MassBudget);
                }
                LOG_INFO_F("MASS_BUDGET rows_per_frame=%u ms_per_frame=%.3f", massWork.GetBudget().RowsPerFrame,
                           static_cast<double>(massWork.GetBudget().MillisecondsPerFrame));
            }

            // --mega-scene-full-sync: MegaGeometry の同期を全量へ戻す（最初のフレームの前に、メインの SceneView へ渡す）
            if (s_bMegaSceneFullSync)
            {
                auto mainSceneView = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderingCoordinator().GetMainSceneView();
                if (mainSceneView)
                {
                    mainSceneView->SetMegaFullSync(true);
                    LOG_INFO("MegaGeometry の同期を全量にしました (--mega-scene-full-sync)");
                }
                else
                {
                    LOG_ERROR("--mega-scene-full-sync: メインの SceneView が無いため、全量の同期にできません");
                }
            }

            // --display-check: ブルームと FXAA を外し、ramp ならトーンマップの入力を色の階段にする（最初のフレームの前）
            if (s_DisplayCheckMode != DisplayCheckMode::None)
            {
                auto mainSceneView = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderingCoordinator().GetMainSceneView();
                NorvesLib::Core::Rendering::PostProcessStack *postProcessStack =
                    mainSceneView ? mainSceneView->GetPostProcessStack() : nullptr;
                NorvesLib::Core::Rendering::IViewPass *toneMappingPass =
                    postProcessStack ? postProcessStack->GetPass("ToneMappingPass") : nullptr;
                if (!toneMappingPass)
                {
                    LOG_ERROR("--display-check: メインの SceneView にトーンマップのパスが無いため、照合の撮影にできません");
                    NorvesLib::Core::Engine::GEngine->RequestExit(1);
                    return;
                }
                postProcessStack->SetPassEnabled("BloomPass", false);
                postProcessStack->SetPassEnabled("FXAAPass", false);
                // GetName() が "ToneMappingPass" を返すのは ToneMappingPass だけ
                static_cast<NorvesLib::Core::Rendering::ToneMappingPass *>(toneMappingPass)
                    ->SetDisplayRampInput(s_DisplayCheckMode == DisplayCheckMode::Ramp);
                LOG_INFO_F("DISPLAY_CHECK mode=%s bloom=off fxaa=off",
                           s_DisplayCheckMode == DisplayCheckMode::Ramp ? "ramp" : "scene");
            }

            // --wasteland-aa=none: 荒野の撮影の FXAA のパスを外す（最初のフレームの前。カメラは FXAA の指定のままなのでジッタも無い）
            if (s_WastelandAntiAliasing == Game::GameModes::WastelandAntiAliasing::None)
            {
                auto mainSceneView = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderingCoordinator().GetMainSceneView();
                NorvesLib::Core::Rendering::PostProcessStack *postProcessStack =
                    mainSceneView ? mainSceneView->GetPostProcessStack() : nullptr;
                if (!postProcessStack || !postProcessStack->GetPass("FXAAPass"))
                {
                    LOG_ERROR("--wasteland-aa=none: メインの SceneView に FXAA のパスが無いため、外せません");
                    NorvesLib::Core::Engine::GEngine->RequestExit(1);
                    return;
                }
                postProcessStack->SetPassEnabled("FXAAPass", false);
                LOG_INFO("WASTELAND_AA_PASS fxaa=off");
            }
        }

        bool bExitAfterAssetCheck = false;
        if (m_bHasTextureAssetRuntimeConfig && !ReloadConfiguredAssetManifest())
        {
            if (!m_TextureLooseAssetRoot.empty())
            {
                // 既定のクック済みの設定が読めないときは、終了せずばらの元画像で続ける。
                LOG_WARNING("COOKED_ASSETS_UNUSABLE %s",
                            Asset::IsCookedOnly(NorvesLib::Core::GEngine.GetAssetFallbackPolicy(), Asset::AssetKind::Texture)
                                ? "クック済みのマニフェストを読めません。クック済みだけを読む設定のため、元画像は開きません"
                                : "クック済みのマニフェストを読めないため、ばらの元画像を無圧縮で読みます");
                m_bCookedManifestUnavailable = true;
            }
            else
            {
                // 起動を続けられない場合も、足りない資産を報告してから終了する。
                bExitAfterAssetCheck = true;
            }
        }

        if (m_bCookedManifestUnavailable)
        {
            InstallCookedManifestUnavailableAssetSystem();
        }

        if (!FinishPendingSceneAssetCheck() || bExitAfterAssetCheck)
        {
            if (NorvesLib::Core::Engine::GEngine)
            {
                NorvesLib::Core::Engine::GEngine->RequestExit(1);
            }
            return;
        }

        // 地図の画像を非同期で読み込んでいる間はアセット設定の差し替えが拒まれるため、設定後に地図を用意する。
        {
            const auto& sceneId = m_bGameFlow ? m_GameFlowConfig.InGameScene : m_StartupSceneId;
            m_SceneMapRegion = m_bLauncherStartup ? Container::String() : UI::Map::ResolveMapRegionForScene(sceneId);
            m_MapRuntime.SetProgressWriteBack(Delegate<void>(this, &GameApplicationHandler::WriteBackMapProgress));
            AttachSceneMap();
            auto* engine = NorvesLib::Core::Engine::GEngine;
            if (engine && !m_FastTravel.Attach(*engine, m_MapRuntime))
            {
                NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(
                    u8"FAST_TRAVEL_ATTACH_FAILED ファストトラベルを初期化できなかったため、無効のまま起動します"));
            }
        }

#if defined(NORVES_GAME_AUDIO)
        if (!m_M9WorldAcceptance)
        {
            if (auto* audio = NorvesLib::Modules::Audio::FindAudioModule(
                    NorvesLib::Core::Module::GetModuleRegistry()))
            {
                constexpr const char* bankPath = "Audio/Banks/default.soundbank.json";
                auto bankAssets = m_AssetSystemSnapshot;
                if (!bankAssets)
                {
                    String looseRoot = m_TextureLooseAssetRoot;
                    if (looseRoot.empty())
                    {
                        looseRoot = NorvesLib::Core::GEngine.GetRuntimePaths().GetAssetRoot();
                    }
                    if (!looseRoot.empty())
                    {
                        bankAssets = MakeShared<Asset::AssetSystem>(AnsiString(looseRoot.c_str()));
                        LOG_INFO("AUDIO_BANK source=loose root=%s", looseRoot.c_str());
                    }
                }
                NorvesLib::Modules::Audio::SoundBankLoadReport report;
                const auto result = bankAssets
                    ? audio->GetSoundSystem().LoadBank(*bankAssets, bankPath, report)
                    : NorvesLib::Modules::Audio::AudioResult::InvalidState;
                if (result == NorvesLib::Modules::Audio::AudioResult::Success && report.Diagnostics.empty())
                {
                    LOG_INFO_F("AUDIO_BANK load=ok bank=%s sounds=%u", bankPath, report.LoadedDefinitionCount);
                    if (!m_bAudioSmoke && NorvesLib::Core::Engine::GEngine)
                    {
                        m_AudioInputs.Install(*audio, *NorvesLib::Core::Engine::GEngine, *bankAssets);
                    }
                    if (m_bAudioSmoke)
                    {
                        LOG_INFO("AUDIO_SMOKE stage=bank_loaded sounds=%u", report.LoadedDefinitionCount);
#if NORVES_BUILD_DEVELOPMENT
                        if (m_AudioSmokeOptions.Mode != Game::Gameplay::Audio::EAudioSmokeMode::Basic)
                        {
                            m_AudioSmokeScenario = Game::Gameplay::Audio::CreateAudioSmokeScenario(m_AudioSmokeOptions);
                            if (!m_AudioSmokeScenario)
                            {
                                FailAudioSmoke("unsupported_mode");
                                return;
                            }
                            const char* failure = "scenario_start";
                            if (!m_AudioSmokeScenario->Start(*audio, *bankAssets, failure))
                            {
                                m_AudioSmokeScenario->Stop(*audio);
                                FailAudioSmoke(failure);
                                m_AudioSmokeScenario.reset();
                                return;
                            }
                        }
#endif
                        m_AudioSmokeStage = AudioSmokeStage::Ready;
                    }
                }
                else
                {
                    LOG_WARNING_F("AUDIO_BANK load=failed bank=%s result=%d diagnostics=%u", bankPath,
                                  static_cast<int>(result), static_cast<uint32_t>(report.Diagnostics.size()));
                    if (!bankAssets)
                    {
                        LOG_WARNING("AUDIO_BANK reason=asset_snapshot_unavailable アセットのスナップショットがありません");
                    }
                    for (const auto& diagnostic : report.Diagnostics)
                    {
                        LOG_WARNING_F("AUDIO_BANK reason=%u detail=%s", static_cast<uint32_t>(diagnostic.Reason),
                                      diagnostic.Detail.c_str());
                    }
                }
                if (auto* settings = m_InputSettings.GetUserSettings())
                {
                    ApplyUserVolumes(settings->Get());
                    settings->OnValueChanged().Remove(&ApplyUserVolumes);
                    settings->OnValueChanged().Add(&ApplyUserVolumes);
                }
            }
        }
#endif

        if (m_bAudioSmoke && m_AudioSmokeStage != AudioSmokeStage::Ready)
        {
            FailAudioSmoke("bank");
            return;
        }

        if (m_M9WorldAcceptance && !PrepareM9WorldAssets())
        {
            LOG_ERROR("M9_WORLD_SMOKE stage=failure reason=asset_prepare");
#if defined(NORVES_GAME_AUDIO)
            Game::GameModes::EmitM9WorldSmokeMarker("M9_WORLD_SMOKE stage=failure reason=asset_prepare");
#endif
            if (NorvesLib::Core::Engine::GEngine)
            {
                NorvesLib::Core::Engine::GEngine->RequestExit(1);
            }
            return;
        }

        // メインディレクショナルライトはGameMode（Rendering3DTest）内の
        // LightComponent経由でSceneViewに登録されるため、
        // ここでの直接登録は行わない
#if defined(NORVES_ENABLE_IMGUI)
        if (m_bImGuiRequested)
        {
            NorvesLib::Core::Engine::Engine* engine = NorvesLib::Core::Engine::GEngine;
            if (engine == nullptr || !engine->GetRenderWorld().IsInitialized())
            {
                LOG_ERROR("EngineStats ImGui view registration failed: RenderWorld unavailable");
                if (engine != nullptr)
                {
                    engine->RequestExit(1);
                }
                return;
            }

            m_EngineStatsImGuiView.SetRenderingCoordinator(
                &engine->GetRenderWorld().GetRenderingCoordinator());
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_EngineStatsImGuiView);
            m_bEngineStatsImGuiViewRegistered = true;
            LOG_INFO("EngineStats ImGui view registered");
#if NORVES_BUILD_DEVELOPMENT
            m_DebugVisImGuiView.SetCameraOverride(&m_DebugCameraOverride);
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_DebugVisImGuiView);
            m_bDebugVisImGuiViewRegistered = true;
            // 世界の位置のデバッグの文字は --imgui の起動の間だけ受け付ける（撮影の起動では文字のキューの抑止が止める）
            NorvesLib::Core::GEngine.GetDebugDraw().GetLabels().SetAccepting(true);
            LOG_INFO("デバッグ表示の ImGui 画面を登録しました");
            m_TuningImGuiView.SetRegistry(&engine->GetTuningRegistry());
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_TuningImGuiView);
            m_bTuningImGuiViewRegistered = true;
#endif
            m_LevelEditView.SetGameModeController(m_pGameModeStateMachine);
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_LevelEditView);
            m_bLevelEditViewRegistered = true;
            LOG_INFO("配置編集の ImGui 画面を登録しました");
        }

        // ImGui モジュールは入力ルーターの最上位で F1 を予約し、解除中は下位の入力を止める（--imgui のデバッグ用）。
        // ランチャーやポーズメニューのためだけに登録したときは、この予約を外す。
        // 外さないと F1 が Rendering3DTest のデバッグ表示へ届かず、続く Esc もポーズメニューへ届かない。
        if (!m_bImGuiRequested && NorvesLib::Core::Engine::GEngine != nullptr)
        {
            NorvesLib::Core::Engine::GEngine->GetInputDebugOverlay().SetEnabled(false);
        }

        // ポーズメニュー。ImGui モジュールが無い（登録に失敗した）ときは使わず、Esc は従来どおり何もしない。
        if (m_bPauseMenuWanted && NorvesLib::Core::Engine::GEngine != nullptr &&
            Module::GetModuleRegistry().FindModule(Identity("NorvesImGuiModule")) != nullptr)
        {
            NorvesLib::Core::Engine::GEngine->GetInputRouter().RegisterController(&m_PauseMenu,
                                                                                  kPauseMenuInputPriority);
            NorvesLib::Modules::Gui::RegisterImGuiView(&m_PauseMenuView);
            m_PauseMenu.SetEnabled(true);
            m_bPauseMenuRegistered = true;
            LOG_INFO("ポーズメニューを登録しました");
        }
#endif
#if NORVES_BUILD_DEVELOPMENT
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            // メニューがキーボード入力を受け取る間も、F9 の押下を先に観測する。
            engine->GetInputRouter().RegisterController(&m_CollisionAuditInput,
                NorvesLib::Core::Input::InputRouter::PriorityOverlay + 1);
        }
#endif
    }

    bool GameApplicationHandler::ReloadConfiguredAssetManifest()
    {
        if (!m_bHasTextureAssetRuntimeConfig ||
            m_TextureAssetRoot.empty() ||
            m_TextureAssetManifestPath.empty())
        {
            LOG_WARNING("Asset runtime snapshot reload rejected: asset runtime config is not set");
            return false;
        }

        if (!NorvesLib::Core::Engine::GEngine)
        {
            LOG_ERROR("Asset runtime snapshot reload failed: GEngine is null");
            return false;
        }

        if (NorvesLib::Core::GEngine.GetSkeletalAssetSession().HasPinnedSnapshot())
        {
            NORVES_LOG_WARNING("SkeletalAssets", "snapshotの変更を拒否します reason=skeletal_snapshot_pinned");
            return false;
        }

        if (!Platform::PathExists(m_TextureAssetRoot))
        {
            LOG_ERROR("Asset runtime snapshot reload failed: root does not exist path=\"%s\"",
                      m_TextureAssetRoot.c_str());
            return false;
        }

        if (!Platform::DirectoryExists(m_TextureAssetRoot))
        {
            LOG_ERROR("Asset runtime snapshot reload failed: root is not a directory path=\"%s\"",
                      m_TextureAssetRoot.c_str());
            return false;
        }

        if (!Platform::PathExists(m_TextureAssetManifestPath))
        {
            LOG_ERROR("Asset runtime snapshot reload failed: manifest does not exist path=\"%s\"",
                      m_TextureAssetManifestPath.c_str());
            return false;
        }

        if (!Platform::FileExists(m_TextureAssetManifestPath))
        {
            LOG_ERROR("Asset runtime snapshot reload failed: manifest is not a regular file path=\"%s\"",
                      m_TextureAssetManifestPath.c_str());
            return false;
        }

        VariableArray<uint8_t> bytes;
        if (!Platform::ReadFileBytes(m_TextureAssetManifestPath, bytes).bSuccess)
        {
            LOG_ERROR("Asset runtime snapshot reload failed: manifest read failed path=\"%s\"",
                      m_TextureAssetManifestPath.c_str());
            return false;
        }

        const std::string manifestBytes(bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data()),
                                        bytes.size());

        const String manifestText = MakeStringFromUtf8Bytes(manifestBytes);
        auto candidate = MakeShared<Asset::AssetSystem>(AnsiString(m_TextureAssetRoot.c_str()));
        const AnsiStringView sourceName(m_TextureAssetManifestPath.data(),
                                        m_TextureAssetManifestPath.size());
        if (!candidate->LoadManifestFromJsonText(manifestText, sourceName))
        {
            LOG_ERROR("Asset runtime snapshot reload failed: manifest parse failed path=\"%s\"",
                      m_TextureAssetManifestPath.c_str());
            return false;
        }

        if (!m_TextureLooseAssetRoot.empty())
        {
            // 既定のクック済みの設定: 足りない項目はばらの元画像で読み、クック済みの色は元画像と同じ標本値で描く。
            candidate->SetLooseAssetRoot(AnsiString(m_TextureLooseAssetRoot.c_str()));
            candidate->SetTreatSrgbTexturesAsLinear(true);
        }

        TSharedPtr<const Asset::AssetSystem> immutableCandidate = candidate;
        if (!NorvesLib::Core::Engine::GEngine->GetRenderResources().ReloadAssetRuntimeSnapshot(
                m_TextureAssetRoot,
                immutableCandidate))
        {
            LOG_WARNING("Asset runtime snapshot reload rejected by runtime root=\"%s\" manifest=\"%s\"",
                        m_TextureAssetRoot.c_str(),
                        m_TextureAssetManifestPath.c_str());
            return false;
        }

        if (!m_TextureLooseAssetRoot.empty() &&
            !NorvesLib::Core::Engine::GEngine->GetRenderResources().Textures().SetTextureAssetFallbackMode(
                NorvesLib::Core::Rendering::TextureAssetFallbackMode::DebugAllowLooseFallback))
        {
            LOG_WARNING("COOKED_FALLBACK_NOT_SET "
                        "クック済みのパッケージが無いときにばらの元画像へ戻す設定"
                        "を反映できませんでした");
        }

        m_AssetSystemSnapshot = immutableCandidate;
        NorvesLib::Core::Engine::GEngine->GetTerrainSystem().SetAssetSystem(immutableCandidate);
        LOG_INFO("Asset runtime snapshot reload completed root=\"%s\" manifest=\"%s\"",
                 m_TextureAssetRoot.c_str(),
                 m_TextureAssetManifestPath.c_str());
        return true;
    }

    void GameApplicationHandler::InstallCookedManifestUnavailableAssetSystem()
    {
        if (m_TextureLooseAssetRoot.empty() || !NorvesLib::Core::Engine::GEngine)
        {
            return;
        }

        // マニフェストが無いのでクック済みは引けず、全パスをばらの元画像で読む。クック済みを使う前提の印を付け、
        // 読んだ各パスに TEXTURE_COOKED_MISSING を1回ずつ警告させる。
        auto candidate = MakeShared<Asset::AssetSystem>(AnsiString(m_TextureLooseAssetRoot.c_str()));
        candidate->SetCookedExpected(true);
        TSharedPtr<const Asset::AssetSystem> immutableCandidate = candidate;
        if (!NorvesLib::Core::Engine::GEngine->GetRenderResources().ReloadAssetRuntimeSnapshot(
                m_TextureLooseAssetRoot,
                immutableCandidate))
        {
            LOG_WARNING("COOKED_MISSING_WARN_NOT_SET "
                        "マニフェストが無いときの警告の設定を反映できませんでした");
        }
        else
        {
            NorvesLib::Core::Engine::GEngine->GetTerrainSystem().SetAssetSystem(immutableCandidate);
        }
    }

    TSharedPtr<const Asset::AssetSystem> GameApplicationHandler::GetAssetSystemSnapshot() const
    {
        return m_AssetSystemSnapshot;
    }

    bool GameApplicationHandler::IsTextureCooked(const String &logicalPath) const
    {
        if (!m_AssetSystemSnapshot || logicalPath.empty())
        {
            return false;
        }

        const AnsiString ansiPath(logicalPath.c_str());
        return m_AssetSystemSnapshot->FindCookedVariant(ansiPath, Asset::AssetKind::Texture).ShouldUseCooked();
    }

    bool GameApplicationHandler::PrepareM9WorldAssets()
    {
        if (!m_M9WorldAcceptance || !m_M9WorldAcceptance->bRequested || !m_AssetSystemSnapshot ||
            !NorvesLib::Core::Engine::GEngine || !m_M9WorldAcceptance->Preparation.CanPrepare())
        {
            return false;
        }

#if !defined(NORVES_GAME_AUDIO)
        return false;
#else
        if (!m_M9WorldAcceptance->bCompare)
        {
            const Asset::AssetResolveResult effectResult = m_AssetSystemSnapshot->ResolveAsset(
                "Audio/M9/effect.wav", Asset::AssetKind::Audio);
            const Asset::AssetResolveResult loopResult = m_AssetSystemSnapshot->ResolveAsset(
                "Audio/M9/loop.wav", Asset::AssetKind::Audio);
            if (!effectResult.UsedCooked() || !loopResult.UsedCooked())
            {
                LOG_ERROR("M9_WORLD_SMOKE audio resolution requires both cooked assets");
                return false;
            }

            Asset::CookedAudioParseResult effect = Asset::ParseCookedAudio(effectResult.Blob);
            Asset::CookedAudioParseResult loop = Asset::ParseCookedAudio(loopResult.Blob);
            if (!effect.Succeeded() || !loop.Succeeded())
            {
                LOG_ERROR("M9_WORLD_SMOKE cooked asset parsing failed");
                return false;
            }

            const NorvesLib::Modules::Audio::AudioPcmFormat effectFormat{
                effect.Audio.SampleRate, effect.Audio.ChannelCount, effect.Audio.BitsPerSample, effect.Audio.BlockAlignment};
            const NorvesLib::Modules::Audio::AudioPcmFormat loopFormat{
                loop.Audio.SampleRate, loop.Audio.ChannelCount, loop.Audio.BitsPerSample, loop.Audio.BlockAlignment};
            Asset::AssetBlob effectPcm = effect.Audio.SourceBlob.TryCreateSubBlob(
                static_cast<size_t>(effect.Audio.PayloadOffset), static_cast<size_t>(effect.Audio.PayloadSize));
            Asset::AssetBlob loopPcm = loop.Audio.SourceBlob.TryCreateSubBlob(
                static_cast<size_t>(loop.Audio.PayloadOffset), static_cast<size_t>(loop.Audio.PayloadSize));
            if (!effectPcm.IsValid() || effectPcm.IsEmpty() || !loopPcm.IsValid() || loopPcm.IsEmpty())
            {
                return false;
            }
            auto effectClip = MakeShared<NorvesLib::Modules::Audio::AudioClipResource>(
                effectPcm, effectFormat, effect.Audio.FrameCount);
            auto loopClip = MakeShared<NorvesLib::Modules::Audio::AudioClipResource>(
                loopPcm, loopFormat, loop.Audio.FrameCount);
            if (!effectClip || !loopClip || !effectClip->IsValid() || !loopClip->IsValid())
            {
                return false;
            }

            m_M9WorldAcceptance->EffectClip = effectClip;
            m_M9WorldAcceptance->LoopClip = loopClip;
        }
        m_M9WorldAcceptance->bAssetsReady = false;
        auto& session = NorvesLib::Core::GEngine.GetSkeletalAssetSession();
        const auto bound = session.BindSnapshot(m_AssetSystemSnapshot);
        if (bound != SkeletalRuntimeStatus::Success && bound != SkeletalRuntimeStatus::Unchanged)
        {
            return false;
        }
        auto* runtime = session.GetRuntime();
        if (!runtime)
        {
            return false;
        }
        const auto admitted = m_M9WorldAcceptance->Preparation.Start(
            *runtime, m_M9WorldAcceptance->SkeletalPath, Container::StringView(m_M9WorldAcceptance->ClipName));
        return admitted.Status == SkeletalRuntimeStatus::Accepted;
#endif
    }

    void GameApplicationHandler::ParseBridgePortOption(const VariableArray<String>& args)
    {
        m_bBridgeEnabled = false;
        m_BridgePort = 0;

        // 既存の --opt=val / --opt val 解析ヘルパを流用する（args[0]=exe、未知はスキップ）。
        for (size_t i = 0; i < args.size(); ++i)
        {
            bool bMatched = false;
            bool bHasInlineValue = false;
            String inlineValue;
            String parseError;
            if (!TryMatchTextureAssetOption(args[i],
                                            kBridgePortOption,
                                            bMatched,
                                            bHasInlineValue,
                                            inlineValue,
                                            parseError))
            {
                // 形式不正（--bridge-portXXX 等）。Bridge は無効のまま警告して継続。
                LOG_WARNING_F("Bridge command line parse warning: %s", parseError.c_str());
                continue;
            }

            if (!bMatched)
            {
                continue;
            }

            String portText;
            if (!ReadTextureAssetOptionValue(args,
                                             i,
                                             kBridgePortOption,
                                             bHasInlineValue,
                                             inlineValue,
                                             portText,
                                             parseError))
            {
                LOG_WARNING_F("Bridge disabled: %s", parseError.c_str());
                return;
            }

            uint16_t parsedPort = 0;
            if (!TryParseBridgePort(portText, parsedPort))
            {
                LOG_WARNING_F("Bridge disabled: invalid --bridge-port value \"%s\" (expected 1-65535)",
                              portText.c_str());
                return;
            }

            m_BridgePort = parsedPort;
            m_bBridgeEnabled = true;
            LOG_INFO_F("Bridge enabled on port %u", static_cast<unsigned>(m_BridgePort));
            return;
        }
    }

    void GameApplicationHandler::FailAudioSmoke(const char* reason)
    {
        m_AudioSmokeStage = AudioSmokeStage::Failed;
        LOG_ERROR("AUDIO_SMOKE stage=failure reason=%s", reason);
        if (NorvesLib::Core::Engine::GEngine)
        {
            NorvesLib::Core::Engine::GEngine->RequestExit(1);
        }
    }

    void GameApplicationHandler::UpdateAudioSmoke()
    {
#if defined(NORVES_GAME_AUDIO)
        if (!m_bAudioSmoke || !NorvesLib::Core::Engine::GEngine || m_AudioSmokeStage == AudioSmokeStage::Disabled ||
            m_AudioSmokeStage == AudioSmokeStage::Complete || m_AudioSmokeStage == AudioSmokeStage::Failed)
        {
            return;
        }
        using namespace NorvesLib::Modules::Audio;
        auto* audio = FindAudioModule(NorvesLib::Core::Module::GetModuleRegistry());
        if (!audio)
        {
            FailAudioSmoke("module_lost");
            return;
        }
        auto& sounds = audio->GetSoundSystem();
        // 時間の倍率・固定刻み・フレーム数に依存せず、エンジンの実経過時間で進める。
        const int64_t now = NorvesLib::Core::Engine::GEngine->GetTimeSystem().GetElapsedNanoseconds();
        constexpr int64_t footstepIntervalNs = 50'000'000;
        constexpr int64_t drainTimeoutNs = 15'000'000'000;
#if NORVES_BUILD_DEVELOPMENT
        if (m_AudioSmokeStage == AudioSmokeStage::Ready && m_AudioSmokeScenario)
        {
            using Game::Gameplay::Audio::EAudioSmokeProgress;
            const char* failure = "scenario_update";
            const auto progress = m_AudioSmokeScenario->Update(*audio, now, failure);
            if (progress == EAudioSmokeProgress::Running)
            {
                return;
            }
            m_AudioSmokeScenario->Stop(*audio);
            if (progress == EAudioSmokeProgress::Failed)
            {
                FailAudioSmoke(failure);
                m_AudioSmokeScenario.reset();
                return;
            }
            m_AudioSmokeScenario.reset();
            m_AudioSmokeDrainStartNs = now;
            m_AudioSmokeStage = AudioSmokeStage::Draining;
        }
#endif
        if (m_AudioSmokeStage == AudioSmokeStage::Ready)
        {
            if (sounds.PlayGlobal(Identity("Ambience.RainLoop"), {}, m_AudioSmokeRain) != AudioResult::Success)
            {
                FailAudioSmoke("rain_play");
                return;
            }
            LOG_INFO("AUDIO_SMOKE stage=rain_started fade_in_ms=3000");
            m_AudioSmokeNextFootstepNs = now + footstepIntervalNs;
            m_AudioSmokeStage = AudioSmokeStage::Footsteps;
        }
        if (m_AudioSmokeStage == AudioSmokeStage::Footsteps && now >= m_AudioSmokeNextFootstepNs)
        {
            SoundInstanceHandle footstep;
            if (sounds.PlayGlobal(Identity("Foley.Footstep"), {}, footstep) == AudioResult::Success)
            {
                ++m_AudioSmokeFootstepsPlayed;
            }
            else
            {
                ++m_AudioSmokeFootstepsFailed;
            }
            // 遅いフレームでも同時にまとめて鳴らさず、各要求の間隔を保つ。
            m_AudioSmokeNextFootstepNs = now + footstepIntervalNs;
            if (m_AudioSmokeFootstepsPlayed + m_AudioSmokeFootstepsFailed == 100)
            {
                LOG_INFO("AUDIO_SMOKE stage=footsteps played=%u failed=%u",
                         m_AudioSmokeFootstepsPlayed, m_AudioSmokeFootstepsFailed);
                if (m_AudioSmokeFootstepsFailed != 0)
                {
                    FailAudioSmoke("footstep_play");
                    return;
                }
                if (sounds.Stop(m_AudioSmokeRain, {}) != AudioResult::Success)
                {
                    FailAudioSmoke("rain_stop");
                    return;
                }
                m_AudioSmokeDrainStartNs = now;
                m_AudioSmokeStage = AudioSmokeStage::Draining;
            }
        }
        if (m_AudioSmokeStage == AudioSmokeStage::Draining)
        {
            if (sounds.GetDiagnostics().ActiveInstanceCount != 0)
            {
                if (now - m_AudioSmokeDrainStartNs >= drainTimeoutNs)
                {
                    FailAudioSmoke("drain_timeout");
                }
                return;
            }
            auto& service = audio->GetAudioService();
            const auto result = service.Shutdown();
            const auto diagnostics = service.GetDiagnostics();
            if (diagnostics.ActiveVoiceCount != 0 || diagnostics.PendingEventCount != 0 ||
                diagnostics.InFlightCallbackCount != 0)
            {
                m_AudioSmokeStage = AudioSmokeStage::Failed;
                LOG_ERROR("AUDIO_SMOKE stage=failure reason=shutdown_not_drained voices=%u callbacks=%u pending_events=%zu",
                          diagnostics.ActiveVoiceCount, diagnostics.InFlightCallbackCount, diagnostics.PendingEventCount);
                NorvesLib::Core::Engine::GEngine->RequestExit(1);
                return;
            }
            if (result != AudioResult::Success)
            {
                FailAudioSmoke("shutdown");
                return;
            }
            m_AudioSmokeStage = AudioSmokeStage::Complete;
            LOG_INFO("AUDIO_SMOKE stage=shutdown voices=0 callbacks=0 shutdown_complete=1");
            NorvesLib::Core::Engine::GEngine->RequestExit(0);
        }
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    void GameApplicationHandler::UpdateDebugTools(float deltaTime)
    {
        auto* engine = NorvesLib::Core::Engine::GEngine;
        if (engine == nullptr)
        {
            return;
        }
        m_DebugToolInput.Update();

        // 最上位の入力の文脈に関わらず、DebugToolInput に届いたアクション全体の押下を毎フレーム読み取る。
        const auto& mapper = engine->GetInputMapper();
        using ETool = Game::Debug::DebugToolInput::ETool;
        const bool bPausePressed = m_DebugToolInput.ConsumePressed(ETool::Pause) && mapper.IsFocused();
        const bool bStepPressed = m_DebugToolInput.ConsumePressed(ETool::Step) && mapper.IsFocused();
        const bool bFreeCameraPressed = m_DebugToolInput.ConsumePressed(ETool::FreeCamera) && mapper.IsFocused();
        const bool bReloadShadersPressed = m_DebugToolInput.ConsumePressed(ETool::ReloadShaders) && mapper.IsFocused();

        NorvesLib::Core::Engine::ApplicationProcessor& processor =
            NorvesLib::Core::Engine::ApplicationProcessor::GetInstance();
        if (bPausePressed)
        {
            processor.SetSimulationStepPaused(!processor.IsSimulationStepPaused());
            LOG_INFO("シミュレーションのデバッグのポーズ: %s", processor.IsSimulationStepPaused() ? "止めた" : "再開した");
        }
        if (bStepPressed && processor.IsSimulationStepPaused())
        {
            (void)processor.RequestSimulationSteps(1);
        }
        if (bFreeCameraPressed)
        {
            m_DebugCameraOverride.Toggle();
        }
        if (bReloadShadersPressed)
        {
            engine->GetRenderWorld().GetRenderingCoordinator().RequestShaderReload();
            LOG_INFO("すべてのシェーダーの再読み込みを要求しました");
        }
        m_DebugCameraOverride.Update(deltaTime);
    }
#endif

    void GameApplicationHandler::OnUpdate(float deltaTime)
    {
#if NORVES_BUILD_DEVELOPMENT
        // デバッグの道具。シネマティックの監督が主カメラの書き込みを控える前に、フリーカメラの上書きを済ませる
        UpdateDebugTools(deltaTime);
#endif
        m_CameraLateUpdateSlot->Reset();
#if NORVES_BUILD_DEVELOPMENT
        m_PreRenderSlot->Reset();
#endif
        // ゲームの更新前に主カメラを控え、外部からの書き込みを検知する。
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            UpdateSceneMap();
            m_MapRuntime.Tick(deltaTime, engine->GetDeterministicCapture().IsSceneReady());
            m_FastTravel.Tick();
            if (m_FastTravel.ConsumeDeferredCloseRequest() &&
                OnCloseRequested() == NorvesLib::Core::Application::ECloseRequestResponse::AllowExit)
            {
                engine->RequestExit(0);
            }
            // 閉じる要求で終了の確認を積む途中は、その上にポーズを積まない
            if (m_bGameFlow && m_pGameModeStateMachine && m_GameSession.GetStage() == Session::EGameFlowStage::InGame &&
                !m_GameSession.IsConfirmPushPending() &&
                engine->GetInputMapper().GetActiveContext() == InputActions::CutsceneContext)
            {
                const auto pause = engine->GetInputMapper().GetAction(InputActions::CutsceneContext, InputActions::CutscenePause);
                if (pause.Valid && pause.Button.Pressed)
                {
                    LOG_INFO("GAME_FLOW action=cutscene_pause");
                    m_pGameModeStateMachine->RequestPush(GameModes::PauseMenu);
                }
            }
            engine->GetTuningRegistry().Poll(deltaTime);
            if (auto* cinematic = NorvesLib::Modules::Cinematic::FindCinematicModule(NorvesLib::Core::Module::GetModuleRegistry()))
                cinematic->GetCameraDirector().BeginFrame(engine->GetRenderWorld());
        }
        UpdateAudioSmoke();
        // シーンの更新（カメラ・入力・ライト）はGameMode（Rendering3DTest）へ移動した。
        // ApplicationHandlerはアプリ全体の責務（boot/コマンドライン/テクスチャ設定/
        // レジストリ・初期モード選択/フォーカス）に集中する。
        (void)deltaTime;

        // Bridge が有効なら受信フレームをこのゲームスレッドで処理して応答する。
        // ポーズゲーティングは ShouldAdvanceSimulation で行う（OnUpdate 自体は常に回す）。
        if (m_bBridgeEnabled)
        {
            m_BridgeHost.DrainInbound();
        }
        m_M6ScriptSmokeController.Update();
        UpdatePauseMenu();
        ApplyPendingEnvironment();
#if NORVES_BUILD_DEVELOPMENT
        if (m_CollisionAuditInput.bRequested)
        {
            m_CollisionAuditInput.bRequested = false;
            if (auto* ai = NorvesLib::Modules::AI::FindAIModule(Module::GetModuleRegistry()))
            {
                const auto count = ai->LogVisibleWithoutCollision();
                LOG_INFO("VISIBLE_WITHOUT_COLLISION count=%u", count);
            }
            else
            {
                LOG_WARNING("AI モジュールが見つからず、可視メッシュの衝突形状を調べられませんでした");
            }
        }
        if (s_bCloudCoverSweepActive)
        {
            auto* engine = NorvesLib::Core::Engine::GEngine;
            if (engine == nullptr || !engine->GetEnvironment().IsEnabled())
            {
                s_bCloudCoverSweepActive = false;
            }
            else
            {
                ++s_CloudCoverSweepElapsedFrames;
                Environment::EnvironmentTarget target;
                target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::CloudCover);
                target.Values.CloudCover = s_CloudCoverSweepElapsedFrames >= s_CloudCoverSweepFrames
                    ? 1.0f : static_cast<float>(s_CloudCoverSweepElapsedFrames) / static_cast<float>(s_CloudCoverSweepFrames);
                engine->GetEnvironment().SetTarget(target);
                if (s_CloudCoverSweepElapsedFrames >= s_CloudCoverSweepFrames)
                {
                    s_bCloudCoverSweepActive = false;
                    LOG_INFO("CLOUD_COVER_SWEEP done frames=%u", s_CloudCoverSweepFrames);
                }
            }
        }
        if (s_bSunSweepActive)
        {
            auto* engine = NorvesLib::Core::Engine::GEngine;
            if (engine == nullptr || !engine->GetEnvironment().IsEnabled())
            {
                s_bSunSweepActive = false;
            }
            else
            {
                if (std::isfinite(deltaTime) && deltaTime >= 0.0f)
                {
                    s_SunSweepElapsedSeconds += deltaTime;
                }
                const float fraction = std::fmin(1.0f, s_SunSweepElapsedSeconds / s_SunSweep[2]);
                Environment::EnvironmentTarget target;
                target.Mask = Environment::EnvironmentFieldBit(Environment::EEnvironmentField::SunAltitude);
                target.Values.SunAltitudeDegrees = s_SunSweep[0] + (s_SunSweep[1] - s_SunSweep[0]) * fraction;
                engine->GetEnvironment().SetTarget(target);
                if (fraction >= 1.0f)
                {
                    s_bSunSweepActive = false;
                    LOG_INFO("SUN_SWEEP done seconds=%.3f", s_SunSweep[2]);
                }
            }
        }
#endif

#if NORVES_BUILD_DEVELOPMENT
        if (NorvesLib::Core::Engine::GEngine != nullptr)
        {
            auto& engine = *NorvesLib::Core::Engine::GEngine;
            auto& coordinator = engine.GetRenderWorld().GetRenderingCoordinator();
            const bool bSceneReady = engine.GetDeterministicCapture().IsSceneReady();
            if (!bSceneReady)
            {
                m_bRTGIStateLogPending = false;
            }
            else if (!m_bPreviousSceneReady)
            {
                // 準備前に送った別のシーンのパケットを、準備後の記録に使わない。
                m_RTGIStateMinimumFrameNumber = coordinator.GetNextFramePacketNumber();
                m_bRTGIStateLogPending = true;
            }
            m_bPreviousSceneReady = bSceneReady;
            if (m_bRTGIStateLogPending)
            {
                NorvesLib::Core::Rendering::RenderedRayTracingState state;
                if (coordinator.TryGetRenderedRayTracingState(state) &&
                    state.FrameNumber >= m_RTGIStateMinimumFrameNumber)
                {
                    const bool bEnabled = state.bRTGIEnabled || state.bDDGIEnabled || state.bTLASAvailable;
                    LOG_INFO("RT_GI_STATE %s rtgi=%d ddgi=%d tlas=%d instances=%llu frame=%llu",
                             bEnabled ? "on" : "off",
                             state.bRTGIEnabled ? 1 : 0,
                             state.bDDGIEnabled ? 1 : 0,
                             state.bTLASAvailable ? 1 : 0,
                             static_cast<unsigned long long>(state.InstanceCount),
                             static_cast<unsigned long long>(state.FrameNumber));
                    m_bRTGIStateLogPending = false;
                }
            }
        }

        // 検査の窓口の配線の確認: ENGINE_CHECK_SELFTEST が有効なら、起動の後の最初の更新で結果を 1 回出す。
        if (!s_bEngineChecksSelfTestReported && NorvesLib::Core::Engine::GEngine != nullptr)
        {
            s_bEngineChecksSelfTestReported = true;
            NorvesLib::Core::Engine::GEngine->GetEngineChecks().Report(
                NorvesLib::Debug::EngineChecks::kSelfTestName, !s_bEngineChecksSelfTestFail, 1);
        }
#endif

        if (m_SceneCycle.IsEnabled() && m_pGameModeStateMachine != nullptr && NorvesLib::Core::Engine::GEngine)
        {
            m_SceneCycle.Update(*NorvesLib::Core::Engine::GEngine, *m_pGameModeStateMachine);
        }

#if NORVES_BUILD_DEVELOPMENT
        if (auto* engine = NorvesLib::Core::Engine::GEngine;
            engine != nullptr && m_MultiViewCapture.IsFreezingSimulation() && m_SceneViewSwitch.IsRequested())
        {
            // 凍結中は PreSimulation が回らないため、World の Tick を止めたまま GameMode だけを dt = 0 で更新する。
            engine->UpdateGameModeStateMachine(0.0f);
            using ViewSwitchState = Game::Scenes::SceneViewSwitch::State;
            const auto state = m_SceneViewSwitch.GetState();
            if (state != ViewSwitchState::Requested)
            {
                LOG_INFO("CAPTURE_SESSION view_switch_tick view=%s result=%s", m_SceneViewSwitch.GetViewName().c_str(),
                         state == ViewSwitchState::Applied ? "applied" : "failed");
            }
        }
#endif

        // 保存の書き込みを毎フレーム進める。OnUpdate は PreUpdate の段にあり、ゲーム内ポーズ中も Bridge の停止中も毎フレーム走る。
        // 状態機械は通常、後の PreSimulation で保留を処理する。撮影中の視点切り替えで状態機械を更新した場合も、
        // ここで遷移の保留を確かめ、残っている間は書き込みを始めない。
        const bool bModeTransitionPending =
            m_pGameModeStateMachine != nullptr && m_pGameModeStateMachine->HasPendingTransitions();
        NorvesLib::Core::GEngine.GetSaveService().Update(bModeTransitionPending);
    }

    void GameApplicationHandler::OnLateUpdate(float deltaTime)
    {
        m_FastTravel.LateUpdate(deltaTime);
        m_CameraLateUpdateSlot->Dispatch(deltaTime);

        // 後段のカメラが提出したゲームカメラと演出のショットから、最終カメラをここで一度だけ確定する。
        auto* engine = NorvesLib::Core::Engine::GEngine;
        if (!engine) return;
        if (auto* cinematic = NorvesLib::Modules::Cinematic::FindCinematicModule(NorvesLib::Core::Module::GetModuleRegistry()))
        {
            auto& director = cinematic->GetCameraDirector();
            director.SetFocusContext({&engine->GetWorld(), &engine->GetSceneQuery()});
            // 環境の解決後、確定前に天候の入力を渡す。天候表の評価と遷移は Commit 内で同じ Unscaled の dt で進む。
            auto& layers = cinematic->GetPostProcessLayers();
            const auto& environment = engine->GetEnvironment();
            if (environment.IsEnabled())
            {
                const auto inputs = NorvesLib::Modules::Cinematic::MakePostProcessWeatherInputs(environment.GetState());
                layers.SetWeatherInputs(&inputs);
            }
            else
            {
                layers.SetWeatherInputs(nullptr);
            }
            director.Commit(engine->GetTimeSystem().GetFrameTimes().Unscaled, engine->GetRenderWorld());
        }
#if defined(NORVES_GAME_AUDIO)
        m_AudioInputs.Tick();
#endif
    }

    void GameApplicationHandler::OnPreRender()
    {
#if NORVES_BUILD_DEVELOPMENT
        // フリーカメラの上書きは、撮影の部品が主カメラを置く処理より前に書く（撮影の置いたカメラを上書きしない）
        m_DebugCameraOverride.OnPreRender();
        if (auto& driver = m_CutsceneBridge.GetSequenceDriver(); driver.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            driver.OnPreRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
#endif
        if (m_SequenceFrameCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_SequenceFrameCapture.OnPreRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
        if (m_CameraScriptCapture.IsConfigured() && NorvesLib::Core::Engine::GEngine)
        {
            m_CameraScriptCapture.OnPreRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
        if (m_MultiViewCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_MultiViewCapture.OnPreRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld(),
                                           HasPendingM9WorldWork() || m_MapRuntime.IsHoldingEngineCapture());
        }
        if (m_MapCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_MapCapture.OnPreRender(&NorvesLib::Core::Engine::GEngine->GetWorld(),
                                     NorvesLib::Core::Engine::GEngine->GetRenderWorld(), HasPendingM9WorldWork());
        }
#if NORVES_BUILD_DEVELOPMENT
        m_PreRenderSlot->Dispatch(0.0f);
#endif
    }

    void GameApplicationHandler::OnPostRender()
    {
#if defined(NORVES_BRIDGE_ENABLED)
        // EndFrame の後、次の AdvanceFrame の前に撮影を進める。
        if (m_bBridgeEnabled)
        {
            m_BridgeAdapter.TickDeterministicCapture();
        }
#endif

#if NORVES_BUILD_DEVELOPMENT
        if (m_M9WorldAcceptance)
        {
            Game::GameModes::ObserveM9WorldCompareCapture(*m_M9WorldAcceptance);
        }
        if (m_CameraPathCapture.bWaitingResult && !m_CameraPathCapture.bFinished &&
            NorvesLib::Core::Engine::GEngine)
        {
            NorvesLib::Core::Rendering::CapturedFrame capturedFrame;
            auto &renderWorld = NorvesLib::Core::Engine::GEngine->GetRenderWorld();
            if (renderWorld.TryConsumeCapturedFrame(capturedFrame))
            {
                m_CameraPathCapture.bWaitingResult = false;
                m_CameraPathCapture.bFinished = true;
                String writtenPath;
                const bool bSaved = Game::Debug::SaveCapturedFrameImage(
                    capturedFrame, m_CameraPathCapturePngPath, &writtenPath);
                const bool bHdr = Rendering::IsHdrPresentationCapture(capturedFrame);
                if (!bSaved)
                {
                    LOG_ERROR_F("CAMERA_PATH_CAPTURE %s の保存に失敗しました status=%u format=%u width=%u height=%u path=%s",
                                bHdr ? "EXR" : "PNG",
                                static_cast<unsigned int>(capturedFrame.Status),
                                static_cast<unsigned int>(capturedFrame.Format), capturedFrame.Width,
                                capturedFrame.Height, writtenPath.c_str());
                    NorvesLib::Core::Engine::GEngine->RequestExit(1);
                }
                else
                {
                    if (bHdr)
                    {
                        LOG_INFO_F("CAMERA_PATH_CAPTURE_FRAME time=%.4f mode=played path=%s",
                                   m_CameraPathCaptureTime, writtenPath.c_str());
                    }
                    else
                    {
                        LOG_INFO_F("CAMERA_PATH_CAPTURE_FRAME time=%.4f mode=played", m_CameraPathCaptureTime);
                    }
                    LOG_INFO("CAMERA_PATH_CAPTURE RequestExit code=0 保存後に終了します");
                    NorvesLib::Core::Engine::GEngine->RequestExit(0);
                }
            }
            else if (++m_CameraPathCaptureWaitedFrames > 120)
            {
                LOG_ERROR("CAMERA_PATH_CAPTURE 120 フレーム待っても撮影結果が届きません");
                m_CameraPathCapture.bWaitingResult = false;
                m_CameraPathCapture.bFinished = true;
                NorvesLib::Core::Engine::GEngine->RequestExit(1);
            }
        }
        if (auto& driver = m_CutsceneBridge.GetSequenceDriver(); driver.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            driver.OnPostRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
#endif
        if (m_SequenceFrameCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_SequenceFrameCapture.OnPostRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
        // 台本の撮影の結果は、MultiViewCapture より先に受け取る（台本の間は MultiViewCapture は撮らない）
        if (m_CameraScriptCapture.IsConfigured() && NorvesLib::Core::Engine::GEngine)
        {
            m_CameraScriptCapture.OnPostRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld());
        }
        if (m_MultiViewCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_MultiViewCapture.OnPostRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld(),
                                            HasPendingM9WorldWork() || m_MapRuntime.IsHoldingEngineCapture());
        }
        if (m_MapCapture.IsEnabled() && NorvesLib::Core::Engine::GEngine)
        {
            m_MapCapture.OnPostRender(NorvesLib::Core::Engine::GEngine->GetRenderWorld(), HasPendingM9WorldWork());
        }
        LogVramLedgerOnce();
#if NORVES_BUILD_DEVELOPMENT
        m_GeometrySettleTrace.OnPostRender();
#endif
    }

    void GameApplicationHandler::LogVramLedgerOnce()
    {
        // 読み込み中を一度も見ない場合の待ち上限（描画フレーム数）。
        constexpr uint32_t kVramLedgerFallbackFrames = 600u;

        if (m_bVramLedgerLogged || !NorvesLib::Core::Engine::GEngine)
        {
            return;
        }

        ++m_VramLedgerFrameCount;
        const bool bPending = NorvesLib::Core::Engine::GEngine->GetRenderWorld().HasPendingAsyncAssets();
        if (bPending)
        {
            m_bVramLedgerSawPending = true;
            return;
        }
        if (!m_bVramLedgerSawPending && m_VramLedgerFrameCount < kVramLedgerFallbackFrames)
        {
            return;
        }

        m_bVramLedgerLogged = true;
        const auto stats = NorvesLib::Core::Engine::GEngine->GetRenderResources().GetResourceStats();
        constexpr double kBytesPerMb = 1024.0 * 1024.0;
        LOG_INFO("VRAM_LEDGER textures=%u texture_mb=%.1f buffers_mb=%.1f",
                 static_cast<unsigned>(stats.TextureCount),
                 static_cast<double>(stats.TextureBytes) / kBytesPerMb,
                 static_cast<double>(stats.TotalBufferMemory) / kBytesPerMb);
    }

    void GameApplicationHandler::UpdatePauseMenu()
    {
#if defined(NORVES_ENABLE_IMGUI)
        if (!m_bPauseMenuRegistered || NorvesLib::Core::Engine::GEngine == nullptr)
        {
            return;
        }
        NorvesLib::Core::Engine::Engine &engine = *NorvesLib::Core::Engine::GEngine;

        ++m_PauseMenuTickCount;
        if (m_bOpenPauseMenuAtStartup && m_PauseMenuTickCount >= kPauseMenuStartupOpenTick &&
            m_PauseMenu.IsEnabled())
        {
            m_bOpenPauseMenuAtStartup = false;
            m_PauseMenu.Open();
        }

        // 決定された項目を実行する。閉じてから遷移や終了を要求する（開いた状態を次のシーンへ持ち越さない）
        Game::Pause::PauseMenu::Item item = Game::Pause::PauseMenu::Item::Resume;
        if (m_PauseMenu.IsOpen() && m_PauseMenu.ConsumeActivation(item))
        {
            m_PauseMenu.Close();
            switch (item)
            {
            case Game::Pause::PauseMenu::Item::Resume:
                LOG_INFO("PAUSE_MENU action=resume");
                break;
            case Game::Pause::PauseMenu::Item::ReturnToLauncher:
                LOG_INFO("PAUSE_MENU action=return_to_launcher");
                if (m_pGameModeStateMachine != nullptr)
                {
                    m_pGameModeStateMachine->RequestChange(Game::GameModes::Launcher);
                }
                break;
            case Game::Pause::PauseMenu::Item::Quit:
                LOG_INFO("PAUSE_MENU action=quit");
                engine.RequestExit(0);
                break;
            }
        }

        // 開閉をエンジンへ反映する。入力イベントの配送中は入力文脈を替えられないので、ここ（更新）で行う。
        const bool bOpen = m_PauseMenu.IsOpen();
        if (bOpen && !m_bPauseMenuApplied)
        {
            m_bPauseMenuApplied = true;
            // メニューの入力文脈（カーソルを出す。シーンの移動・視点・攻撃などの写像を止める）を積む
            m_bPauseMenuPushedContext = engine.GetInputMapper().PushContext(Game::InputActions::MenuContext);
            // 開く前に押していたキー・ボタンの状態を捨てる（カメラ操作の Alt などが押しっぱなしにならないように）
            engine.GetInputSystem().ReleaseAll();
            NorvesLib::Modules::Gui::SetImGuiOverlayInCapture(true);
            LOG_INFO("PAUSE_MENU state=open");
        }
        else if (!bOpen && m_bPauseMenuApplied)
        {
            m_bPauseMenuApplied = false;
            if (m_bPauseMenuPushedContext)
            {
                (void)engine.GetInputMapper().RemoveContext(Game::InputActions::MenuContext);
                m_bPauseMenuPushedContext = false;
            }
            NorvesLib::Modules::Gui::SetImGuiOverlayInCapture(false);
            LOG_INFO("PAUSE_MENU state=closed");
        }
#endif
    }

    bool GameApplicationHandler::ShouldAdvanceSimulation() const
    {
#if NORVES_BUILD_DEVELOPMENT
        if (m_MultiViewCapture.IsFreezingSimulation())
        {
            return false;
        }
#endif
        // Bridge 無効なら従来挙動（常に進行）。
        if (!m_bBridgeEnabled)
        {
            return true;
        }

        // Edit/Playing は進行、Paused/Stopped は停止。
        return m_BridgeRuntimeState == Game::Bridge::BridgeRuntimeState::Edit ||
               m_BridgeRuntimeState == Game::Bridge::BridgeRuntimeState::Playing;
    }

    void GameApplicationHandler::OnPreShutdown()
    {
#if defined(NORVES_GAME_AUDIO)
#if NORVES_BUILD_DEVELOPMENT
        if (m_AudioSmokeScenario)
        {
            if (auto* audio = NorvesLib::Modules::Audio::FindAudioModule(NorvesLib::Core::Module::GetModuleRegistry()))
            {
                m_AudioSmokeScenario->Stop(*audio);
            }
            m_AudioSmokeScenario.reset();
        }
#endif
        // 足音を取り付けた GameMode が残っていれば、この後の GameModeStateMachine::Shutdown でその GameMode の後始末が入力の登録を外して破棄する。
        m_AudioInputs.Uninstall();
        if (auto* settings = m_InputSettings.GetUserSettings())
        {
            settings->OnValueChanged().Remove(&ApplyUserVolumes);
        }
#endif
        Game::Settings::UninstallAccessibilitySettings(m_InputSettings.GetUserSettings());
        if (auto* gameplay = NorvesLib::Modules::Gameplay::FindGameplayModule(
                NorvesLib::Core::Module::GetModuleRegistry()))
        {
            gameplay->GetInteractionService().SetInteractPressedSource(NorvesLib::Core::Delegate<bool>{});
        }

        m_FastTravel.Detach();
        m_MapRuntime.Detach();
        m_MapRuntime.SetProgressWriteBack({});
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            engine->GetUiSystem().GetScreenStack().SetHost(nullptr);
        }
        m_UiHost.Detach();
        m_pGameModeStateMachine = nullptr;
        m_M6ScriptSmokeController.Shutdown();
        LOG_INFO("GameApplicationHandler::OnPreShutdown()");
#if NORVES_BUILD_DEVELOPMENT
        // フリーカメラとデバッグの道具のキーの入力の登録を、入力のルーターより先に外す
        m_DebugCameraOverride.Shutdown();
        m_DebugToolInput.Unregister();
#endif

#if NORVES_BUILD_DEVELOPMENT
        if (auto* engine = NorvesLib::Core::Engine::GEngine)
        {
            engine->GetInputRouter().UnregisterController(&m_CollisionAuditInput);
        }
        m_CollisionAuditInput.bRequested = false;
#endif

#if defined(NORVES_ENABLE_IMGUI)
        if (m_bEngineStatsImGuiViewRegistered)
        {
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_EngineStatsImGuiView);
            LOG_INFO("EngineStats ImGui view unregistered");
            m_bEngineStatsImGuiViewRegistered = false;
        }
        m_EngineStatsImGuiView.ClearRenderingCoordinator();
#if NORVES_BUILD_DEVELOPMENT
        if (m_bDebugVisImGuiViewRegistered)
        {
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_DebugVisImGuiView);
            m_bDebugVisImGuiViewRegistered = false;
            NorvesLib::Core::GEngine.GetDebugDraw().GetLabels().SetAccepting(false);
        }
        m_DebugVisImGuiView.SetCameraOverride(nullptr);
        if (m_bTuningImGuiViewRegistered)
        {
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_TuningImGuiView);
            m_bTuningImGuiViewRegistered = false;
        }
        m_TuningImGuiView.SetRegistry(nullptr);
#endif
        if (m_bLevelEditViewRegistered)
        {
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_LevelEditView);
            m_bLevelEditViewRegistered = false;
        }
        m_LevelEditView.Shutdown();
        if (m_bPauseMenuRegistered)
        {
            m_PauseMenu.SetEnabled(false);
            NorvesLib::Modules::Gui::UnregisterImGuiView(&m_PauseMenuView);
            if (NorvesLib::Core::Engine::GEngine != nullptr)
            {
                NorvesLib::Core::Engine::GEngine->GetInputRouter().UnregisterController(&m_PauseMenu);
            }
            m_bPauseMenuRegistered = false;
        }
#endif

        // Bridge を World/RenderWorld 破棄より前に停止する（close→join、冪等）。
        // 受信スレッドは GEngine に触れないが、確実に join してから先の解体へ進む。
        m_BridgeHost.Stop();

        // 終了前の保存処理など
        // セーブデータの保存を完了し、ハンドラを参照する呼び出し先を解除する。
        auto& saveService = NorvesLib::Core::GEngine.GetSaveService();
        saveService.FlushAndWait();
        saveService.SetSnapshotProvider(Delegate<bool, String&>());
        saveService.SetLoadConsumer(Delegate<bool, Span<const uint8_t>>());
        // - 設定の保存
    }

    bool GameApplicationHandler::HasPendingM9WorldWork() const
    {
        return m_M9WorldAcceptance && m_M9WorldAcceptance->bRequested &&
               m_M9WorldAcceptance->Preparation.HasPendingWork();
    }

    bool GameApplicationHandler::HasPendingAssetConsumers() const
    {
        // --capture-views は撮り終えるまで、ApplicationProcessor の --capture-png の撮影と終了を止めておく
#if NORVES_BUILD_DEVELOPMENT
        // --map-smoke の結果が出るまで、ApplicationProcessor の --capture-png による撮影と終了を待たせる。
        if (m_MapRuntime.IsHoldingEngineCapture())
        {
            return true;
        }
        // パスの指定時刻の撮影が終わるまで、ApplicationProcessor の撮影を待たせる。
        if (m_CameraPathCaptureTime >= 0.0 && !m_CameraPathCapture.bFinished)
        {
            return true;
        }
        // --geom-settle-trace は、記録を書き終えるまで撮影と終了を止める
        if (m_GeometrySettleTrace.IsHolding())
        {
            return true;
        }
#endif
        return HasPendingM9WorldWork() || m_MultiViewCapture.IsHoldingEngineCapture() ||
               m_MapCapture.IsHoldingEngineCapture();
    }

    void GameApplicationHandler::OnShutdown()
    {
        LOG_INFO("GameApplicationHandler::OnShutdown()");
        // Enter前の失敗でも、runtime終了より先に借用取消先とeventを解放する。
        if (m_M9WorldAcceptance)
        {
            m_M9WorldAcceptance->Preparation.Cancel();
        }

        // ゲーム固有の終了処理
        // - リソースの解放
        // - オーディオシステムの終了
        // - ネットワーク切断
    }

    NorvesLib::ECursorMode GameApplicationHandler::ResolveCursorMode(NorvesLib::ECursorMode requested) const
    {
        const auto *engine = NorvesLib::Core::Engine::GEngine;
        if (!engine)
        {
            return requested;
        }
        const auto window = engine->GetMainWindowShared();
        if (!window)
        {
            return requested;
        }
        return Input::EvaluateCursorMode({
            .LastDevice = engine->GetInputSystem().GetActiveDeviceKind(),
            .bWindowActive = window->IsInputFocused(),
            .bInputSuppressed = engine->GetInputMapper().IsInputSuppressed(),
            .bMenuContext = engine->GetInputMapper().GetActiveContext() == InputActions::MenuContext || m_UiHost.IsCursorRequested(),
            .ContextMode = requested});
    }

    NorvesLib::Core::Application::ECloseRequestResponse GameApplicationHandler::OnCloseRequested()
    {
        using NorvesLib::Core::Application::ECloseRequestResponse;
        if (!m_bGameFlow || !m_pGameModeStateMachine || !m_GameSession.IsPlaying())
        {
            return ECloseRequestResponse::AllowExit;
        }

        if (m_FastTravel.IsTravelling())
        {
            m_FastTravel.DeferCloseRequest();
            return ECloseRequestResponse::Defer;
        }

        RequestQuitConfirm();
        return ECloseRequestResponse::Defer;
    }

    void GameApplicationHandler::RequestQuitConfirm()
    {
        m_GameSession.SetPendingConfirm(Session::EGameFlowConfirm::QuitGame);
        LOG_INFO("GAME_FLOW action=close_requested");
        if (!m_GameSession.IsConfirmPushPending())
        {
            m_GameSession.SetConfirmPushPending(true);
            m_pGameModeStateMachine->RequestPush(GameModes::ConfirmQuit);
        }
    }

    void GameApplicationHandler::OnFocusGained()
    {
        LOG_INFO("GameApplicationHandler::OnFocusGained()");
        m_bIsPaused = false;
    }

    void GameApplicationHandler::OnFocusLost()
    {
        LOG_INFO("GameApplicationHandler::OnFocusLost()");
        // ゲームによってはフォーカスを失った時にポーズ
        // m_bIsPaused = true;
    }

    namespace
    {
        bool AppendMissingSceneAssets(const Scenes::SceneDescriptor &scene, String &sceneReport)
        {
            bool bMissing = false;
            for (std::size_t index = 0; index < scene.RequiredAssetCount; ++index)
            {
                const char *assetPath = scene.RequiredAssets[index];
                if (!Scenes::IsRequiredAssetAvailable(assetPath))
                {
                    LOG_WARNING_F("SCENE_ASSET_MISSING scene=%s path=%s", scene.Id, assetPath);
                    sceneReport += String("missing_asset=") + assetPath + "\n";
                    bMissing = true;
                }
            }
            return bMissing;
        }
    }

    bool GameApplicationHandler::WriteStartupSceneReport(const char *sceneId, const String &sceneReport) const
    {
        if (m_SceneReportPath.empty())
        {
            return true;
        }
        const String reportBody = String("scene=") + sceneId + "\n" + sceneReport;
        const Span<const uint8_t> reportBytes(
            reinterpret_cast<const uint8_t*>(reportBody.c_str()), reportBody.size());
        if (!Platform::WriteFileAtomic(m_SceneReportPath, reportBytes, false).bSuccess)
        {
            LOG_ERROR_F("SCENE_REPORT_WRITE_FAILED path=%s", m_SceneReportPath.c_str());
            return false;
        }
        return true;
    }

    bool GameApplicationHandler::FinishPendingSceneAssetCheck()
    {
        const auto *scene = m_pPendingAssetCheckScene;
        if (!scene)
        {
            return true;
        }

        const bool bMissing = AppendMissingSceneAssets(*scene, m_PendingSceneReport);
        const bool bSuccess = !bMissing || WriteStartupSceneReport(scene->Id, m_PendingSceneReport);
        m_pPendingAssetCheckScene = nullptr;
        m_PendingSceneReport = {};
        return bSuccess;
    }

    bool GameApplicationHandler::ResolveStartupScene()
    {
        const char* smokeOption = m_bAIScentSmoke ? "--ai-scent-smoke" :
                                  m_bAIPerceptionSmoke ? "--ai-perception-smoke" :
                                  m_bAIFollowSmoke ? "--ai-follow-smoke" :
                                  m_bAINavSmoke ? "--ai-nav-smoke" : nullptr;
        if (m_bGameFlow)
        {
            const char* conflict = !m_StartupSceneId.empty() ? "--scene" :
                                   !m_StartupSceneView.empty() ? "--scene-view" :
                                   m_SceneCycle.IsEnabled() ? "--scene-cycle-smoke" :
#if NORVES_BUILD_DEVELOPMENT
                                   !m_CinematicShowcaseScene.empty() ? "--cinematic-showcase" :
#endif
                                   smokeOption;
            if (conflict)
            {
                LOG_ERROR("--game-flow は %s と併用できません", conflict);
                return false;
            }
            m_StartupSceneId = "title";
        }
#if NORVES_BUILD_DEVELOPMENT
        if (!m_CinematicShowcaseScene.empty())
        {
            if (!m_StartupSceneId.empty() || !m_StartupSceneView.empty())
            {
                LOG_ERROR("--scene・--scene-view は --cinematic-showcase と併用できません");
                return false;
            }
            if (m_SceneCycle.IsEnabled())
            {
                LOG_ERROR("--scene-cycle-smoke は --cinematic-showcase と併用できません");
                return false;
            }
            if (smokeOption)
            {
                LOG_ERROR("%s は --cinematic-showcase と併用できません", smokeOption);
                return false;
            }
            return true;
        }
#endif
        if (smokeOption)
        {
            if (!m_StartupSceneId.empty() || !m_StartupSceneView.empty())
            {
                LOG_ERROR("--scene・--scene-view は %s と併用できません", smokeOption);
                return false;
            }
            if (m_SceneCycle.IsEnabled())
            {
                LOG_ERROR("--scene-cycle-smoke は %s と併用できません", smokeOption);
                return false;
            }
            return true;
        }
        if (m_SceneCycle.IsEnabled() && (!m_StartupSceneId.empty() || !m_StartupSceneView.empty()))
        {
            LOG_ERROR("--scene・--scene-view は --scene-cycle-smoke と併用できません");
            return false;
        }

        // 解決結果のレポート（--scene-report）。ログとは別に、未知の id・視点と欠けた資産を行ごとに残す。
        String sceneReport;

        // ランチャーから始める: --scene=launcher、--scene を省いた起動、--scene-cycle-smoke（ランチャーと行き来する）。
        // --animation-debug と --fur-debug は --scene を省いても既定のシーンへ入る。
        const bool bExplicitLauncher = Scenes::SceneTextEquals(m_StartupSceneId.c_str(), Scenes::kLauncherSceneId);
        const bool bImplicitLauncher = m_StartupSceneId.empty() && !m_bAnimationDebugRequested && !m_bFurDebugRequested;
        m_bLauncherStartup = !m_bGameFlow && (bExplicitLauncher || bImplicitLauncher || m_SceneCycle.IsEnabled());
        const auto ignoreFurDebug = [this](const char* sceneId)
        {
            if (m_bFurDebugRequested)
            {
#if NORVES_BUILD_DEVELOPMENT
                LOG_WARNING("FUR_DEBUG_ARGS_IGNORED scene=%s --fur-debug、--fur-shell-count、--fur-wetness、--coat-shake-at は rendering3dtest だけで使います", sceneId);
                m_CoatShakeAtSeconds = -1.0f;
#endif
                m_bFurDebugRequested = false;
                m_FurDebugShellCount = 0;
                m_FurDebugWetness = -1.0f;
            }
        };
        // タイトルとランチャーでは既定の視点だけを扱い、起動画面をレポートに残す。
        if (m_bGameFlow || m_bLauncherStartup)
        {
            const char* screenId = m_bGameFlow ? m_StartupSceneId.c_str() : Scenes::kLauncherSceneId;
            ignoreFurDebug(screenId);
            if (!m_StartupSceneView.empty())
            {
                LOG_ERROR_F("SCENE_VIEW_UNKNOWN scene=%s view=\"%s\" ランチャーに名前付き視点はありません",
                            Scenes::kLauncherSceneId, m_StartupSceneView.c_str());
                sceneReport += "unknown_view=" + m_StartupSceneView + "\n";
                m_StartupSceneView = {};
            }
            const bool bCaptureViewsValid =
                m_CaptureViewsRequest.empty() || ResolveCaptureViews(nullptr, sceneReport);
            if (!WriteStartupSceneReport(screenId, sceneReport))
            {
                return false;
            }
            if (!bCaptureViewsValid)
            {
                return false;
            }
            LOG_INFO("SCENE_SELECTED id=%s view=default", screenId);
            return true;
        }

        const Scenes::SceneDescriptor *scene = nullptr;
        if (!m_StartupSceneId.empty())
        {
            scene = Scenes::FindScene(m_StartupSceneId.c_str());
            if (scene == nullptr)
            {
                sceneReport += "unknown_scene=" + m_StartupSceneId + "\n";
                LOG_ERROR_F("SCENE_UNKNOWN id=\"%s\" 既定のシーン（%s）で起動します", m_StartupSceneId.c_str(),
                            Scenes::kDefaultSceneId);
                m_StartupSceneView = {};
            }
        }
        if (scene == nullptr)
        {
            scene = Scenes::FindScene(Scenes::kDefaultSceneId);
        }
        if (scene == nullptr)
        {
            LOG_ERROR_F("SCENE_CATALOG_INVALID 既定のシーン（%s）が一覧に無い", Scenes::kDefaultSceneId);
            return false;
        }
        if (m_bFurDebugRequested)
        {
            if (Scenes::SceneTextEquals(scene->Id, Scenes::kRendering3DTestFurDebugScene.Id))
            {
                scene = &Scenes::kRendering3DTestFurDebugScene;
            }
            else
            {
                ignoreFurDebug(scene->Id);
            }
        }
        m_StartupSceneId = String(scene->Id);
        if (m_AssetPreviewArguments.HasAny() && !Scenes::SceneTextEquals(scene->Id, Scenes::kAssetPreviewSceneId))
        {
            LOG_WARNING_F("ASSET_PREVIEW_ARGS_IGNORED scene=%s --asset-preview-* は asset-preview のシーンだけで使います", scene->Id);
        }
#if NORVES_BUILD_DEVELOPMENT
        if ((s_UiGalleryOptions.bScreenSpecified || s_UiGalleryOptions.bScaleSpecified) &&
            !Scenes::SceneTextEquals(scene->Id, Scenes::kUiGallerySceneId))
        {
            LOG_WARNING_F("UI_GALLERY_ARGS_IGNORED scene=%s --ui-screen と --ui-scale は ui-gallery のシーンだけで使います", scene->Id);
        }
#endif

        // 視点の一覧。先頭が既定の視点。撮影スクリプトが -Views を省いたときに、全視点を撮るのに読む。
        {
            String viewList;
            for (std::size_t index = 0; index < scene->ViewCount; ++index)
            {
                if (index > 0)
                {
                    viewList += ",";
                }
                viewList += scene->Views[index].Name;
            }
            sceneReport += "views=" + viewList + "\n";
        }

        // --capture-views の列を決める（先頭を起動時の視点にし、下の --scene-view と同じ確かめを通す）
        const bool bCaptureViewsValid = m_CaptureViewsRequest.empty() || ResolveCaptureViews(scene, sceneReport);

        if (!m_StartupSceneView.empty())
        {
            const Scenes::SceneViewDescriptor *view = Scenes::FindSceneView(*scene, m_StartupSceneView.c_str());
            if (view == nullptr)
            {
                LOG_ERROR_F("SCENE_VIEW_UNKNOWN scene=%s view=\"%s\" シーンの既定の視点で起動します", scene->Id,
                            m_StartupSceneView.c_str());
                sceneReport += "unknown_view=" + m_StartupSceneView + "\n";
                m_StartupSceneView = {};
            }
            else if (view->Kind == Scenes::SceneViewKind::SpringArm)
            {
                if (s_bRendering3DTestHasStartupCamera)
                {
                    LOG_WARNING_F("SCENE_VIEW_OVERRIDDEN scene=%s view=%s --startup-camera の指定を優先します",
                                  scene->Id, view->Name);
                }
                else
                {
                    s_bRendering3DTestHasStartupCamera = true;
                    s_Rendering3DTestStartupCamera[0] = view->Yaw;
                    s_Rendering3DTestStartupCamera[1] = view->Pitch;
                    s_Rendering3DTestStartupCamera[2] = view->ArmLength;
                }
            }
        }

        const bool bWaitForManifest = Scenes::RequiresManifestForAssetCheck();
        if (!bWaitForManifest)
        {
            AppendMissingSceneAssets(*scene, sceneReport);
        }

        if (!WriteStartupSceneReport(scene->Id, sceneReport))
        {
            return false;
        }
        if (!bCaptureViewsValid)
        {
            return false;
        }

        if (bWaitForManifest)
        {
            m_pPendingAssetCheckScene = scene;
            m_PendingSceneReport = std::move(sceneReport);
        }

        LOG_INFO_F("SCENE_SELECTED id=%s view=%s", scene->Id,
                   m_StartupSceneView.empty() ? scene->Views[0].Name : m_StartupSceneView.c_str());
        return true;
    }

    bool GameApplicationHandler::ResolveCaptureViews(const Scenes::SceneDescriptor *pScene, String &sceneReport)
    {
        if (!m_StartupSceneView.empty())
        {
            LOG_ERROR("--capture-views は --scene-view と併用できません（--capture-views の先頭が起動時の視点）");
            return false;
        }

        const char* sceneId = pScene ? pScene->Id : (m_bGameFlow ? m_StartupSceneId.c_str() : Scenes::kLauncherSceneId);
        // 「all」は既定の視点（default）と残りの全視点。それ以外はカンマ区切りの視点の名前
        VariableArray<String> viewNames;
        bool bExpandAll = m_CaptureViewsRequest == String(TEXT("all"));
#if NORVES_BUILD_DEVELOPMENT
        // セッションの名前はそのまま照合する。
        bExpandAll = bExpandAll && m_CaptureSessionPlan.Frames.empty();
#endif
        if (bExpandAll)
        {
            viewNames.push_back(String(TEXT("default")));
            for (std::size_t index = 1; pScene != nullptr && index < pScene->ViewCount; ++index)
            {
                viewNames.push_back(String(pScene->Views[index].Name));
            }
        }
        else
        {
            size_t begin = 0;
            while (begin <= m_CaptureViewsRequest.size())
            {
                size_t end = begin;
                while (end < m_CaptureViewsRequest.size() && m_CaptureViewsRequest[end] != TEXT(','))
                {
                    ++end;
                }
                viewNames.push_back(m_CaptureViewsRequest.substr(begin, end - begin));
                begin = end + 1;
            }
        }

        bool bValid = true;
        for (std::size_t index = 0; index < viewNames.size(); ++index)
        {
            const String &viewName = viewNames[index];
            const bool bKnown = pScene != nullptr ? Scenes::FindSceneView(*pScene, viewName.c_str()) != nullptr
                                                  : viewName == String(TEXT("default"));
            if (viewName.empty() || !bKnown)
            {
                LOG_ERROR_F("SCENE_VIEW_UNKNOWN scene=%s view=\"%s\" --capture-views の視点がシーンにありません",
                            sceneId, viewName.c_str());
                sceneReport += "unknown_view=" + viewName + "\n";
                bValid = false;
            }
            for (std::size_t other = 0; other < index; ++other)
            {
                if (viewNames[other] == viewName)
                {
                    LOG_ERROR_F("--capture-views の視点 %s が重複しています", viewName.c_str());
                    bValid = false;
                }
            }
        }
        if (!bValid)
        {
            return false;
        }

        // 2つ以上の視点は、実行中に視点を置き直せる（GameMode が SceneViewSwitch を受ける）シーンだけで撮れる
        const NorvesLib::Core::GameMode::GameModeId mode = pScene != nullptr ? pScene->Mode : Game::GameModes::Launcher;
        const bool bSwitchable = mode == Game::GameModes::Wasteland || mode == Game::GameModes::NightVillage ||
                                 mode == Game::GameModes::MegaBananas || mode == Game::GameModes::Sandbox ||
                                 mode == Game::GameModes::Grassland ||
                                 mode == Game::GameModes::MegaStress || mode == Game::GameModes::MaterialGallery ||
                                 mode == Game::GameModes::InteriorLight || mode == Game::GameModes::AssetPreview;
        if (viewNames.size() > 1 && !bSwitchable)
        {
            LOG_ERROR_F("CAPTURE_VIEWS_UNSUPPORTED scene=%s 実行中に視点を置き直せないシーンです（視点ごとに起動して撮る）",
                        sceneId);
            sceneReport += "capture_views=unsupported\n";
            return false;
        }

        String viewList;
        for (std::size_t index = 0; index < viewNames.size(); ++index)
        {
            if (index > 0)
            {
                viewList += ",";
            }
            viewList += viewNames[index];
        }
        sceneReport += "capture_views=" + viewList + "\n";
        // 先頭が起動時の視点。default は既定の視点なので、--scene-view を省いた起動と同じにする
        m_StartupSceneView = viewNames[0] == String(TEXT("default")) ? String() : viewNames[0];
        m_CaptureViewNames = viewNames;
        return true;
    }

    NorvesLib::Core::Container::TUniquePtr<NorvesLib::Core::GameMode::IStateMachine>
    GameApplicationHandler::CreateGameModeStateMachine()
    {
        LOG_INFO("GameApplicationHandler::CreateGameModeStateMachine()");

        // 3Dレンダリングテスト用のステートマシンを作成
        using namespace Game::GameModes;

        auto stateMachine = MakeUnique<GameModeStateMachine>();
        namespace Cinematic = NorvesLib::Modules::Cinematic;

        NorvesLib::Modules::Cinematic::CutsceneGameModeConfig cutsceneConfig;
        cutsceneConfig.CreateHost.Bind([bridge = &m_CutsceneBridge](GameModeContext& ctx)
        {
            return MakeUnique<Game::Cutscene::GameCutsceneHost>(*bridge, ctx);
        });
        cutsceneConfig.LoadTimeline.Bind(&Game::Cutscene::LoadGameCutsceneTimeline);
        Game::Cutscene::RegisterGameCutsceneNames();
        cutsceneConfig.InputContext = Game::InputActions::CutsceneContext;
        // スキップでも通常の終わりと同じブレンドでゲームカメラへ戻す。
        cutsceneConfig.PlayerSettings.SkipBlendOut = cutsceneConfig.PlayerSettings.EndBlendOut;
#if NORVES_BUILD_DEVELOPMENT
        if (m_CutsceneBridge.GetSequenceDriver().IsEnabled())
        {
            // 連番の書き出し中はスキップ・一時停止の入力と外部スキップを結ばない。一時停止すると決めた時間刻みで描画できないため。
            // --cinematic-showcase-skip-at との併用は起動引数の確認時に拒否する。
            cutsceneConfig.DrivePlayer.Bind(
                [bridge = &m_CutsceneBridge](NorvesLib::Modules::Cinematic::CutscenePlayer& player, float deltaTime)
                {
                    bridge->GetSequenceDriver().DrivePlayer(player, deltaTime);
                });
        }
        else
#endif
        {
            cutsceneConfig.SkipAction = Game::InputActions::CutsceneSkip;
            if (!m_bGameFlow)
            {
                cutsceneConfig.PauseAction = Game::InputActions::CutscenePause;
            }
            cutsceneConfig.ExternalSkip.Bind([bridge = &m_CutsceneBridge](double elapsed)
            {
                return bridge->ShouldSkip(elapsed);
            });
        }
        // 下のモードの環境設定を保つため、環境の包みは通さず、場所の基盤だけを共通の包みで置く。
        const auto registerCutsceneMode = [this, &stateMachine](GameModeId id, GameModeRegistry::Creator creator)
        {
            if (!creator)
            {
                LOG_ERROR("カットシーンのモードを登録できませんでした id=%s", id.ToString().c_str());
                return;
            }
            creator = FastTravel::WrapGameModeCreatorWithObserver(
                {.OnEntered = {&m_FastTravel, &FastTravel::FastTravelRuntime::BeginCutscene},
                 .OnLeaving = {&m_FastTravel, &FastTravel::FastTravelRuntime::EndCutscene}},
                std::move(creator));
            if (!s_bPostProcessProfileArgument)
            {
                creator = Cinematic::WrapGameModeCreatorWithPostProcessLocation(id, std::move(creator));
            }
            stateMachine->Registry().Register(id, std::move(creator));
        };
        registerCutsceneMode(CutsceneMode, Cinematic::MakeCutsceneGameModeCreator(CutsceneMode, cutsceneConfig));
        registerCutsceneMode(CutsceneVideo, MakeCutsceneVideoModeCreator(cutsceneConfig));

        const auto registerMode = [this, &stateMachine](GameModeId id, GameModeRegistry::Creator creator)
        {
            if (id != Launcher)
            {
                creator = FastTravel::WrapGameModeCreatorWithObserver(
                    {.OnEntered = {this, &GameApplicationHandler::BeginFastTravelScene},
                     .OnLeaving = {&m_FastTravel, &FastTravel::FastTravelRuntime::EndScene}},
                    std::move(creator));
#if NORVES_BUILD_DEVELOPMENT
                // 地図の確認はランチャー以外のモードへの入場に成功してから数え、入場に失敗したら失敗で終える。
                creator = Game::UI::Map::WrapGameModeCreatorWithMapSceneEntry(m_MapRuntime, std::move(creator));
#endif
            }
            if (HasEnvironmentArguments())
            {
                creator = [id, inner = std::move(creator)](const GameModeParams& params)
                {
                    PrepareEnvironmentForGameMode(id);
                    return inner(params);
                };
            }
#if defined(NORVES_GAME_AUDIO)
            creator = NorvesLib::Modules::Audio::WrapGameModeCreatorWithAudioOwner(id, std::move(creator));
#endif
            // 場所の基盤はモードに入るときに置き、離れるときに外す。
            // 撮影用の起動引数で基盤を指定したときはモードを包まない。
            if (!s_bPostProcessProfileArgument)
            {
                creator = Cinematic::WrapGameModeCreatorWithPostProcessLocation(id, std::move(creator));
            }
            creator = [this, region = UI::Map::ResolveMapRegionForGameMode(id), inner = std::move(creator)](
                          const GameModeParams& params)
            {
                auto mode = inner(params);
                if (mode)
                {
                    // 予約済みのミニマップ描画がテクスチャを使い終えるまで、地図の交換は次の OnUpdate に延ばす。
                    m_SceneMapRegion = region;
                }
                return mode;
            };
            stateMachine->Registry().Register(id, std::move(creator));
        };
        const bool bUseCookedModel = m_bRendering3DTestUseCookedModel;
        const bool bPhysicsSmoke = s_bRendering3DTestPhysicsSmoke;
        const bool bSkyOccluderDemo = s_bSkyOccluderDemo;
        const TSharedPtr<M9WorldAcceptanceConfig> m9WorldAcceptance = m_M9WorldAcceptance;
        const Container::TWeakPtr<CameraLateUpdateSlot> lateCameraSlot = m_CameraLateUpdateSlot;
        registerMode(AINavSmoke, [](const GameModeParams&) -> Container::TUniquePtr<IGameMode> {
            return MakeUnique<AINavSmokeMode>();
        });
        registerMode(AIPerceptionSmoke, [](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
        {
            return MakeUnique<AIPerceptionSmokeMode>();
        });
        registerMode(AIFollowSmoke, [](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
        {
            return MakeUnique<AIFollowSmokeMode>();
        });
        registerMode(AIScentSmoke,
            [capturePath = m_AIScentCapturePath, fogDensity = m_AIScentFogDensity](const GameModeParams&) -> Container::TUniquePtr<IGameMode> {
                auto mode = MakeUnique<AIScentSmokeMode>();
                mode->GetData().CapturePath = capturePath;
                mode->GetData().FogDensity = fogDensity;
                return mode;
            });
#if NORVES_BUILD_DEVELOPMENT
        if (m_bCinematicShowcaseSkipAtSet)
        {
            m_CutsceneBridge.SetSkipAtSeconds(m_CinematicShowcaseSkipAtSeconds);
        }
        registerMode(
            CinematicShowcase,
            [bridge = &m_CutsceneBridge, sceneName = m_CinematicShowcaseScene,
             editPath = m_CutsceneEditPath, videoId = s_CinematicVideoId](const GameModeParams&)
            {
                return MakeUnique<CinematicShowcaseMode>(*bridge, sceneName, editPath, videoId);
            });
#endif
        registerMode(
            Rendering3DTest,
            [this, bUseCookedModel, bPhysicsSmoke, bSkyOccluderDemo, m9WorldAcceptance,
             lateCameraSlot](const GameModeParams &params) -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<Rendering3DTestMode>();
                mode->GetData().m_LateCameraSlot = lateCameraSlot;
                // カメラの台本（--camera-script。開発ビルドだけ）は軌道カメラへ流す
                mode->GetData().m_CameraScriptPath = m_CameraScriptPath;
#if NORVES_BUILD_DEVELOPMENT
                mode->GetData().m_GpuParticleStressCount = m_GpuParticleStressCount;
#endif
                mode->GetData().m_pScriptCapture = &m_CameraScriptCapture;
                mode->GetData().m_ModelPath = params.ModelPath;
                mode->GetData().m_bUseCookedModel = bUseCookedModel;
                mode->GetData().m_BoardSmokeCount = s_Rendering3DTestBoardSmokeCount;
                mode->GetData().m_BillboardSmokeCount = s_Rendering3DTestBillboardSmokeCount;
                mode->GetData().m_ImpostorSmokeCount = s_Rendering3DTestImpostorSmokeCount;
                mode->GetData().m_InstancedMeshCount = s_Rendering3DTestInstancedMeshCount;
                mode->GetData().m_bLayerCompositeSmoke = s_bRendering3DTestLayerCompositeSmoke;
                mode->GetData().m_bPhysicsSmoke = bPhysicsSmoke;
                mode->GetData().m_bSkyOccluderDemo = bSkyOccluderDemo;
                mode->GetData().m_bHasStartupCamera = s_bRendering3DTestHasStartupCamera;
                mode->GetData().m_StartupCameraYaw = s_Rendering3DTestStartupCamera[0];
                mode->GetData().m_StartupCameraPitch = s_Rendering3DTestStartupCamera[1];
                mode->GetData().m_StartupCameraArmLength = s_Rendering3DTestStartupCamera[2];
                mode->GetData().m_bHasStartupSunElevation = s_bRendering3DTestHasSunElevation;
                mode->GetData().m_StartupSunElevation = s_Rendering3DTestSunElevation;
                mode->GetData().m_bHasStartupSunAzimuth = s_bRendering3DTestHasSunAzimuth;
                mode->GetData().m_StartupSunAzimuth = s_Rendering3DTestSunAzimuth;
                mode->GetData().m_bHasStartupExposureEV100 = s_bRendering3DTestHasExposureEV100;
                mode->GetData().m_StartupExposureEV100 = s_Rendering3DTestExposureEV100;
                mode->GetData().m_bHasStartupHeightFogDensity = s_bRendering3DTestHasHeightFogDensity;
                mode->GetData().m_StartupHeightFogDensity = s_Rendering3DTestHeightFogDensity;
                mode->GetData().m_bHasStartupHeightFogFalloff = s_bRendering3DTestHasHeightFogFalloff;
                mode->GetData().m_StartupHeightFogFalloff = s_Rendering3DTestHeightFogFalloff;
                mode->GetData().m_OrbitDegreesPerSecond = s_Rendering3DTestOrbitDegreesPerSecond;
                mode->GetData().m_StartupCameraShutterAngleDegrees = s_Rendering3DTestCameraShutterAngleDegrees;
                mode->GetData().m_StartupRenderScale = s_Rendering3DTestRenderScale;
                mode->GetData().m_bDebugDrawTestLines = s_bRendering3DTestDebugDrawTestLines;
                mode->GetData().m_bStartupSkinnedProbe = s_bRendering3DTestSkinnedProbe ||
                    s_Rendering3DTestSkinnedProbeMaterialCount == 2u;
                mode->GetData().m_StartupSkinnedProbeMaterialCount = s_Rendering3DTestSkinnedProbeMaterialCount;
                mode->GetData().m_bAnimationDebug = m_bAnimationDebugRequested;
                mode->GetData().m_bFurDebug = m_bFurDebugRequested;
                mode->GetData().m_FurDebugShellCount = m_FurDebugShellCount;
                mode->GetData().m_FurDebugWetness = m_FurDebugWetness;
#if NORVES_BUILD_DEVELOPMENT
                mode->GetData().m_CoatShakeAtSeconds = m_CoatShakeAtSeconds;
#endif
                mode->GetData().m_bAnimationDebugPoseModifiersOff = m_bPoseModifiersOffRequested;
#if defined(NORVES_ENABLE_IMGUI)
                mode->GetData().m_bDebugImGui = m_bImGuiRequested;
                mode->GetData().m_bFurMaterialEdit = s_bRendering3DTestExplicitImGui;
#endif
                mode->GetData().m_bStartupScanProps = s_bRendering3DTestScanProps;
                mode->GetData().m_StressMegaInstanceCount = s_Rendering3DTestStressMegaInstances;
                if (s_Rendering3DTestStressGeometryCount > 0u)
                {
                    mode->GetData().m_bStressGeometry = true;
                    mode->GetData().m_StressMegaInstanceCount = s_Rendering3DTestStressGeometryCount;
                    mode->GetData().m_StressGroundMegaInstanceCount = s_Rendering3DTestStressMegaInstances;
                }
                mode->GetData().m_bStartupTemporalAA = s_bRendering3DTestTemporalAA;
                mode->GetData().m_bStartupNight = s_bRendering3DTestNight;
                mode->GetData().m_StartupDebugViewMode = s_Rendering3DTestDebugViewMode;
                mode->GetData().m_bVirtualTexture = s_bRendering3DTestVirtualTexture;
                // --no-cooked-textures はクック済みを使わない指定なので、岩・小屋も glTF の経路で読む。
                mode->GetData().m_bStartupModelsFromGltf = s_bRendering3DTestModelSourceGltf || m_bNoCookedTextures;
                mode->GetData().m_bBigSphereFromRuntime = s_bRendering3DTestBigSphereRuntime || m_bNoCookedTextures;
                mode->GetData().m_GetAssetSystem = [this]()
                {
                    return GetAssetSystemSnapshot();
                };
                mode->GetData().m_bStressTextures = s_bRendering3DTestStressTextures;
                mode->GetData().m_M9WorldAcceptance = m9WorldAcceptance;
                mode->GetData().m_IsTextureCooked = [this](const String &logicalPath)
                {
                    return IsTextureCooked(logicalPath);
                };
                return mode;
            });
        // ランチャーがシーンへ渡す引数（Rendering3DTest の岩のパスなど）。シーンから戻ってきたときも同じ値を渡す。
        GameModeParams params;
        params.ModelPath = m_Rendering3DTestModelPath.empty()
                               ? String(kDefaultRendering3DTestModelPath)
                               : m_Rendering3DTestModelPath;

        if (m_bGameFlow)
        {
            Session::LoadGameFlowConfig(
                NorvesLib::Core::GEngine.GetRuntimePaths().ResolveContentPath("Assets/Config/game_flow.json"), m_GameFlowConfig);
            m_GameSession.SetCurrentSlot(m_GameFlowConfig.SaveSlot);
            m_GameSession.SetEndingStateKey(m_GameFlowConfig.EndingStateKey);
            const auto* scene = Scenes::FindScene(m_GameFlowConfig.InGameScene.c_str());
            const auto sceneMode = scene ? scene->Mode : Rendering3DTest;

            // InGame が生成するシーンには既に環境・音・ポスト処理が付くため、フローのモードは直接登録する。
            auto* registry = &stateMachine->Registry();
            registry->Register(Title, [this](const GameModeParams&)
            {
                return MakeUnique<TitleMode>(m_GameSession, &m_PauseMenu, FlowMenuServices{&m_InputSettings});
            });
            registry->Register(InGame, [this, registry, sceneMode, params](const GameModeParams&)
            {
                // 保存した発見の印と敵の ID をそろえるため、毎回 1 から振り直す。
                m_MapRuntime.ResetEnemyMarkerIds();
                RestoreLoadedProgress();
                return MakeUnique<InGameMode>(m_GameSession, *registry, sceneMode, params, &m_PauseMenu);
            });
            registry->Register(GameModes::PauseMenu, [this](const GameModeParams&)
            {
                constexpr bool bShowLauncherItem = NORVES_BUILD_DEVELOPMENT != 0;
                return MakeUnique<PauseMenuMode>(m_GameSession, bShowLauncherItem, FlowMenuServices{&m_InputSettings});
            });
            registry->Register(ConfirmQuit, [this](const GameModeParams&)
            {
                return MakeUnique<ConfirmQuitMode>(m_GameSession);
            });
            registry->Register(Ending, [this](const GameModeParams&)
            {
                return MakeUnique<EndingMode>(m_GameSession, &m_PauseMenu);
            });
        }

        registerMode(
            Launcher,
            [params, pauseMenu = &m_PauseMenu](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<LauncherMode>();
                mode->GetData().m_SceneParams = params;
                mode->GetData().m_pPauseMenu = pauseMenu;
                return mode;
            });
        registerMode(
            MemoryAgingTest,
            [](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                return MakeUnique<MemoryAgingTestMode>();
            });
        // バナナのシーン。本数・視点・台本は起動引数から渡す。
        registerMode(
            MegaBananas,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
#if NORVES_BUILD_DEVELOPMENT
             captureTime = m_CameraPathCaptureTime, pathCapture = &m_CameraPathCapture,
#endif
             bPathPlay = m_bCameraPathPlay, bananaCount = m_BananaCount, bShowInfo = m_bOpenSceneInfo,
             pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<MegaBananasMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
#if NORVES_BUILD_DEVELOPMENT
                mode->GetData().m_CameraPathCaptureTime = captureTime;
                mode->GetData().m_pCameraPathCapture = pathCapture;
#endif
                mode->GetData().m_BananaCount = bananaCount;
                mode->GetData().m_bShowInfoAtStart = bShowInfo;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                return mode;
            });
        // 荒野のシーン。視点・台本は起動引数から渡す。
        registerMode(
            Wasteland,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             scriptCapture = &m_CameraScriptCapture,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<WastelandMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_pScriptCapture = scriptCapture;
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                // 共通の照明と灰色の板（起動引数。--common-light-case だけでは点けない）
                mode->GetData().m_CommonLight.Opts = s_WastelandCommonLight;
                mode->GetData().m_HideMask = s_WastelandHideMask;
                mode->GetData().m_bFinestLod = s_bWastelandFinestLod;
                mode->GetData().m_bCliffDetailOff = s_bWastelandCliffDetailOff;
                mode->GetData().m_bTalusLimitOff = s_bWastelandTalusLimitOff;
                mode->GetData().m_TerrainExportDir = s_WastelandExportTerrainDir;
                mode->GetData().m_PlacementExportPath = s_WastelandExportPlacementPath;
                mode->GetData().m_CaptureDirectory = s_WastelandCaptureDir;
                mode->GetData().m_AntiAliasing = s_WastelandAntiAliasing;
                mode->GetData().m_RenderScale = s_WastelandRenderScale;
                mode->GetData().m_bRTGINonCasterOcclusion = s_bWastelandRTGINonCasterOcclusion;
                if (!s_WastelandCommonLight.bEnabled && s_WastelandCommonLight.bGrayPlate)
                {
                    LOG_WARNING("--wasteland-gray-plate は --wasteland-common-light と一緒に使います（板は置き、照明は既定のまま）");
                }
                return mode;
            });
        // 夜の集落のシーン。荒野のモードの型で、夜の集落として組む。視点・台本は起動引数から渡す（荒野の比較用の引数は渡さない）
        registerMode(
            NightVillage,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             scriptCapture = &m_CameraScriptCapture,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<WastelandMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_bNightVillage = true;
                mode->GetData().m_pScriptCapture = scriptCapture;
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                return mode;
            });
        // 材質ギャラリー。視点・台本は起動引数から渡す。テクスチャが焼いてあるかは AssetSystem で確かめる
        registerMode(
            MaterialGallery,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<MaterialGalleryMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                return mode;
            });
        // 室内の光。視点・台本は起動引数から渡す。テクスチャと家具のメッシュが焼いてあるかは AssetSystem で確かめる
        registerMode(
            InteriorLight,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<InteriorLightMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                return mode;
            });
#if NORVES_BUILD_DEVELOPMENT
        // 確認用の sandbox は開発ビルドだけ（ランチャーのカードも同じ）。視点と台本は起動引数から渡す。
        registerMode(
            Sandbox,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             skinnedCrowdCount = m_SkinnedCrowdCount, parallelPose = m_ParallelPose,
             parallelPoseMinCount = m_ParallelPoseMinCount, parallelPoseGrain = m_ParallelPoseGrain,
             loadScenePaths = s_LoadScenePaths]
            (const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<SandboxMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_SkinnedCrowdCount = skinnedCrowdCount;
                mode->GetData().m_LoadScenePaths = loadScenePaths;
                mode->GetData().m_ParallelPose = parallelPose;
                mode->GetData().m_ParallelPoseMinCount = parallelPoseMinCount;
                mode->GetData().m_ParallelPoseGrain = parallelPoseGrain;
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                return mode;
            });
        // 草原地形の grassland は開発ビルドだけ（ランチャーのカードも同じ）。視点と台本は起動引数から渡す。
        registerMode(
            Grassland,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu,
             scatterStressCount = m_GrasslandScatterStressCount, bForestPlacement = m_bGrasslandForest,
             bStreaming = m_bGrasslandStreaming,
             bSnapTest = m_bStreamingSnapTest, snapTestX = m_StreamingSnapTestX, snapTestZ = m_StreamingSnapTestZ,
             bWither = m_bGrasslandWither, witherX = m_GrasslandWitherX, witherZ = m_GrasslandWitherZ,
             witherRadius = m_GrasslandWitherRadius, bWitherRoundtrip = m_bGrasslandWitherRoundtrip,
             viewSwitch = &m_SceneViewSwitch](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<GrasslandMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ScatterStressCount = scatterStressCount;
                mode->GetData().m_bForestPlacement = bForestPlacement;
                mode->GetData().m_bStreaming = bStreaming || bSnapTest;
                mode->GetData().m_bStreamingSnapTest = bSnapTest;
                mode->GetData().m_StreamingSnapTestX = snapTestX;
                mode->GetData().m_StreamingSnapTestZ = snapTestZ;
                mode->GetData().m_bGrasslandWither = bWither;
                mode->GetData().m_GrasslandWitherX = witherX;
                mode->GetData().m_GrasslandWitherZ = witherZ;
                mode->GetData().m_GrasslandWitherRadius = witherRadius;
                mode->GetData().m_bGrasslandWitherRoundtrip = bWitherRoundtrip;
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                return mode;
            });
        // 負荷シーン mega-stress も開発ビルドだけ。Entity の数・視点・台本は起動引数から渡す。
        // バナナは --banana-count を指定したときだけ同時に置く（混在の負荷）。
        registerMode(
            MegaStress,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime,
             bPathPlay = m_bCameraPathPlay, bananaCount = m_bBananaCountSet ? m_BananaCount : 0u,
             entityCount = m_StressEntityCount, movingPercent = m_StressMovingPercent,
             movingStartTime = m_StressMovingStartTime, streamCell = m_StressStreamCellMeters,
             streamPeriod = m_StressStreamPeriod, streamMaxCycles = m_SceneCycle.IsEnabled() ? Game::GameModes::kSmokeStreamCycles : 0u,
             batchCells = m_bStressBatchCells,
             pauseMenu = &m_PauseMenu, viewSwitch = &m_SceneViewSwitch,
             getAssetSystem = [this]() { return GetAssetSystemSnapshot(); }](const GameModeParams&)
                -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<MegaStressMode>();
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_EntityCount = entityCount;
                mode->GetData().m_BananaCount = bananaCount;
                mode->GetData().m_MovingPercent = movingPercent;
                mode->GetData().m_MovingStartTime = movingStartTime;
                mode->GetData().m_StreamCellMeters = streamCell;
                mode->GetData().m_StreamPeriod = streamPeriod;
                mode->GetData().m_StreamMaxCycles = streamMaxCycles;
                mode->GetData().m_bBatchCells = batchCells;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_GetAssetSystem = getAssetSystem;
                return mode;
            });
        // 資産の確認用シーン asset-preview も開発ビルドだけ。資産・クリップ・時刻・視点・台本は起動引数から渡す。
        const Container::TWeakPtr<CameraLateUpdateSlot> preRenderSlot = m_PreRenderSlot;
        registerMode(
            AssetPreview,
            [mapCapture = &m_MapCapture, viewName = m_StartupSceneView, scriptPath = m_CameraScriptPath,
             pathTime = m_CameraPathTime, bPathPlay = m_bCameraPathPlay, pauseMenu = &m_PauseMenu,
             viewSwitch = &m_SceneViewSwitch, arguments = m_AssetPreviewArguments, reportPath = m_SceneReportPath,
#if defined(NORVES_ENABLE_IMGUI)
             bDebugImGui = m_bImGuiRequested, bOwnsCanvas = m_bAssetPreviewCanvas,
#endif
             lateCameraSlot, preRenderSlot,
             getSkeletalRuntime = [this]() -> SkeletalAssetRuntime*
             {
                 if (!m_AssetSystemSnapshot || !NorvesLib::Core::Engine::GEngine)
                 {
                     return nullptr;
                 }
                 auto& session = NorvesLib::Core::GEngine.GetSkeletalAssetSession();
                 const auto bound = session.BindSnapshot(m_AssetSystemSnapshot);
                 if (bound != SkeletalRuntimeStatus::Success && bound != SkeletalRuntimeStatus::Unchanged)
                 {
                     LOG_WARNING_F("ASSET_PREVIEW_SKELETAL_BIND_FAILED status=%u", static_cast<uint32_t>(bound));
                     return nullptr;
                 }
                 return session.GetRuntime();
             }](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                auto mode = MakeUnique<AssetPreviewMode>();
#if defined(NORVES_ENABLE_IMGUI)
                mode->GetData().m_bDebugImGui = bDebugImGui;
                mode->GetData().m_bOwnsCanvas = bOwnsCanvas;
#endif
                mode->GetData().m_Rig.SetMapCapture(mapCapture);
                mode->GetData().m_ViewName = viewName;
                mode->GetData().m_CameraScriptPath = scriptPath;
                mode->GetData().m_CameraPathTime = pathTime;
                mode->GetData().m_bCameraPathPlay = bPathPlay;
                mode->GetData().m_pPauseMenu = pauseMenu;
                mode->GetData().m_pViewSwitch = viewSwitch;
                mode->GetData().m_Arguments = arguments;
                mode->GetData().m_SceneReportPath = reportPath;
                mode->GetData().m_LateCameraSlot = lateCameraSlot;
                mode->GetData().m_PreRenderSlot = preRenderSlot;
                mode->GetData().m_GetSkeletalRuntime = getSkeletalRuntime;
                return mode;
            });
        registerMode(
            Scenes::kUiGalleryModeId,
            [this](const GameModeParams&) -> Container::TUniquePtr<IGameMode>
            {
                const Scenes::UiGalleryServices services{
                    &m_InputSettings, &m_GameSession,
                    m_SaveDirectoryOverride.empty()
                        ? NorvesLib::Core::GEngine.GetRuntimePaths().GetUserDataDirectory()
                        : Platform::GetUserDataDirectoryUnder(m_SaveDirectoryOverride, "Game")};
                return MakeUnique<Scenes::UiGalleryMode>(s_UiGalleryOptions, services);
            });
#endif

        // --game-flow はタイトルから始める。ほかの起動では専用の引数かシーンの指定に従う。
        const Scenes::SceneDescriptor *startupScene = Scenes::FindScene(m_StartupSceneId.c_str());
        NorvesLib::Core::GameMode::GameModeId startMode = Rendering3DTest;
        if (m_bGameFlow)
        {
            startMode = Title;
        }
        else if (m_bAINavSmoke)
        {
            startMode = AINavSmoke;
        }
        else if (m_bAIPerceptionSmoke)
        {
            startMode = AIPerceptionSmoke;
        }
        else if (m_bAIFollowSmoke)
        {
            startMode = AIFollowSmoke;
        }
        else if (m_bAIScentSmoke)
        {
            startMode = AIScentSmoke;
        }
#if NORVES_BUILD_DEVELOPMENT
        else if (!m_CinematicShowcaseScene.empty())
        {
            startMode = CinematicShowcase;
        }
#endif
        else if (m_SceneCycle.IsEnabled())
        {
            // 周回の検査は、ランチャーから始める（シーンへは検査が RequestChange で入る）
            startMode = Launcher;
            m_SceneCycle.SetModeParams(params);
        }
        else if (m_bLauncherStartup)
        {
            startMode = Launcher;
        }
        else if (startupScene != nullptr)
        {
            startMode = startupScene->Mode;
        }
        stateMachine->Start(startMode, params);
        m_pGameModeStateMachine = stateMachine.get();

        if (m_bGameFlow)
        {
            LOG_INFO("GAME_FLOW start=title scene=%s", m_GameFlowConfig.InGameScene.c_str());
        }
        else if (m_bAINavSmoke)
        {
            LOG_INFO("AI のナビゲーション場面を開始します");
        }
        else if (m_bAIPerceptionSmoke)
        {
            LOG_INFO("AI の知覚の場面を開始します");
        }
        else if (m_bAIFollowSmoke)
        {
            LOG_INFO("AI の追従の場面を開始します");
        }
        else if (m_bAIScentSmoke)
        {
            LOG_INFO("AI の嗅覚を確かめる場面を開始します");
        }
#if NORVES_BUILD_DEVELOPMENT
        else if (!m_CinematicShowcaseScene.empty())
        {
            if (!m_CutsceneEditPath.empty())
            {
                LOG_INFO_F("カットシーンの編集の道具を場面 %s で開きます(%s)",
                           m_CinematicShowcaseScene.c_str(), m_CutsceneEditPath.c_str());
            }
            else if (m_bCinematicShowcaseSkipAtSet)
            {
                LOG_INFO_F("カットシーンの確かめのモードを場面 %s で開始します（スキップ: %g 秒）",
                           m_CinematicShowcaseScene.c_str(), m_CinematicShowcaseSkipAtSeconds);
            }
            else
            {
                LOG_INFO_F("カットシーンの確かめのモードを場面 %s で開始します", m_CinematicShowcaseScene.c_str());
            }
        }
#endif
        else if (m_SceneCycle.IsEnabled())
        {
            LOG_INFO_F("シーンの周回の検査を開始します（周回数 %u）", m_SceneCycle.GetCycleCount());
        }
        else if (m_bLauncherStartup)
        {
            LOG_INFO("ランチャーから開始します");
        }
        else if (startMode == Rendering3DTest)
        {
            LOG_INFO("3Dレンダリングテストモードを開始します");
        }
        else
        {
            LOG_INFO_F("シーン %s を開始します", m_StartupSceneId.c_str());
        }

        return stateMachine;
    }

} // namespace Game
