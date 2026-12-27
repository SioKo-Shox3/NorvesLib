# Rendering Flow

## 目的

この文書は GameThread、RenderThread、`FramePacket`、`SceneView`、RHI 境界の責務を定義します。

## レイヤー

- `RenderWorld`: Game 側の入口。フレーム進行、RenderThread 起動、Resize 保留を管理する。
- `RenderingCoordinator`: Screen、SceneView、DrawCommand、FramePacket、RHI リソースを調整する。
- `RenderThread`: スレッド管理と `RenderingCoordinator::RenderFrame()` 呼び出しだけを担当する。
- `RHI::IDevice`: backend 固有オブジェクトの生成口。Rendering 層は Vulkan などの具象型を直接生成しない。

## FramePacket

`FramePacket` は GameThread から RenderThread へ渡す 1 フレーム分のスナップショットです。

状態遷移:

1. `Empty -> Writing`: GameThread が `AcquireForWrite()` で取得する。
2. `Writing -> Ready`: GameThread が `FinishWrite()` で確定する。
3. `Ready -> Queued`: Multi-threaded path で RenderThread に渡す。
4. `Queued -> Reading`: RenderThread が描画直前に読み取り権を取る。
5. `Reading -> Recycling -> Empty`: 描画完了後に再利用可能にする。

Single-threaded path では `Ready -> Reading -> Empty` を GameThread 内で完了する。

## Packet 所有規約

- `BeginFrame()` の Ready packet drain は single-threaded path 専用。
- Multi-threaded path では `Ready` packet を GameThread 側で回収しない。
- `RenderFrame(nullptr)` は描画をスキップする。
- RenderThread は live `SceneView` を読まず、必ず `FramePacket` の snapshot を読む。
- `ReleasePacket()` は `Reading` packet だけを `Empty` に戻す。

## SceneView 同期

- `World::SyncToSceneView()` は現在の World 状態から proxy を再構築する。
- Mesh、Light、MegaGeometry proxy は毎回 `ClearAllProxies()` 後に有効な Component だけを追加する。
- Component が disabled または owner が inactive の場合、その frame の proxy には残らない。
- DrawCommand は `GenerateDrawCommands()` で `SceneView` から生成され、`FramePacket` にコピーされる。

## カメラ供給経路

`Rendering3DTest` のカメラは入力、姿勢、描画 snapshot を3層に分けます。

1. `CameraInputCollector` は `InputRouter` で上位 controller に consume されず到達したマウスと左右 Alt の状態だけを、フレーム限定 `InputState` へ集約します。Alt なしの drag はカメラ intent にならず、scroll は Alt に依存しません。
2. `MayaCameraController::BuildIntent()` は値 `InputState` を値 `SpringArmIntent` へ変換します。`SpringArmComponent` は World 所有 pivot の `ObjectId` を安全に再解決し、camera Entity の world transform を更新します。
3. camera Entity が Inner 所有する `CameraComponent` は `BuildCameraProxy()` で値 `CameraProxy` を構築し、GameThread が `RenderWorld::SetMainCamera()` へ渡します。

GameThread から RenderThread へ渡るのは `FramePacket` に複製された `CameraProxy` snapshot だけです。`Entity`、`CameraComponent`、`SpringArmComponent` などの live `Object` pointer は RenderThread へ渡しません。Enter 失敗と Leave では `InputRouter` の借用登録を先に解除して公開 pointer を null 化し、Entity と Inner Component の実所有解放は `GameModeScope` が行います。

## DebugViewMode

- `Rendering3DTest` の入力は `F1=Normal`、`F2=Unlit`、`F3=Wireframe`、`F4=MegaGeometryClusters`、`F5=循環`。
- オンスクリーン HUD は現状なく、モード名確認は `DebugView` カテゴリのログで行う。ログは `RenderWorld::SetDebugViewModeAll()` 後に `GetMainViewportDebugViewMode()` で読み直した main Viewport の反映後値を出す。
- canonical な保持先は GameThread の live `Viewport`。`RenderingCoordinator::BuildViewportRenderPlan()` が `Viewport::GetDebugViewMode()` を `ViewportRenderPlan.DebugMode` へコピーし、RenderThread / pass 側は `ViewRenderContext::GetActiveDebugMode()` 経由で snapshot 値だけを見る。
- `DebugViewMode != Normal` のときは postprocess bypass を有効化し、SSR / Bloom / ToneMapping / FXAA は local GPU params で無効化する。RenderGraph の named resource / export contract は通常経路と同じまま維持する。
- シェーダーは CMake copy ではなく、`NORVES_SHADER_DIR=${CMAKE_SOURCE_DIR}/Assets/Shaders` を使って `ShaderManager` が実行時コンパイルする。

## 名前つきテクスチャのデバッグ表示（DebugOverlay）

機能ごとに `DebugViewMode`（`RenderTypes.h`）の enum や `lighting.frag` の同じ番号の定数を増やさず、RenderGraph に名前で公開されたテクスチャを 1 枚選んで、最後の出力の前に全画面で見る汎用の表示。`DebugViewMode` の enum は増やさない。

### 名前の約束

- 表示したい量（風・濡れ・草の状態・シェルの数・雨の遮蔽など）は、各機能のパスがその名前で RenderGraph にテクスチャを公開する（`RenderGraphBuilder::PublishTexture`、または名前つきの `WriteTexture`）だけで表示できる。表示の側（パス・シェーダー・ImGui）は直さない。
- 名前は `<機能>.<中身>` の形にし、定数は `RenderGraphResourceNames.h` に置く（既存の例: `GBuffer.Velocity`・`GBuffer.Normal`・`Lighting.SpecularReflectance`）。これからの例: `Wind.Field`・`Wetness.Mask`・`Grass.State`・`Shell.Count`・`Rain.Occlusion`。
- 1 チャンネルの量は r に、2 成分のベクトルは xy に入れておくと、`heat`・`vector` の形でそのまま見られる。
- 表示できるのは、浮動小数で標本にできる 2D のテクスチャ（UNORM・FLOAT・深度）と符号なし整数の 2D のテクスチャ（`R32_UINT` など）。符号なし整数は `debug_overlay_uint.frag` が `usampler2D` で読み、単精度に変換して同じ方法で色にする。2^24 を超える値には丸めが入る。ステンシル付きの深度・キューブ・3D・配列・シェーダーから読めない用途のテクスチャは描かない。
- 選べるのは `DebugOverlayPass` より前に宣言されたパスが公開した名前だけ（遅延描画では Upscale まで、パストレースでは ToneMapping まで）。
- パストレースの後段の束では、オーバーレイが最後のパスとして `PresentationColor` を作る。
  この束の後ろに `PresentationColor` を公開するパス（`UpscalePass` など）を足すときは、オーバーレイをそのパスの後ろへ移す。現時点でこの構成は使っておらず、その場合の表示と候補は保証しない。

### 選び方

- `--imgui` で起動し、Engine Statistics の「デバッグ表示」の欄を開く。コンボの候補は、同じフレームの全ビューで `DebugOverlayPass` より前に宣言されたパスが公開したテクスチャの名前。重複を除いて名前順に並べ、次に名前を収集したフレームで公開するため、収集が続く間は 1 フレーム遅れて出る。RenderThread は欄を開いている間だけ名前を集める。対象は後段の束にオーバーレイがあるビュー。形と範囲もそこで変えられる。
  - 選択中は `DebugOverlayPass::Declare` の冒頭で写した名前を使う。パストレースの経路でオーバーレイ自身が作って公開する `PresentationColor` や、後続パスが公開する名前は候補に入らない。
  - 選ばないフレームはパスを登録しない。統計が有効な構成では、グラフが名前ごとに初めて公開したパスの番号を記録し、SceneView は差し込み位置より前に公開された名前だけを使う（差し込み位置は、グラフのパス数から後段の束でオーバーレイより後ろの有効なパスと表示用パスの数を引いて求める）。選択の有無で同じ候補になり、オーバーレイより後ろのパスが初めて公開する名前は候補から外れる。
- 起動引数は `--debug-overlay=<名前>[:rgb|heat|vector][:最小,最大]`。形と範囲を省くと `rgb`・`0,1`。形だけを省くときは `<名前>:最小,最大` と書く（形は `rgb`）。名前は完全一致のほか、`.` を除いて同じなら合う（`GBufferVelocity` は `GBuffer.Velocity`）。空の名前・空白を含む名前・知らない形・不正な範囲（カンマ 1 つで区切った有限の小数で、最小 < 最大）は無視する。受け付けたときは `DEBUG_OVERLAY_OPTION`、不正なときは `DEBUG_OVERLAY_OPTION_INVALID` をログに出す。指定例は `--debug-overlay=GBufferVelocity:0,0.01`、`--debug-overlay=GBufferVelocity:vector:0,0.01`、`--debug-overlay=GBuffer.Depth:heat:0,1`。
- 起動引数の解析は純関数 `ParseDebugOverlaySpec`（`Rendering/DebugOverlay.h`）。

### 形と範囲

`t(x) = clamp((x − 最小) / (最大 − 最小), 0, 1)` とする。差（最大 − 最小）が単精度で無限大にあふれるときだけ、値と範囲の両端を 0.5 倍してから差を取る。たとえば `heat:-3e38,3e38` で入力が 0 のとき、`t(0)` は 0.5 になる。範囲の幅が非正規化数になる場合の結果は、GPU による非正規化数の扱いの違いに依存する。

- `rgb`: `(t(r), t(g), t(b))` をそのまま表示用の線形の色として出す。
- `heat`: `t(r)` を Turbo のヒートマップ（0 = 濃い青 → 0.5 = 緑 → 1 = 暗い赤）の色にする。
- `vector`: `xy` の向きを色相、長さの `t` を明度にする（長さ 0 は黒）。
- 形が使う成分に NaN・±Inf がある画素はマゼンタにする。

### 置き場所と登録しない条件

- `SceneView` の後段の束で、遅延描画では `UpscalePass` の後・`DebugDrawPass` の前、パストレースでは `ToneMappingPass` の後に置く。最終解像度の `PresentationColor`（表示用の線形の色。この後に表示の OETF が掛かる）へ全画面で描く。選んだ資源が `PresentationColor` と同じとき（拡大なしで `ToneMappedColor`・`PresentationColor` を選んだとき）か、`PresentationColor` が未公開のときは、元の資源を読むように宣言してから新しい `PresentationColor` を作って公開し、そこへ描く。解像度が違うテクスチャは、画面の UV で最も近い texel を読んで全画面に伸ばす。
- 統計が有効な構成（`NORVES_ENABLE_STATS`。Debug・RelWithDebInfo）だけに存在し、Release には入らない。
- 選ばないフレームはパスを無効のままにし、`View::Render` がグラフに登録しない（描画の結果も GPU の時間も選ばないときと同じ）。シェーダー・パイプラインも初めて選ばれたフレームに作る。
- 選択は GameThread の `RenderingCoordinator::SetDebugOverlaySelection` → `FramePacket::DebugOverlay` → `ViewRenderContext::DebugOverlay` → `SceneView` と値の写しで渡す。名前の一覧は RenderThread が排他つきの板（`DebugOverlayTextureNameBoard`）に書き、GameThread が写す。描けない理由の報告は `ViewRenderContext::DebugOverlayResults` を通して `RenderingCoordinator` の `DebugOverlayProblemLog` へ渡す。
- パスは `RenderGraph::HasNamedTexture`・`ForEachNamedTexture`（読むだけ。グラフをエラーにしない）で名前を確かめてから `TryReadTexture` で読む。バッファの名前を `TryReadTexture` に渡すとフレーム全体が失敗するため。
- 公開されていない名前（`DEBUG_OVERLAY_MISSING`）、バッファの名前（`DEBUG_OVERLAY_NOT_TEXTURE`）、標本にできない形式（`DEBUG_OVERLAY_UNSAMPLEABLE`）、初期化の失敗（`DEBUG_OVERLAY_INIT_FAILED`）、描き先が使えない場合（`DEBUG_OVERLAY_TARGET_UNAVAILABLE`）、定数または記述子セットを借りられない場合（`DEBUG_OVERLAY_FRAME_RESOURCES_UNAVAILABLE`）は、オーバーレイを描かず、パスは理由をフレームの報告として返す。ログを出すのは `RenderingCoordinator` のメンバ `DebugOverlayProblemLog`。同じフレームの全ビューの報告をまとめ、1 つも描画に回らず理由の報告があったときに、最初に受け取った理由で選択ごとに 1 回だけ警告を出す。選択が変わると再び警告できる。
- 新しい `PresentationColor` は黒でクリアしてから描くため、標本にできない形式を選んだ場合はその描き先に黒が残る。既存の `PresentationColor` を使う場合は元の色が残る。選択を変えたときは `DEBUG_OVERLAY_SELECT` を 1 行出す。

## RenderGraph 主経路

`SceneView::Render(ViewRenderContext&)` は登録済み `IViewPass` / `IRenderGraphPass` から 1 viewport 分の `RenderGraph` を組み立て、compile 後に実行する。
RenderThread は live view/pass object を実行するが、カメラ、viewport、draw command、proxy などのフレーム描画データは `FramePacket` snapshot と `ViewRenderContext` の active viewport から読む。

Deferred pipeline の production 経路は pass pointer や `SharedResourceRegistry` ではなく、RenderGraph named resource で pass 間接続を行う。

- `ShadowMapPass` は `ShadowMap` を publish/export し、`LightingPass` は named `ShadowMap` を優先して読む。
- `GBufferPass` は `GBuffer.Albedo` / `GBuffer.Normal` / `GBuffer.Material` / `GBuffer.Emissive` / `GBuffer.Depth` を publish する。
- `MegaGeometryPass` は 5 本の GBuffer named attachment がすべて存在する場合だけ load/store attachment として扱う。partial named resource の場合は graph 上では GBuffer を mutate せず、legacy fallback に落とす。
- `SSAO` / `Lighting` / `Forward` / `SSR` / `Bloom` / `ToneMapping` / `FXAA` / `Upscale` は named input/output を優先する。
- `PresentationPass` は通常の swapchain 合成経路であり、`PresentationColor`、次に `ToneMappedColor` を入力として backbuffer へ blit する。

`SceneView::SetupDeferredPipeline()` では production pass pointer 接続を行わない。
`SetGBufferPass()` / `SetInputPass()` などの setter は legacy/fallback bridge 用の互換 API として残す。

### IBL（環境光）

全球の平均照度 E_avg は `CreateIblResources` が IBL の組ごとに CPU で求める。
拡散照度の資源と同じ選び方で、強度（`ambientColor.w`）を掛ける前の値を照明の UBO に載せる。
G11 の GR54 が雲量によって IBL を GPU で混ぜるときは、E_avg も同じ重みで線形に混ぜて更新する。

### スキンの転送と視錐台の絞り込み

`SkinnedMeshGpuStore` の頂点バッファ（VB）とインデックスバッファ（IB）は `CPUAccessible = false` の DeviceLocal に置き、ステージングを経由して転送する。`FramePacket` のフレームリースに初めて載った資産は、RenderThread のフレームの始めに、パスの記録より前に転送する。ボーンパレットは毎フレーム書き込むため CPU から見えるメモリに置く。ログ有効時は、最初の転送で `SKINNED_MESH_MEMORY vb=<型> ib=<型>` を一度だけ出す。

`AppendSkinnedDrawCommands` は姿勢に応じた局所の `AnimatedBounds` を `DrawCommand::Skinned.LocalBounds` に持たせる。`SkinnedLodSelection.h` の純関数 `MakeSkinnedViewFrustum` と `IsSkinnedDrawInView` は、主カメラの View×Projection から作った視錐台とワールド変換後の境界を照合する。判定は保守的で、面をまたぐ描画、境界がない描画、視錐台が無効な場合は残す。`RenderWorld::SetSkinnedViewCullingEnabled` は検証用の切り替えで、`SceneProxy::bSkinnedViewCulling` に写される。既定は on。

可視バッファの経路では、`SkinningComputePass` は主カメラに見える描画と、影の出力を読むときは視錐台外でも影を落とす描画を変形する。VSM は主カメラの視錐台外の影も描くためである。`VisibilityRasterPass` は主カメラに見えないインスタンスを ID のラスタに記録しない。予備の `GBufferPass` も視錐台外のスキンを記録しない。両経路で記録したスキンの描画は `SkinnedGBufferRecordedDraws` に数える。

### スキンの RT（BLAS と TLAS）

GameThread では `RenderingCoordinator.cpp` の `RayTracingSceneSubsystem::BuildFrameSnapshot` が通常のメッシュを集めた後、`AppendRayTracingSkinnedInstances` を呼ぶ。
フレームの借用があるときだけ、主ビューの不透明描画の範囲（`packet.OpaqueCommandRange`）を走査する。範囲内で `AppendSkinnedDrawCommands` が作った `DrawPayloadKind::Skinned` の描画から、コンポーネントのサブメッシュごとに `bSkinned = true` のインスタンスを一つ足す。
差分同期の `packet.Scene.SkinnedMeshProxies` は全量を持たない。描画コマンドを起点に、`packet.SkinnedMeshFrameLeases` の強い参照と、ラスタと同じビット列のパレットと変換を使う。
借用が切れた描画やパレットが空の描画は除き、`mask` は `bCastShadow` で分ける。
`FramePacket.h` の `Skinned`（`RayTracingSkinnedInstanceSource`）には借用、パレット、ワールド変換、`ComponentId`、`SubMeshIndex`、`MeshHandle`、パレットとワールド変換のハッシュが入る。

RenderThread では `BuildAccelerationStructures` が通常のメッシュの BLAS と TLAS を作る前に、`Private/Rendering` の `SkinnedRtStore` で変形を記録する。
`SkinnedRtStore` は `SkinningComputePass.h` の `SkinningCompute` を独自に持ち、RenderGraph のパスとは別の UBO と記述子の輪を使う。
出力はパストレーサーがヒット時に読む並びと同じ、ワールド空間の位置と法線、それに UV を収めた 1 頂点 32 バイトの形式である。
出力のデバイスローカルバッファはコンポーネントとパケットスロットの組ごとに持ち、`VertexBuffer`、`StorageBuffer`、`BufferDeviceAddress` を指定して加速構造の入力にも使う。
影と同じく `SkinnedMeshResources::PrepareDraw` には現在のパレットだけを渡す。フレーム内の共有は [SkinnedPaletteSharing.md](SkinnedPaletteSharing.md) に従う。
インデックスは資産ごとに保持する。元のバッファにデバイスアドレスがあれば共有し、必要な場合はアドレス付きの複製を一度作る。
変形の書き込み後、シェーダーの読み取りへの障壁は `SkinnedRtStore` が張り、加速構造の入力への障壁は RHI が張る。
同じスロットの出力などを使い回すフレームでは、前の GPU 利用との間に全体の障壁を一度張る。

BLAS はスロット内のサブメッシュの範囲（`IndexOffset`、`IndexCount`）ごとに RHI のコマンドとして記録し、提出の `CommitRecordedFrame` と `AbortRecordedFrame` で記録の状態を確定・取り消しする。
出力がワールド空間にあるため、TLAS のインスタンス変換は単位行列になる。スキンの BLAS の記録に失敗したインスタンスはその回の TLAS から外し、フレームは続行する。
スキンが一つでも残れば、入力が一致する場合も TLAS を記録する。既存の TLAS があり、インスタンスの顔ぶれ、並び、BLAS、属性が一致すれば `Update` を試みる。条件が揃わない場合や `Update` の記録に失敗した場合は `Build` を記録する。

方針は `RayTracingSceneSubsystem::SetSkinnedBlasPolicy(RayTracingSkinnedBlasPolicy{bRefit, RebuildIntervalFrames})` で設定する。既定の `bRefit = false` では毎フレーム BLAS を作り直す。
`bRefit = true` では同じ BLAS をリフィットし、`RebuildIntervalFrames`（既定 8）ごとに作り直す。間隔は同じ BLAS の使用回数で数え、切り替えの閾値は `G18-GR104-CHECK` の計測で決める。
Debug と RelWithDebInfo に限って統計を集計し、値が変わったときだけ `RT_SKIN components=… instances=… kept=… failures=… refit=… interval=…` を一行出す。

`PathTracingPass.inl` の `HashPathGeometry` は、スキンではスロットごとに替わる頂点バッファのアドレスに代えて、`ComponentId`、`SubMeshIndex`、`MeshHandle`、現在と前回のパレットのハッシュを混ぜる。
動くスキンは通常の描画では毎フレーム累積をリセットする。累積は連番撮影の同じ `SequenceFrame` 内で行い、`ApplyPathTracingSequenceCarry` が現在と前回のパレットのハッシュを持ち越す。スキンの動きぼけは対象外である。

スキンの BLAS は `AccelerationStructureDesc::preferFastBuild = true` で作り、Vulkan は容量の照会と構築の記録の両方で `ePreferFastBuild` を立てる。ほかの BLAS と TLAS には既定の `ePreferFastTrace` を使う。
作り直しの負荷は三角形の数に比例する。巨大なスキンメッシュ（GR63）は、AI で生成した高密度メッシュから張り直した低ポリゴン版（GR103）だけをこの経路に入れる前提である。
スキンのないフレームでは変形も BLAS の記録も行わず、パイプライン作成や障壁の記録も発生しない。この経路による描画結果の変更や GPU の描画時間の増加はない。以前にスキンを処理していれば、`SkinnedRtStore` の残りのエントリを解放する。
ラスタの通常の影（CSM と VSM）は従来からスキンを含み、RT とは別の経路で描く。

### 連番のパストレーサーの草

主ビューがパストレーサーで、主カメラの `SequenceFrame` が 0 以外のときだけ、草の板を RT のシーンに加える。
`RenderingCoordinator.cpp` の `RayTracingSceneSubsystem::AppendGrassPathTracingCards` は番号ごとに `packet.GrassField` が null でない最初のパケットで板を作る。草の場が遅れて届いた場合も、そのパケットの主カメラ位置を基準にし、視界を確保する範囲（`ViewClearance`）、風、ゲーム時刻を同じパケットから取る。

`GrassPathTracingCards.h` と `GrassPathTracingCards.cpp` の `BuildGrassPathTracingCards` は、根元が基準位置から半径 30 m 以内にある株を選び、1 株につき板 1 枚（三角形 2 枚）を作る。合計が 20 万三角形を超える分は遠い株から除く。
`BuildGrassPathTracingAtlas` は種ごとの色と葉の輪郭を 1 枚の画像にまとめ、粗さも同じ配置で別の画像にまとめる。板の UV はこの 2 枚のアトラスの同じ区画を指す。
草の場の基礎の枯れ度は色に反映する。世界のフィールドによる曲げ、GPU の枯れ度の層、枯れ度による曲がりの増加、濡れ、草の動きぼけは反映しない。

RenderThread は MegaGeometry の選別と並べ替えを終えてから、全ての板を 1 インスタンスとして末尾に加える。
専用のマスク `0x40` はパストレーサーの主光線、影の光線、間接光の光線に含まれ、実時間の RT 影、RTGI、DDGI の光線には含まれない。
`PathTracingPass.inl` は草があるときに `RayAlphaClip[0]` に切り抜きビットを加える。any-hit シェーダーは色のアトラスのアルファが 0.5 未満の部分に光線を通す。

`BuildAccelerationStructures` は、各フレームの最初のサンプルから草を描けるよう、未構築の BLAS のうち草を先に作る。提出を取り消した場合は、記録だけの BLAS を次の回に作り直す。
板を作った後は `SequenceFrame` が変わるまで、頂点バッファ、索引バッファ、アトラスを使い回す。草の場の参照先や `ContentRevision` が変わっても、`packet.GrassField` が null になっても、同じ板を加える。株がない場合や板の作成に失敗した場合も、その番号では再試行しない。
番号が変わったとき、草の場の参照先と `ContentRevision` がどちらも板を作ったときと同じなら、アトラスを使い回して板だけを作り直す。どちらかが異なるか、`packet.GrassField` が null なら、アトラスを手放してキャッシュを空にする。

### 連番のパストレーサーの毛

主ビューがパストレーサーで、主カメラの `SequenceFrame` が 0 以外のときだけ、`ShadingModel::Fur` の体を毛の平均色と高い粗さで描く。
毛の殻（シェル）は RT のシーンに加えない。照明や影、間接光が構図の中でどう見えるかを確認するための近似で、毛の長さによる輪郭の広がりや濡れは反映しない。

平均色は `skinned_fur_gbuffer.frag` の色の式を根元（`h = 0`）から毛先（`h = 1`）まで積分して求める。
`b0 = 1 - RootDarkness`、`b1 = 1 + TipBrightness`、`m = UndercoatAlbedoMix` とすると、アルベドに掛ける倍率は `(b0 + b1) / 2 - m * (b0 / 3 + b1 / 6)` になる。
CPU からは領域の面積が分からないため、各領域の倍率を単純平均する。`RegionCount` が 0 なら既定の `FurRegion` を 1 つ使う。
アルベドの最も粗いミップにこの倍率を掛け、下毛の色 `UndercoatColor * m / 2` を足す。インスタンスの色は掛けない。ミップが 1 段しかないときはアルベドの模様がそのまま残る。

`MaterialCreateData::BaseColor` の RGB に既定の白（1, 1, 1）以外を指定すると、各成分を 0〜1 に収めた色を平均色として使う。
粗さは `MaterialCreateData::Roughness` が 0 以上なら 0〜1 に収め、負なら `FurPathTracingDefaultRoughness`（暫定値 0.8）を使う。金属度は 0 とする。
毛の殻をラスタで描くときは、この 2 つの指定を使わない。

`RenderingCoordinator.cpp` では、通常のメッシュは `RayTracingSceneSubsystem::BuildFrameSnapshot`、スキンは `AppendRayTracingSkinnedInstances`、MegaGeometry は `AppendMegaInstance` で材質の写しを作る。
いずれも `FurPathTracingMaterial.h` と `FurPathTracingMaterial.cpp` の `ApplyFurPathTracingMaterial` で写しに平均色と粗さを設定する。
MegaGeometry では `MegaMeshMaterial` の `BaseColor` と `Roughness` で平均色と粗さを指定できる。毛の設定は持たないため、平均色を指定しない場合は既定の `FurMaterialData` と白のアルベドで計算する。

### 太陽の影とカスケードの絞り込み

`ShadowMapPass` は CSM の各カスケードで、MegaGeometry に加え、スキンと通常のメッシュの影を落とす描画を絞り込む。スキンの境界は `BuildSkinnedShadowCasterWorldBounds`、通常のメッシュは `MeshProxy` の境界球から求める。インスタンシングでは、同じメッシュの影を落とす proxy の境界球を包む球を使う。`SelectCascadedShadowCasterDraws` は `CascadedShadowCascadeMayContainCaster` を使い、影の地図の XY にかからないカスケードには描画を出さない。境界を求められない描画はすべての有効なカスケードに残す。ログ有効時は描画数か候補数が変わったときに `CSM_CASTER_CULL c0=<描いた>/<候補> …` を出す。

`RenderWorld::SetSunShadowParameters` は `SunShadowParameters` の `MaxDistance` と `SplitLambda` を設定し、`SceneProxy::SunShadow` と `FramePacket` を経由して `ShadowMapPass` に渡す。`MaxDistance` は CSM と VSM の影の範囲、`SplitLambda` は CSM の分割に効く。`SanitizeSunShadowParameters` は非有限値と 0 以下を「設定のまま」を表す 0 にし、`SplitLambda` の上限を 1 にする。既定は 80 m と λ 0.5。旧 `SetSunShadowMaxDistance` も残り、新しい設定口へ転送する。

### トーンマップとグレーディング

- `CameraProxy::PostProcess.bValid == true` のとき、`ToneMappingPass` は `CameraProxy::PostProcess`（`Library/Core/Public/Rendering/PostProcessProfile.h`）の値だけでポストプロセス定数を作る。`GradingContrast`、`GradingOverride`、`LookLut` と、View のグレーディング・ビネット・グレイン設定は読まない。
- 既定の `bValid == false` では従来の経路を通り、同じ設定で同じ色を出力する。
- `Assets/Shaders/tonemapping.frag` の入力 `SceneColor` は、照明の段で `PreExposure` を掛けたシーンリニアの色である。トーンマップのパスでは露出を掛け直さない。`ContrastPivot` の既定値 0.18 は露出後の 18% グレー、すなわちこの入力の 0.18 を指す。
- `gradingMode == 2` のときだけ、トーンマップ演算子の前にシーンリニアで Grade を掛ける。順序は露出バイアス → ホワイトバランス → 暗部の持ち上げ → log2 空間のコントラスト（`出力 = pivot × (c / pivot)^contrast`）→ 彩度 → ハイライトの肩 → スプリットトーン。彩度の調整では、有効な保護色相の彩度を残す。Grade の各値が中立なら入力色をそのまま返す。
- トーンマップ演算子の後、`gradingMode` が 0・1 なら従来の display-linear グレーディングと 1 枚のルック LUT を掛ける。ACES 2.0 SDR LUT 演算子では、この二つを省く。
- `gradingMode == 2` の Look は、ACES 2.0 SDR LUT を含む全演算子の出力に掛ける。`LutA` と `LutB` の結果を `Blend` で混ぜ、`Intensity` で元の色への適用率を決める。
- グレーディングと LUT の後は、ビネット → フィルムグレイン → ディザ → 色覚の補正 → 出力の順に処理する。補正の設定と適用範囲、開発時の閃光の検査は[描画のアクセシビリティ](Accessibility.md)を参照。
- `Lens.Grain` は sRGB 符号化値でのフィルムグレインの標準偏差を表す。ディザは sRGB 符号化値に三角分布のノイズを加え、強さが 0 なら省く。
- `bValid == true` のビネットは `ToneMappingPass` が掛ける。`VignettePass` は `PostProcess.Lens` の色収差だけを掛け、`BloomPass` は同じ `PostProcess.Lens` からレンズダートの強さを読む。

コントラストの調整箇所は三つある。新しい調整はシーンリニアの Grade（`PostProcess.Grade.Contrast`）で行う。display-linear の `CameraProxy::GradingContrast` と `GradingOverride` は既存シーンの見た目を保つ互換経路とし、表示段の利得（GR120 の `ContrastGain`）は Grade の上に掛ける。`ToneMappingPassGpuTypes.h` の `GPUToneMappingParams` を広げるときは欄を末尾に足し、ブロックの大きさと各欄のオフセットの `static_assert`、`tonemapping.frag` の GLSL ブロック `ToneMappingParams` を同じ変更で更新する。GR120 の欄は GR61 の欄（80 バイトから 192 バイトまで）の後ろに足す。

## 材質ごとの GBuffer プログラム

GameThread は `RenderWorld::RegisterGBufferProgram(GBufferProgramDesc)` に名前とシェーダーのファイル名を渡す。初期化の窓では即時に登録され、窓が閉じた後の登録・解除は保留されて RenderThread の `SceneView::Render` 冒頭で反映される。頂点シェーダーの名前が空なら標準を使う。材質は `MaterialCreateData::Program` で名前を指定し、空なら標準を使う。未登録、シェーダーを読めない、またはパイプラインを作れない場合は標準へ落ちる。

`GBufferPass` は `{Program, Cull, bAlphaClip, Polygon, bSkinned, bLodCrossfade, bVertexExtra}` を鍵とする表を持ち、初めて必要になった鍵のパイプラインを同期して作り、同じ鍵の材質で再利用する。作成成功時には `GBufferPipelineCreated program=<名前|standard> skinned=<0|1> polygon=<fill|line> cull=<back|none|front> alphaClip=<0|1> ext=<0|1> total=<N>` を INFO で出す。並列のコマンド記録中は表の検索だけを行い、シェーダーやパイプラインは記録の準備段で作る。パイプライン作成時に永続キャッシュは使わないため、新しい鍵の初回描画ではヒッチが生じうる。

可視バッファが on のとき、通常のメッシュとスキンのうち独自プログラムを指定したものは ID の描画から外す。`VisibilityResolvePass` の後、`DecalPass` の前に `GBufferProgramOverlayPass` がこれらを GBuffer と深度へ重ねて描く。標準プログラムでも切り抜きや LOD 遷移などは重ね描きの対象になる。第 2 頂点ストリームの有無だけでは対象は変わらず、重ねる描画がなければこのパスは資源を宣言しない。fallback（`--visibility-buffer=off`）では `GBufferPass` が標準材質の後にプログラム材質を描く。重ねる物は ID のラスタの深度に載らないため、2 パスの遮蔽に使う HZB の遮蔽物にならない。

MegaGeometry では登録名から `MakeGBufferProgramId` で求めた ID を `MegaMeshMaterial::Program` に指定する。既定は標準のプログラムで、材質のほかの値が同じでも ID が違えば描画区間が分かれる。拡張の頂点はエンジンの頂点シェーダーが共有プールの記憶域から読むため、`GBufferProgramDesc` で MegaGeometry 用に指定するのは断片シェーダーだけである。プログラムの登録には通常のメッシュ用の `FragmentShader` も必要になる。

| 断片シェーダーの指定欄 | 組み合わせる頂点シェーダー | 拡張の入力 |
| --- | --- | --- |
| `MegaFragmentShader`（通常版） | `megageometry.vert` | なし |
| `MegaExtraFragmentShader`（拡張版） | `megageometry_ext.vert` | location 13 にワールド空間の接線と符号、14 に頂点色、15 に UV1 |

`MegaGeometryPass` は拡張を持つメッシュを 1 つでも含む区間では拡張版を優先し、拡張版が未指定かパイプラインを作れなければ通常版を試す。拡張のない区間では通常版を使う。拡張版だけを指定した場合は拡張のない区間にも拡張版を使い、頂点シェーダーが接線に 0、頂点色に白、UV1 に 0 を渡す。

両方の欄が空か、指定した断片シェーダーを 1 つでも読み込めない場合は、プログラム ID ごとに 1 回だけ警告を出し、標準の材質で描く。使えるパイプラインを作れなかった場合も標準の材質で描く。

独自の断片シェーダーでは `MEGAGEOMETRY_FRAGMENT_NO_MAIN` を定義し、拡張版ではさらに `MEGAGEOMETRY_VERTEX_EXTRA` を定義してから `Common/MegaGeometryFragment.glsl` を取り込む。自分の `main` で `Common/GBufferEncoding.glsl` に従い、GBuffer の 5 枚（Albedo・Normal・Material・Emissive・Velocity）に書き込む。LOD 遷移と視界確保のディザは自動ではかからない。デバッグ表示、影、RT、パストレーサーには標準の処理を使う。

`MegaGeometryPass` は `GBufferPipelineKey` のうち `{Program, Cull, bVertexExtra}` を鍵にパイプラインを再利用する。作成に成功すると `MegaGeometryProgramPipelineCreated program=%s ext=%u cull=%s total=%u` を出す。`ext` は鍵の `bVertexExtra`（0 または 1）、`cull` は片面なら `back`、両面なら `none`、`total` は表を空にしてからの作成成功数を表す。

## 第 2 頂点ストリームと GBuffer の varying

通常のメッシュとスキンは、接線・頂点色・UV1 を任意の第 2 頂点ストリーム（binding 1）で受け取る。第 1 ストリーム（binding 0）の stride は通常の `Mesh3DVertex` が 32 バイト、スキンの `SkinnedMeshVertex` が 64 バイトのままである。第 2 ストリームには同じ頂点番号の `MeshVertexExtra` を 1 頂点 16 バイトで並べる。

| 頂点入力の location | 属性 | 形式 | 先頭からのオフセット（バイト） |
| --- | --- | --- | --- |
| 3 | `Tangent`（xyz は接線、w は従法線の符号。0 は接線なし） | half4 | 0 |
| 4 | `Color0`（頂点色） | RGBA8 UNORM（リニア） | 8 |
| 5 | `TexCoord1`（UV1） | half2 | 12 |

`VertexLayout::CreateMeshVertexExtraStream()` は slot 1 の stride と 3 属性の順序・形式・オフセットを定める。`AppendMeshVertexExtraInput` は各形式を RHI の形式に変換し、GBuffer と方向光の影のパイプライン記述に binding 1 と location 3〜5 を追加する。

- 通常のメッシュでは `MeshCreateInfo::ExtraVertexData` を空にするか、要素数を `VertexCount` に合わせる。不一致なら `MeshResource::CreateFromInfo` は作成を拒否し、`MeshResources::Register` も登録を拒否する。登録時に `ProceduralMeshGpuStore::RegisterMesh` が空でない配列を `ProceduralMeshGPUData::ExtraVertexBuffer` に転送する。
- スキンでは `SkinnedMeshResource::GetVertexExtras()` の配列を `SkinnedMeshAssetLease` が保持する。`SkinnedMeshGpuStore::FindOrUpload` が拡張のある資産にバッファを作り、`PrepareDraw` が `SkinnedMeshPreparedDraw::ExtraVertexBuffer` に渡す。

`SceneRenderer` はどちらの描画でも `ExtraVertexBuffer` があるときだけ slot 1 に束縛する。束縛した属性を読むかどうかはパイプラインで決まる。

### GBuffer のパイプラインと接線空間

描画に第 2 頂点ストリームがあれば、プログラムの種類にかかわらず `GBufferPipelineKey::bVertexExtra` は真になる。このとき、標準プログラムの頂点シェーダー（VS）は通常のメッシュなら `gbuffer_ext.vert`、スキンなら `skinned_gbuffer_ext.vert` を使う。断片シェーダー（FS）は切り抜きなら `gbuffer_alphaclip_ext.frag`、切り抜きのない LOD 遷移なら `gbuffer_crossfade_ext.frag`、それ以外なら `gbuffer_ext.frag` を使う。切り抜き用の FS も LOD 遷移を判定する。第 2 頂点ストリームを読む独自プログラムは、通常のメッシュなら `GBufferProgramDesc::ExtraVertexShader`、スキンなら `GBufferProgramDesc::SkinnedExtraVertexShader` に拡張用の VS を宣言する。対応する宣言があるときだけ、その VS と binding 1 の入力を使う。宣言がなければ拡張のない描画と同じ VS を使い、binding 1 を読まない。組み込みの `Dissolve` と `fur_shell` はどちらも拡張用の VS を宣言しない。

`GBufferPass::GetGBufferPipeline` は独自プログラムのパイプラインを作れないとき、`bVertexExtra` を保ったまま標準プログラムに戻す。標準でも作れなければ、拡張（`bVertexExtra`）、切り抜き（`bAlphaClip`）、LOD 遷移（`bLodCrossfade`）の順で有効なフラグを一つずつ外す。各段階で作成を再試行し、最初に成功したものを使う。並列記録中は同じ順で表を検索する。

標準の拡張版 VS は `TransformVertexTangent` で接線の xyz をワールド空間に変換してから正規化し、w はそのまま FS に渡す。入力に有効な接線がない場合や、変換後の接線を正規化できない場合（長さが 0 の場合など）は 4 成分すべてを 0 にする。スキンではワールド変換の前に、各ボーンの位置行列から平行移動を除いて接線を変換し、重み付き平均を求める。頂点色はリニアのまま、UV1 もそのまま FS に渡す。

`Common/GBufferFragment.glsl` は接線の有無で分岐する前に、`QueryCotangentDerivatives` で基底に使うワールド位置と元の UV0 の画面微分を 1 回だけ取る。拡張があり、補間した接線 `t` が `HasVertexTangent(t)` を満たせば `BuildVertexTangentFrame` で頂点の接線から基底を組む。それ以外は `BuildCotangentFrame` で微分から余接フレームを組む。視差遮蔽マッピング（POM）と法線マップはこのどちらか一方の基底（TBN）を共用する。頂点の接線を使う場合は、表側の法線を正規化した `N` と `T = normalize(t.xyz)` から `B = -cross(N, T) * sign(t.w)` を求める。glTF・NVMESH の規約で保存した w を使うと、`cross(N, T) * w` は v が減る向きを指す（[NVMESHv0.md](NVMESHv0.md)）。エンジンの接線空間では、余接フレーム、POM、可視バッファの解決と同じく `T = +∂P/∂u`、`B = +∂P/∂v` の向きにそろえるため、B の符号を反転する。裏面では余接フレームと同じく N だけを反転する。可視バッファの解決でも、頂点の接線を使うときは同じ規約に従う。

### ファイルごとの varying の location

表は `Assets/Shaders/` の各ファイルが宣言する varying（`.vert` の出力と `.frag` の入力）を示す。頂点入力や FS の描画先とは別の番号である。通常のメッシュとスキンでは 0〜8 が共通で、9〜12 は描画の種類によって用途が変わる。`Common/VertexExtra.glsl` の拡張属性は 13〜15 だけを使う。

| 共通の location | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 意味 | ワールド位置 | ワールド法線 | オブジェクト色 | 発光色度と輝度（nit） | UV0 | カメラ方向 | 現在のクリップ座標 | 前回のクリップ座標 | インスタンスの材質パラメータ |

| ファイル | 0〜8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `gbuffer.vert` | 共通 | — | — | LOD 遷移値 | — | — | — | — |
| `skinned_gbuffer.vert` | 共通 | — | — | LOD 遷移値（0） | — | — | — | — |
| `gbuffer.frag` | 共通 | — | — | — | — | — | — | — |
| `gbuffer_alphaclip.frag` | 共通 | — | — | LOD 遷移値 | — | — | — | — |
| `gbuffer_crossfade.frag` | 共通 | — | — | LOD 遷移値 | — | — | — | — |
| `gbuffer_ext.vert` | 共通 | — | — | LOD 遷移値 | — | ワールド接線と符号 | 頂点色 | UV1 |
| `skinned_gbuffer_ext.vert` | 共通 | — | — | LOD 遷移値（0） | — | ワールド接線と符号 | 頂点色 | UV1 |
| `gbuffer_ext.frag` | 共通 | — | — | — | — | ワールド接線と符号 | 頂点色 | UV1 |
| `gbuffer_alphaclip_ext.frag` | 共通 | — | — | LOD 遷移値 | — | ワールド接線と符号 | 頂点色 | UV1 |
| `gbuffer_crossfade_ext.frag` | 共通 | — | — | LOD 遷移値 | — | ワールド接線と符号 | 頂点色 | UV1 |
| `gbuffer_dissolve.vert` | 共通 | 変形前の位置 | 保護の重み（0） | LOD 遷移値 | — | — | — | — |
| `skinned_gbuffer_dissolve.vert` | 共通 | バインド姿勢の位置 | 保護の重み | LOD 遷移値（0） | — | — | — | — |
| `gbuffer_dissolve.frag` | 共通 | 変形前の位置 | 保護の重み | LOD 遷移値 | — | — | — | — |
| `skinned_fur_gbuffer.vert` | 共通 | 殻の高さ | 殻の番号 | 殻の総数 | — | — | — | — |
| `skinned_fur_gbuffer.frag` | 共通 | 殻の高さ | 殻の番号 | 殻の総数 | — | — | — | — |
| `object_id.vert` | 共通 | — | — | LOD 遷移値 | インスタンス番号 | — | — | — |
| `object_id.frag` | — | — | — | — | インスタンス番号 | — | — | — |
| `object_id_skinned.vert` | 共通 | — | — | LOD 遷移値（0） | — | — | — | — |
| `object_id_skinned_fur.vert` | 共通 | 殻の高さ | 殻の番号 | 殻の総数 | — | — | — | — |
| `object_id_constant.frag` | — | — | — | — | — | — | — | — |

表の「—」は宣言がない箇所を示す。撮影用 ID の再描画は GBuffer の VS 本体を共有する。通常のメッシュだけが location 12 で番号を渡し、スキンの `object_id_constant.frag` は定数から ID を読む。

インポスターの描画と GBuffer を読む全画面パスには別の割り当てがある。どちらも 13〜15 は使わない。

| ファイル | varying の location と意味 |
| --- | --- |
| `impostor_gbuffer.vert` | 0 ワールド位置、1 四角形の UV、2〜4 回転行列（mat3）、5 物体空間の視線方向、6 前回の原点との差、7 ワールド空間の寸法、8 アトラス情報、9 セル解像度、10 色、11 LOD 遷移値 |
| `impostor_gbuffer.frag` | 0〜11 は `impostor_gbuffer.vert` の出力と同じ |
| `fullscreen.vert` | 0 画面 UV |
| `gbuffer_debug.frag` | 0 画面 UV |
| `gbuffer_aov.frag` | 0 画面 UV |

### 計算スキニングの拡張出力

`SkinningComputePass` は拡張用のパイプラインが使え、処理対象に拡張を持つスキンがあるときだけ、RenderGraph に `Skinning.ExtraVertices`（`RenderGraphResourceNames::SkinningExtraVertices`）を宣言する。拡張のないフレームにはこの資源を追加しない。

拡張の入出力がそろったスキンの dispatch だけが `skinning_compute_ext.comp` を使う。binding 6 の `SourceExtras` から読み、接線の xyz をスキニングしてワールド空間に変換し、w・色・UV1 を保って binding 7 の `ExtraVertices` に書く。w が 0 なら接線の 4 成分をすべて 0 にする。出力は現在のフレーム分だけで、入力の頂点 i を通常の出力と同じ `VertexBase + i` に置く。拡張のないスキンは同じフレームでも `skinning_compute.comp` を使い、拡張の出力には書き込まない。

`SkinningComputeInstance::bHasVertexExtra` は出力の有無を示す。`ExtraVertexAddress` は出力バッファのデバイスアドレスに `VertexBase × 16` バイトを足した値で、出力またはデバイスアドレスがなければ 0 になる。可視バッファの解決はこの拡張出力を読む。RT は読まない。ラスタの GBuffer は VS でスキニングする。

### MegaGeometry と可視バッファの拡張の頂点

MegaGeometry は共有プールの同じバッファ（塊）に、メッシュが常駐する区画と、必要に応じて読み込むページごとの区画を確保する。各区画の末尾に 16 バイト境界から始まる小区画を設け、その区画の頂点と同じ順に `MeshVertexExtra`（接線・頂点色・UV1、1 頂点 16 バイト）を並べる。拡張のないメッシュでは小区画も整列用の余白も設けず、区画の大きさは変わらない。

クラスタの記録にある `GPUClusterData::ExtraVertexBias` は、頂点番号から拡張の位置を求めるための補正値である。`MEGA_EXTRA_VERTEX_BIAS_NONE`（`0x80000000`）は拡張がないことを示す。メッシュの先頭の頂点番号を `meshVB`（`VertexBufferOffsetBytes / 32`）とすると、塊の先頭から数えた頂点番号 `n` は `meshVB` にクラスタの `VertexOffset` とインデックスの値を足したものになる。拡張があれば、その位置は塊の先頭から `16 × (n + meshVB + ExtraVertexBias)` バイトである。

カリングで描画コマンドを直接書き出す `EmitDrawCommand` と、可視クラスタを詰めて書き出す `mega_bin_scatter.comp` は、どちらも `ComputeDrawExtraWord` でコマンドごとの補正値を求める。書き込み先は `MegaGeometryPass` の `m_DrawExtraBuffer`（カリングの set 0 binding 27）で、`drawInfos` と同じ添字 `c` で 32 ビットの値を 1 つずつ書く。`drawExtras[c]` は拡張があれば `meshVB + ExtraVertexBias`、なければ `MEGA_DRAW_EXTRA_NONE`（`0xFFFFFFFF`）となる。

標準の材質を GBuffer に描くとき、`MegaGeometryPass` は拡張を持つメッシュを含む区間だけで拡張版のパイプラインを選ぶ。VS は `megageometry_ext.vert`、FS は通常時に `megageometry_ext.frag`、LOD 遷移時に `megageometry_crossfade_ext.frag` を使う。視界確保の区間とデバッグ表示、対応する拡張版を作れなかった場合には、拡張を読まないパイプラインを使う。

頂点配列から拡張までの距離は区画ごとに違うため、区間全体に共通の第 2 頂点入力を設定できない。そこで拡張版の VS は set 0 binding 29 で `drawExtras[c]` を読み、拡張があれば塊の記憶域の先頭から `16 × (n + drawExtras[c])` バイトの位置を読む。FS に渡す location は 13 がワールド接線と符号、14 が頂点色、15 が UV1 である。同じ区間でも拡張のないコマンドでは接線を 0、頂点色を白、UV1 を 0 とする。

可視バッファの ID を描く `visbuffer_mega.vert` は頂点属性のうち位置だけを読み、拡張版を持たない。ID の描画で書き込むのは三角形の ID と深度だけで、頂点色や UV1 を読み出しても使う処理がない。標準の材質が拡張から使うのは接線だけである。材質の解決時に描画の記録と同じ番号で別の表を引き、そこにあるアドレスを使って接線を読む。可視バッファの解決には計算シェーダーを使うため、材質ごとの断片シェーダーを実行できない。そこで、独自の GBuffer プログラムを使う区間は解決の対象から外し、GBuffer に直接ラスタ描画する。このうち頂点色や UV1 を使う区間は `megageometry_ext.vert` で描く。

可視バッファが on で材質を解決できる通常表示では、`MegaGeometryPass::Declare` がフレームの最初に描画方法を決める。今回の区間を準備する前に、`MegaGeometryResources::GetGBufferProgramMeshCount` で独自プログラムを指定した登録中のメッシュの数を読み取る。数えるのは材質の `MegaMeshMaterial::Program` が標準以外のメッシュである。この数は `CreateMegaMesh` で対象のメッシュを登録するときに増え、解放するときに減る。登録後に材質は変わらない。読み取った数が 1 以上なら、MegaGeometry の全区間を先に GBuffer へラスタ描画する。個体を描くにはメッシュの登録が済んでいる必要があるため、独自プログラムの区間が初めて現れたフレームからそのプログラムで描く。登録中のメッシュは今回描かないものも数えるため、独自プログラムの区間がないフレームでも全区間を先に描くことがある。その場合は描画の負荷が増えるだけで、見た目は変わらない。独自プログラムのシェーダーやパイプラインを準備できなかった区間は標準の材質で描く。この区間は ID の描画にも含めるため、材質の解決結果で GBuffer の値が上書きされる。判定が切り替わると `MEGA_PROGRAM_RASTER active=%u meshes=%u` を出す。`active` は全区間を先に描くときに 1、それ以外は 0 で、`meshes` は判定時に読み取ったメッシュの数である。

全区間を先に描くとき、`MegaGeometryPass` は独自プログラムで描いた区間だけに `VisibilityDrawPlan::Section::bRasterOnly` を設定する。`VisibilityRasterPass` はその区間を ID の描画から外す。独自プログラムの区間が手前にあれば、深度判定で奥の ID も描かれない。`VisibilityResolvePass` は ID のない画素に書き込まないため、独自プログラムの出力が残る。標準の区間で ID がある画素は解決結果で上書きする。

このフレームでは描画コマンドの記録を ID のラスタに移さず、ソフトウェアラスタを使わない（理由は `gbuffer_program`）。2 パスの遮蔽判定に使う階層深度バッファ（HZB）は、MegaGeometry が 1 パス目を描き終えた時点の GBuffer の深度から作る。

可視バッファの ID 画像（`VisBuffer.Id`）だけを読んでも、独自プログラムで描いた区間の ID は得られない。撮影用の `ObjectId` を書き出すときは `ObjectIdMegaRedrawPass` が GBuffer の描画記録を使ってこの区間も再描画し、最終的な深度と一致する画素に物体 ID を書く。

描画の記録 `DrawRecord` は 64 バイトのまま、別の表 `VisBuffer_ExtraVertexAddresses` に記録番号ごとに 8 バイトのアドレス `A` を置く。`A` が 0 なら拡張はない。0 でなければ、位置と同じ頂点番号 `n`（インデックスの値 + 記録の `VertexBase`）を使って `A + 16 × n` から拡張を読む。

| 描画の種類 | アドレスの書き手 | 拡張があるときの `A` |
| --- | --- | --- |
| 通常のメッシュ | CPU が描画の記録と同じ順に転送 | `ProceduralMeshGPUData::ExtraVertexBuffer` の先頭アドレス |
| スキン | CPU が描画の記録と同じ順に転送 | 計算スキニングの拡張出力のうち、そのインスタンスの先頭を指す `SkinningComputeInstance::ExtraVertexAddress` |
| MegaGeometry | `visbuffer_records.comp` が set 0 binding 9 で `drawExtras` を読み、binding 10 で表に書く | 塊の先頭アドレス + `16 × drawExtras[c]`。塊の先頭アドレスが 0 なら 0 |

`VisibilityResolvePass` は計算スキニングの拡張出力があるフレームに限り、RenderGraph に `SkinningExtraVertices` の読み取りを宣言する。`Common/VisibilityResolve.glsl` は set 0 binding 42 でアドレスの表を引く。`A` が 0 でなければ三角形の 3 頂点の接線を読み、ワールド空間で補間する。スキンの接線はすでにワールド空間にある。補間した接線が `HasVertexTangent` を満たすときだけ、ラスタと同じ `BuildVertexTangentFrame` で基底を組む。拡張のない画素や接線が無効な画素では、従来どおり `VisCotangentFrame` でワールド位置と UV0 の微分から求めた余接フレームを使う。

RT の BLAS とパストレーサーは第 1 ストリームの頂点（1 頂点 32 バイト）だけを読み、拡張を参照しない。

### 方向光の影と RT

頂点を動かすプログラムは `GBufferProgramDesc::bDisplacesVertices` を真にして宣言する。`ShadowMapPass` は方向光のカスケード（CSM）で、そのプログラムを指定した材質と拡張頂点バッファがそろう不透明描画だけに拡張版を使う。通常のメッシュなら `shadow_ext.vert`、スキンなら `skinned_shadow_ext.vert` のパイプラインを使う。対応するパイプラインがなければ通常の影を描く。

切り抜きの経路、点光源の影、描画拡張が提出する影の描き手（`ShadowCaster`）、MegaGeometry、インポスターは対象外である。登録済みの `Dissolve` と `fur_shell` はどちらも `bDisplacesVertices` が既定の `false` のままである。

影の拡張版 VS も GBuffer と同じ `TransformVertexTangent` で第 2 ストリームの接線の xyz をワールド空間に変換してから正規化する。w はそのまま保ち、有効な接線がない場合や変換後に正規化できない場合は 4 成分すべてを 0 にする。スキンでは先にパレット内の各ボーンの位置行列の線形部分で接線を変換し、重み付き平均を求める。通常のメッシュでは頂点を変位させるときだけ接線を変換する。どちらも現在は第 2 ストリームの値を頂点位置の計算には使わない。

RT の BLAS は通常のメッシュでは第 1 ストリームの `sizeof(Mesh3DVertex)`、スキンでは変形後の `sizeof(SkinnedOutputVertex)` を stride に使う（ともに 32 バイト）。パストレーサーの `PathTracingClosestHit.glsl` は三角形の辺と UV0 の差分から余接フレームを求める。どちらも第 2 ストリームを読まない。

## シェーダーの再読み込み

新しい描画パスは作成時から `IViewPass::SupportsShaderReload()` で `true` を返し、`OnShadersReloaded(const ShaderReloadSet&)` を実装する。未対応のパスが使うシェーダーが差し替わると、ログに `SHADER_RELOAD_RESTART_REQUIRED pass=<名前> files=<ファイル名,...>` が出る。そのパスは再起動まで前のシェーダーで描く。

開発ビルドでは、`View` と `PostProcessStack` がパス名を指定した `ShaderLoadOwnerScope` の中で各パスの `Initialize` を呼ぶ。`RenderingCoordinator` も同じ方法でオーバーレイのパスを初期化する。そこで `LoadShader` を呼ぶと、`ShaderManager` がパス名をシェーダーの持ち主として記録する。Release では持ち主を記録しない。部品が自分で読むシェーダーを親のパスが `OnShadersReloaded` で扱わない場合は、部品名を指定した `ShaderLoadOwnerScope` でその呼び出しを包む（親の名前で記録すると再起動を促すログが出ない）。

開発ビルド（Debug と RelWithDebInfo）では、入力コンテキスト `Debug` のアクション `ReloadShaders`（既定は F11、`Assets/Config/DefaultInputBindings.json`）か、ImGui の「Engine Statistics」の「シェーダー」欄にある「シェーダーを再読み込み (F11)」ボタンで全件を読み直す。Windows では Game が `RenderingCoordinator::SetShaderFileWatchEnabled(true)` でシェーダーディレクトリの監視も有効にする。GameThread は手動操作やファイルの変更による要求を `FramePacket` に載せて RenderThread に渡す。Release では再読み込みは動作しない。

- RenderThread は再読み込みの要求を受けると、フレームの境界で `WaitIdle` を呼ぶ。差し替えがあれば、フレームの記録を始める前に `View` と `PostProcessStack` の初期化済みのパスに通知する。無効なパスも通知を受ける。`ShaderReloadSet` には差し替わったファイルだけが入り、コンパイルに失敗したものや SPIR-V が前と同じものは入らない。
- `OnShadersReloaded` では `LoadShader` に渡したファイル名を `shaders.Contains(filename)` で照合する。通知には `NormalizeShaderFileName` で `\` を `/` に置き換えたファイル名を使うため、材質の登録時などに外部から受け取ったファイル名も同じ形に直してから照合する。通知時は一致したシェーダーの `ShaderPtr` とそれを使うすべてのパイプラインを手放すだけで、`LoadShader` を呼んだりパイプラインを作ったりしない。パスの `Shutdown()` は呼ばない。
- 通常は次の `Declare` や既存の `Ensure*`・`PrepareResources` で必要になったときに、`LoadShader` で `ShaderPtr` を取り直してからパイプラインを作る。古い `ShaderPtr` を渡すと、デバイスのキャッシュから古いパイプラインが返ることがある。
- 自分の `Declare` より先にほかのパスが準備状況を調べる場合は、`IViewPass::PrepareReloadedShaders` でシェーダーを取り直し、パイプラインを作り直す。例えば `GBufferPass` は `CanResolve` を通じて `VisibilityRasterPass` と `VisibilityResolvePass` の準備状況を調べる。開発ビルドでは、`View` が毎フレームの組み立て時に、有効な `IRenderGraphPass` に対してだけ `PrepareReloadedShaders` を呼ぶ。その後に `RenderGraph::Compile` で全パスの `Declare` を呼ぶ。無効なパスは手放したままにし、次に有効になったときに作り直す。
- コンパイルに失敗したシェーダーは前のものを使い続ける。ログに `SHADER_RELOAD_FAILED file=<名前>` とエラー文を出し、ImGui の「シェーダー」欄にもファイル名とエラー文を表示する。再読み込みごとに `SHADER_RELOAD generation=<n> changed=<k> rebuilt=<m> failed=<f>` をログに 1 行出す。

## Legacy fallback 境界

`SharedResourceRegistry` は主経路ではなく legacy/fallback bridge である。
production deferred pipeline では GBuffer / ShadowMap / Lighting / Forward transparent の registry 登録を無効化し、named resource を正とする。
ただし単体利用や未移行 fallback のため、各 pass の既定値は互換寄りに保つ。

`PresentationComposer` は `PresentationPass` が graph input や blit resource 不足で handle できない場合の legacy fallback helper である。
`RenderFrameExecutor` は graph presentation が handled したときだけ fallback compose をスキップする。
graph presentation も fallback compose も成功しない viewport は presentation 済みとして数えず、次の presentation は clear 判定を維持する。

旧 direct draw fallback は、pass が未登録で draw command だけがある view の互換経路として残す。
RenderGraph 対応済み view では pass chain を登録して graph 経路を使う。

## RHI 境界

- Rendering 層は `RHI::IDevice`、`ICommandList`、`ISwapChain` などの抽象 API だけを見る。
- backend 固有の型は `Library/Core/Private/RHI/<Backend>/` に閉じ込める。
- shaderc/GLSL compiler は `IDevice::CreateShaderCompiler()` で作成する。
- Slang compiler は `IDevice::CreateSlangShaderCompiler()` で作成する。未対応 backend は `nullptr` を返す。
- Rendering 層から `RHI/Vulkan/*` を include しない。

## RenderGraph debug dump

`RenderGraph` は `RGDumpOptions` で text / dot / json の debug dump と debug marker を制御できる。
`RenderingCoordinatorSettings::RenderGraphDumpOptions` または `RenderWorldSettings::RenderGraphDumpOptions` から設定し、`RenderingCoordinator` が内部 `RenderGraph` へ渡す。

主要オプション:

- `bEnabled`: dump 構築を有効化する。
- `bWriteFiles`: `OutputDirectory` へファイルを書き出す。
- `bText` / `bDot` / `bJson`: 生成形式を選ぶ。
- `bDebugMarkers`: command list の debug marker を pass 単位で出す。
- `MaxFrameCount`: file write 対象フレーム数を制限する。
- `FilePrefix`: 出力ファイル名の prefix。

`NORVES_ENABLE_RENDERGRAPH_DUMP` が無効な build では dump 文字列と file write は無効化されるが、`RenderGraphDebugStats` は compile / execute / barrier / transient acquire の確認に使える。

## Resize と Shutdown

- Resize は `RenderWorld::Resize()` で保留し、次の `BeginFrame()` で `WaitForRender()` 後に適用する。
- Shutdown は RenderThread を先に停止し、その後 RenderResources、RenderingCoordinator、RHI 参照を解放する。
- SwapChain 依存リソースは Resize/dirty presentation のタイミングで再作成する。

## Canvas(画面空間の UI)と画面の寸法

- **起動**　Canvas は既定では作らない。`BootConfig::bEnableCanvasView` または `--enable-canvas-view` で有効にする。Game は初期化前の `ConfigureFromArguments` で、`--game-flow`、`--scene=ui-gallery`、`--capture-ui` のいずれかがあるときだけこの設定を有効にする。
- **寸法**　シーンの描画寸法には `RenderScale` を適用する。Canvas とそのカメラの正射影は、`RenderScale` にかかわらず画面の幅と高さに合わせる。
- **合成と表示**　Canvas があるとき、`CompositePass` は `Composite.Color` を Canvas の寸法で作り、寸法の異なるシーンと Canvas のテクスチャを同じ UV で読んで重ねる。Canvas がなければシーンをそのまま通す。表示時は、その出力を UV で読み、出力先のビューポート全体に描く。
- **撮影**　`--capture-png` は Canvas を無効にして最終出力を写す。`--capture-ui` を併用すると Canvas を残し、製品の UI も写す。ImGui のオーバーレイは撮影時には既定で描かず、ランチャーなどが明示的に撮影を有効にした場合だけ描く。
- **入力**　製品の UI の標準順位は `InputRouter::PriorityUI`（500）。ゲーム入力（0）より先に受け取り、オーバーレイ（1000）とデバッグオーバーレイによる入力の遮断（999）がそれに優先する。
- **DPI**　`WinMain` の冒頭でプロセスを Per-Monitor V2 に設定する。`BootConfig::WindowWidth` と `WindowHeight` は起動時のクライアント領域の物理 px 数で、`AdjustWindowRectExForDpi` がその寸法に必要な外枠を求める。`WM_DPICHANGED` を受けると OS が提案した矩形にウィンドウを移す。`WM_SIZE` がクライアント領域の幅と高さを物理 px で保持し、`ApplicationProcessor::ProcessPlatformMessages` がメッセージ処理の直後にメインウィンドウの `IWindow::GetClientSize` でその寸法を読み、`RenderWorld::Resize` へ渡す。`RenderWorld` は寸法が変わったときだけ変更を保留し、次の `BeginFrame` で描画の完了を待つ。その後、`RenderingCoordinator::Resize` がスワップチェーンを再作成し、RenderScale の寸法を更新して Canvas とキャンバスのカメラ、各 View を新しい寸法に合わせて作り直す。スワップチェーンの `OutOfDate` による再作成経路も残る。

## 描画の拡張の段（GR25）

ゲーム側は `RenderExtensionDesc` の `Name`・`Stage`・`Order` と `RenderExtensionFactory` を指定してパスを登録する。`Stage` が決める差し込み位置と書き込み先の例は次のとおり。`ShadowCaster` 以外のパスは `Declare` で RenderGraph 資源の読み書きを宣言し、後続が参照する名前へ接続する。

| `RenderExtensionStage` | 差し込む位置 | 書き込む対象の例 |
|---|---|---|
| `GBuffer` | `FoliagePass` の後、`SSAOPass` の前 | `GBuffer` の色・法線・深度 |
| `AfterLighting` | `LightingPass` の直後、`ShadowProbePass`・`SSRPass` の前 | 照明後の HDR シーンカラー `Scene.Color` |
| `Transparent` | 半透明の `ForwardPass` の後、`DistortionPass` の前 | 半透明合成後の HDR シーンカラー `SSR.SceneColor` または `Scene.Color` |
| `PostTemporalAA` | 後段スタックの `TemporalAAPass` の後 | TAA が有効なら TAA 適用後の HDR シーンカラー |
| `PostTonemap` | 後段スタックの `VignettePass` の後 | トーンマップ・Vignette 適用後の `ToneMappedColor` |
| `ShadowCaster` | RenderGraph のパスとして差し込まず、`View::Render` の直前に RenderThread で束を集める | 太陽の CSM のカスケードと VSM、印のある束は点光源のキューブまたは VSM の面 |

`GBuffer` は、GBuffer を書く最後のパスの後に当たり、`--visibility-buffer` の on / off で位置は変わらない。同じ段の拡張は `Order` の小さい順に並び、同じ `Order` なら登録順に並ぶ。

パス名の規約は `Ext.<Game>.<Name>` とする。`Ext.` で始まらない名前と、登録済みまたは保留中の同名パスは拒否される。`ShadowCaster` 以外の段は `IViewPass` と `IRenderGraphPass` の両方を実装したパスだけを登録でき、レガシー経路のパスは拒否される。ファクトリは生成関数ポインタと `context` の組であり、登録時に一度呼んで返された実体の型を検査し、初期化せず破棄する。実際の差し込みや再構築でも呼ばれるため、`context` は登録解除の反映まで有効に保ち、ファクトリから登録表へ再入しない。

登録・解除・有効状態の変更は GameThread から `Register`・`Unregister`・`SetEnabled` で行い、mutex で守られた保留の列に積む。初期化の窓では即時に反映され、モジュールの登録と `OnPostInitialize` の後、ゲームスレッドが走り出す前に `CloseInitializationWindow` で窓を閉じる。呼ばれない場合は最初の `ApplyPending` で閉じる。以後、通常の登録操作による `m_Passes` と後段スタックの変更は RenderThread の `SceneView::Render(ViewRenderContext&)` 冒頭の `ApplyPending` で行う。`SetupDeferredPipeline` で組み直す場合は末尾の `ReinsertAll` が登録済みの拡張を入れ直し、既にある実体は重複して挿入しない。

拡張パスは守りの包みを通して呼ばれる。`Initialize` の失敗や `Setup`・`Declare`・`Execute` などで発生した例外はそのパスの実体だけを無効にし、失敗のログをその実体につき一度だけ出す。失敗を `View::Render` に伝播させず、ほかのパスの描画を続ける。後段スタックの初期化後に拡張が追加された場合も、`View::Render` が未初期化のネイティブパスを初期化してから RenderGraph に追加する。

ゲーム側の窓口には `RenderWorld::RegisterRenderExtension(desc, factory)` などがある。描画モジュールは `IRenderModule::RegisterRenderExtensions(RenderExtensionRegistry&)` でも登録でき、この関数はモジュールのインストール後に一度呼ばれる。

`SetupPathTracingPipeline` の経路には拡張を挿入しない。セットアップ時に登録があればその時点で、なければ後から初めて登録された時点で、登録表につき一度だけ警告を出す。

被写界深度の `DepthOfFieldPass` と動きぼけの `MotionBlurPass` は `SetupDeferredPipeline` で、検証用パスの後・後段スタックの前に、この順で追加される。パイプラインの組み直し時にも追加される。

### 影を落とす物の段（ShadowCaster）

- 登録する `Stage = ShadowCaster` の `IViewPass` は `IRenderExtensionShadowCaster` も実装する。実装していなければ登録を拒否する。RenderGraph にパスを差し込まず、`Order` の小さい順、同値なら登録順に集める。
- RenderThread の `SceneView::Render` は、パスがある場合に毎フレーム Viewport ごとに `View::Render` の直前で一覧を空にし、有効な拡張に `SubmitShadowCasters(context, sink)` を呼ぶ。初期化の失敗や提出中の例外はその拡張だけを無効にし、提出中に例外が起きた場合はその拡張が途中まで追加した束とインスタンスを取り除く。登録解除や終了時には初期化を試みた拡張の `Shutdown` を呼ぶ。パストレーシングの経路では集めない。
- `RenderExtensionShadowCasterBatch` の頂点は `Mesh3DVertex`（位置 3・法線 3・UV 2 の 32 バイト）、インデックスは 32 bit。`FirstIndex` と `IndexCount` はインデックス単位で、`IndexCount` は 0 より大きい 3 の倍数。`VertexOffset` は頂点単位の開始位置で、`LocalBounds` は全頂点を含むローカルの境界とする。
- `Instances` は `MeshProxy::WorldTransform` と同じワールド行列の配列で、`Submit` の呼び出し中だけ有効ならよい。`Material` が無効なら不透明、Masked なら切り抜きに使う。`CoverageMultiplier` が負なら材質の値を使い、`bPointLightShadow` は既定で false。`Key` は拡張内で束ごとに異なる安定した値とし、0 なら提出順を使う。`ContentRevision` は頂点やインデックスの中身を変えるたびに増やす。鍵と版は VSM のキャッシュの無効化に使う。
- 受理した束は View の描画中、頂点・インデックスの `RHI::BufferPtr` を保持するため、拡張は自分の参照を手放せる。参照がなくなった資源の破棄時期は RHI が管理する。頂点・インデックスのバッファにはそれぞれ `VertexBuffer`・`IndexBuffer` と `StorageBuffer` の用途を付け、VSM 用に装置のアドレスを取れるようにする。アドレスを取れない束は VSM では省かれる。
- `Submit` はバッファの有無、インデックス数、インデックス範囲、開始位置の頂点 1 個が頂点バッファに収まること、境界の妥当性と有限性、空でないインスタンス、束とインスタンスの上限、ワールド行列の有限性を順に検査する。GPU 内のインデックス値までは検査しない。不正な束は捨て、ログ有効時は理由ごとに拡張につき 1 回だけ警告する。上限は一覧全体で `RENDER_EXTENSION_SHADOW_CASTER_MAX_DRAWS` の 4096 束と `RENDER_EXTENSION_SHADOW_CASTER_MAX_INSTANCES` の 65536 インスタンス。
- CSM の `ShadowMapPass::PlanShadowFrame` は各インスタンスの境界球をカスケードの深度範囲の入力に足す。各カスケードにかかるインスタンスを、UBO の `world` と `worldSource` を使い 1 インスタンスにつき 1 描画で描く。Masked は G5-GR27 の切り抜きパイプラインを使い、必要な資源が使えなければ不透明で描く。ログ有効時、件数が変わると `CSM_EXTENSION_CASTERS c0 c1 c2 c3 masked fallback omitted` を出す。
- 点光源のキューブでは `bPointLightShadow` が true の束だけを対象とし、光源と各面の境界判定を通ったインスタンスを同じ形で描く。ログ有効時、件数が変わると `POINT_SHADOW_EXTENSION_CASTERS draws masked fallback omitted` を出す。
- VSM の `VirtualShadowMapPass::CollectCasters` はスキニングの後・草の前で、`PlanProceduralChunks` と `AppendProceduralInstance` により束を三角形 128 個以下の手続きメッシュの塊にする。新しい `RecordKind` は追加していない。Masked は `AppendMaskedCasterDraw` で切り抜きの範囲を作るが、材質の資源が使えない場合や範囲の上限を超えた場合は不透明になる。印のない束は太陽の段だけ、印のある束は点光源 VSM が有効なら点光源の面にも写る。鍵・版・行列などをキャッシュの無効化の入力にする。ログ有効時、件数が変わると `VSM_EXTENSION_CASTERS draws instances chunks masked_chunks skipped point_draws` を出す。草などと共有する `MAX_CASTER_CHUNKS`（32768）の上限を超えた塊は捨て、`VSM_CASTERS` の `dropped` に数える。
- 最初から拡張の束が 0 件なら、境界・記録・描画・拡張のログは増えない。一度束があった後に 0 件になった場合は、件数の変化を知らせるログが出ることがある。
- 拡張は影のマップに直接描かない。CSM とキューブのレンダーパスは消去を前提とし、描画は `FrameCommand` 経由で記録される。VSM の物理ページも塊の展開と `atomicMin` による専用の流れで描く。
- この束は RT の影・DDGI・RTGI・パストレーサーには渡らない。MegaGeometry と草の株の専用経路も変わらない。CSM とキューブでは描画ごとに UBO の枠と記述子を使い、枠が足りない場合などは描画が省かれる。

### 拡張データ枠

- キーは `inline constexpr RenderExtensionDataKey<MyParams> kMyKey{Identity::Literal("MyKey", sizeof("MyKey") - 1)};` の形で定義する。値の型 `T` は trivially copyable とする。
- GameThread から `RenderWorld::SetExtensionData(key, value)` または `SetExtensionArray(key, values)` で設定する。バイト列の入口は `SetExtensionBytes`、削除は `RemoveExtensionData(key.Name)`。いずれもロック無しの GameThread 専用で、次の `FramePacket` から反映される。
- 値は不変の `RenderExtensionBlob` として保持する。`LayoutHash` は型名・サイズ・アラインメントのハッシュ、`Count` は要素数、`Revision` は更新の識別値。同じ名前への Set でレイアウト・要素サイズ・要素数・全バイトが前回と一致すれば、同じブロブと `Revision` を使い回す。
- `SnapshotSceneParameters` は `Scene.Extensions` へ共有ポインタだけを写す。変わらないフレームのデータ本体のコピーは 0 で、RenderThread はパケットが共有する不変の値を読む。
- RenderThread のパスは `context.FindExtension(key)` で値、`context.FindExtensionArray(key)` で配列を借用する。`LayoutHash` が合わなければ値は `nullptr`、配列は空の `Span` を返し、ログ有効時はブロブごとに一度だけ警告する。借用はそのブロブの共有参照が保持されている間だけ有効。
- パスはブロブの `Revision` を比較し、必要なときだけ GPU へアップロードする。

### 拡張データと履歴の約束

- GPU 資源をブロブに入れない。GameThread は GPU に触れない。
- MB 級の配列を毎フレーム Set しない。同じバイト列でも比較の費用は掛かる。
- 1 つの View に複数の Viewport があると、パスは Viewport ごとに `Declare`・`Execute` される。パス内の履歴は Viewport の id で分ける。
- 拡張データの変化は `ComputeSceneRevisionHash` に含めず、それだけでは RTGI・DDGI の履歴をリセットしない。

### 拡張パスの時間（ExtensionFrame）

`ViewRenderContext::ExtensionFrame`（`RenderExtensionFrameInfo`）は、描画するパケットのゲーム時間と、最後に描いたパケットの時間を渡す。

| メンバ | 意味 |
|---|---|
| `FrameNumber` | パケットのゲームのフレーム番号 |
| `GameTotalTime` | パケットに記録したゲームの累積時間（秒） |
| `GameDeltaTime` | パケットに記録したゲームのフレーム時間（秒） |
| `PreviousRenderedTotalTime` | RenderThread が最後に描いたパケットの `GameTotalTime`。初回は `GameTotalTime - GameDeltaTime` |

- `ViewRenderContext::DeltaTime` は通常 RenderThread のフレーム時間であり、ゲームの dt ではない。ゲーム時間には `ExtensionFrame` を使う。決定的撮影時は `DeltaTime` もパケットの固定刻みに置き換わる。
- `PreviousRenderedTotalTime` は `RenderedObjectHistory` が渡す値で、描画がゲームのフレームを飛ばしても、物体の前の位置を最後に描いたフレームへ付け替える処理と同じ基準になる。

### TAA と半透明

`Scene.Reactive` は TAA 前の半透明による被覆率を R8_UNORM で表す。ForwardPass は材質の `bWritesReactive` の印のある半透明の描画だけを、主の描画の後に Scene.Reactive へ同じブレンドで描き直し、Transparent 段の拡張パスは `ReactiveTargetBinder` で書ける。
TAA はリアクティブに応じて現在の色の割合を 1 へ寄せ、前フレームのリアクティブを専用の R8 履歴で減衰させながら持ち越す。色の履歴を収める箱の半幅は現在のリアクティブで広げる。
雨や粒子は `PostTemporalAA` 段で TAA の後に合成することを推奨する。この経路ではリアクティブも velocity も要らない。
リアクティブは湯気など TAA の前に描く半透明に使う。

### 拡張パスの補助

- `GBuffer` の段では `GBufferTargetBinder` を使える。パスの `Initialize` でデバイスを渡し、`Declare` で 5 枚の色と深度の Load/Store を宣言する。`Execute` で `Prepare` が成功したら `BeginRenderPass(GetRenderPass(), GetFramebuffer())` へ進む。描画先が替わると Framebuffer、形式が替わると RenderPass も作り直す。RenderPass が替わったらパス側のパイプラインも作り直し、`Shutdown` では `Reset` する。
- `PostTemporalAA` の段では `ResolveHdrChainHead(builder)` が `SSR.SceneColor`、次に `Scene.Color` の順で存在する資源名を返す。どちらも無ければ空の `Identity` を返す。アクセスは宣言しないので、パス自身が戻り値を使って必要な読み書きを宣言する。

## RT の無い経路（必須）

- 新しい描画の機能は、RT（加速構造・レイクエリ・RT パイプライン）の無い GPU でも描ける経路を必ず持つ。RT の経路は上乗せとして足し、RT が無いとフレームが壊れる形や、機能が黙って消える形にしない（RT が無いことで機能を切るときは、理由をログに出す）。
- 分岐は `IDevice::GetCapabilities()` が返す `DeviceCapabilities` の `RayTracing`（`RayTracingCapabilities` の `bAccelerationStructure`・`bRayQuery`・`bRayTracingPipeline`）で行い、DDGI のように機能によっては `DeviceCapabilities` のほかの値（`bBufferDeviceAddress`・`bShaderInt64` など）も合わせて見る。GPU の型番や種別（離散か統合か）では分けない。
- 今ある例:
  - DDGI: `DDGIProbePass` と `LightingPass` の `SupportsDDGILighting` は、`RayTracing.bAccelerationStructure`・`RayTracing.bRayQuery` と、`DeviceCapabilities` の `bBufferDeviceAddress`・`bShaderInt64` の 4 つがそろうときだけ DDGI を使う。
  - RT の影: `RayTracingShadowPass` は、`bAccelerationStructure`・`bRayTracingPipeline` が無ければパイプラインを作らない。
  - パストレーサー: `PathTracingPass::IsSupported` が偽なら、`RenderingCoordinator` が警告を出して既定の Deferred の経路で描く。
- 対応の段（RT の無い離散 GPU・統合 GPU）は [`Docs/Platform/HardwareRequirements.md`](../Platform/HardwareRequirements.md) を見る。

## 今後の拡張方針

- pass 間の texture state と lifetime は RenderGraph を正とし、`SharedResourceRegistry` へ戻さない。
- frames-in-flight を増やす場合は、command buffer、descriptor、uniform allocation、resource retirement を frame index 単位で分離する。
- RHI コメントや型名には backend 固有語を出さず、backend 実装ファイル内でだけ Vulkan/DX へ変換する。
