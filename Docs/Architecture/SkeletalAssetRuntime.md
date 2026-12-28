# 統合骨格資産のevent-driven CPU runtime

SkeletalAssetRuntimeは独立instanceであり、製品loop/GPU/M9を自動駆動しない。所有者がRegistry、JobSystem、immutable AssetSystemと明示owner threadを一度Bindする。

## ロードと通知

LoadAsyncはowner限定。論理UTF-8 pathを厳密検証・正規化し、同snapshot/pathの未配送groupへ合流する。group IDはinstance内で非再利用・非wrap。拒否はID0でcallback無し。実finite TaskはP1のCPU解析だけを行い、外側catchで非std例外やlogging例外も型付き失敗にする。

完了eventは事前確保requestのintrusive ready slotへ一度linkする。worker/Task cancel/登録callerからconsumerを呼ばず、Resourceも作らない。全Pendingの状態pollはしない。handoff終了counterはTaskのterminal stateとは別であり、requestの一時参照を解放した最後に減らす。

ownerのFlushCompletedでP2aの未登録組立→4型Registry一括公開を行い、delegateをlock外で呼ぶ。通常失敗もtyped completionを一度配送する。成功aggregateは全clipを保持し、消費者は強参照をcopyして寿命を延長する。runtimeはFinished後に永久strong cacheを持たない。

## batchと再入

maxLoadsはgroup配送pass数でありcallback数/時間ではない。0はFlush開始時にreadyだった全group。入口でPendingCallbacksとBatchCallbacksを分け、callbackから同group・選択済み別groupへ追加した購読も次Flushに回す。新規load/cachehitも同様。再入FlushはReentrant、active snapshot変更はBusy。

callback予約をState mutex内で行い、それを開始境界とする。予約後にCancel/Closeが来てもその1呼出は完走できる。callback例外はsubscriberごとに捕捉し、残りの正常配送とcleanupを進める。Delegate member targetは非所有なので、未開始通知の取消だけで実行中targetの破棄が安全になるとは限らない。

## 取消と終了

Cancelはgroupの未予約通知を抑止し、同じgroupである場合だけByKeyを外す。ByIdは配送/cleanupまで残す。Task取消はState lock外。assembly前後とcommit前で取消/閉鎖/snapshot/sessionを検査し、最後の検査とP2a commitはState→Registryの順にlockを保持する。取消が先なら登録0。commitが先ならbundle全部が公開済みで、後勝ち取消はそれをrollbackしない。

Closeは受付を閉じ、既存Owned listからTaskを一つずつpinしてlock外で取消す。追加vector確保やTask/consumer終了待ちはしない。ただしmutex獲得待ちはあり、lock-freeや時間上限ではない。Drainはclosedのみで、admission/terminal handoff/Flush/callback/cancel pin終了後に既存requestを一つずつlock外で破棄する。cleanup中の新Cancel/Closeは所有を取り直さず、複数Drainは一つのcleanup完了を待つ。

自身のcallback/active操作内DrainはDeferred。外側で改めてDrainedを確認する。callbackからruntime自身を同期破棄する運用は非対応。Registry/JobSystemの寿命とInitialize/Shutdown排他はDrainedまでcallerが保持する。DrainはJobSystem全体のqueue空や全TaskPtr物理破棄を保証しない。

## cache-domainと世代

Registry mutex内の専用counterでsession/ordinalを発行する。ResourceIdや架空Resourceは使わない。keyはsession:domain:snapshot-generation:default:pathの実文字列。in-flight索引はIdentityを使い、Identityの保持viewと入力key、既存Requestの完全keyをそれぞれ照合する。hashだけで合流せず、不一致は拒否する。同Registry内の別runtime・再生成・新sessionを混同しない。別runtime間の同snapshot共有は今回保証しない。

SetSnapshotはownerかつ完全idle限定。同pointerは無変更、別pointerは世代を非wrapで進める。旧資産の利用者参照は保持する。cache hitも遅延通知で、配送中だけaggregateをpinする。外部参照解放後は既存Registryの2sweep GCで回収し、次回は新ResourceId/handle世代になる。

## 有限性と検証範囲

group/subscriber/path/key/clip/Registry cloneメタデータに有限上限を置く。P2aのshadow copyは追加ごとO(既存pool)であり高スループット/RSS/時間上限を保証しない。Closeの既存list再走査も件数依存である。

一般Taskの任意worker/先行handler例外、OS同期障害、異常capture destructor、任意Registry並行破棄は契約外。実allocator全域のOOMやGPU/実キャラ品質も保証しない。

worker/handlerがSubmit返答より前に完了しても、受理確定後の公開と通知は各1回とする。commit中はState mutexを保持し、Registryの読取待機でState gateを代用しない。

既知の入口制約: 現AssetManifestのJSON文字列取得はASCII限定で、非ASCIIのlogical_pathを拒否する。runtimeはUTF-8の構文を厳密検証するが、非ASCII論理pathのcooked読込成功までは保証しない。ASCII manifestを読み込み、合法UTF-8の未登録pathはResolveRejectedとして一度通知する。GR84のUnicode物理locatorの検証とは別の境界である。manifestのUTF-8化は、旧拒否契約/lookup/cook互換を扱う独立変更として残す。

## slot ごとの材質の組み立て

3 資産の split の `SkinnedMeshResource` は、MATS の材質 record と 4 つの論理パス（albedo・normal・arm・emissive）を slot の名前と並べて保持する。`GetSlotMaterialSources` は `GetMaterialSlots` と同じ slot 順で返し、旧経路と `Unload` 後は空になる。`GetSplitMeshGeneration` は `SetSplitMesh` の成功と `Unload` ごとに進む資産の世代である。

`ResourceIO::SkinnedMaterialBuilder` は `RenderResources` を借用し、構築時に明示した owner thread（GameThread）だけで `Build`・`Bind`・`Collect`・`Clear` を受ける。破棄も owner thread で行い、`RenderResources` は builder より長く生かす。

`Build` は slot ごとに、record と 4 つの論理パスを受ける skin 用の `BuildImportedMaterialStaging` の多重定義を使い、静的と同じ `ValidateImportedOpaqueMaterial` で検査する。続いてスキンで表せない Mask・両面・AO texture を使う場合の恒等でない `occlusionStrength` を拒否する。

次に cooked の texture を解決して検査する。基本色と発光は RGBA8 か BC7 を受け付ける。設定によって sRGB を Linear に読み替えるため、どちらの色空間も通す。法線は Linear の RGBA8 か BC5、ARM は Linear の RGBA8 か BC7 に限る。いずれも 1 層で、1×1 までの mip が揃い、各 mip の寸法とブロック単位で求めたバイト数が合うことを確かめる。
不透明な材質の基本色は RGBA8 のときだけ全 mip の全画素で alpha が 255 かを調べる。BC7 では cook 時に圧縮前の alpha を 255 に揃える。骨格モデルの cook は基本色と発光に BC7 sRGB、法線に BC5 Linear、ARM に BC7 Linear を使う。静的モデル用の `--model-textures=rgba8` は指定できない。

ARM が RGBA8 なら使う成分だけを R8 に分ける。BC7 なら定数の成分も焼き込んだ 1 枚をそのまま `ORMTexture` に入れる。発光画像は nits が正でパスがあるときに読み込み、handle を `EmissiveTexture` に入れる。0 nits では読み込まない。

`Build` は材質を作り始める前に `IsMaterialVirtualTextureEnabled()` を 1 回読む。基本色・法線・ORM・発光の各画像について、CPU での検査と世代の再確認を終えてから読み込み方を決める。設定が有効で、画像がタイル配置（NVTEX v0.2）かつブロック圧縮なら、共通の `LoadMaterialTextureAsync` に読み込みを任せる。装置が対応していれば、必要なタイルだけを GPU に載せる仮想テクスチャ（VT）を使う。設定が無効か、画像が条件を満たさない場合は、材質を作る前に画像全体を GPU に載せる（全常駐）。資産プレビューのシーンは設定を切っているので全常駐になる。

VT を要求する枠の handle は無効のまま `Materials().Create` に渡し、画像を待つ間は描画側の既定のテクスチャを使う。発光画像を待つ間は材質全体が一様に光らないように、発光色と nits をともに 0 にする。`SkinnedMaterialSlotResult::CreateData` は作成時の値を保つ。

全 slot の作成を終えてから、作成に成功した材質に限って VT を要求する。同じ論理パスの画像は 1 回の `Build` につき 1 回だけ要求する。同じ slot 内でも別の slot でも、その画像を使う枠は 1 つの handle を共有する。別の mesh の `Build` とは要求も VT も共有しない。

画像が届くと、builder はその画像を使う各材質の `MaterialCreateData` の写しに handle を入れる。発光画像なら発光色と nits を元に戻す。法線は作成時も差し替え時も RHI 形式が `BC5_UNORM` のときに `bNormalTwoChannel` を立てる。`Materials().Update` で同じ `MaterialHandle` のまま材質を更新するので、`Bind` のやり直しは要らない。

装置が VT に対応しない、VT を作れない、またはミップテイル（最も粗い mip のまとまり）が常駐しないときは、共通処理が `VT_FALLBACK` の警告を出して全常駐で読み直す。全常駐でも読めなければ論理パスを添えてエラーを 1 回記録し、slot の状態は `Created` のまま既定のテクスチャを使い続ける。発光画像が届かなければ発光は 0 のままになる。

材質の作成に失敗したときはその slot の状態と理由を返し、ほかの slot の作成を続ける。slot の状態は `Created`・`InvalidMaterial`・`Unsupported`・`TextureFailed`・`CreateFailed` で、1 つでも失敗すれば全体は `PartialFailure` になる。slot 0 の既定の材質には落とさない。

理由は `imported_opaque: ` に名前を続ける。静的と共通の材質検査には `layout`・`shading_model`・`invalid_material_values`・`logical_path`・`alphaMode_blend_unsupported` がある。texture の解決・検査には `cooked_texture_required`、`texture_profile`・`texture_mip_count`・`texture_mip_dimensions`・`texture_mip_bytes`・`texture_incomplete_mip_chain`・`opaque_albedo_alpha_requires_shader_support` などがあり、理由には ` role=albedo|normal|arm|emissive` が付く（`|` は候補の区切り）。

スキン側で追加する理由は `alphaMode_mask_unsupported`・`doubleSided_unsupported`・`occlusionStrength_requires_shader_support`・`texture_exception`・`material_create`。texture の作成時には `texture_generation_changed`・`texture_finalize role=albedo|normal|arm|emissive` も返す。`texture_finalize` の `arm` は BC7 の場合に限る。RGBA8 の ARM を R8 に分けて作るときだけ `arm_channel_finalize`・`arm_channel_owner`・`arm_channel_pointer` を返す。

builder の項目は mesh の弱参照と世代を保持し、作った材質、受け取った VT、RGBA8 の ARM から分けた R8 texture を所有する。同じ mesh・同じ世代の 2 回目の `Build` は以前の結果を返し、作り直さない。基本色・法線・発光と BC7 の ORM が全常駐の場合は texture のキャッシュが handle を所有する。

`Collect` は mesh が破棄された・読み込み済みでない・世代が変わった項目を離す。`Clear` と builder の破棄では全項目を離す。各項目は材質を全て解放し、所有する VT を 1 枚ずつ `Textures().ReleaseTexture` で返し、R8 の所有を離してから材質の更新に使う状態を手放す。通知側はこの状態への弱参照だけを持つ。画像を待つ間に項目を離すと、共通処理が要求を取り消して届いた VT を返し、材質は更新しない。

`Bind` は component の mesh と結果の資産 ID・世代を照合し、作れた slot だけ `SkinnedMeshComponent::SetSlotMaterial` する。split の mesh は `Load` で描画 lease を出す。`SetSlotMaterial` はその handle で slot 材質を結ぶので split の mesh でも成功し、`Bind` は作れた slot を `Bound` にする。`BuildSkinnedMeshProxy` は MATS の slot 数の材質で proxy を作れる。`Unload` と `SetSplitMesh` による差し替えでは `ReleaseAssetLease` で lease を離し、component は古い handle の slot 材質を返さない。slot 0 を含む上書きは描画 lease の handle に結び付き、共通材質はそのまま保持される。世代が変わった場合や資産を差し替えた場合は、`SetMaterial` か `MaterialTexture` で決めた共通材質を使う。`RigSplitAssetAccess::Matches` は mesh が lease を持ち、その handle の ID が mesh の `ResourceId` と一致することをキャッシュヒットの条件にする。

スキンの GBuffer は材質の BaseColor を読まないため、色は cook の焼き込みに頼る（[CookedMaterialV1.md](CookedMaterialV1.md)）。`MaterialCreateData` には staging の BaseColor をそのまま入れる。

取り込みの既定の `doubleSided` Auto は開いた形に両面を付けるため、その slot は `doubleSided_unsupported` で失敗する。スキンの資産は取り込み設定に `"material":{"doubleSided":"force_false"}` を置く。

複数材質でもslotの数・名前・`MaterialCreateData` の値を保持し、MASK と texture の解決の失敗は該当 slot だけを失敗させる。資産の解放後は `Collect` で材質を回収する。GPU の描画・実物の見た目は未確認。

## 確認用のシーン asset-preview

`asset-preview` は開発ビルド（Debug・RelWithDebInfo）だけの資産確認用シーンで、ランチャーのカード「資産の確認」から入る。Release には含まれない。直接入る場合は `--scene=asset-preview` を指定する。資産を指定しない場合は `ASSET_PREVIEW_EMPTY` を記録する。

### 起動引数と視点

値を取る引数は `=` の後に値を書く。`--asset-preview-skeleton-lines` と `--imgui` は値を付けずに指定する。論理パスには元の glTF/GLB に対応する名前を使う。cooked の物理ファイルや package のパスは指定しない。

| 引数 | 動作 |
| --- | --- |
| `--asset-preview-model=<論理パス>` | 静的モデルを追加する。繰り返し指定でき、`RenderResources::MegaGeometry().LoadModelAsync`（内部は `ModelAssetRuntime`）で読む。 |
| `--asset-preview-skeletal=<論理パス>` | 骨格つきの資産を追加する。繰り返し指定でき、`SkeletalAssetSession` の runtime の `LoadAsync`（単一パスの NVSKEL の経路）で読む。 |
| `--asset-preview-clip=<クリップ名>` | 骨格つきの資産ごとに、指定した名前に一致するクリップが 1 本だけあれば再生する。引数を省略した場合や、1 本に特定できない場合はバインド姿勢にする。 |
| `--asset-preview-time=<秒>` | 指定クリップをこの時刻で止め、撮影の姿勢を固定する。省略時は先頭から繰り返し再生する。 |
| `--asset-preview-turntable=<度/秒>` | 全資産の回転台の初速を -3600～3600 度/秒で指定する。Y 軸を中心に回り、負の値で逆回りになる。0 を指定するか引数を省略すると停止する。 |
| `--asset-preview-skeleton-lines` | 骨格つきの全資産に関節を結ぶ線を表示する。撮影時にも線が写る。 |
| `--imgui` | ImGui を有効にしたビルドで「資産プレビュー」窓を開き、表示中の版、再読み込みの段階、最後の失敗を確認する。ファイルの監視はこの引数を省いても動く。 |

骨格つきの資産は既定で cooked を使う。cooked が無い資産を glTF/GLB から直接読む場合は `--allow-loose-skeletal` も指定する。[SkeletalAssetLoader.md](SkeletalAssetLoader.md) の規則どおり、manifest・variant の欠落による loose の解決だけを許し、壊れた cooked から loose へは切り替えない。

視点は `--scene-view=<名前>` で指定する。自由飛行カメラで移動でき、`--capture-views=front,side,close,top` を使えば 1 回の起動で複数の視点を撮影できる。

| 視点 | 位置・向き |
| --- | --- |
| `front` | 既定。+Z 側から正面を見る。 |
| `side` | +X 側から横を見る。 |
| `close` | 並びの中央の資産へ寄る。 |
| `top` | 真上から見る。 |

次の指定は起動を止め、`ASSET_PREVIEW_ARGS_INVALID` を記録する。

- 未知の `--asset-preview-*`、空のパス、同じ種類での同じパスの重複。
- `--asset-preview-clip`、`--asset-preview-time`、`--asset-preview-turntable`、`--asset-preview-skeleton-lines` のいずれかを 2 回以上指定。
- 空のクリップ名、時刻、回転速度。空白だけの値も空とみなす。
- 有限の数として読めない時刻や回転速度。
- 0～100000 秒の範囲外の時刻、または -3600～3600 度/秒の範囲外の回転速度。
- `--asset-preview-skeleton-lines=` のように `=` を付けた指定。右辺が空でも拒否する。
- clip を指定しない time、skeletal を指定しない clip。

`--scene` で別のシーンへ直接入る際に asset-preview の引数があれば、`ASSET_PREVIEW_ARGS_IGNORED` の警告を記録する。

### ImGui の窓

ImGui を有効にした開発ビルドで `--imgui` を付けて起動し、シーンに入ると「資産プレビュー」窓が開く。読み込みが済んだら「資産」で操作するモデルを選ぶ。

静的モデルでも骨格つきの資産でも、資産の見出しと「資産の数」で読み込み時間を確認できる。「読み込み」には、その資産の読み込みを要求する直前から完了通知を受け取るまでの時間（ms）が出る。同じ資産をすでに読み込んでいてすぐに通知が届くと、値は 0 ms に近くなる。

静的モデルに限り、ログに記録があれば「読み込みの最終処理」に最終処理の所要時間（ms）も表示する。時間の記録がない項目には「記録なし」と表示する。

| 項目 | 操作・表示内容 |
| --- | --- |
| 版・再読み込み・最後の失敗 | 選んだ資産の表示中の版、段階（待機中・焼いている・読み込み中・無効）、試行回数、最後の焼き直しにかかった時間を表示する。無効ならその理由、失敗したときは理由と AssetCook の出力の末尾も表示する。 |
| 回転台 | 選んだ資産の回転速度を変える。「回転を一時停止」で止め、「角度を 0 に戻す」で初期の向きに戻す。 |
| 表示モード | シーン全体を「通常」「ワイヤ」または G バッファの「基本色」「法線」「材質」「深度」に切り替える。シーンを出ると入場時の表示に戻る。 |
| 全資産の骨格の線を表示 | 骨格の線を一括で表示・非表示にする。骨格つきの資産を選ぶと、その資産の線の本数も分かる。 |
| クリップ | 骨格つきの資産では「クリップ名」に全クリップを元の添字順に表示する。添字は 0 から数え、表示は `#<添字> <名前>`、名前がなければ `#<添字> （名前なし）` となる。同じ名前のクリップや名前のないクリップも添字で見分けて選べる。「バインド姿勢」にも戻せる。クリップの再生・停止、再生速度（0～4 倍）、ループ、時刻を指定できる。 |
| テクスチャのチャンネル | 選んだテクスチャを画面右下の板に表示する。ウィンドウの大きさを変えても板は右下にとどまる。元の色（RGBA）と各チャンネル（R・G・B・A）を切り替えられる。「隠す」で板を消し、「表示」で再び表示する。 |
| 資産の数 | 選んだ資産の三角形・頂点・サブメッシュ・材質スロット・関節の数やテクスチャの情報を表示する。全クリップを 0 から始まる元の添字順に `#<添字> <名前>` の形で表示する。名前がなければ `#<添字> （名前なし）` と表示する。同名や無名のクリップも、ここで確認した添字を使って「クリップ名」で選べる。全体の資産数、三角形と頂点の合計、テクスチャの推定 VRAM 使用量も分かる。 |
| 制約の違反 | 関節数（128）、1 頂点に影響する関節数（4）、材質スロット数（8）、サブメッシュ数（8）の上限を超えた資産のパスと、該当項目の値・上限を表示する。上限を超えて読み込みを拒否された骨格つきの資産も、パスと該当項目の上限を表示する。 |
| 読み込めなかったもの | 読み込めなかった資産のパスと理由を表示する。指定したクリップが見つからないときは、資産のパスに続いて理由とクリップ名を表示する。 |
| ファーと濡れの調整値 | グループ名に `fur` または `wet` を含む調整値を大文字・小文字を区別せずに探し、読み取り専用で表示する。編集には「調整値」窓を使う。 |

起動引数 `--asset-preview-clip=<クリップ名>` は名前で検索するため、資産内で名前が重複するクリップや名前のないクリップは選べない。

画面右下の板には Canvas が必要になる。`--scene=asset-preview --imgui` で直接入るときと、`--imgui` と `--asset-preview-*` の引数を付けてランチャーを起動するときに、このシーン用の Canvas を作る。撮影や自動実行、複数のシーンを順に巡る確認では作らない。起動時に別の指定で作成済みの Canvas があれば、そのまま使う。

### 元のファイルの変更で焼き直す

ビューアは配置できた資産の元のファイルを監視する。内容が変わると AssetCook で焼き直し、新しい版を読み込んで表示を差し替える。焼き直し、読み込み、差し替えのどこで失敗しても、前の版を表示し続ける。

#### 監視するファイル

監視が動くのは Windows の開発ビルド（Debug・RelWithDebInfo）で統計が有効なときだけ。`CookedOnly` では `ASSET_VIEWER_RELOAD_DISABLED reason=cooked_only` を記録し、監視を始めない。それ以外のモードで統計が無効なら `ASSET_VIEWER_RELOAD_DISABLED reason=watcher_unavailable` を記録する。Release にはこのシーン自体が含まれない。

- 資産のルートを基準に論理パスから求めた元の `.gltf` または `.glb`。
- 元のファイルと同じ場所の取り込み設定 `<元のファイル名>.import.json`。`model.gltf` なら `model.gltf.import.json` が対象で、監視開始時になくても後から追加すると検知する。
- glTF の `buffers` と `images` が相対パスで参照する外部バッファと画像。元のファイルと同じフォルダーか、その下にあるものが対象になる。静的モデルでは外部画像をすべて監視する。骨格つきの資産では材質スロットが基本色、法線、金属度・粗さに使う外部画像だけを監視する。
- 骨格つきの資産では元のファイルの隣に置く任意の設定 `<元のファイル名>.preview.json`。監視開始時になくても追加を検知する。設定が指す BVH ファイルと骨格の役割の対応表も、ファイルの有無にかかわらず監視する。

既定では 0.25 秒ごとに調べ、ファイルの有無と内容が 2 回続けて同じになるまで待つ。更新日時だけが変わっても焼き直さない。焼き直し中や読み込み中に同じ資産の変更を何度検知しても、今の試行が終わってからまとめて 1 回だけ焼き直す。試行の開始時に元のファイルと外部参照を調べ直し、監視先を追加したときや、内容がまだ確定していない監視先があるときは、AssetCook の起動を待つ。待っている間はその資産の版も試行回数も進めず、ほかの資産の試行を優先する。すべての監視先の内容が確定したら、元のファイルと外部参照を調べ直し、設定で指定した BVH ファイルの有無も確かめ直してから AssetCook を起動する。待っている間に元のファイルや設定など現在の監視先の変更が確定したら、保存した一覧を捨てて元のファイルと外部参照を調べ直し、新しい一覧にある監視先だけの確定を待つので、参照から外れたファイルが読めないままでも焼き直しは止まらない。

元のモデルや取り込み設定、骨格つきの資産で使う BVH の設定が保存の途中なら、ビューアは元のファイルや外部参照を調べ直さずに待つ。これらのファイルについて、監視で確定した有無や内容が待ち始めたときと違えば、変更通知がなくても監視先の一覧を捨てて調べ直す。モデルや BVH の設定を読み取れなかったり、読み取った内容が監視で確定した内容と違ったりしたときは、その結果を使わずに待つ。元のモデルが見つからないという失敗（`source_missing`）は、監視で削除が確定したときだけ記録する。

#### BVH の設定

骨格つきの資産 1 つにつき、BVH 1 本とクリップ 1 件の組を指定できる。例えば `model.gltf` の隣に `model.gltf.preview.json` を次のように置く。

```json
{
  "version": 1,
  "bvh": {
    "file": "motion.bvh",
    "role_profile": "roles.json",
    "operation": "add",
    "clip_name": "Motion"
  }
}
```

設定は UTF-8 の JSON で、先頭に BOM があってもよい。例のキーはすべて必須で、ほかのキーや同じキーの重複は認めない。`version` は整数の `1`、`bvh` は次の 4 項目を文字列で指定するオブジェクトとする。

| キー | 値 |
| --- | --- |
| `file` | BVH ファイルのパス。 |
| `role_profile` | 骨格の役割の対応表のパス。 |
| `operation` | `add` は元のモデルに同名のクリップがないときに追加する。`replace` は同名のクリップが 1 件だけあるときに置き換える。 |
| `clip_name` | 追加または置き換えるクリップの名前。UTF-8 で 1～4096 バイト。`--dump-fk` そのものと `--dump-fk=` で始まる名前は使えない。 |

パスは設定ファイルのあるフォルダーからの相対パスか絶対パスで指定する。空のパスは使えない。パスとクリップ名に NUL 文字は使えない。

設定があると、モデルを焼く段だけに `--bvh <BVH の絶対パス> --role-profile <対応表の絶対パス> --clip-operation <operation> --clip-name <clip_name>` を足す。版 0（最初の表示）にはこの設定のクリップは入らず、最初の再読み込みで差し替えに成功したときから反映される。

設定ファイルがなければ BVH の指定なしで焼き直す。設定が不正なときや参照先がないときは、AssetCook を起動する前に試行が失敗し、前の版を表示し続ける。監視開始時に問題があれば、その時点でも `ASSET_VIEWER_RELOAD_WARNING` に `reason=bvh_settings_invalid:<理由>` を記録する。

#### AssetCook の場所と引数

`Game.exe` が `<ビルド先>/Game/<構成>/` にあれば、まず `<ビルド先>/Tools/AssetCook/<構成>/AssetCook.exe` を探し、次に `Game.exe` と同じフォルダーを探す。どちらにもなければ再読み込みを無効にし、ログの `tried` に探した場所を記録する。

ビューア全体で 1 件ずつ処理する。モデルを先に焼き、次に静的モデルの材質や骨格つきの資産の各材質スロットが使う外部画像を 1 枚ずつ焼く。同じ論理パスの画像は 1 回だけ焼く。各段で窓のない子プロセスを 1 本起動し、標準出力と標準エラーを同じログに書く。最初の段を始めてから合計 10 分を超えても実行中なら、子プロセスに停止を要求する。

試行ごとの出力先は `<作業ディレクトリ>/.harness/viewer-assets/<セッション>/<名前>/a<試行>/`。ここにマニフェスト、各段の `.nvpkg` と `cook-<k>.log` が残る。モデルは `k=0`、画像は 1 から順に番号を振る。ビューアはゲームの `Assets` や本番の cook の出力先には書き込まない。試行の出力は自動で消えないので、不要になったら手動で削除する。

AssetCook の単体処理には各段で `--input <入力> --out <出力> --manifest <段ごとのマニフェスト> --logical <論理パス> --variant default` と下表の引数を渡す。入力と出力には絶対パスを使う。表の出力名は試行先からの相対名。

モデルの段は試行先の `model.manifest.json`、画像の段はそれぞれ `image<k>.manifest.json` に書き出す。全段が成功したらビューアが各段のマニフェストを `manifest.json` にまとめてから新しい版を読み込む。まとめられなければ `manifest_merge_failed:<理由>` で試行が失敗する。

| 入力 | 出力名 | 論理パス | 種類と形式の引数 |
| --- | --- | --- | --- |
| 静的モデル | `model.nvpkg` | `viewer/<名前>#<版>` | `--kind model --entry model.nvmesh --entry-type Msh0 --format nvmesh.v0.mesh3d.pnt.u32.clustered --model-textures=rgba8` |
| 骨格つきのモデル | `model.nvpkg` | `viewer/<名前>#<版>` | `--kind model --entry model.nvskel --entry-type Skl0 --format nvskel.v0.skinned.pnujiw.u32` |
| 静的モデルと骨格つきのモデルの外部画像 | `image<k>.nvpkg` | `viewer/<画像の相対パス>` | `--kind texture --entry image.nvtex --entry-type Tex0` に、基本色なら `--format nvtex.v0.rgba8.srgb`、法線や金属度・粗さなら `--format nvtex.v0.rgba8.linear` を付ける。兼用なら基本色を優先する。 |

#### 版と差し替え

各資産の最初の版は 0。候補の論理パスは `viewer/<名前>#<版>` で、名前は `a<配置順の添字>-<拡張子を除いたファイル名>` をもとに作る。候補の版は表示中の版に 1 を足した番号になる。試行回数は失敗しても増えるが、表示中の版が進むのは差し替えに成功したときだけ。

候補は試行ごとに専用の `AssetSystem` を作って読み込む。骨格つきの資産にはビューア専用のランタイムを使う。ゲームが共有するマニフェスト、キャッシュ、骨格のセッション（`SkeletalAssetSession`）は変更しない。既存のハンドルには結び直さず、資産の親と子の `Entity` を作り直す。

骨格つきの資産の版 0 は画像の付かない既定の材質で表示する。再読み込みでは、その試行で焼いた外部画像からスロットごとに材質を作って付けるため、版 0 と見た目が変わることがある。その試行で材質を 1 つでも作ったときは、外部画像を使わないスロットにも既定の材質を明示的に割り当てる。材質を付ける際にスロット数が合わない場合（`material_slot_mismatch`）や材質を付けられない場合（`material_bind_failed`）は差し替えに失敗する。

- 回転台の角度、速さ、一時停止の状態は差し替え直前の値を引き継ぐ。カメラのリグは作り直さないので視点は動かない。
- 選んでいたクリップと同じ添字に同名のクリップがあればそれを使う。なければ先頭から同名のものを探し、見つからなければバインド姿勢に戻す。
- クリップを引き継げたときは再生中か停止中か、ループの有無、再生速度を保つ。再生時刻は新しい長さに合わせ、ループ中は終点で先頭に戻し、それ以外は始点から終点の範囲に収める。
- 前の版にあったクリップ名が新しい版にない場合も差し替える。選んでいなかったクリップも含め、なくなった名前を `ASSET_VIEWER_RELOAD_WARNING` の `clips` と「資産プレビュー」窓の警告に表示する。名前のないクリップは比較から外し、同じ名前は前の版の順に 1 回だけ記録する。

#### 再読み込みと資産のログ

失敗時は `ASSET_VIEWER_RELOAD_FAILED` に理由を記録する。最後に起動した段のログを読めた場合は、末尾 4096 バイトに収まる最大 20 行を `ASSET_VIEWER_RELOAD_OUTPUT` に 1 行ずつ記録する。「資産プレビュー」窓にも理由と出力の末尾が残り、次に差し替えが成功すると消える。

| 記録する時点 | ログの形 |
| --- | --- |
| 監視開始時に BVH の設定が不正、または参照先がないとき | `ASSET_VIEWER_RELOAD_WARNING path=… version=0 reason=bvh_settings_invalid:<理由>` |
| 元のファイルの内容を比較の基準として記録したときに資産ごとに 1 回 | `ASSET_VIEWER_WATCH_READY path=… source=…` |
| 試行の開始 | `ASSET_VIEWER_RELOAD_START path=… version=… attempt=…` |
| 差し替えの成功 | `ASSET_VIEWER_RELOAD path=… version=… cook_ms=… load_ms=… source=…` |
| 差し替え後に前の版のクリップ名が見つからないとき | `ASSET_VIEWER_RELOAD_WARNING path=… version=… reason=clips_missing clips=…` |
| 試行の失敗 | `ASSET_VIEWER_RELOAD_FAILED path=… version=… reason=…` |
| 失敗時の出力 | `ASSET_VIEWER_RELOAD_OUTPUT path=… line=…` |
| 監視を開始できないとき | `ASSET_VIEWER_RELOAD_DISABLED reason=cooked_only`、`ASSET_VIEWER_RELOAD_DISABLED reason=watcher_unavailable` または `ASSET_VIEWER_RELOAD_DISABLED reason=assetcook_missing tried=…`。個別の資産では `ASSET_VIEWER_RELOAD_DISABLED path=… reason=…`（`source_missing` または `source_not_gltf`）。 |
| シーンを出るときに子プロセスの停止を要求 | `ASSET_VIEWER_RELOAD_CANCELLED path=… version=…` |
| 初回の配置と差し替えの成功時に資産ごとに記録 | `ASSET_VIEWER_ASSET path=… kind=… version=… triangles=… vertices=… joints=… clips=… load_ms=… violations=…` |
| 初回の監視開始処理の後と差し替えの成功時に GPU 資源を集計 | `ASSET_VIEWER_RESOURCES trigger=… path=… version=… textures=… buffers=… texture_bytes=… buffer_bytes=… materials=… meshes=… models=…` |

`path` は元の論理パス、`source` は元のファイルの絶対パス。試行の開始・失敗・取消の `version` は候補の版、警告の `version` は表示中の版を指す。`kind` は `model` または `skeletal`。

初回の `ASSET_VIEWER_RESOURCES trigger=initial path=- version=0` は監視の開始処理を終えた後に記録する。元のファイルの内容がまだ確定していない資産では、`ASSET_VIEWER_WATCH_READY` がその後に出ることもある。差し替え時は `trigger=reload` で対象のパスと新しい版を記録する。

項目は空白で区切る。`ASSET_VIEWER_ASSET` ではクリップ名を `|`、制約違反（`項目:値:上限`）を `;` で区切る。名前がちょうど `none` のクリップは `%6Eone` と書き、クリップがない場合の `none` と区別する。`clips_missing` の警告ではクリップ名をカンマで区切る。値に含まれる空白・制御文字（0x00～0x20、0x7F）と `"`、`|`、`;`、`=`、`%` は 1 バイトずつ大文字の 16 進数で `%XX` と書く。区切ってから復号する。クリップや違反がない場合と読み込み時間の記録がない場合は `none`、不明な数量は `unknown` になる。

#### 焼き直しの制限

- BVH から焼き直せるのは `.preview.json` に指定した 1 組だけ。版 0 にはこの設定を適用しない。
- 静的モデルは NVMESH v0 を使う。メッシュが 1 つでプリミティブが 1 つという条件を満たさない glTF は焼き直しの段階で失敗する。材質はそのプリミティブが指定した 1 つだけを扱う。
- 骨格つきの資産は単一パスの NVSKEL を使う。版 0 は既定の材質で、再読み込みで材質に反映できるのは各スロットが参照する外部画像だけ。埋め込み画像は対象外。
- 旧版の GPU 資源はシーンを出るまで解放しない。静的モデルの再読み込みはゲームスレッド（`GameThread`）で同期的に行うため、大きな資産では表示が一時的に止まることがある。

#### 撮影と再読み込みの記録

[`Scripts/CaptureAssetViewer.ps1`](../../Scripts/CaptureAssetViewer.ps1) は指定した資産を撮影し、PNG、ログ、`metrics.json` を保存する。

| 引数 | 内容 |
| --- | --- |
| `-Model`・`-Skeletal` | 静的モデルと骨格つきの資産の論理パスをそれぞれ配列で渡す。少なくとも一方が必要。 |
| `-Clip` | 再生するクリップ名。 |
| `-OutDir` | 必須の出力先。相対パスはリポジトリのルートが基準。 |
| `-ReloadCount` | 再読み込みの回数。既定は 0。正の値を指定すると撮影後に記録用の Game を別に起動する。 |
| `-Configuration`・`-TimeoutSeconds` | 構成の既定は Debug。Release では資産のログが出ず集計に失敗する。初回の配置と監視の準備が済むまでの待ち時間と、再読み込み 1 回ごとの待ち時間の上限は既定で各 300 秒。 |

撮影と再読み込みの記録では、どちらも Game の起動時に `--allow-loose-skeletal` を付ける。既定のマニフェストは `Game.exe` の隣の `Assets/manifest.json` を先に探し、配布用でないビルドでは次に `build/CookedAssets/manifest.json` を探す。見つからないときだけ `-OutDir` の下の `empty-cooked/manifest.json` に空のマニフェスト（`{"version":1,"assets":[]}`）を作り、`--texture-asset-root=<出力先>/empty-cooked` を渡す。資産のパスやクリップ名にカンマがあるときは、Game がカンマを含む 1 つの値として受け取れるよう、カンマで分けた各部分を引用符で囲んで渡す（例 `--asset-preview-clip="walk","run","idle"`）。

`-ReloadCount` が正のとき、スクリプトは **元の `.gltf` または `.glb` を一時的に書き換える**。対象は最初の `-Model`（なければ最初の `-Skeletal`）に対応する `Assets` 内のファイル。記録用の Game で対象の版 0 の配置と `ASSET_VIEWER_WATCH_READY` を待ち、`source` が書き換え先と一致することを確かめてから書き換える。2 回目以降は直前の差し替えの成功と資源の集計を待つ。

- `.gltf` は 1 回につきファイルの末尾に空白を 1 バイト足す。
- `.glb` は 1 回につき先頭の JSON チャンクの末尾に空白を 4 バイト足し、チャンクとファイル全体の長さを更新する。

書き換えと終了時の復元は、ファイルの内容がスクリプトの直前の書き込み内容（初回は記録開始時の内容）と一致するときだけ行う。書き換え前に外部の変更を検知したら、以後の書き換えと復元を中止し、`failures` に理由を残す。復元時に変更を検知した場合も上書きせず、警告を出して `asset_viewer.warnings` に残す。

`metrics.json` の `asset_viewer` には、警告の有無にかかわらず次の 3 項目が入る。

- `assets` は初回に配置した資産ごとの三角形・頂点・関節の数、クリップ名、読み込み時間、制約違反。上限を超えて読み込みを拒否された骨格つきの資産（`ASSET_PREVIEW_LIMIT_REJECTED`）も版 0 として加え、`violations` に項目（`limit`）と上限（`max`）を記録する。拒否の理由は最上位の `failures` にも残す。
- `resources` は初回の監視開始処理の後に集計した GPU 資源の数とバイト数。
- `reloads` は再読み込みの結果と、差し替えに成功したときの GPU 資源の集計。

| 終了コード | 条件 |
| --- | --- |
| `0` | `failures` が空。復元時の警告だけなら成功とする。 |
| `1` | 今回の撮影の `metrics.json` がないか、`failures` に撮影の失敗、初回の資産ログの欠落、制約違反、読み込みの拒否、要求した再読み込みの失敗などがある。 |
| `2` | 資産の指定がないか、`-ReloadCount` が正で書き換え対象が次の条件を満たさない。 |

書き換え対象の拡張子は `.gltf` または `.glb` に限る。先頭の `Assets/` または `Assets\` を除いた部分は相対パスとし、`:` や親フォルダーを示す `..` は使えない。

### 起動と撮影の例

以下はリポジトリのルートから実行する PowerShell の例。既存の開発ビルドと、静的モデルの cooked データ・対応する runtime manifest を用意しておく。静的モデルの cook と資産のルート・manifest の設定は [AssetCookWorkflow.md](AssetCookWorkflow.md) を参照する。`--allow-loose-skeletal` は骨格つきの資産への許可であり、静的モデルの cooked データの代わりにはならない。

直接の起動では、M9 の fixture の `Wave` を 0.5 秒で止め、静的モデルを 1 つ並べる。

```powershell
& ./build/Game/Debug/Game.exe `
  --scene=asset-preview `
  --allow-loose-skeletal `
  --asset-preview-skeletal=Models/M9Skinned/ValidU8Float.gltf `
  --asset-preview-clip=Wave `
  --asset-preview-time=0.5 `
  --asset-preview-model=Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf
```

`Game/CMakeLists.txt` は実行ファイル `Game` を定義し、`AssetCookWorkflow.md` と `Scripts/CaptureScene.ps1` の実行先も `build/Game/Debug/Game.exe` になっている。骨格の論理パスとクリップ名は `Game/GameModes/Rendering3DTest/M9WorldAcceptance.h` の `SkeletalPath`・`ClipName` に対応する。

静的モデルの元資産は `Assets/Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf`。例は [NVMESHv0.md](NVMESHv0.md) の manifest の `logical_path` と同じ表記を使う。`ModelAssetRuntime.cpp` の `TryBuildPlan`・`LoadModelAsync` は論理パスを正規化し、先頭の `Assets/` を除く。`Rendering3DTestRoutine.cpp` も `modelPath` を `MegaGeometry().LoadModelAsync` に渡すため、ここでもモデルの要求には元資産の論理名を使う。

同じ資産を 4 視点から撮る場合は、出力先を `-OutDir` に指定する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CaptureScene.ps1 `
  -Scene asset-preview `
  -OutDir ./build/Captures/asset-preview `
  -Views front,side,close,top `
  -RequireAssets `
  -GameArgs allow-loose-skeletal,asset-preview-skeletal=Models/M9Skinned/ValidU8Float.gltf,asset-preview-clip=Wave,asset-preview-time=0.5,asset-preview-model=Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf
```

`-GameArgs` は各引数の先頭の `--` を除き、カンマ区切りで渡す。この用途では値にカンマを含めない。`-Configuration` の既定は `Debug`。上の撮影ではスクリプトが `--capture-views` を付け、1 回の起動で各視点の PNG と `metrics.json`、ログ、シーンの報告を出力先へ保存する。

### 配置と材質

全要求が成功または欠けとして決着してから、静的モデル（指定順）→骨格つき（指定順）の順で +X 方向へ一列に並べる。隣り合う AABB の間を 0.5 m 空け、各資産の最下点を Y=0、Z の中心を 0、並び全体の X の中心を 0 にする。骨格つきの AABB はバインド姿勢の頂点にメッシュノードの変換を掛けて求める。

床は 1 m ごとの格子で、原点を通る線に色が付く。各資産の原点（Entity の位置）には、長さ約 0.3 m の軸の印を置く（+X は赤、+Y は緑、+Z は青）。

骨格つきの資産は単一パスの `LoadAsync` で読み込む。`SkinnedMaterialBuilder` の `Build` が `NotSplitMesh` を返すため、版 0 は画像の付かない既定の材質で描き、`ASSET_PREVIEW_MATERIAL` に `status=not_split_mesh` を記録する。再読み込み時の材質は「版と差し替え」を参照する。静的モデルの材質は cooked モデルのまま使う。

3 資産の split を読む `LoadRigSplitAsync` はこのシーンの引数では使わない。split の mesh は `Load` で描画 lease を出すので、split で読めば `Build`・`Bind` で slot ごとに材質を付けられる。

### ログと欠けの報告

- 配置した資産ごとに `ASSET_PREVIEW_PLACED kind=model|skeletal path=… x=… y=… z=…` を記録する。
- 資産が欠けると `ASSET_PREVIEW_MISSING path=<論理パス> reason=<理由>` を記録する。クリップの欠けも報告し、資産自体はバインド姿勢で置く。
- 読み込み元の cooked・loose は GR83 の `AssetLoadProfile` のログ（`skeletal_asset_resolve` などの `source=`）で確認する。シーン独自の読み込み元のログは出さない。

欠けの理由は次のとおり。

| 理由 | 内容 |
| --- | --- |
| `admission_rejected` | 静的モデルの要求の受付を拒否した。 |
| `admission_rejected_<数値>` | 骨格つきの要求の受付を拒否した。数値は `SkeletalRuntimeStatus` の値。 |
| `load_failed` | 静的モデルの読み込みに失敗した。 |
| `skeletal_<failure>` | 骨格つきの読み込みに失敗した。`SkeletalRuntimeFailure` の snake_case（例: `skeletal_resolve_rejected`）。 |
| `skeletal_resource_load_failed` | 完了通知は届いたが、骨格つきの資産が無かった。 |
| `clip_not_found clip=<名前>` | 指定した名前で再生できるクリップを 1 本に特定できなかった。資産はバインド姿勢で配置する。 |
| `invalid_bounds` | 配置に使う境界が不正。 |
| `skeletal_runtime_unavailable` | 骨格つきの runtime が使えない。 |

`--scene-report=<path>` の報告には、シーンの組み立て中に欠けごとに `missing_asset=<論理パス> reason=<理由>` の行を追記する。`Scripts/CaptureScene.ps1 -RequireAssets` はこの行を検出して失敗にする。報告による欠けの検出は Release でも有効だが、`asset-preview` 自体は開発ビルドだけで使える。

`SCENE_READY scene=asset-preview` は、全要求が決着して配置を終え、最初の数フレームを過ぎたときに 1 回だけ記録する。欠けがあっても出るため、資産が揃ったかどうかはシーンの報告と `-RequireAssets` で判定する。

### 既知の限界

- 静的モデルは cooked のメッシュ（NVMESH）に AABB が無いため、MegaMesh の境界球から AABB を作る。床より下には沈まないが、少し浮くことがある。
- 3 資産の split は未対応。単一パスの骨格資産は版 0 では画像の付かない既定の材質で表示し、再読み込みから材質スロットの外部画像を反映する。
- クリップで動いた分は配置の空きに含めないため、再生中に隣の資産と重なることがある。
