# managed texture asset-set CLI

G2-S6／GR96のtexture spec v1用adapter。入力の読込と結果表示だけをCLI/service側へ置き、初期化・新規公開・既存更新・復旧は受入済みの共通controllerへ委譲する。旧独立stage/publication経路は通常実行から除去する。

## 通常実行

`AssetCook --asset-set <spec.json> --runtime-root <new-or-managed-directory> [--source-root <directory>] [--manifest <file>]`

- 未所有の既存rootは拒否する。旧CLI/PSで作った出力を黙って採用しない
- 新しいrootはstoreを初期化し、Bootstrapで公開する
- 所有済みrootはUpdateへ渡す。NoChangeは書込・世代加算を行わない
- store/ownerを観測してpendingがあれば停止する。通常実行で他のtransactionを自動復旧しない
- specのJSONとsource内容を読む前にpendingを調べる。ただし通常のowner解決には既存spec fileが必要なので、spec自体が消えている場合は下の明示復旧を使う
- source/specの実内容、旧state/controlの現在性はcontrollerがlock内でもう一度確認する

SourceRoot省略は開始時cwd。相対spec/runtime/source/manifestは従来のcwd規則を保つ。SourceRootの`.`、`source/.`、`source/`はdirectory表記として扱う。dotを畳む前に実componentを共通validatorで検査し、`CON/../safe`のように不正componentを隠す表記は拒否する。runtimeはASCII local-drive、manifestはruntime直下の安全な単一名に限定する。

specは16MiB以内。BOMはJSON解析時だけ除き、controllerへは解析に使ったBOM込みの原bytesを渡す。v1 parser、serializer、単体出力形式は変更しない。増分判断や衝突判断をadapterへ複製せず、共通Prepare/SetGuard/Decideを使う。

## 明示復旧

`AssetCook --recover --runtime-root <directory>`

このruntime locatorは親workspaceを選ぶためのもの。処理する対象はそのworkspaceの固定store/pendingであり、検証済みpendingが兄弟rootを指す場合もそのtransactionを復旧する。root単独に対象を限定するコマンドではない。

source/spec/manifestのオプションや通常cookのオプションは混在できない。sourceとspecが不在でも、原controlとbefore/afterのnative ID/bytesでrollbackまたはcommit確定する。復旧後に新しいcookを自動継続しない。新cookには改めて通常コマンドのowner/spec/source検査が必要。

固定storeが無ければ失敗し、作成しない。NoPending、RolledBack、Committedは成功。Busy、未知/壊れたpending、ancestor pending等は失敗して保持する。stage/retired prefixを探索・採用・清掃しない。

## 結果と失敗後の状態

終了codeは成功0、失敗1を維持する。通常結果はpublished、updated、unchangedを表示する。復旧はworkspace_recoveryのno_pending、rolled_back、committedを表示する。

NeedsRecoveryはpendingを残し、明示復旧コマンドを案内する。CommittedButErrorはcommit済み状態を保つ。初期化のPublishedButErrorは公開済みstoreを保ち、自動削除・自動再試行しない。成功後のknown cleanup失敗は成功＋UTF8 locator付き警告とする。

新規store初期化後に画像のcook等が失敗した場合、初期化済みstoreと未公開stageが残ることがある。runtimeは未公開のままで、原index/既存claimを保持する。これを投機的にremove_allで消さない。

## 互換と検証

- 固定単体CLIの79出力byteと5診断を変えない
- texture v1はorigin/mainのCookTextureAssetSet.ps1から凍結したRendering3DTestSilverTextures / Rendering3DTestSilverGltfTexturesの10出力byteと直接比較する
- 元の25呼出し（9成功・16拒否）を別群としてそのまま維持する。既存rootの拒否fixtureは全て未所有なので、新しい所有rootの反復成功とは矛盾しない
- managed CLIの実呼出しは別receipt群。作成、NoChangeの原ID/bytes/write-time不変、1Cook/1Skip、SourceRoot表記、inventory/owner拒否、source/spec不在NoPending、復旧引数拒否を追加する
- native CPUのadapter試験はtest-only probeで中断を作り、通常pending停止、source/spec不在のcommit/rollback、兄弟locatorのworkspaceスコープ、再cookしないこと、未知pending保持を反証する。production故障注入flagは追加しない

## 管理metadataの証拠

runtimeのgolden payload比較は従来の有限一覧のまま。artifactはruntime2ディレクトリを明示選択し、管理証拠を可視のmanaged/配下へ別保存する。hidden-fileの既定除外や一括ignoreに依存しない。

各baseline workspaceはheader、generation3のroots、generation1のstate2本という4fileだけを持つことを確認する。元workspace/store/root/fileのnative IDと時刻、physical GUID path、raw SHA/sizeをreceiptへ保存し、別コピーのbytesを照合する。元IDがコピー先にも保持されるとは扱わない。

ownerは実spec/root canonical identityとmanifestから独立にSHA-256 tupleで算出する。strict JSON/有限shape、claim/stateの対応、golden manifestとのrecord対応、package全bytesのFNVとSHA/sizeを照合する。baseline2回分の各4file＋receipt、CLI receipt、summaryを有限の別inventoryとして受け入れる。79/10 fileの直接byte比較器は変更しない。

textureのproduction callerは `CookTextureAssetSet.ps1` が `AssetCook --asset-set` へ委譲する形で接続済み。`--asset-set` はspec v2のmodel/skeletalを受け付ける（`Tools/AssetCook/TextureAssetSetCook.cpp:106`、`Tools/AssetCook/TextureAssetSetSpec.cpp:270`）。所属資産の追加・除去は `Test/Core/Asset/TextureManagedCliTest.cpp:312` で検証し、budget・`--jobs`・reportsはコミット `d9c2f019` で導入済み。依存の印（`CaptureCookDependencySnapshot`、`CookDependencySnapshot.md`）には、glTF/GLBの全外部buffer・外部imageと選択sidecarのraw byteが既に含まれ、共通の増分判断 `CookCacheDecision` がそれを使う。model資産もこの印による増分cookの対象である。G2-S6全体や全kindの増分統合完了とはしない。texture以外のproduction callers、旧standalone ModelCookCache移行、cross-session実測、最大規模性能、電源断保証は後続。

## 実行受入れ（2026-10-05）

19128d41503a72784ad4703c4ce048e1310d3a9f / run37303534756で36CPUとadapter receipt、Update29/Bootstrap17の実child終了、全条件flagを確認。元25実CLIの9成功/16拒否、別15実CLIの8成功/7拒否、7単体smoke/79＋10直接byte/5診断が成功した。管理metadata12fileの有限一覧・raw SHA/size・原native ID・独立owner tuple・package/dependency record、3 ZIP/API digest/CRC/exact inventory、両実MSVC x64 binaryのCNGを独立照合し、親側でも全verifierを再実行した。

旧証拠216fileを保持し、共通controller/cache/parser/serializerの不変を確認した。cross-session実測と広いGR96残件は未完了。次はロードマップのGR79モデル材質writer/cookを進め、spec v2/可変inventory拡張を先行させない。

## 実行受入れ（2026-11-02、ローカル Windows）

Windows 11 10.0.22631、Windows PowerShell 5.1.22621.6133で実行した。使用したDebug構成の `AssetCook.exe` のSHA-256は `430a20c25bf2ad58a8422385a2618ebe6414147bc469cba3af500305b2b080bb`、`CookedMeshTest.exe` は `c70158994cc512d0c8b13248018573a4e4964febf2d5cbf2fdf75aebf01ce8bb`。凍結基準を作ったRelease構成の `AssetCook.exe` は `7ac890ce40434bf9e1c062ca0fe0ee0f5f2b49d79fbf40ca7b81662a01b50079`、`CookedMeshTest.exe` は `93b8d1dfc012bcb4afeffdefd4eca356bf2d709dead2bd76cf6ab4bbbeaf0c48`。

- texture旧基準（run 37205025949、artifact 11303728946）の `snapshot.json` はSHA-256 `9e20e823c0c518c5b6dc34f5d561472ebcf10ac4dc5acd0042627d8e5bfe96e2` に一致。Debugの `AssetCook --asset-set` と `CookTextureAssetSet.ps1` の両方で、2 specの各10出力（6＋4）がそれぞれ基準と生byte一致した。各経路の同一root再実行でも10出力のbytesと更新時刻が不変で、管理情報のbytesと更新時刻も不変だった。直接呼び出しは `unchanged` を表示し、包みの再実行後に同じrootを直接呼んだときも `unchanged` を表示した。
- 標準の `Scripts/VerifyTextureAssetSet.py` は当初、凍結時との入力hash差3件で停止した。うち `Scripts/CookTextureAssetSet.ps1` の不一致は旧PSから包みへの変更によるもので、CIの `texture_parity` も必ず停止する原因だったため、checkout入力の初回と終了時の照合対象から外した。native検証はこのPS1を読まず、旧出力の正しさはreceiptのsnapshot SHAとpayload hashで保つ。残る2 specはこの機のcheckoutがLFのため凍結値と異なり、CIのWindows checkout（CRLF）に相当するHEADのCRLF化では凍結値と一致した。8 PNGはrawで一致した。照合変更後のローカル実行もspec 2件を名指しして入口で停止した。この機の `powershell.exe` のbinary SHA-256は `3247bcfd60f6dd25f34cb74b5889ab10ef1b3ec72b4d4b3d95b5b25b534560b8` で、receiptの `38f4384643b3fa0de714d2367b712c2e0fa1c89e2cfd131ae6b831ad962b1033` と異なるため、specの行末を直してもローカルの完走は `powershell.exe` のbinary照合で止まる。スクリプトの失敗時検査（既存のdirectory・empty・file・junctionの拒否、source-reparseの拒否、prefix・manifestの衝突の拒否、失敗したrootを公開しないこと・stageを残さないこと）と末尾の `VerifyManagedTextureCli.py` に対するローカルの根拠は、通過済みの `TextureManagedCliTest` と `TextureAssetSetOutputTest` である。スクリプト全体の完走には `windows-assetcook.yml` のCI手動起動による確認が必要で、2026-11-02 の手動起動は `texture_parity` の前の段で止まった（次の小節）。上記のbyte比較には固定snapshotを検証したうえで比較器の `load_reference`・`files`・`compare` を使用した。
- 指定のDebugビルドは成功し、`TextureAssetSetSpecTest`、`TextureAssetSetOutputTest`、`CookDependencySnapshotTest`、`CookCacheDecisionTest`、`CookOutputPackageTest`、`SingleAssetCookServiceTest`、`AssetCookTextureSmoke`、`AssetCookGlbSmoke` は8/8成功。`CookDependencySnapshotTest` と `CookCacheDecisionTest` は、外部buffer・画像の変更・不在・復帰、sidecarの追加・変更・不正・必須不在、出力packageの破損に対する依存記録・再cook判定・拒否を受け持つ。依存記録の段では画像を完全decodeしない。
- 追加の管理試験は `CookManagedUpdateTest` と `TextureManagedCliTest` が成功し、`CookManagedBootstrapTest` は180秒でタイムアウトした。出力には復旧で `RolledBack` を期待した箇所の `rename_no_replace; win32_hex=5` と `Error` が残ったため、Bootstrapの失敗時の保持・復旧をこの実行で合格とは扱わない。比較と並行しない単独の再実行（`ctest -R "^CookManagedBootstrapTest$" --timeout 300`）でも300秒でタイムアウトし、最後の出力は `line 182: InitializeNewCookManagedStore(Owner, out, error) == CookManagedStoreInitializationResult::Created` だった。今回の変更ではC++と試験を変更していない。
- 単体CLI旧基準（run 37200047966、artifact 11302304928）の `snapshot.json` はSHA-256 `09af3262f55ce75cf512cfb9086c0dbf3b81cd8344233b5f10ebda8e87f36c85` に一致。指定captureは出力先がsource配下のため拒否された。checkoutと32入力fileのSHA-256が一致する作業用コピーをsourceにしたcaptureも、Skeletalの警告文判定で停止した。完全なcandidate snapshotと79出力の正式比較は未完了。
- そのcaptureで得られた途中出力を旧79出力と照合すると、Textureは既存4一致・12追加、Audioは6一致、Importは13一致、Glbは12一致、Meshは6一致・20不一致、Rawは2不一致、Skeletalは11一致・1不一致・4未生成だった。Skeletalの不一致はmanifestの `source_hash` で、未生成分はcaptureの停止による。Rawの入力は凍結時のCRLFに対しローカルはLF。Meshはmainのクラスタ化変更に加え入力の行末差もあり、各出力差への寄与は未分離。Textureの追加分は現行smokeが生成した出力で、旧出力の不一致ではない。

## 実行受入れ（2026-11-02、CI 手動起動）

`gh workflow run windows-assetcook.yml --ref feature/scene-launcher` で `workflow_dispatch` を1回実行した。run IDは `41416450819`（[実行結果](https://github.com/SioKo-Shox3/NorvesLib/actions/runs/41416450819)）、headは `85e3a0faedc5685ba1b800b58416f406d68d6291`、開始は `2026-11-02T08:54:23Z`、結論は `failure`。照合の直し `66499489` を含むことは `git merge-base --is-ancestor` で確認した。

- 段1〜5（Set up job・checkout・検証環境を記録する・固定した分割前基準を取得する・基準snapshotと実行ファイルを固定hashで照合する）は `success`。段6「基準payloadとWindows入力recipeを先行検証する」が `failure` だった。
- 段7〜15・17〜25・27は `skipped`。「native asset-setを旧PS1の全出力と比較する」（id `texture_parity`）とその保存段も `skipped` だった。`always()` の段16「Role Profileの専用出力と記録を保存する」と段26「検証ログを保存する」は `success` だった。
- 失敗ログは `2026-11-02T08:55:03.2086674Z` の `Frozen recipe mismatch` に続き、`throw 'Frozen baseline preflight failed'` でexit code 1となった。
- `workflow_dispatch` では `head_commit` が無いため `NORVES_MERGE_VALIDATION` は `false` となる。段6は単体CLI旧基準（run 37200047966の79出力snapshot）の `recipe` を、`Scripts/AssetCookCliParity.py` の `build_recipe` で現在のcheckoutから作り直して照合する。
- recipeは5つのsmokeの `.cmake.in`、`CookedSkeletalAssetTest.cmake.in`、3つのfixture/資産フォルダーの全ファイル、比較器自身（`driver`）のSHA-256から成る。凍結後（c1690c91以降）に `AssetCookCliParity.py`、smokeの `.cmake.in`、`CookedSkeletalAssetTest.cmake.in`、資産が変わっている（例: `2707ab89`・`619e16eb`・`4bc840da`・`585ebd09`・`e4a71feb`・`bb53b109`）ため一致しない。どのキーが違うかはログに出ない。
- `VerifyTextureAssetSet.py` の段（失敗時の検査と末尾の `VerifyManagedTextureCli.py` を含む）はCIで一度も走っておらず、このrunでは照合の直し（`66499489`）のCIでの完走を確認できていない。
- 完走には、段6のrecipe照合を `workflow_dispatch` で通る形にする必要がある。たとえば単体CLIの基準の取り直し G2-S6-ASSET-SET-P2 の後に凍結基準を差し替えるか、統合の検証と同じくrecipe照合を外す方法がある。いずれもworkflowの変更、push、再起動が必要となる。
- P4 の後の 2 回目の起動の結果は下の小節に書いた。

### 2 回目の手動起動（P4 の後）

- 起動前に、リモートの `feature/scene-launcher` のhead `512437fbb3afeeaf240009dfaa08e425158191f0` が照合の直し `66499489` とP4の統合 `c1246be5` の両方を含むことを `git merge-base --is-ancestor` で確認した。その後 `gh workflow run windows-assetcook.yml --ref feature/scene-launcher` を1回だけ実行した。`frozen_parity` は指定せず、既定の `false` とした。
- run IDは `41440202386`（[実行結果](https://github.com/SioKo-Shox3/NorvesLib/actions/runs/41440202386)）、headは `512437fbb3afeeaf240009dfaa08e425158191f0`、開始は `2026-11-02T11:52:30Z`、終了は `2026-11-02T12:20:25Z`、結論は `failure` だった。
- 手動起動で `frozen_parity` が `false` のため、P4のとおり `NORVES_MERGE_VALIDATION` は `true` だった。
- 段1〜12は `success`。段6「基準payloadとWindows入力recipeを先行検証する」はrecipeを照合せず、在庫の照合で `Frozen 79-file snapshot verified; merged CLI behavior uses current smoke contracts` を出して通過した。1回目に停止したrecipe照合の問題は解消した。段12「AssetCookとテストbundleをビルドする」も `success` だった。
- 段13「CPU契約を実行する」は `failure` だった。Releaseのctestは78件中2件が失敗し、`97% tests passed, 2 tests failed out of 78` を出した。段は `throw 'CPU contracts failed'` でexit code 1となった。
  - `ModelResourcesAssetRuntimeTest`（#279）: `2026-11-02T12:18:41.1819251Z` に `Assertion failed: bDestroyHookRan at .../Test/Core/Rendering/ModelResourcesAssetRuntimeTest.cpp:323`。
  - `MegaGeometryResourcesTest`（#301）: `2026-11-02T12:18:42.6691038Z` に `Assertion failed: otherData != nullptr && otherData->GroupBVHNodeCount == 0 && otherData->GroupBVHBufferBytes == 0 && otherData->GroupBVHLevelNodeCounts.empty() at ...\Test\Core\Rendering\MegaGeometryResourcesTest.cpp:1989`。
- `always()` 系の段14「分離rigの実CLIを確認する」・段16・段26「検証ログを保存する」は `success`。段15・17〜25・27は `skipped` だった。段17・18（capture・parity）の `skipped` はP4の設計どおりである。
- 段19「native asset-setを旧PS1の全出力と比較する」（`texture_parity`）は今回も走らなかった。この段は `Scripts/VerifyTextureAssetSet.py` を呼び、失敗時の検査と末尾の `VerifyManagedTextureCli.py` を含む。照合の直し `66499489` のCIでの完走は未確認のままである。
- 失敗した2試験はtexture asset-setと関係しないRenderingの資源の寿命・MegaGeometryの試験である。CPU契約の段は `texture_parity` より前にあるため、CPU契約が通るまで `texture_parity` は走らない。2試験の修正はこのタスクの外で、別の項目で扱う。
- P5 の後の 3 回目の起動の結果は下の小節に書いた。

### 3 回目の手動起動（P5 の後）

- 起動前に、リモートの `feature/scene-launcher` のhead `90ee7cedb39f839c5b8d879da5d7412a251321cf` が照合の直し `66499489`・P4の統合 `c1246be5`・P5の統合 `eec54527` の3つを含むことを `git merge-base --is-ancestor` で確認した。その後 `gh workflow run windows-assetcook.yml --ref feature/scene-launcher` を1回だけ実行した。`frozen_parity` は既定の `false` だった。
- run IDは `41532207190`（[実行結果](https://github.com/SioKo-Shox3/NorvesLib/actions/runs/41532207190)）、headは `90ee7cedb39f839c5b8d879da5d7412a251321cf`、開始は `2026-11-02T21:51:57Z`、結論は `failure` だった。ランナーのイメージはprovenanceの記録によるとwindows-2022 `20261026.347.1` だった。
- 段1〜16は `success`。段13「CPU契約を実行する」は今回 `success` で、2回目に失敗した2試験はP5で通るようになった。
- 段17・18（capture・parity）は `NORVES_MERGE_VALIDATION` が `true` のため `skipped` で、P4の設計どおりだった。
- 段19「native asset-setを旧PS1の全出力と比較する」（`texture_parity`）が初めて走り、`failure` だった。`Scripts/VerifyTextureAssetSet.py` は、固定したPowerShellのbinaryのSHA-256照合、2 spec（`Rendering3DTestSilverTextures`・`Rendering3DTestSilverGltfTextures`）の各1・2回目のnative cookと旧出力10 fileのbyte一致、管理metadataの採取まで通った。
- 失敗時の検査（default-source・unicode-cwd・unicode-source・custom-manifest・existing-directory/empty/file/junction・source-reparse・late-corrupt・missing-source・bad-format・reserved-name・invalid-name・prefix-collision・manifest-collision・mixed・skip・duplicate・empty-value）と、全printable ASCIIのvariantを持つ `ascii-probe` のcookも通った。
- その後のPS5.1 serializerの照合で停止した（`VerifyTextureAssetSet.py` 203行の `raise ValueError("PS5.1 ASCII escape/format probe不一致")`）。ログには `2026-11-02T22:19:33.8739309Z` に `ValueError: PS5.1 ASCII escape/format probe不一致` が出て、続いて `throw 'Native texture asset-set contracts failed'` でexit code 1となった。
- 原因は、probeの包み（`serializer-probe.ps1`）の先頭の版の固定 `if ($PSVersionTable.PSVersion.ToString() -ne "5.1.20348.5622") { throw "PowerShell version changed" }` が投げたことだった。artifactの `NorvesTextureNative/logs/ps-probe.stderr.log` に `PowerShell version changed`（`serializer-probe.ps1:3 char:66`）が残っている。`powershell.exe` のbinaryのSHA-256照合は通っているため、実行ファイルは同じで、ランナーのイメージの更新でWindows PowerShell 5.1の版（`$PSVersionTable.PSVersion`）だけが変わったと見られる。新しい版の値はログに出ていない。
- 末尾の `VerifyManagedTextureCli.py` と `verification.json` の書き出しは走っていない。段20〜25・27は `skipped`、`always()` の段26「検証ログを保存する」は `success` だった。
- 照合の直し `66499489` に関わる入口の照合・byte一致・失敗時の検査はCIで通ったが、スクリプト全体の完走は未確認のままである。修正には、版の固定をbinaryのSHA-256照合に任せる、版を記録だけにするなどのスクリプト変更とpush・再起動が必要となる。この記録の範囲では修正しない。
- P6 の後の 4 回目の起動の結果は下の小節に書いた。

### 4 回目の手動起動（P6 の後）

- P6（serializer probeの版の完全一致の固定をやめ、Windows PowerShell 5.1であることの検査と版の記録に替えた）の統合 `df27c810` を含む `feature/scene-launcher` のhead `df27c8105a9190990af6788a9940607e2146c6bf` を対象に、`workflow_dispatch` で起動した。照合の直し `66499489` を含むことは `git merge-base --is-ancestor` で確認した。
- run IDは `41956479841`（[実行結果](https://github.com/SioKo-Shox3/NorvesLib/actions/runs/41956479841)）、開始は `2026-11-05T02:38:00Z`、終了は `2026-11-05T03:01:03Z`、結論は `failure` だった。ランナーのイメージはwindows-2022 `20261025.346.1` だった。
- 段1〜12は `success`。段13「CPU契約を実行する」は `failure`、段14は `success`、段15は `skipped`、段16は `success`、段17〜25は `skipped` だった。`always()` の段26「検証ログを保存する」は `success`、段27は `skipped` だった。
- 段13のReleaseのctestは78試験中 `SingleAssetCookServiceTest`（試験番号409）だけが失敗し、`99% tests passed, 1 tests failed out of 78` を出した。ログの該当行は `2026-11-05T02:59:40.3310536Z` の `line 45: !CookSingleAsset(request,error) && Equals(error,"--kind must be raw, texture, model, or audio")` だった。
- 原因は、2026-11-04の `4d1d3c57` でAssetCookに地形のスペックからNVTRNを焼く `--kind world` の経路を足した際、`Tools/AssetCook/SingleAssetCook.cpp` の誤りの文言が `"--kind must be raw, texture, model, audio, or world"` に変わった一方、`Test/Core/Asset/SingleAssetCookServiceTest.cpp` 45行の期待値が前の文言のまま残ったことだった。texture asset-setとは関係しない。現在のheadでも試験と文言は同じなので、同じ段で止まる見込みである。
- 段19「native asset-setを旧PS1の全出力と比較する」（`texture_parity`）は `skipped` で、`Scripts/VerifyTextureAssetSet.py` は走っていない。P6の直しがCIで通るか、スクリプト全体（失敗時の検査と末尾の `VerifyManagedTextureCli.py` を含む）が完走するかは未確認のままである。
- 試験の期待値の直しはこのタスクの外で、別の項目で扱う。直しが統合ブランチに入ってから起動し直す。
