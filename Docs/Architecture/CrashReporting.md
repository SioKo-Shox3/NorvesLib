# クラッシュ報告の読み方

## 概要

Windows で未処理の例外や異常終了を捉えたとき、起動に失敗したとき、描画を続けられなくなったときに、
報告を手元の `Reports` フォルダに保存する。報告を自動で送信することはない。
起動時にデバッガが付いている場合は異常終了のハンドラを設置せず、保存先も初期化しない。
前回の終了状態は読み書きせず、起動失敗や致命的な描画エラーの報告も書かない。

報告を受け取ったら、まず `report.txt` の `kind` と `reason` で何が起きたかを確かめる。
すべてのビルド構成で `thread_name` に `GameThread`、`RenderThread`、`JobSystem Worker <番号>` などの名前が入る。
ゲームスレッドの名前はハンドラの設置時に登録する。描画スレッドやジョブのワーカーには開始前に名前を付ける。
各スレッドが本処理に入る前にその名前を登録するので、本処理の開始直後に落ちても報告に名前が残る。
報告用の表にはスレッド名を 512 件まで登録できる。`--job-workers` で上限の 256 本を指定しても、
ゲーム、描画、監視などのスレッド用に 256 本分の空きがある。
開発ビルドでは `thread_id` と同じ番号の `tid` を `log_tail.txt` で探すと、直前の処理を追える。
例外が起きた場所を詳しく調べるには、`build_id` と `config` に合うシンボルを用意して `crash.dmp` を開く。

## 保存先の決め方

Game の既定の報告先は `%LOCALAPPDATA%/NorvesLib/Game/Reports/`。
親フォルダの `%LOCALAPPDATA%/NorvesLib/Game/` はセーブと設定にも使う。
フォルダ名の `Game` は `Game/Boot/GameBoot.cpp` の `BootConfig::UserDataFolderName` で指定している。
この名前を変えると報告、セーブ、設定の保存先が変わる。変更時には既存のセーブと設定を新しい場所に移し、
`GameApplicationHandler.cpp` でセーブの保存先を上書きするときに使う固定名 `Game` も同時に変更する必要がある。

`Reports` の親フォルダは次の順に決まる。

1. 起動引数 `--user-data-dir=<パス>` または `--user-data-dir <パス>` の最初の空でない値を使う。
2. 引数でパスを指定していなければ環境変数 `NORVES_USER_DATA_DIR` の値を使う。
3. どちらも空なら Windows のローカルアプリデータフォルダに `NorvesLib/<名前>/` を作る。通常は `%LOCALAPPDATA%/NorvesLib/<名前>/` になる。
4. そこにフォルダを作れなければ、環境変数 `TEMP` が指す一時フォルダの下に `NorvesLib/<名前>/` を作る。`TEMP` が空か取得できなければ `TMP` を使う。

`--user-data-dir` と `NORVES_USER_DATA_DIR` で指定したパスには直接 `Reports` を付ける。相対パスの基準は実行ファイルのあるフォルダ。
`<名前>` には `BootConfig::UserDataFolderName` を使う。空なら拡張子を除いた実行ファイル名を使い、
それも取得できなければ `NorvesLib` を使う。

クラッシュ報告に使う一時フォルダは起動時に 1 回だけ決め、そのパスを記憶する。
環境変数を調べる順序は上の 4 番でユーザーデータの保存先を決めるときと同じ。
まず `TEMP` を調べ、値が空か取得できなければ `TMP` を調べる。
環境変数の値は絶対パスにして使う。絶対パスに変換できない場合も、値を取得できなかったときと同じ扱いになる。
どちらからも絶対パスを取得できないときだけ `GetTempPathW` を使う。
この時点ではフォルダがあるか、書き込めるかは確かめない。
そのため、`TEMP` が書き込めない場所を指していると、`TMP` が使えても一時フォルダには保存できない。

起動時には `Reports` に試しのファイルと子フォルダを作れるか、既存の `Reports/.session` を置き換えられるかを確かめる。
どれかができない場合や保存先が未設定の場合は、一時フォルダの下の `NorvesLib/<名前>/Reports/` を使う。
指定先に加えてこのフォルダでも前回の `.session` を探す。
報告時に設定先で報告フォルダを作れない場合や `report.txt` を書けない場合は、一時フォルダで 1 回だけやり直す。

一時フォルダで使う `<名前>` はアプリ名と一時フォルダのパスだけで決める。両方が同じなら起動するたびに同じ場所を探す。
起動設定を作る途中で落ちた場合は拡張子を除いた実行ファイル名を使う。
フォルダ名に使える 255 文字以下のアプリ名は、次の長さの条件を満たせばそのまま使う。空白や日本語を含む名前も、64 文字を超える名前も同じ扱いになる。
たとえば `My Game` なら、上の 4 番でユーザーデータを保存するのと同じ `NorvesLib/My Game/` の下で `Reports/.session` を探す。

まず、一時フォルダを `\\?\` で始まる拡張パスで表し、次のパスが終端を含めて 1,024 文字（`CrashPathChars`）に収まるかを調べる。
ビルドが変わっても同じ名前を選べるように、ここではビルド ID を 0 文字と数える。
時刻の後の `-`、連番 `-9`、最も長いファイル名も含める。

`<一時フォルダ>\NorvesLib\<名前>\Reports\<yyyyMMdd-HHmmss>-<ビルドID>-9\gpu_fault.txt`

元の名前を使えるときは、一時フォルダのパスを元の書き方に戻し、今回のビルド ID の先頭 96 文字までを使って長さを計算し直す。
終端を除いて報告フォルダまでが 247 文字、またはファイル名までが 259 文字を超える場合は、拡張パスで同じフォルダに書く。
`COM¹` などの Windows の予約名にも拡張パスを使う。それ以外は一時フォルダのパスの書き方を変えない。

拡張パスにすると、`C:\T` は `\\?\C:\T`、共有フォルダの `\\server\share\T` は `\\?\UNC\server\share\T` になる。
`\\?\` で始まるパスはそのまま使い、`\\.\` で始まるパスは先頭を `\\?\` に変える。

空の名前、`.`、`..`、末尾が `.` か半角空白の名前はそのまま使えない。
NUL などの制御文字や `\ / : * ? " < > |` のいずれかを含む名前も同様。
こうした名前や 255 文字を超える名前は置き換える。
一時フォルダを拡張パスで表せない場合や、ビルド ID を 0 文字と数えてもパスが終端を含めて 1,024 文字を超える場合も置き換える。
置き換えるときは先頭の 64 文字までを取り出し、ASCII の英数字と `-`、`_`、`.` 以外を `_` に変える。
途中に NUL があればその手前までを使う。`.` と `..` はそれぞれ `_` と `__` に置き換える。
通常のパスと拡張パスでは末尾の `.` の扱いが異なるため、名前を置き換えた場合は一時フォルダのパスの書き方を変えない。
置き換えた名前を使うと、ユーザーデータの保存先と別のフォルダになることがある。使う名前が残らない場合や未設定の場合は一時フォルダの下の `NorvesLib/Reports/` を探す。

開発ビルド（`Debug` と `RelWithDebInfo`）のログ（既定は `Game.log`）はログを開いた時点の作業ディレクトリに残る。
`--user-data-dir` で報告の保存先を変えても、このログの場所は変わらない。

## フォルダの中身

報告ごとに `Reports/<yyyyMMdd-HHmmss>-<ビルドID>/` を作る。時刻は報告時の現地時刻で、同名のフォルダがあれば
末尾に `-2` から `-9` まで順に付けて試す。
設定した保存先でも一時フォルダでも、フォルダ名の `<ビルドID>` には先頭から最大 96 文字を使う。
パスの上限は終端を含めて 1,024 文字。時刻の後の `-` までのパスに連番 `-9`、`\gpu_fault.txt`、終端を加えて数える。
ビルド ID が残りの文字数を超える場合は末尾を切る。残りがなければ時刻の後の `-` は残し、ビルド ID を省く。
`report.txt` の `build_id` にはビルド ID 全体が残る。
どの `kind` でも、次の順にファイルを書き出す。

| ファイル | 内容と作成条件 |
|---|---|
| `report.txt` | 終了の理由、ビルド、スレッド、例外、GPU、実行環境など。これを書けなければ以降の処理を止める。 |
| `log_tail.txt` | メモリに残っている直近の診断ログを最大 2,048 件、古い順に書く。先頭の `[-0.125]` は報告の 0.125 秒前を表し、続いて重要度、カテゴリ、スレッド ID、本文が並ぶ。 |
| `gpu_fault.bin` | GPU のデバイス喪失を検知した記録があり、ドライバーからメーカー固有のバイナリを取得できたときだけ保存する。 |
| `gpu_fault.txt` | GPU のデバイス喪失を検知した記録があれば、検知した場所、CPU と GPU の描画パス、ドライバーの故障情報を書く。 |
| `crash.dmp` | 専用スレッドで作る Windows のミニダンプ。起動失敗や描画エラーでも作成を試み、完了を最大 30 秒待つ。専用スレッドの準備や書き込みに失敗した場合は残らないことがある。 |

開発ビルドでログが 0 件なら `log_tail.txt` に「ログの記録が無い」と書く。
`Release` でもファイルを作り、ログ本文の代わりに次の行を書く。

```text
Release の構成ではログの末尾を記録しない(ログは Debug と RelWithDebInfo だけ)
```

報告の成否は `report.txt` を書けたかどうかで決まる。他のファイルがすべて揃うとは限らない。
`DebugTest` を除き、最初の報告が成功すると同じプロセスではそれ以降の報告を作らない。
前回の終了状態から作る `unknown-exit` フォルダの中身は「前回の異常終了の印」を参照。

## `report.txt` の項目

UTF-8 のテキストで、1 行に 1 項目を `欄の名前=値` の形で書く。最初の `=` で区切って読む。
表は出力順で、例は各欄の書式を示す。空欄でも `=` までは出力する。
`<i>` は `0` から始まる番号で、GPU 候補は 1 台ごとに 4 行、描画パスの履歴は 1 件ごとに 1 行を繰り返す。

| 欄の名前 | 意味 | 例 |
|---|---|---|
| `schema` | 報告の書式 | `norves_crash_report_v1` |
| `redaction` | 伏せ字に必要な情報を取得できたら `applied`、取得できなければ `unavailable` | `applied` |
| `kind` | 報告の種別 | `Crash` |
| `build_id` | バージョンと Git の短いハッシュ。未コミットの変更があれば末尾に `.dirty` が付く | `0.1.0+a1b2c3d` |
| `config` | ビルド構成 | `RelWithDebInfo` |
| `git_hash` | Git の短いハッシュ。取得できなければ `nogit` | `a1b2c3d` |
| `git_dirty` | ビルド時に作業ツリーに変更があれば `1`、なければ `0` | `0` |
| `uptime_seconds` | プロセスの起動からの秒数。小数点以下 3 桁 | `12.345` |
| `process_id` | プロセス ID | `4820` |
| `game_frame` | ゲームスレッドで最後に記録したフレーム番号 | `43` |
| `game_stage` | ゲームスレッドで最後に記録した処理の段階 | `Render` |
| `render_frame` | 描画スレッドで最後に記録したフレーム番号 | `42` |
| `render_stage` | 描画スレッドで最後に記録した処理の段階 | `Record` |
| `exception_code` | Windows の例外コード | `0xc0000005` |
| `exception_address` | 例外が起きた命令のアドレス | `0x00007ff600012340` |
| `exception_module` | その命令を含む実行ファイルまたは DLL の名前 | `Game.exe` |
| `exception_rva` | 命令のアドレスからモジュールの先頭アドレスを引いた値 | `0x12340` |
| `thread_id` | 例外を起こしたスレッドの ID。指定がなければ報告を呼び出したスレッドの ID | `3184` |
| `thread_name` | その ID で登録されたスレッド名。表が満杯で登録できなかった場合など、未登録なら空欄 | `GameThread` |
| `reason` | 報告の理由を示す固定の値またはエラーメッセージ | `unhandled_exception` |
| `what` | `std::terminate` の時点で処理中の C++ 例外の説明 | `debug-crash throw-worker` |
| `gpu_published` | 選択した GPU の情報を読み取れたら `1`、それ以外は `0` | `1` |
| `gpu_name` | 選択した GPU の名前 | `NVIDIA GeForce RTX 3080` |
| `gpu_vendor_id` | ベンダー ID（16 進数） | `0x10de` |
| `gpu_device_id` | デバイス ID（16 進数） | `0x2206` |
| `gpu_driver_version` | Vulkan が返したドライバーバージョンの整数値 | `2306867200` |
| `gpu_driver_version_text` | `gpu_vendor_id` が `0x10de` なら 4 要素、その他なら 3 要素で表したドライバーのバージョン | `550.0.0.0` |
| `gpu_vulkan_version` | 選択した GPU が対応する Vulkan API のバージョン | `1.3.280` |
| `gpu_candidates` | 報告に載せた GPU 候補の数。最大 8 台 | `2` |
| `gpu_candidates_total` | 列挙した GPU の総数 | `2` |
| `gpu_candidate_<i>_name` | 候補の GPU 名 | `gpu_candidate_0_name=NVIDIA GeForce RTX 3080` |
| `gpu_candidate_<i>_api` | 候補の Vulkan API のバージョン | `gpu_candidate_0_api=1.3.280` |
| `gpu_candidate_<i>_selected` | 選択した候補なら `1`、それ以外は `0` | `gpu_candidate_0_selected=1` |
| `gpu_candidate_<i>_missing` | 不足した条件をカンマで区切った値。記録がなければ `-` | `gpu_candidate_1_missing=no_swapchain,no_sampler_anisotropy` |
| `os_version` | Windows のメジャー、マイナー、ビルド番号 | `10.0.22631` |
| `memory_total_mb` | 物理メモリの総量（MiB） | `32768` |
| `memory_available_mb` | 利用できる物理メモリの量（MiB） | `12480` |
| `processor_count` | Windows が返したプロセッサ数 | `16` |
| `command_line` | 実行ファイル名を含むコマンドライン | `Game.exe --no-dialog` |
| `storage` | 実際に使った `Reports` の親フォルダ | `D:\Data` |
| `report_dir` | 今回の報告フォルダ | `D:\Data\Reports\20261218-090501-0.1.0+a1b2c3d` |
| `log_tail_records` | 報告用に読み取れた診断ログの件数 | `42` |
| `log_suppressed_total` | 頻度制限で省略したログの累計件数 | `12` |
| `log_suppressed_unwritten` | 省略したログのうち、省略件数を知らせる行にも記録できなかった件数の累計 | `0` |
| `pass_history_count` | 報告に載せた直近の描画パスの件数。最大 64 件 | `2` |
| `pass_history.<i>` | 通し番号、フレーム番号、グラフ番号、実行順、パス名。通し番号の昇順 | `pass_history.0=seq=501;frame=42;graph=83;order=3;name=GBufferPass` |
| `last_pass` | 履歴の最後のパス名。履歴がなければ空欄 | `LightingPass` |

Windows の例外情報を受け取っていなければ `exception_code` から `exception_rva` までの 4 欄は空になる。
モジュール名や先頭アドレスを取得できないときは、対応する欄だけが空になる。

`gpu_published=0` なら `gpu_name` から `gpu_vulkan_version` までの 6 欄は空になる。
GPU を選べずに起動に失敗した場合でも、候補を列挙できていれば `gpu_candidate_<i>_missing` で不足した条件を調べられる。
順位や優先指定だけで選ばれなかった候補にも `-` が入るので、選択の有無は `gpu_candidate_<i>_selected` で確かめる。

### フレーム番号と処理の段階

Game は各スレッドが最後に処理したフレーム番号と、その中で最後に入った段階を記録する。
`game_frame` はゲームの更新を始めたときの番号、`render_frame` は描画側が受け取ったフレームの番号で、両者は異なることがある。
記録を始める前は番号が `0`、段階が空欄になる。

| `game_stage` | ゲーム側の処理 |
|---|---|
| `PreUpdate` | フレームの準備、アプリの更新処理、スクリプトの前処理 |
| `GameMode` | ワールドの更新に先立ち、ゲームモードの状態を進める |
| `World` | ワールドとその中のオブジェクトを更新する。一時停止中に続ける更新や読み込みも含む |
| `Fixed` | 物理演算などを一定の時間刻みで進める |
| `LateUpdate` | 描画用の補間率を設定し、ワールドの更新後の処理を行う |
| `Sync` | ワールドの状態を描画用のデータに反映する |
| `Render` | フレームのデータを描画側に渡す。受け渡しの待ち時間も含む |
| `Idle` | フレームの更新を終えた、または途中で打ち切った |

| `render_stage` | 描画側の処理 |
|---|---|
| `Prepare` | 受け取ったフレームの描画を準備する |
| `Acquire` | 前の処理の完了を待ち、画面に出す画像を取得する。画面に出さない描画の開始も含む |
| `Record` | 描画パスを実行し、GPU に渡す命令を記録する |
| `Submit` | 記録した命令を GPU のキューに送る |
| `Present` | 描画した画像を画面に出すよう要求する |
| `Finish` | 送信を終えたフレームの後処理を行う |
| `Idle` | フレームの描画処理を終えた |

### 描画パスの履歴

`pass_history.<i>` は CPU が描画パスの記録を始めたときの履歴で、`frame` は描画側のフレーム番号を示す。
`seq` はパスを記録するたびに、`graph` は描画グラフを実行するたびに増える。どちらもプロセス内で `1` から始まる通し番号。
`order` はそのグラフ内で GPU がパスを実行する順番で、`0` から始まる。
並列に記録すると `seq` の順と実行順が異なることがある。GPU の実行順を追うときは `graph`、次に `order` を比べる。
`last_pass` は履歴で `seq` が最大のパスで、CPU が記録を始めた時点で履歴に入る。
GPU がどこまで進んだかを調べるには、`gpu_fault.txt` に残る GPU の通過点（チェックポイント）を見る。

### 報告の種別

| `kind`（`CrashKind`） | 報告のきっかけ |
|---|---|
| `Crash` | Windows の未処理例外、純粋仮想関数の呼び出し、C ランタイム（CRT）への不正な引数 |
| `Terminate` | `std::terminate` の呼び出し |
| `Abort` | `SIGABRT` の受信 |
| `FatalRender` | 描画を続けられないエラー。GPU メモリ不足も含む |
| `GpuLost` | 描画エラーの種別が `GpuDeviceLost` |
| `StartupFailure` | `InitializePlatform` や `ApplicationProcessor::Initialize` の失敗、または致命的なエラーの記録がなく `Run` が `-1` を返した場合 |
| `Hang` | 応答停止用の列挙値。現在のハンドラからは出力しない |
| `DebugTest` | 診断用の列挙値。`--debug-crash` で起こした異常には、ハンドラやエラー処理が捉えた種別を使う |

列挙値に該当しない場合、文字列への変換は `Unknown` を返す。

### 報告の理由

| `reason` | `kind` | 意味 |
|---|---|---|
| `unhandled_exception` | `Crash` | Windows の未処理例外フィルタに届いた。アクセス違反やスタックの溢れを含む |
| `std_terminate` | `Terminate` | C++ の未捕捉例外や `noexcept` 違反などで `std::terminate` が呼ばれた |
| `abort` | `Abort` | `abort()` などで `SIGABRT` が届いた |
| `pure_virtual_call` | `Crash` | 純粋仮想関数を呼び出した |
| `invalid_parameter` | `Crash` | CRT が不正な引数を検出した |
| `platform_initialize_failed` | `StartupFailure` | `InitializePlatform` が失敗した |
| `application_initialize_failed` | `StartupFailure` | `ApplicationProcessor::Initialize` が失敗した |
| `application_run_failed` | `StartupFailure` | 初期化に成功した後、`ApplicationProcessor::Run` が `-1` を返し、致命的なエラーの記録がなかった |
| エラーメッセージ | `FatalRender`、`GpuLost`、`StartupFailure` | 描画エラーの例外の `what()` や、呼び出し元が渡した説明。起動失敗時は先に記録した理由があればその内容 |

`ApplicationProcessor::Initialize` の実行中は最初の致命的な描画エラーの報告を保留する。
初期化に成功すると `FatalRender` または `GpuLost` として報告する。失敗すると `StartupFailure` にまとめ、
最初に記録した空でない理由を使う。理由がなければ表の起動失敗の固定値を使う。

開発ビルドで起動失敗だけを知らせるログは `STARTUP_FAILURE_EXIT reason=<固定値> dialog=<shown または suppressed> exit_code=-1`。
致命的なエラーの詳細がある場合は `FATAL_ERROR_EXIT` にまとめ、終了コードは適合する GPU がなければ `3`、その他は `1` になる。
ログの初期化失敗や、起動前の確認で `PreflightResult::Fail` を返した場合には、この起動失敗の報告は作らない。

## `gpu_fault.txt` の読み方

GPU のデバイスが失われたことを最初に検知したときの記録を、すべてのビルド構成で保存する。
画面の出力先だけが失われた場合（`SurfaceLost`）は作らない。
まず `site` でエラーを検知した場所を確認する。`gpu_last_pass` に名前があれば `cpu_last_pass` と比べる。
`cpu_last_pass` は検知時、`report.txt` の `last_pass` は報告の作成時の記録なので、異なることがある。
検知した場所と故障の原因になったパスは異なることがある。

| 欄の名前 | 意味 |
|---|---|
| `schema` | 書式は `norves_gpu_fault_v1` |
| `redaction` | 伏せ字に必要な情報を取得できたら `applied`、取得できなければ `unavailable` |
| `snapshot` | 採取を終えていれば `complete`。最大 2 秒待っても採取中なら `incomplete` |
| `trigger`、`trigger_code` | 検知したエラーの名前 `VK_ERROR_DEVICE_LOST` と数値 `-4` |
| `site` | エラーを検知した処理の名前。画像の取得時は `VulkanSwapChain::BeginFrame.AcquireImage`、フレームの送信時は `VulkanSwapChain::SubmitFrame.QueueSubmit` など |
| `injected` | デバイス喪失を模擬した場合は `1`、実際にエラーを検知した場合は `0` |
| `cpu_last_pass`、`cpu_last_pass_detail` | 検知時に CPU の履歴から読み取れた最新のパス名と `seq`、`frame`、`graph`、`order`。履歴がなければ両方とも空欄 |

`snapshot=incomplete` の場合は `cpu_last_pass_detail` の行で終わり、`gpu_fault.bin` も作らない。
`complete` は採取処理が終わったことを示す。どの情報を取得できたかは次の欄で分かる。
`[i]` は `0` から始まる番号。アドレス、メーカー固有の情報、チェックポイントはそれぞれ最大 16 件を記録する。

| 欄の名前 | 意味 |
|---|---|
| `gpu_last_pass`、`gpu_last_pass_detail` | GPU が最後に到達したと推定したパス名と `seq`、`frame`、`graph`、`order`、`queue`、`stage` |
| `fault_status`、`fault_result` | 故障情報の取得状況と Vulkan の問い合わせ結果の数値。問い合わせていないときも数値は `0` になる |
| `description` | ドライバーが返した故障の説明 |
| `address_count`、`address_total` | 保存したアドレスの件数とドライバーが知らせた総数 |
| `address[i].type`、`address[i].address`、`address[i].precision` | アクセスの種類（`WRITE_INVALID` など）、報告されたアドレス（16 進数）、アドレスの精度 |
| `vendor_count`、`vendor_total` | 保存したメーカー固有の情報の件数とドライバーが知らせた総数 |
| `vendor[i].description`、`vendor[i].code`、`vendor[i].data` | メーカーによる説明、故障コードと付加データ（ともに 16 進数） |
| `vendor_binary_total`、`vendor_binary_written` | ドライバーが知らせたバイナリの総バイト数と `gpu_fault.bin` に書き込めたバイト数（最大 128 KiB） |
| `checkpoint_status` | チェックポイントの取得状況 |
| `checkpoint_count`、`checkpoint_total` | 保存したチェックポイントの件数とキューから取得した総数 |
| `checkpoint[i].queue`、`checkpoint[i].stage` | キューの名前（`graphics` または `present`）と GPU の処理段階（`TOP_OF_PIPE` など。未識別なら `UNKNOWN`） |
| `checkpoint[i].marker` | GPU がその段階で到達した印の番号。CPU の履歴の `seq` に対応する |
| `checkpoint[i].pass`、`checkpoint[i].pass_detail` | 印に対応するパス名と `frame`、`graph`、`order`。履歴から読み取れなければ両方とも空欄 |
| `gpu_name`、`gpu_vendor_id`、`gpu_device_id` | GPU の名前、メーカー ID、デバイス ID。ID は 16 進数 |
| `gpu_driver_version`、`gpu_vulkan_version` | ドライバーのバージョンの整数値と、対応する Vulkan API のバージョン |

### 故障情報とチェックポイントの取得状況

| 値 | `fault_status` | `checkpoint_status` |
|---|---|---|
| `captured` | 故障の詳細を取得した。一部だけ取得できた場合も含む | 1 件以上取得した |
| `feature_unavailable` | デバイスの故障情報を取得する機能が無効 | — |
| `extension_unavailable` | — | チェックポイント用の拡張機能が無効 |
| `function_unavailable` | 故障情報を取得する関数が使えなかった | チェックポイントを取得する関数が使えなかった |
| `counts_failed` | 件数やサイズを取得できなかった | — |
| `details_failed` | 件数やサイズを取得した後、詳細を取得できなかった | — |
| `no_data` | — | 問い合わせたが、印が 1 件もなかった |
| `injected` | デバイス喪失を模擬したため問い合わせていない | 同左 |

### GPU が最後に到達したパスの決め方

エンジンは描画パスの開始時に GPU の命令列に印を付ける。
NVIDIA の拡張機能 `VK_NV_device_diagnostic_checkpoints` が使えると、処理の各段階で GPU がどの印に到達したかをキューごとに調べられる。
NVIDIA 以外の GPU ではチェックポイントが空になる。CPU のパス履歴とドライバーから取得できた故障情報を手掛かりにする。

印の番号に対応するパスを CPU の履歴から探し、`graph` が最も大きいものを選ぶ。
同じグラフなら `order` が大きい方を選び、同じパス内に複数の印があれば `seq` が大きい方を選ぶ。
履歴の上書きなどで対応するパスが 1 件も見つからない場合は、番号が `0` の印を除き、番号が最も大きい印を選ぶ。
この場合は `seq`、`queue`、`stage` だけを
`gpu_last_pass_detail` に残し、パス名は空欄にする。該当する印もなければ両欄とも空になる。
印への到達だけではパスの完了や故障の原因は断定できない。各段階の印が示す詳しい進み具合は実機でまだ確認していない。

## 前回の異常終了の印

ハンドラを設置できた場合は「保存先の決め方」で決まった指定先の `Reports/.session` と、
起動時に決めた一時フォルダの下の `NorvesLib/<名前>/Reports/.session` を両方読む。
指定先に書き込めず、今回の保存先が一時フォルダに切り替わった場合も元の指定先を読む。両方が同じファイルなら 1 回だけ読む。

ファイルの先頭は `schema=norves_crash_session_v1` で、続いて `state`、`build`（ビルド ID）、`pid`（プロセス ID）、
`start`（起動時刻）をこの順に 1 行ずつ `名前=値` で書く。
`start=` の値は 1601 年 1 月 1 日 0 時（UTC）から起動までの時間を 100 ns 単位で数えた 10 進の整数で、
同じ起動の `running`、`clean`、`reported` には同じ値を使う。
`running` のときは必ず `log=` の行を付ける。ログを出さない `Release` では値を空にする。
開発ビルドでは通常の名前でも別名でも、今回開くログの絶対パスを UTF-8 で書く。
値を空にするのは、絶対パスを取得できない場合、パスに改行が含まれる場合、
パスを書くと末尾の改行を含めて `.session` 全体が 16 KiB を超える場合だけである。
`reported` のときだけ末尾に `report=<報告フォルダのパス>` が付く。

| `state` | 書き込む時点 |
|---|---|
| `running` | 前回の状態を読み終え、今回の実行を始めたとき |
| `reported` | 今回の報告を保存できたとき。終了処理でも `clean` で上書きしない |
| `clean` | 報告がないまま通常の終了処理を通ったとき。終了コードが `0` だったことまでは示さない |

`state` が `running`、`clean`、`reported` のいずれかなら、その `.session` を有効な印とする。
有効な印が 1 つならそれを前回とし、2 つなら `start=` の値が大きい方（起動時刻が新しい方）を前回とする。
`start=` のない古い形式は値を `0` とみなし、最も古い印として扱う。
`start=` の値が同じなら `running` を優先し、両方が `running` なら指定先の印を使う。
前回に選ばなかった印は状態にかかわらず退避しない。
どちらにも `.session` がなければ、前回の記録はないと判断する。

次のいずれかに当てはまる場合は、前回を判定できないものとして扱う。

- 指定先か一時フォルダの `.session` を読めなかった。ファイルがない場合は除く。
  別のプロセスが読み取りを許可せずに開いている場合や、読み取り権限がない場合、ファイルが 16 KiB を超える場合などが該当する。
- 有効な印が 1 つもなく、空の `.session` か `state` が分からない `.session` がある。
- `.session` のパスを組み立てる途中や、ファイルを読む途中で例外が出た。そのファイルだけを読めなかったものとする。
- 2 つの `.session` が同じファイルかどうかの確認中に例外が出た。
  別のファイルとして一時フォルダの `.session` も読み、上の規則に従って前回の記録を選ぶ。
- 前回と今回のログが同じファイルかどうかの確認中や、前回のログの読み取り中に例外が出た。
  この場合はログを写さず、`session.txt` の退避と今回の `.session` の書き込みを続ける。

片方の `.session` を読めなくても、もう片方に有効な印があれば、退避にはその印を使う。
前回の状態が `running` なら、今回の保存先に `Reports/<yyyyMMdd-HHmmss>-unknown-exit/` を作り、
前回の `.session` を `session.txt` に写す。フォルダ名には今回の起動時刻を使う。
この処理では前回の `report.txt` や `crash.dmp` を作り直せない。

開発ビルドでは今回のログを開く前に、前回のログを読めれば同じファイル名で退避先に写す。
前回の `.session` に `log=<絶対パス>` があればその場所を探し、`log=` の値が空ならログは写さない。
`log=` の行自体がない古い `.session` のときだけ、今回の作業ディレクトリで起動設定のログ名（既定は `Game.log`）を使って探す。
64 MiB を超えるログは写さず、`session.txt` に `log_copy=skipped_too_large` を追記する。`Release` はログを写さない。

退避先のフォルダを作れない場合や、`session.txt`、ログの写し、今回の `.session` のいずれかを書けない場合は、
今回のログを開く前に一時フォルダの `NorvesLib/<名前>/Reports/` で 1 回だけやり直す。
退避や書き込みの途中で例外が出た場合も、書けなかった場合と同じように扱う。
すでに同じ一時フォルダを使っている場合はやり直さない。

一時フォルダに切り替えても、起動時に選んだ印をそのまま使う。
前回が `running` なら、元の保存先で退避が済んでいても、切り替えた先に `Reports/<yyyyMMdd-HHmmss>-unknown-exit/` を作る。
そこに前回の `.session` を `session.txt` として写し、開発ビルドでは読み取れた前回のログも写す。その後で今回の `.session` を書く。
元の退避フォルダは消さないので、同じ異常終了の記録が 2 か所に残ることがある。

今回の保存先の `.session` だけを更新し、もう一方の印は消さない。
次の起動で両方の印を読めて、今回の印の `start=` の値が大きければ、もう一方に古い `running` が残っていても退避しない。

開発ビルドでは退避の結果が分かった後、`running` を書く前に今回のログ名を決める。
次のどちらかに当てはまると、今回のログを別名で開く。`Release` はログを開かない。

- 前回を判定できない。前回と今回のログが同じファイルかどうかや、退避の成否にかかわらず、必ず別名を使う。
- 前回の `running` に対応するログが今回開く予定のファイルに残っていて、次のいずれかに当てはまる。
  - 前回のログを写せなかった。ログを読めない場合や 64 MiB を超える場合、退避先を作れない場合や書き込めない場合を含む。
  - 今回の `.session` を指定先にも一時フォルダにも書けなかった。前回のログを写せた場合も別名を使う。

前回を判定できた場合は、一時フォルダでのやり直しで前回のログと今回の `.session` を両方保存できれば、通常の名前でログを開く。

別名は `<名前>-<プロセスID>-<起動時刻>.<拡張子>` の形で、既定の `Game.log` なら `Game-<プロセスID>-<起動時刻>.log` になる。
プロセス ID が前回と同じでもログの名前が重ならないように、起動時刻を付ける。
起動時刻は 1601 年 1 月 1 日 0 時（UTC）からの時間を 100 ns 単位で数えた 10 進の整数で、`start=` とは別に取得する。

別名で開くときに今回の `.session` を書けた場合は、`log=` に別名の絶対パスを記録する。
絶対パスを取得できない場合、パスに改行がある場合、パスを書くと `.session` が 16 KiB を超える場合も、ログは別名で開く。
このときは `log=` が空になるため、次の起動ではそのログを退避できない。

別名を使って古いログの上書きを防ぐのは、その起動だけ。次の起動では `start=` の規則で前回を選び直す。
通常の名前に戻ると、その名前で残っていた古いログは退避できていなくても上書きされる。
片方の `.session` がずっと読めない環境では、起動のたびに別名のログが増える。

開発ビルドでは前回の状態が `running` なら、ログの先頭付近の `BUILD_INFO` に続いて次の警告が出る。
`copy` は最後に退避できたフォルダのパスを示す。両方に退避できた場合は一時フォルダ側のパスになり、どこにも退避できなければ空になる。
`log_copied` は前回のログを少なくとも 1 か所に写せたときに `1`、それ以外は `0` になる。

```text
PREVIOUS_SESSION_UNKNOWN_EXIT pid=<前回のプロセスID> build=<前回のビルドID> copy="<退避先>" log_copied=<0または1>
```

今回の `.session` を書けなかった場合は、どのビルド構成でも終了時に `clean` を書かない。
ハンドラを設置できても今回の起動状態を記録できなかった場合は、ログ名を変えたかどうかにかかわらず、
開発ビルドのログに次の警告が出る。

```text
CRASH_SESSION_NOT_RECORDED 今回の起動状態を .session に記録できませんでした
```

前回の状態やログを確認するときは、次の 3 点に注意する。

- 別名でログを開くと、`Game.log` だけを読むスクリプトでは今回のログを見つけられない。
- `start=` は OS の時計を使うため、時計を戻すと前回の判定を誤ることがある。
- 一時フォルダに `running` が残ったまま、起動のたびに `--user-data-dir` で新しいフォルダを指定すると、毎回その `running` を前回として退避する。
  次の起動でも同じ指定先から今回の新しい印を読めれば、古い `running` を再び退避せずに済む。

## 捉えられる異常と限界

`WinMain` は引数を解析して窓の表示条件を決め、`InstallHandlers` を呼んでから `CreateApplicationBootConfig` で起動設定を作る。
ハンドラを設置できた場合は `ConfigureStorage` で保存先を設定し、前回の状態を確認してからアプリを起動する。

- Windows の構造化例外処理（SEH）で処理されなかった例外は、未処理例外フィルタ（UEF）で捉える。
  フィルタは例外情報とスレッド ID を報告に渡し、`EXCEPTION_EXECUTE_HANDLER` を返す。
- `std::terminate` の時点で処理中の例外が `std::exception` なら `what()` の内容を `what` に残す。
  それ以外の例外なら `non_std_exception`、処理中の例外がなければ空欄になる。
- `abort()` は `SIGABRT` で捉える。`_set_abort_behavior` で CRT のメッセージと障害報告の呼び出しを抑える。
  純粋仮想関数の呼び出しと不正な引数にも専用のハンドラを設定する。
  `std::terminate` を含むこれらの CRT 経由の異常では報告後に終了コード `3` でプロセスを終了する。
- スタックが溢れても例外を処理できるよう、`SetThreadStackGuarantee` に 64 KiB を指定する。
  ゲームスレッドに加え、`Thread::Start` の開始フックを通る描画スレッドやジョブのワーカーにも設定する。
  各スレッドで `std::set_terminate` と `std::signal(SIGABRT, ...)` も呼ぶ。

Vulkan の論理デバイスを作った直後に UEF を設定し直す。開発ビルドでは、元の設定が残っていれば
`CRASH_FILTER_KEPT`、置き換えられていれば `CRASH_FILTER_RESTORED` がログに出る。
その後に別のモジュールが UEF を置き換えると、未処理例外が届かないことがある。
プロセスの外から強制終了された場合もハンドラは動かない。`running` が残っていれば次の起動で終了処理を通らなかったことだけが分かる。

実機で確かめる点は MSVC での `std::terminate` と `SIGABRT` の設定がスレッドごとにどう働くか、`Release` の `abort()` がハンドラに届くかの 2 点。

## エラーを知らせる窓

クラッシュ後、起動失敗時（`StartupFailure`）、致命的な描画エラーが起きたときは、別のスレッドでエラーの窓を出す。
報告を保存できた場合は本文に保存先が表示される。
「はい」で報告フォルダが開き、「いいえ」で窓が閉じる。保存先を表示できない場合は「OK」だけが出る。
このスレッドを作れない場合や動かせない場合は、いずれのエラーでも窓を出さない。保存できたログと報告だけが残る。

`--no-dialog` を指定するか、環境変数を `NORVES_NO_DIALOG=1` にすると窓を出さない。
`--exit-after-frames=`、`--exit-after-rendered-frames=`、`--capture-png=` で始まる引数があるときも同じ。
これらの指定は起動設定を作る前から有効で、作成中に異常が起きても窓を出さない。

## PDB の保管とダンプの開き方

PDB はダンプに記録されたアドレスから関数名やソースの行を調べるためのシンボルファイル。
`Release` のビルド後にリポジトリのルートで次のコマンドを実行する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/ArchiveReleaseSymbols.ps1 -BuildDirectory build -Configuration Release
```

`Scripts/ArchiveReleaseSymbols.ps1` は実行ファイルに埋め込まれたビルド ID をビルド時の記録と照合し、
実行ファイルと PDB が対になっているかを `GUID` と `Age` で確認する。
既定の保管先は `symbols/<ビルドID>/` で、`Game.exe`、`Game.pdb`、`symbols.json` が入る。`-CheckOnly` を付けると確認だけで複製しない。

報告を受け取ったら `report.txt` の `build_id` で保管先を探し、`symbols.json` の `config` も報告と一致するか確かめる。
ビルド ID には構成名が含まれない。`RelWithDebInfo` のダンプにはそのビルドの実行ファイルと PDB を用意する。

### Visual Studio で開く

1. 「ファイル」から「開く」→「ファイル」を選んで `crash.dmp` を開く。
2. 「ツール」→「オプション」→「デバッグ」→「シンボル」で、対になる `Game.pdb` がある保管先をシンボルのパスに追加する。
3. ダンプの画面で「ネイティブのみでデバッグ」を選び、対象スレッドの「呼び出し履歴」で関数名と行を調べる。

### WinDbg で開く

1. `crash.dmp` を開く。`.sympath` で現在のシンボルのパスを確認する。Windows のシンボルの取得先を初期設定する場合は先に `.symfix` を実行する。
2. `.sympath+ D:\NorvesLib\symbols\0.1.0+a1b2c3d` のパスを実際の保管先に置き換えて実行し、`.reload /f` でシンボルを読み直す。
3. 例外情報がある場合は `.ecxr` で例外発生時の状態に切り替え、`k` で呼び出し履歴を表示する。
   例外情報がないダンプでは `~` でスレッドを一覧し、`report.txt` の `thread_id` に対応するスレッドを選んで `k` を実行する。

## 個人情報の注意

`report.txt` の理由、例外の説明、コマンドライン、パスなどの文字列と、`log_tail.txt` のカテゴリと本文では、
環境変数 `USERPROFILE` と `USERNAME` の値を `<user>`、`COMPUTERNAME` の値を `<pc>` に置き換える。
`USERNAME` と `COMPUTERNAME` の値が UTF-8 で 3 バイト未満なら、単語の一部として現れたときは置き換えない。
3 つの値を揃えられないときは `redaction=unavailable` となり、伏せ字の対象となる空でない値全体を `<redacted>` にする。

`redaction=applied` でも、コマンドラインやログに別の人名、パス、引数に渡した秘密情報が残ることがある。
`crash.dmp` にはメモリの一部が含まれ、伏せ字の処理はかからない。`.session` の報告先や `unknown-exit` に写したログにも注意する。
人に渡す前にテキストの内容と添付ファイルを確認し、共有できない情報を含むファイルは渡さない。

## 開発ビルドで故意にクラッシュを起こす方法

`DebugCrash` の基本形式は `--debug-crash=<kind>[@frame=N]`。種別が `gpu-fault` のときだけ `@pass=<パス名>` も指定する。この機能は開発ビルド専用で、`Release` には含まれない。
`@frame=N` は完了したフレームの数を正の整数で指定する。省略時は `1`。
`startup-fail` を除き、完了数が初めて `N` 以上になったときに 1 回だけ処理する。描画とワーカーでは、該当する処理を実行した時点で異常が起きる。

次の表は、アプリが `DebugCrash` の各関数を呼び、ハンドラやエラー処理が異常を捉えた場合の対応を示す。
起動引数を読む `ConfigureDebugCrash` とフレームごとに判定する `TickDebugCrash` を呼んでいないアプリでは、引数だけを指定しても異常は起きない。

| 引数の種別 | スレッドと処理 | 報告の `kind` |
|---|---|---|
| `av-game` | ゲームスレッドでアドレス `0` に書き込み、アクセス違反を起こす | `Crash` |
| `av-render` | 描画スレッドで `GetDebugCrashOverlayPass` が返す描画パスを実行し、アクセス違反を起こす | `Crash` |
| `av-worker` | `JobSystem` のワーカーでアクセス違反を起こす | `Crash` |
| `throw-worker` | `JobSystem` のワーカーで `std::runtime_error("debug-crash throw-worker")` を投げ、未捕捉のまま終了する | `Terminate` |
| `abort` | ゲームスレッドで `std::abort()` を呼ぶ | `Abort` |
| `stack-overflow` | ゲームスレッドで再帰呼び出しを繰り返し、スタックを使い切る | `Crash` |
| `fatal-render` | 描画スレッドで `std::runtime_error("debug-crash fatal-render")` を投げ、描画の致命的なエラーとして処理する | `FatalRender` |
| `gpu-fault@pass=<パス名>` | 指定した描画パスの直後に GPU が無効なアドレスへ書き込む | `GpuLost` |
| `startup-fail` | 起動時のゲームスレッドで `ShouldFailStartupForDebugCrash` が `true` を返し、呼び出し元が初期化失敗として扱う。フレーム数は待たない | `StartupFailure` |

単一スレッド描画（`--render-thread=st`）では `av-render` と `fatal-render` の描画パスをゲームスレッドで実行する。
有効な指定を読むと `DEBUG_CRASH_ARMED`、異常を起こす直前に `DEBUG_CRASH_FIRE` が種別とフレーム数とともにログに出る。
種別やフレーム数が不正なら `DEBUG_CRASH_INVALID` が出て指定は無効になる。ワーカーへの処理の登録に失敗した場合は `DEBUG_CRASH_SUBMIT_FAILED` が出る。

`Scripts/Test-CrashReport.ps1` がある環境では `-Configuration`、`-BuildDirectory`、`-TimeoutSeconds` を指定し、`-Kinds` で確認する種別を選ぶ。
スクリプトは `--user-data-dir` に一時フォルダを指定し、`--no-dialog` を付けて起動して `Reports` を検査する。
`-SmokeOnly` は故意のクラッシュを起こさずに正常終了を確かめるときに使う。

### 指定したパスの直後に GPU の故障を起こす

**GPU ドライバーがリセットされ、同じ PC で動いているほかのアプリにも影響するおそれがある。**
`--debug-crash=gpu-fault@pass=<パス名>` は GPU に無効なアドレスへの書き込みを 1 回だけ実行させる。
これでデバイスが失われると `gpu_fault.txt` に `injected=0` と記録する。

`@frame=N` は `@pass=<パス名>` の前後どちらにも付けられる。
ゲーム側が `N` フレーム以上の処理を終えた後に作るフレームだけが対象になる。
それより前に作ったフレームはまだ描画中でも対象にならない。
対象のフレームで指定した名前のパスを最初に描いた直後に、GPU の故障を起こす計算を記録する。
パス名は `pass_history.<i>` の `name` で調べる。大文字と小文字を区別し、`IRenderGraphPass::GetName()` が返す名前全体と照合する。
名前が一致しなければ実行しない。計算の直前に `DebugGpuFault@<パス名>` という印を付け、履歴には UTF-8 で 39 バイトに収まる部分までを残す。

`gpu-fault` でパス名が未指定、空、または UTF-8 で 39 バイトを超える場合は `DEBUG_CRASH_INVALID` が出る。
ほかの種別に `@pass=` を付けた場合や、不明な項目や重複した項目がある場合も指定は無効になる。
`gpu-fault` の場合だけ `DEBUG_CRASH_ARMED` と `DEBUG_CRASH_FIRE` に `pass=<パス名>` が付く。
バッファのデバイスアドレスが使えない場合や、シェーダーの読み込み、パイプラインの作成、命令の記録に失敗した場合は
`DEBUG_CRASH_GPU_FAULT_FAILED reason=<理由>` を 1 回だけ出し、再試行しない。
確認用の `debug_gpu_fault.comp` は標準のシェーダーバンドルに含まれないため、`--shader-bundle-required` を付けると読み込めない。

デバイスを失わせずに終了時の処理だけを確認するには、開発ビルドで環境変数 `NORVESLIB_FORCE_DEVICE_LOST` に
`submit`（命令の送信時）か `acquire`（画像の取得時）を設定する。
この場合は `injected=1` となり、故障情報とチェックポイントをドライバーに問い合わせない。
