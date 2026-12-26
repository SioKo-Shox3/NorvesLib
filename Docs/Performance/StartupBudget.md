# 起動時間の測定と予算

## 何を測るか

Game の起動から初回の表示受付までの時間と、その間の各処理（段）の所要時間をミリ秒で測ります。対象は Debug と RelWithDebInfo です。Release は起動記録を出力しません。

## 段ごとの測定範囲

通常の描画は描画スレッド、ウォームアップや単一スレッド時の描画はゲームスレッドが担当します。

| 段の名前 | 測る範囲 | 実行するスレッド |
| --- | --- | --- |
| `window_created` | 主ウィンドウの作成と表示 | ゲーム |
| `rhi_device_create` | Vulkan デバイスの作成。ディスクからのパイプラインキャッシュの読み込みを含む | ゲーム |
| `swapchain_create` | スワップチェーンの作成を含む画面の初期化。画面の幅か高さが 0 で作成を保留した場合は、初期化が戻るまで | ゲーム |
| `shader_compile` | シェーダーのコンパイル時間の合計。コンパイラがファイルを読む Slang では読み込みも含む。コンパイル前のソース展開、RHI シェーダーの作成、バンドルやキャッシュから再利用した分は除く | ゲーム・描画 |
| `dfg_lut` | 鏡面反射を補正する表（DFG LUT）を CPU で計算する時間 | ゲーム・描画 |
| `ibl_source_decode` | HDR 環境マップの読み込み、輝度への換算と検査。パストレーサーの初期化時の読み込みも含む。キャッシュが使えたときは、保存した計算結果を読み込んで復元する時間 | ゲーム・描画 |
| `ibl_derive` | 環境マップ、曇り空、一様な環境から間接光のテクスチャを CPU で計算する時間。キャッシュが使えたときは計算を省くため、ほぼ 0 ms | ゲーム・描画 |
| `ibl_upload` | 上記のテクスチャの転送を CPU から呼び出す時間 | ゲーム・描画 |
| `sky_lut` | 晴れた空の基準となる 1 枚の計算と転送。透過率の表を作り直す場合はその時間も含む | ゲーム・描画 |
| `asset_flush` | 読み込み済みのテクスチャとモデルを GPU 資源にする処理。処理待ちの資産があるフレームだけが対象 | ゲーム |
| `first_frame_submitted` | プロセスの開始から通常フレームの提出が初めて成功するまで。パイプラインの作成、キューのロック待ち、フェンスのリセット、提出にかかる時間を含む | 描画（単一スレッド時はゲーム） |
| `first_frame_presented` | プロセスの開始からシステムが通常フレームの表示を初めて受け付けるまで。受付後にスワップチェーンを作り直す時間は含まない。画面が実際に光る時刻は測れない | 描画（単一スレッド時はゲーム） |

晴れた空の間接光は `sky_lut` に含め、`ibl_derive` と `ibl_upload` からは除きます。先読みのジョブは集計対象外です。

画面に出さずに描く準備のフレーム（ウォームアップ）は、最初の通常フレームに数えません。最初の表示が受け付けられた後に始まった処理は記録しません。段は入れ子になり、最後の 2 段にはそれまでの処理も含まれます。全段の所要時間を合計すると重複が生じます。

`VK_SUCCESS` と `VK_SUBOPTIMAL_KHR` はどちらも表示の受付として扱います。提出が成功した後、表示が受け付けられずに終了すると、最後の 2 段のうち `first_frame_submitted` だけが記録に残ります。

## 測り方

リポジトリの直下で実行します。1 行目は既定の設定です。

```powershell
powershell -File .\Scripts\RunStartupBudget.ps1 -Configuration RelWithDebInfo -Cache On -Runs 3
powershell -File .\Scripts\RunStartupBudget.ps1 -Configuration Debug -Cache Off -Runs 3
```

- `-Cache On` はパイプラインキャッシュを有効にし、準備のために 1 回起動してから指定回数を測ります。派生データの保存先（`NORVES_DDC_DIR`）は準備を含めて共通です。
- `-Cache Off` はパイプラインキャッシュを無効にし、毎回新しい空のフォルダを `NORVES_DDC_DIR` に指定します。準備の起動はありません。

Debug と RelWithDebInfo では、静的な HDR 環境マップから計算した間接光（IBL）のデータをディスクに保存し、次回以降の起動で再利用します。保存先は環境変数 `NORVES_DDC_DIR` で指定できます。指定しない場合は実行ファイルの隣にある `DerivedData` フォルダに保存します。Release ではこのキャッシュを使いません。

`-Cache On` と `-Cache Off` のどちらでも実行ファイルの隣にある `ShaderCache` は消しません。ドライバが持つキャッシュもこの台本では消せません。`cache.shader_disk_hits` と `cache.shader_bundle_hits` はディスクとバンドルからシェーダーを再利用した回数です。その分のコンパイルは省かれます。

Game を直接起動する例は `.\build\Game\Debug\Game.exe --exit-after-rendered-frames=3 --startup-profile=C:\work\startup.json` です。

### 記録の読み方

既定の出力先は `build/StartupBudget/<構成>-<OnまたはOff>-<日時>/` です。各回の記録は `run1/startup.json`、`run2/startup.json` など、準備の記録は `warmup/startup.json` に保存します。`-OutputDir` で変更する場合は未作成のフォルダを指定します。

`configuration` は構成、`commit` はビルドしたコミット、`time_origin` は時間の起点です。プロセスの開始時刻を取得できないときはエンジンの作成時刻（`engine_create`）を起点にします。`stages` の各段には開始時刻（`start_ms`）、所要時間（`duration_ms`）、成否（`success`）、親の位置（`parent_index`、先頭は 0）が入ります。`shader_compile` の所要時間はスレッドをまたいだ合計で、`top_files` はファイル別の合計時間が長い順に最大 8 件です。

静的な HDR 環境マップから間接光を求めるときは、`ibl_source_decode`、`ibl_derive`、`ibl_upload` の 3 段に `cache_hit` が付きます。保存した計算結果を復元できたときは `true`、それ以外は `false` です。`true` の場合もテクスチャは転送します。

パストレーサーはこのキャッシュを使わず、初期化時に HDR 環境マップを直接読み込みます。このときの `ibl_source_decode` の記録には `cache_hit` が付きません。

ログが有効なときは、JSON の保存先を指定しなくても各段の所要時間と成否を `AssetLoadProfile` の行に記録します。`shader_compile` の集計は起動ごとに 1 行です。初回の表示受付時にコンパイルがすべて終わっていればその場で、続いていれば最後の 1 件が終わった時点で出力します。表示を受け付ける前に起動が失敗した場合も、終了処理で集計を出力します。

保存した記録だけを集計するには、PowerShell で `.\Scripts\SummarizeStartupProfile.ps1 -Path $file1,$file2,$file3` のように各回のパスを渡します。構成とコミットをそろえ、プロセス開始（`process_start`）を起点にした記録を使います。記録の取りこぼし（`dropped_count`）、必須の段の欠落、失敗や未完了の段があると集計できません。

### 終了コード

`RunStartupBudget.ps1` は超過なしなら 0、超過ありなら 1 を返します。引数・記録・予算の不備や Game の異常終了、時間切れは 2 です。

`powershell -File .\Scripts\RunStartupBudget.ps1 -SelfTest` は Game を起動せず、用意した合成の記録で集計と判定を確かめます。予算のファイルの 4 区分（2 つの構成それぞれのキャッシュ有りと無し）が読めることも確かめます。成功なら 0、失敗なら 2 を返します。

## 予算の決め方

1 回の起動で同じ段が複数回走ったら所要時間を足し、走らなかった段は 0 ms として、段ごとに全回の中央値を求めます。偶数回なら中央の 2 値を平均します。中央値が予算を超えた段だけが超過です。

構成とキャッシュの設定ごとに実測し、予算を「実測の中央値 × 1.3 ＋ 余裕時間（ms）」で決めます。加えるミリ秒数は実測値のばらつきに応じて決めます。`Docs/Baselines/Startup/StartupBudget.json` の予算は現在すべて `null` です。予算が空の段は判定せず、全段が空なら終了コードは 0 です。
