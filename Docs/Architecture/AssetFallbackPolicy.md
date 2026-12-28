# Asset Fallback Policy

配布の構成ではテクスチャ（`texture`）、モデル（`model`）、音声クリップ（`audio`）をクック済みのデータだけで読みます。
クックとは、画像やモデルなどを実行時に使う形式にあらかじめ変換することです。同じ資産から用途別に作ったデータをバリアントと呼びます。マニフェスト（`manifest.json`）には、資産の名前（論理パス）、種別、バリアントの組ごとに、どのパッケージのどの項目を読むかを記録します。
UI の画像や設定ファイルなど、これらの種別を通さずに読むファイルもあります。配布時には下の「種別と用途ごとの配置」に従って、元のファイルも同梱してください。

## Manifest Schema

The manifest is a JSON object:

```json
{
  "version": 1,
  "assets": [
    {
      "logical_path": "Textures/Silver.png",
      "kind": "texture",
      "source_hash": "0123456789abcdef",
      "variant": "default",
      "format": "nvtex.v0.rgba8.srgb",
      "cooked_package": "Cooked/Textures.nvpkg",
      "entry_name": "Textures/Silver.nvtex",
      "entry_type": "Tex0",
      "cooked_hash": "fedcba9876543210",
      "cooked_version": 0
    }
  ]
}
```

`version` must be the integer value `1`. Non-integral values such as `1.5`, strings, and other numeric versions are rejected. `assets` must be an array of flat records. Duplicate records with the same normalized `(logical_path, kind, variant)` are rejected.

## Fields

`kind` には `texture`、`model`、`raw`、`audio`、`skeleton`、`animation`、`world`、`material`、`collision`、`video` のいずれかを指定できます。これら以外の種類は manifest の解析時に拒否されます。

`source_hash` and `cooked_hash` are FNV-1a64 values encoded as exactly 16 lowercase hex characters. Uppercase hex and non-hex characters are rejected.

`entry_type` is a FourCC string. It must contain exactly 4 ASCII bytes. Literal spaces are allowed, for example `Raw `. It is converted using `MakeAssetPackageFourCC(s[0], s[1], s[2], s[3])`.

Manifest strings must be ASCII without control bytes. Decoded control characters below `0x20` and `0x7f` are rejected, including values introduced through JSON escape sequences.

`logical_path`, `cooked_package`, and `entry_name` are relative logical paths. Empty paths, absolute paths, UNC paths, drive-relative paths, and paths that escape through `..` are rejected. Separators are normalized before duplicate checks.

`format` はデータの形式を示す文字列です。空にはできません。

## 読み込みモードの決まり方

`ApplicationProcessor::Initialize` が起動時に `TryParseAssetFallbackOption` で引数を確認し、資産の読み込みが始まる前に設定を `GEngine` のメンバ `NorvesEngine::m_AssetFallbackPolicy` に保存します。
`AssetSystem::ResolveAsset` と `TextureAssetResolver`（通常の読み込みと事前準備）は、要求ごとに `SelectAssetFallbackMode` で適用するモードを決めます。

- 配布の構成（`NORVES_DISTRIBUTION_BUILD=ON`）では、対象の3種別は `CookedOnly` に固定します。正しい起動引数を渡しても警告を出して無視します。
- 開発の構成（同じ設定が `OFF` の Debug、RelWithDebInfo、通常の `build` の Release）では、引数を省くと要求ごとの指定が有効です。`ResolveAsset` の既定は `FailOnCookedFailure` です。Game はマニフェストを設定したとき、元ファイルのルートも指定されていればテクスチャに `DebugAllowLooseFallback` を指定します。
- 開発の構成で引数を指定すると、対象の3種別には最後に指定したモードを適用します。ただし、要求で明示した `CookedOnly` は維持します。
- どちらの構成でも `--asset-fallback` だけの指定、空の値、下表にない値は起動エラー（`invalid_asset_fallback_argument`）です。値の検査は配布の構成で引数を無視する前に行います。

| 起動引数 | モード | 元ファイルを試す条件 |
|---|---|---|
| `--asset-fallback=cooked-only` | `CookedOnly` | 試しません。登録がなくても失敗します。 |
| `--asset-fallback=fail-on-cooked-failure` | `FailOnCookedFailure` | マニフェストが未読か、要求したバリアントの登録がないときに試します。 |
| `--asset-fallback=debug-allow-loose` | `DebugAllowLooseFallback` | 上記に加え、登録済みの項目を開けないときにも試します。 |

## モード別の結果

表の「/」の左は `AssetSystem::ResolveAsset` の結果（`AssetResolveStatus`）、右はテクスチャの事前準備の結果（`PreparedTextureAssetStatus`）です。
「元を読む」は元ファイルを開き、成功なら `SuccessLoose`、失敗なら `LooseReadFailed` を返すという意味です。事前準備は代用できるかを呼び出し元に知らせるだけで、元画像を開きません。

| 状況 | `FailOnCookedFailure` | `DebugAllowLooseFallback` | `CookedOnly` |
|---|---|---|---|
| クック済みの読み込みに成功 | `SuccessCooked` / `CookedReady` | `SuccessCooked` / `CookedReady` | `SuccessCooked` / `CookedReady` |
| マニフェストが未読 | 元を読む / `ManifestMissingLooseFallback` | 元を読む / `ManifestMissingLooseFallback` | `InvalidManifest` / `ManifestInvalid` |
| マニフェストの解析・検証に失敗 | `InvalidManifest` / `ManifestInvalid` | `InvalidManifest` / `ManifestInvalid` | `InvalidManifest` / `ManifestInvalid` |
| 論理パス・種別・バリアントの組が未登録 | 元を読む / `VariantMissingLooseFallback` | 元を読む / `VariantMissingLooseFallback` | `CookedEntryMissing` / `CookedEntryMissing` |
| 登録済みの項目を開けない | 両方とも下記の失敗状態 | 元を読む / `DebugLooseFallback` | 両方とも下記の失敗状態 |
| 項目を開けたが `nvtex` の解析に失敗 | `SuccessCooked` / `CookedTextureParseFailed` | `SuccessCooked` / `DebugLooseFallback` | `SuccessCooked` / `CookedTextureParseFailed` |
| 絶対パスを指定 | `InvalidRequest` / `AbsolutePathUnsupported` | `InvalidRequest` / `AbsolutePathUnsupported` | `InvalidRequest` / `AbsolutePathUnsupported` |
| 絶対パスなどを従来のテクスチャ読み込みに直接渡す | 元画像を開く | 元画像を開く | 開かずに失敗 |
| `GLTFAnalyzer` でモデルを読む | glTF を直接読める | glTF を直接読める | 直接読み込みは失敗。非同期の要求は `GLTFAnalyzer` が管理し、ワーカーがクック済みのモデルだけを読む |

登録済みの項目を開けない場合の状態名は両方に共通です。パッケージを読めなければ `CookedPackageReadFailed`、解析できなければ `CookedPackageParseFailed`、項目がなければ `CookedEntryMissing`、ハッシュが一致しなければ `CookedEntryHashMismatch` です。
`DebugAllowLooseFallback` でこの失敗から元ファイルに切り替えると、`ResolveAsset` は読み込み元を `AssetResolveSource::DebugLooseFallback` とし、ログ用に失敗の種類、論理パス、パッケージ、項目名、理由を残します（`RequiresExplicitLog()`）。未読・未登録時の読み込み元は `Loose` です。

表の「未読」と「解析・検証に失敗」の違いは、要求を受けた時点で `AssetSystem` がマニフェストのエラーを保持しているかどうかです。
Game の起動時に `ReloadConfiguredAssetManifest` が失敗した場合、元ファイルのルートが設定されていれば `GameApplicationHandler` はマニフェスト未読の `AssetSystem` に切り替えます。この場合は「未読」の行が適用され、`CookedOnly` では読み込みに失敗します。元ファイルのルートがない場合は終了を要求します。

## `CookedOnly` の対象と対象外

- **対象**　`AssetKind` が `texture`、`model`、`audio` の資産はクック済みのデータだけを読みます。`Assets/AssetSets` の一覧で `texture` や `model` としてクックする元ファイルも、層のインポスター用の NVTEX 4枚も直接は開きません。
- **対象外**　HDR 環境マップ、色変換表（LUT）、DFG の表、ニューラル BRDF の重み、フォント、AngelScript、JSON の定義、地形の高さの格子、接地用の格子、レベル編集のマスクは元のまま置いて読みます。UI、入力ボタン、ランチャーの PNG のうち、`Assets/AssetSets` の一覧に載っていないものも同様です。

地形のモデルを作るときに使う `height.json` と `horizon.json` は、実行時にも地形の定義として直接読みます。モデル本体はクック済みのものだけを読みます。

## シーンに必要な資産の判定

ランチャーのカードに出る「資産が足りません」、起動時のログ `SCENE_ASSET_MISSING`、`--scene-report` の `missing_asset=` 行は、どれも同じ基準で資産の不足を知らせます。

開発時の既定を含め、`CookedOnly` 以外の設定では元のファイルがあるかを調べます。`CookedOnly` ではマニフェストの読み込み後に、起動するシーンに必要な資産がそろっているかを判定します。

モデル（`.gltf`・`.glb`）と画像（`.png`・`.jpg`）については、`CookedOnly` ではシーンが指定する論理パスと資産の種別に対応する既定のバリアント（`default`）をマニフェストで探します。登録がない場合やマニフェストを読めなかった場合は、その資産が足りないとみなします。元のファイルの有無やパッケージの中身は確認しません。

それ以外の資産はどちらの設定でも元のファイルがあるかを調べます。

## 種別と用途ごとの配置

配布物では実行ファイルの隣に `Assets/` を置きます。マニフェストの既定の場所は `Assets/manifest.json` です。表の配置とマニフェストの `cooked_package` は、この `Assets/` からの相対パスです。開発時のクック出力先は通常 `build/CookedAssets/` です。

「元のまま」は、使う機能が参照するファイルをそのまま同梱するという意味です。`raw` と記した行では `AssetKind::Raw` でパッケージの登録を先に調べ、マニフェスト未読・未登録時には元のファイルを読めます。ファイルの拡張子が同じでも、どの処理で読むかによって規則が変わります。

| 種別・用途 | 配布時の読み方 | 読むコード | 配置（`Assets/` 以下） |
|---|---|---|---|
| `texture`（材質の画像、領域マップ、地図の本体など） | クック済みだけ | `TextureAssetResolver.cpp`、`TextureAssetLoader.cpp` | `cooked_package` が指すパッケージ内 |
| `model`（一体型の骨格モデルを含む） | クック済みだけ | `ModelAssetResolver.cpp`、`ModelAssetLoader.cpp`、`SkeletalAssetLoader.cpp` | 同上 |
| `audio`（音声クリップ） | クック済みだけ | `AudioClipLoader.cpp` の `LoadAudioClip` | 同上 |
| `skeleton`、`animation`、`world`、`material`、`collision`、`video` | モードの対象外。各処理の規則に従う | `AssetManifest.h` の `SelectAssetFallbackMode` と各種別の読み込み処理 | 登録したパッケージ内、または各処理が指定する場所 |
| HDR 環境マップ | 元のまま | `EnvironmentMapSource.cpp` | `Textures/Atmosphere/*.hdr` など指定のパス |
| ACES と色調補正の色変換表（LUT） | 元のまま | `ToneMappingPass.cpp`、`AcesOutputLut.cpp` | `ColorManagement/*.lut3d`、`Textures/LookLuts/*.lut3d` |
| 反射の計算に使う DFG の表、ニューラル BRDF の重み | 元のまま | `DfgLut.cpp`、`NeuralBRDFData.h` | `Lighting/DfgLutGgxSmith256.bin`、`Data/disney.ns.bin` |
| フォントとライセンス文 | 元のまま | `FontFaceCache.cpp`、`CreditsScreen.cpp` | `Fonts/` の TTF、OTF、ライセンス文 |
| AngelScript のソース | 元のまま | `ScriptSourceTracker.cpp` | `Scripts/*.as` など指定のパス |
| シーンと再利用するシーン部品（プレハブ）の JSON | 元のまま（直接または `raw`） | `SceneSerializer.cpp` | `Scenes/*.scene.json` と参照先 |
| UI の画像をまとめたアトラス、入力ボタンの絵と定義 | 元のまま | `UiAtlas.cpp`、`InputGlyphSet.cpp` | `UI/ui_atlas.json`、`UI/InputGlyphs/` と各定義が指す PNG |
| UI の文字スタイル、表示規則、翻訳 | 元のまま | `UiTextStyles.cpp`、`UiHudChannel.cpp`、`StringTable.cpp` | `UI/ui_text_styles.json`、`UI/ui_hud_policy.json`、`Text/*.strings.json` |
| ランチャーの縮小画像 | 元のまま | `LauncherView.cpp` | `Textures/Launcher/*.png` |
| 地形の高さの格子、接地用の格子、地形・遠景・材質・配置の定義 | 元のまま | `TerrainHeightField.cpp`、`TerrainMaterialDesc.cpp`、`TerrainPlacementGround.cpp` | `Terrain/` などの JSON（`surface.json` を含む）、`Terrain/ValleyOfTheGods/height.r32`、`Terrain/WastelandPlacementGround.bin` |
| 地表の分類の地図（`texture`） | 描画用（既定のバリアント）も配置用（`placement`）もクック済みだけ | `WastelandRoutine.cpp` の `LoadMaterialTexture` と `LoadPlacementSurfaceMask` | `cooked_package` が指す各パッケージ内。どちらも論理パスは `Assets/Terrain/ValleyOfTheGods/surface.png` |
| レベル編集のマーカーと塗った範囲 | 元のまま | `LevelEditOperations.cpp`、`LevelPaintMask.cpp` | レベルごとに指定した JSON とマスクの PNG |
| Rendering3DTest の大きな球の形状（`model`） | クック済みのモデルだけ。高さ PNG は読まない | `Rendering3DTestRoutine.cpp` | `cooked_package` が指すパッケージ内（論理パスは `Assets/Models/BigCobbleSphere/BigCobbleSphere.generated`） |
| 層のインポスター（遠くの物体を画像で表す仕組み） | JSON は元のまま。画像4枚はマニフェストに登録したクック済みの `texture` だけ | `LayerImpostorAsset.cpp` | メッシュ名に対応する `*.impostor.json` と、`cooked_package` が指すパッケージ内の NVTEX 4枚 |
| サウンドバンクとミキサーの JSON | 元のまま（`raw`） | `SoundSystem.cpp`、`AudioMixerDomain.cpp` | `Audio/Banks/`、`Audio/Mixer.json` |
| 足音、環境音、音声イベントの定義 | 元のまま（`raw`） | `GameAudioInputs.cpp`、`AudioSmokeAmbience.cpp` | `Audio/Footsteps.json`、`Audio/Ambience/`、`Audio/Events.json` |
| 地図の座標変換、分割情報、マーカーの規則 | 元のまま（前二つは `raw` または直接） | `MapRuntime.cpp`、`MapProjection.cpp`、`MapMarkerRegistry.cpp` | 地図ごとの `map_transform.json`、`map_tiles.json` と `UI/map_markers.json` |
| 草の種別表 | 元のまま（`raw` が失敗したら直接読む） | `GrassFieldComponent.cpp` | `Vegetation/GrassSpecies.json` |
| 画質、入力、振動、衝突レイヤー、進行の設定 | 元のまま | `QualityManager.cpp`、`GameInputSettings.cpp`、`GameHapticsSettings.cpp`、`GamePhysicsLayers.cpp`、`GameSession.cpp` | `Config/*.json` |
| ゲームの状態を記録するキーの一覧 | 元のまま | `GameStateStore.cpp` | `Data/state_keys.json` |
| 表面の種類、音の伝わり方、実績の対応表 | 元のまま | `SurfaceRegistry.cpp`、`AcousticTransmission.cpp`、`StoreModule.cpp` | `Data/Surfaces.json`、`Data/Acoustics.json`、`Data/Store/` |
| 太陽の位置、夜間の光、天候、雨の設定 | 元のまま | `EnvironmentDataFile.cpp`、`EnvironmentState.cpp`、`RainModel.cpp`、`RainSplashBudget.cpp` | `Data/Environment/*.json`、`Data/Vfx/RainSplashBudget.json` |
| 視覚効果の JSON | 元のまま | `EnvironmentSystem.cpp`、`ParticleEmitterComponent.cpp`、`VfxEffectSerialization.cpp`、`VanishEffectDefinition.cpp` | `Data/Vfx/` など各効果の指定先 |
| 画面の後処理、カメラ、移動の設定 | 元のまま | `PostProcessLayers.cpp`、`FollowCameraComponent.cpp`、`QuadrupedLocomotionComponent.cpp` から `TextAssetReloadTracker.cpp` を通して読む | `PostProcess/*.json`、`Gameplay/*.json` |
| 姿勢補正、骨への取り付け位置、アニメーションの付加情報 | 元のまま | `AnimatorComponent.cpp`、`AnimationDebugScene.cpp`、`SocketTypes.cpp`、`AnimationClipResource.cpp` | `Gameplay/` など各機能が指定する JSON |
| AI の移動・知覚・行動の設定 | 元のまま | `AIModule.cpp`、`SteeringArchetype.cpp`、`LocomotionProfileCache.cpp`、`PerceptionTuning.cpp`、`AnimalArchetype.cpp` | `AI/NavProfiles.json` と各設定の参照先 |
| ゲームプレイの定義とカットシーン | 元のまま | `GameplayModule.cpp`、`CombatDataLoader.cpp`、`GripTuningLoader.cpp`、`EnemyDefinition.cpp`、`GameCutsceneLibrary.cpp` | `Gameplay/`、`Combat/` など指定の JSON、`Cutscenes/*.cutscene.json` |
| 区画の一覧、静的な衝突形状、メッシュの一覧 | 元のまま | `GrasslandRoutine.cpp`、`StaticColliderPayloadHandler.cpp`、`MegaStressRoutine.cpp` | `World/*.cells.json`、参照先の衝突形状 JSON、`AssetSets/MegaStressMeshes.json` |

大きな球の形状を作る高さ画像（`Textures/CobbleStoneFloor/cobblestone_floor_09_disp_4k.png`）は、`Assets/AssetSets/Rendering3DTestStartupMaterials.json` で指定する材質用テクスチャの元画像でもあります。材質用にはクック済みのテクスチャを配布し、元の PNG は同梱しません。

地形の高さ PNG にはクック時だけ使うものもあります。`TerrainSpecs/Grassland/GrasslandTerrain.json` の `height_source` で指定した PNG は `Tools/AssetCook/HeightfieldImport.cpp` が読みます。実行時の `TerrainHeightField::LoadGrid` が読むのは JSON と高さの格子データです。

地表の分類の地図を描画用に BC7 で圧縮すると、配置に使う元の画素値を CPU で復元できません。そのため、同じ PNG から配置用に非圧縮のバリアントも作ります。`Assets/AssetSets/WastelandTerrain.json` の `textures` では、配置用の項目に `"variant": "placement"` と書き、`cook_usage` の代わりに `"format": "nvtex.v0.rgba8.linear"` を指定します。`Scripts/CookAssets.ps1` で `textures` の `format` に指定できるのはこの形式だけです。

層のインポスターの画像は、`Assets/AssetSets` の一覧で `textures` に1枚ずつ登録します。`source_path` には `Tools/ImpostorBaker` が出力した PNG のパスを指定します。`logical_path` は `*.impostor.json` と同じフォルダのパスに、JSON の `files` が指す NVTEX のファイル名を続けます。`cook_usage` は albedo に `albedo`、normal と orm に `orm`、depth に `single` を指定します。現在の一覧にはインポスターの画像はありません。

`LayerImpostorAsset.cpp` は4枚の論理パスをそれぞれ `AssetSystem::ResolveAsset` に `AssetKind::Texture` として渡します。開発の既定では、未登録の画像は JSON と同じフォルダの NVTEX から直接読みます。`CookedOnly` で1枚でも未登録なら、NVTEX を直接開かずに `Failed` を返し、`GrasslandScatter.cpp` はメッシュのまま描画します。

起動引数で指定するアクセシビリティ設定（`AccessibilitySettings.cpp`）も元の JSON を読みます。開発時の性能予算（`PerfBudget.cpp`、`HitchDetector.cpp`）は `Config/perf_budget.json`、調整値（`TuningRegistry.cpp`）は `Tuning/*.tuning.json` を使います。

`Platform::ReadFileBytes` に相対パスを直接渡すと、作業ディレクトリが基準になります。`Assets/Data/state_keys.json` や雨の設定を読むには、作業ディレクトリの直下に `Assets/` が必要です。

`WastelandCliffScan.cpp`、`WastelandCommonLight.cpp`、`WastelandPlacementExport.cpp` は、`ResolveContentPath` で `Assets/` と同じ階層の `Scripts/Terrain/` から地形用 JSON を読みます。シェーダーの既定の配布先は実行ファイルの隣の `Shaders/` です。ユーザー設定、セーブ、キャッシュ、撮影データは配布する資産に含めません。

### 対象外の種別と読み込み側の制限

`raw`、`skeleton`、`animation`、`world`、`material`、`collision`、`video` には起動時のモードを適用しません。要求ごとの指定と各読み込み処理の規則に従います。これらの種別に `CookedOnly` を直接指定すると、`SelectAssetFallbackMode` は `FailOnCookedFailure` として扱います。

- `FurMaterialAsset.cpp` は材質本体を `material` として扱います。元の JSON を読めるのは `NORVES_BUILD_DEVELOPMENT=1`（Debug、RelWithDebInfo）のときだけです。通常の Release でも材質本体にはクック済みの登録が必要です。領域マップなどの画像は `texture` の規則に従います。
- `ResolveAsset` が元ファイルを読めても、`ModelAssetLoader.cpp` はクック済みのモデルだけを受け付けます。`LoadAudioClip` は元ファイルを使えるモードでは WAV を読めます。`CookedOnly` で音声を取得できなければ `AudioClipLoadResult::NotCooked` を返します。

## 骨格モデルで元ファイルを使える条件

`SkeletalAssetLoader.cpp` は一体型の骨格モデルを `model` として要求し、既定ではクック済みの結果だけを採用します。Debug と RelWithDebInfo の Game で `--allow-loose-skeletal` を指定すると、未読・未登録で元ファイルを読めた場合（`AssetResolveSource::Loose`）も採用できます。`CookedOnly` ではこの許可があっても元ファイルを開きません。`DebugLooseFallback` の結果は許可の有無にかかわらず拒否します。

`LoadRigSplitAsync` で骨格（`skeleton`）、メッシュ（`model`）、動き（`animation`）を分けて読む場合、`RigSplitAssetLoader.cpp` は各項目の登録を先に確認し、すべてクック済みの結果だけを採用します。分割後の論理パスに対応する元ファイルはありません。

## テクスチャの事前準備と glTF

`GEngine->GetRenderResources().Textures()` から取得した `TextureResources` で `PrepareTextureAssetForWorker` を呼ぶと、マニフェストから項目を探し、パッケージを開いて `nvtex` を解析します。`CookedReady` なら描画側で `FinalizePreparedTextureAsset` に渡せます。`ShouldUseLooseFallback()` が真になるのは `ManifestMissingLooseFallback`、`VariantMissingLooseFallback`、`DebugLooseFallback` の3つだけです。

不正な要求は `InvalidRequest`、無効な論理パスは `InvalidPath`、絶対パスは `AbsolutePathUnsupported` で、いずれも事前準備に失敗します。従来の直接読み込みも `CookedOnly` では `CanLoadLegacyFile` が拒否します。

モデルの材質を処理する `ModelStaging.cpp` は上記の3つの失敗でも元画像の場所が分かれば代用を試せます。ただし `CookedOnly` では `DecodeImageFile` が元画像を開く前に拒否します。glTF の画像 URI が `data:` で始まる場合は画像を準備しません。

`CookedOnly` では、同期の `LoadModel` や `AnalyzeSkeletal` などが glTF を直接開こうとすると、`CanReadGltfFile` が読み込みを拒否します。

`CookedOnly` で `GLTFAnalyzer::LoadModelAsync` を呼ぶと、`GLTFAnalyzer` は指定されたパスをモデルの論理パスとして扱い、要求を自分の待ち行列に入れます。要求を受けた時点で `MegaGeometryResources::GetModelAssetSystem` から `AssetSystem` を取得し、読み込みが完了するまで保持します。ワーカースレッドはこの `AssetSystem` を使い、`ModelAssetLoader.cpp` の `LoadCookedModelForWorker` でクック済みのモデルを読みます。

要求を個別に取り消す処理も、すべて取り消して終了を待つ処理も、glTF を直接読むときと共通です。読み込みの完了処理と保留件数の数え方も同じです。

`GLTFAnalyzer` は要求を `MegaGeometry().LoadModelAsync` に渡さないため、読み込んだモデルは `MegaGeometry` のキャッシュに入りません。モデルを受け取った側は、使い終わったら `ReleaseModel` で返します。

### Game が元ファイルを開く条件

開発の構成の既定では、次の条件で Game が元ファイルを直接開きます。`CookedOnly` では各処理が元ファイルを開く前にモードを確認します。

- Sandbox で `--skinned-crowd` に 1〜10000 を指定すると、`SandboxRoutine.cpp` の `LoadSkinnedCrowdAsset` は `Assets/Models/M9Skinned/ValidU8Float.gltf` を読み、一時ファイルを作ります。`CookedOnly` では glTF を読む前に失敗を返します。一時ファイルは作らず、群れも表示されません。
- Rendering3DTest の `PrepareBigSphereMeshData` は、クック済みの大きな球を取得できないときに `BuildBigSphereMegaData` を呼び、高さ PNG から球を作ります。PNG を読めなければ凹凸のない球を作ります。`--rendering3dtest-big-sphere-source=runtime` または `--no-cooked-textures` を指定すると、クック済みの球を探さずに実行時に球を作ります。`CookedOnly` ではクック済みの球だけを読みます。実行時に球を作る指定があれば、警告を出して無視します。クック済みの球を読み込めなければエラーを記録し、高さ PNG を開かずに低ポリゴンの仮の球を残します。
- Debug と RelWithDebInfo の AssetPreview では、ファイル監視が有効で `AssetCook` が見つかると、配置後と再読み込み時に `AssetPreviewReloadSource.cpp` が元の glTF / GLB を読んで依存先を調べます。`FileChangeWatcher.cpp` は監視対象の外部画像も開いてハッシュを計算します。`CookedOnly` では `AssetPreviewReloader::Start` が `ASSET_VIEWER_RELOAD_DISABLED reason=cooked_only` を記録し、監視を始めません。監視のために元の glTF / GLB や画像を開くこともありません。
- 荒野と夜の集落で地形の高さの格子を読み込むと、`WastelandRoutine.cpp` の `LoadPlacementSurfaceMask` が配置用の地図を読みます。開発の既定では `TerrainSurfaceMask::Load` が `surface.json` と `surface.png` を直接読みます。`CookedOnly` では `surface.json` を元のまま読み、PNG は開きません。画素は `placement` だけから取得します。取得できない場合や形式・寸法が合わない場合は `WASTELAND_FOLIAGE_MASK_MISSING` の警告を出します。その場合、草・低木は傾斜と密度の斑だけで配置し、礫は置きません。

## Ownership

`AssetManifest` owns metadata only. It does not own package objects, file bytes, decoded images, or RHI resources.

元ファイルへの切り替えは `AssetSystem` と各読み込み処理が判断します。`AssetFileReader` や `Platform::ReadFileBytes`、`Platform::OpenFileUtf8` 自体には `CookedOnly` による一律の制限はかかりません。上記の Game の4か所では、呼び出し側がモードを判定して元ファイルの読み込みを防ぎます。
