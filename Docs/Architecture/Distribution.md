# Windows 向けの配布物

配布するのは `Game.exe`、ゲームが使うデータ、実行に必要な DLL、ライセンスの原文をそろえたフォルダです。
[BuildDistribution.ps1](../../Scripts/BuildDistribution.ps1) でこのフォルダを作り、[TestDistribution.ps1](../../Scripts/TestDistribution.ps1) で中身を調べます。既定の[配布一覧](../../Assets/Config/distribution.json)にあるシーンはランチャーと `rendering3dtest` です。

## 組み立てる前の準備

Windows で次のものを用意します。コマンドはリポジトリの一番上のフォルダで PowerShell から実行します。

- Visual Studio 2022 の「C++ によるデスクトップ開発」、C++23 に対応する MSVC x64/x86 ビルドツール、Windows SDK
- Windows PowerShell 5.1、Git、CMake 3.28 以上と付属の CPack（ZIP を作るツール）。`git` と `cmake` を実行できるようにします。
- Python 3.10 以上。段 9 で生成 AI の使用申告を検査するときに使います。
- `shaderc_combined` を含む Vulkan SDK。環境変数 `VULKAN_SDK` が SDK のフォルダを指していることを確かめます。

最初のコマンドで Git のサブモジュールとして管理している FreeType を指定のバージョンで取得します。
既定の一覧に必要な Poly Haven の元画像とモデルは Git に入っていません。続く 2 本のスクリプトで取得します。ダウンロードにはネットワーク接続が必要です。

```powershell
git submodule update --init -- Library/ThirdParty/freetype
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/FetchPolyHavenTextures.ps1 -Set startup
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/FetchPolyHavenModels.ps1 -Set startup
```

画像は `Assets/Textures/PolyHaven/`、モデルと付属のバイナリや画像は `Assets/Models/PolyHaven/` に入ります。
組み立てのスクリプトは元のファイルを自動では取得しません。

## フォルダと ZIP の作成

配布フォルダの `Assets/manifest.json` に生成元の記録がない資産が 1 つでも残っていると、既定の設定では段 9 で組み立てが止まります。人が作った資産にも記録が必要です。

出力先に同じ製品名とバージョンの配布フォルダがあると、組み立ての段 7 で中身ごと作り直します。残しておきたい場合は別の出力先を指定してください。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/BuildDistribution.ps1 -Configuration Release -OutDir build/Distribution/dist-release -Zip
```

`$LASTEXITCODE` が 0 なら成功、1 なら失敗です。成功したら次のコマンドでフォルダを検査します。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/TestDistribution.ps1 -DistDir build/Distribution/dist-release -ContentOnly
```

| 組み立ての引数 | 指定するもの |
|---|---|
| `-OutDir`（必須） | 配布フォルダと ZIP を置く親フォルダ。下に挙げる作業用の 4 フォルダとその中は指定できません。 |
| `-Configuration` | `Release`（既定）か `RelWithDebInfo`。構成名は出力名に入らないので、両方を残すときは出力先を分けます。 |
| `-Zip` | フォルダに加えて ZIP も作ります。省くと段 9 で終わります。 |
| `-ListPath` | 配布一覧の JSON。既定は `Assets/Config/distribution.json` です。別の一覧を使うときは検査にも同じ `-ListPath` を渡します。 |
| `-AssetCook` | 資産の変換や検査に使う実行ファイル。既定は `build/Distribution/cmake/Tools/AssetCook/<構成>/AssetCook.exe` です。指定しても段 2 のビルドは行います。 |
| `-Python` | 生成 AI の使用申告の検査に使う Python の実行ファイル名かパス。既定は `python` です。 |
| `-SkipAiDisclosure` | 申告の検査だけを省きます。パックは検査します。手元で動かすだけのときに使い、この指定で作った配布物は頒布しないでください。 |

### 配布フォルダの中身

この例では `build/Distribution/dist-release/` に `NorvesLib-0.1.0/` と `NorvesLib-0.1.0.zip` ができます。名前は配布一覧の `name` と、リポジトリ直下の [CMakeLists.txt](../../CMakeLists.txt) の製品バージョンを組み合わせたものです。ZIP を展開すると同名のフォルダができます。

| 配布フォルダからの相対パス | 作り方 |
|---|---|
| `Game.exe` | 配布用の設定でビルドした Game を配置します。 |
| `*.dll` | Windows で MSVC を使う場合に CMake の `InstallRequiredSystemLibraries` が集めた再頒布用の DLL を置きます。 |
| `Assets/manifest.json` | 変換後の資産の一覧（マニフェスト）をまとめます。ゲームはここで資産の名前から読み込むパックとその中の項目を探します。 |
| `Assets/Cooked/` | 画像、モデル、音声などを実行用に変換してまとめたファイル（パック）のうち、マニフェストが参照する `.nvpkg` を置きます。音声は `Assets/Cooked/shared/audio.nvpkg` にまとまります。 |
| `Assets/Fonts/`、`Assets/Config/` など | 配布一覧の `raw` に合うファイルを、元のフォルダ構成のままコピーします。 |
| `Assets/Scenes/`、`Assets/Scripts/` | 既定ではどちらも空のフォルダです。ZIP にも空のまま入ります。 |
| `Shaders/shaders.nvspv` | `Assets/Shaders/shaders.manifest.json` に従って AssetCook が描画用のプログラム（シェーダー）を変換し、1 ファイルにまとめます。 |
| `Licenses/THIRD_PARTY_NOTICES.txt`、`Licenses/<id>/` | ライセンスの台帳から、各製品の表記と原文をまとめたファイルと、製品別の原文を作ります。 |
| `build_info.json` | `BuildInfo.<構成>.json`、配布一覧、`shaders.nvspv.json` から製品名、版、ビルド ID、Git の情報、構成、シーン、シェーダーの変換情報を記録します。 |

### 組み立ての各段と中間ファイル

画面の `[4/10]` は段 4 を表します。画像やモデルなどを実行用に変換する処理を「クック」と呼びます。

| 段 | 処理 |
|---|---|
| 1 | 配布一覧の形式、資産セットの定義、音声ファイル、`raw` の対象、出力先を確認します。`test_only` に一致する資産か、`raw` でコピーできないファイル（PDB やシェーダーのソースなど）があれば、該当するパスをすべて表示して止まります。 |
| 2 | CMake に `-DNORVES_DISTRIBUTION_BUILD=ON` と `-DNORVES_DISTRIBUTION_NAME=<製品名>` を渡し、Game と AssetCook をビルドします。 |
| 3 | 指定したセットをクックします。音声は同じクリップへの重複した参照をまとめ、1 つのパックにします。 |
| 4 | 変換対象の一覧と各マニフェストを照合します。項目の重複、パックの有無、コピー先の重複を調べ、マニフェストを 1 つにまとめます。 |
| 5 | パック、マニフェスト、`raw` のファイル、変換したシェーダー、ライセンスを配置前のフォルダに集めます。`raw` で指定した空のフォルダも作ります。 |
| 6 | `build_info.json` を作ります。未コミットの変更があると `dirty` が `true` になり、警告が出ます。 |
| 7 | `cmake --install` で [Game/CMakeLists.txt](../../Game/CMakeLists.txt) の `NorvesDistribution` に属するファイルを出力先に配置します。 |
| 8 | `Game.exe` 内で見つけた MSVC の再頒布用 DLL が実行ファイルの隣にあるかを調べます。 |
| 9 | [VerifyDistribution.ps1](../../Scripts/VerifyDistribution.ps1) が `AssetCook --verify-pack` で配置後のパックとマニフェストを検査します。続いて `ExportAiDisclosure.py` に `--check` を付けて生成 AI の使用申告を検査し、`Assets/manifest.json` で生成元の記録に抜けがないか、許可されていないライセンスがないかを調べます。 |
| 10 | `-Zip` を付けたときだけ、CPack が同じ `NorvesDistribution` の指定で ZIP を作り、スクリプトが出力先に移します。 |

段 9 ではパックの検査に失敗しても申告の検査を続け、最後に両方の結果を表示します。どちらかが失敗すると配布フォルダを残して組み立てを止めます。`-Zip` を付けていても新しい ZIP は作りません。

`build/Distribution/` の下には次の作業用フォルダが残ります。

| フォルダ | 中身と再実行時の扱い |
|---|---|
| `cmake/` | CMake の設定、ビルドした実行ファイル、`generated/Diagnostics/` のビルド情報。`cmake/stage/` は段 5 で作り直し、段 6 までに配置するデータをそろえます。 |
| `cooked/` | まとめて変換したセットは `assets/`、個別に変換したセットは `sets/`、音声は `audio/` にパックとマニフェストを置きます。`CookAssets.ps1` は入力が変わっていない項目で前の結果を再利用します。 |
| `work/` | 段 3 で作り直します。`specs/` に集めたセットの定義、音声用の `audio.json`、`shaders.nvspv` と変換情報が入ります。 |
| `package/` | ZIP を作るときに CPack が使います。完成した ZIP の移動後も作業用ファイルが残ることがあります。 |

### 止まったときの見方

最後に表示された段番号と、その後のエラーを見ます。失敗した場合は出力先にフォルダや ZIP があっても配布しないでください。

| 段と症状 | 確かめること |
|---|---|
| 1 でファイルが見つからない | 指定したセットや音声バンクの JSON、バンクが参照する音声、`raw` の必須ファイルを確認します。 |
| 4 で「変換後のマニフェストに次の項目がありません」と出る | 段 3 で元画像やモデルがなくて飛ばした項目など、登録が足りないものをまとめて表示します。各行は `論理パス\|種別\|バリアント` の順です。段 3 の `COOK_ASSETS missing=` とセットの定義から元ファイルの場所を調べ、足りないものを取得します。 |
| 7 で既存のフォルダを削除できない | 同名のフォルダにある `build_info.json` から同じ製品名だと確認できなければ、スクリプトはそのフォルダを消しません。中身を確認し、別の `-OutDir` を指定します。 |
| 8 で再頒布用 DLL が見つからない | 表示された DLL 名を確認します。Visual Studio Installer で「C++ によるデスクトップ開発」と対象の MSVC x64/x86 ビルドツールを追加し、組み立て直します。 |
| 9 で生成 AI の使用申告の検査に失敗する | `AI_DISCLOSURE_` で始まるコードが出たら、[検査で止まったとき](../../Scripts/AiDisclosure/README.md#検査で止まったとき)を参照して記録を直し、組み立て直します。ファイルが見つからない場合は、表示されたパスや `-Python` の指定を確認します。 |

段 7 では同じ製品だと確認した既存の配布フォルダを丸ごと削除してから配置します。配置の途中や段 8 以降で止まると、その時点のフォルダが残り、前の状態には戻りません。原因を直して再実行する際も、同じ製品名を確認できるかどうかで削除の可否が決まります。

同名の ZIP を置き換えるのは段 10 で ZIP 内の `build_info.json` の製品名を確認した後です。それより前に止まった場合や `-Zip` を省いた場合は、以前の ZIP が残ることがあります。

### フォルダの検査範囲

`TestDistribution.ps1` の `-DistDir` には `Game.exe` があるフォルダか、その親を指定します。親を指定できるのは、直下で `Game.exe` を含むフォルダが 1 つに絞れる場合です。
`-ContentOnly` は必須です。ZIP を調べるときは別の場所に展開してから実行します。

- 実行ファイル、ビルド情報、マニフェスト、シェーダー、ライセンス表記、必要な原文の有無を調べます。表記に対象の製品名が 1 行ずつあるかも確認します。
- 検査用の一覧にある MSVC ランタイムのうち、`Game.exe` の中で名前が見つかった DLL を必須とします。
- マニフェストの必須欄の名前を大文字と小文字まで照合し、不足している欄をすべて示します。
  - ルートには `version` と `assets` が必要です。
  - `assets` の各行には `logical_path`、`kind`、`source_hash`、`variant`、`format`、`cooked_package`、`entry_name`、`entry_type`、`cooked_hash`、`cooked_version` が必要です。
- `logical_path` には空でない文字列が必要です。問題のある行はすべて `assets[番号].logical_path` で示し、値があれば併せて表示します。
  - 値に使えるのは印字できる ASCII 文字（半角の空白から `~` までの 0x20〜0x7E）だけです。
  - 区切りには `/` を使います。`\` は使えません。`/` で区切った部分が空、`.`、`..` のいずれかになる書き方も認めません。先頭や末尾の `/`、途中の `//` も該当します。
  - 最初の部分に `Assets` は使えません。大文字と小文字は区別せず、`Assets` だけの指定も認めません。`C:` などのドライブ名で始まるパスも使えません。
- マニフェストの `cooked_package` が `Cooked/` 以下の `.nvpkg` を指し、配布物の `Assets/` 以下にそのファイルがあるかを調べます。
- `raw` で指定した必須ファイルと、`include` が空の項目のフォルダがあるかを確認します。
- 配布フォルダ内の全ファイルの拡張子を調べます。デバッグ情報のファイル（PDB）とシェーダーのソースは、`raw` で許可されていても他の条件で必須になっていても報告します。
- 配布フォルダ内の全ファイルの相対パスと、正しい形式の `logical_path` の先頭に `Assets/` を 1 回付けたパスを `test_only` と照合します。他の条件で許可されたファイルでも、一致すれば問題として報告します。
- 許可していないファイル、リンクやジャンクション、大文字と小文字だけが異なるファイルを報告します。
- 各ファイルの中から検査を実行したリポジトリの絶対パスを探します。UTF-8 と UTF-16LE で、区切り文字や大文字と小文字の違いも調べます。別の場所でビルドした場合、その場所のパスは検出できないことがあります。

問題があれば一覧を出して終了コード 1、なければファイル数と合計バイト数を出して 0 で終わります。
パックの中身と生成 AI の使用申告は組み立ての段 9 で検査します。`-ContentOnly` ではこの 2 つを検査しません。DLL の動作やゲームの起動も確認できません。

## 配布するシーンの追加

[Assets/Config/distribution.json](../../Assets/Config/distribution.json) には次の 7 つの欄が必要です。`asset_sets`、`sound_banks`、`raw` のパスはリポジトリの先頭から `Assets/` で始まる相対パスで指定します。

| 欄 | 意味 |
|---|---|
| `version` | 配布一覧の形式を示す番号。数値の `1` を指定します。 |
| `name` | 製品名。配布フォルダと ZIP の名前に使うので、Windows のファイル名に使える名前を指定します。 |
| `scenes` | 配布対象のシーン ID の配列。最低 1 件必要です。`build_info.json` に記録します。 |
| `asset_sets` | 変換する資産を列挙した JSON のパスの配列。既定では `Assets/AssetSets/` の `Rendering3DTestStartupMaterials.json`、`Rendering3DTestStartupModels.json`、`Rendering3DTestStartupScanProps.json` を使います。 |
| `sound_banks` | 音とクリップの対応を定めた JSON のパスの配列。既定は `Assets/Audio/Banks/default.soundbank.json` です。 |
| `test_only` | 配布に含めない試験用の資産のパスを並べた配列です。ワイルドカードを使えます。 |
| `raw` | 変換せずに置くファイルの条件や空のフォルダを指定する配列です。 |

1. `scenes` に ID を足します。ID を書いただけでは必要な資産は増えません。
2. `asset_sets` に必要なセットを足します。同じ資産から用途別に作ったデータをバリアントと呼びます。資産の名前（論理パス）、種別、バリアントの組が他の項目と重ならないようにします。`cook_assets` が `true` のセットは `CookAssets.ps1` がまとめて処理し、それ以外は `CookTextureAssetSet.ps1` が個別に処理します。
3. 音声を追加するときは `sound_banks` にバンクを足します。ゲームが直接読むバンクの JSON 自体も `raw` に含めます。
4. [資産の種別と用途ごとの配置](AssetFallbackPolicy.md#種別と用途ごとの配置)の表で「元のまま」とあるもののうち、シーンが使うファイルを `raw` に足します。組み立てとフォルダの検査をもう一度実行します。

骨格付きモデルも `asset_sets` に追加できます。[資産セットの例](TextureAssetSetSpec.md)に従い、`"version": 2` のセットで `assets` の項目に `"kind": "skeletal"` を指定してください。`cook_assets` は省きます。AssetCook はマニフェストに `model` と書くため、段 1 の重複確認と段 4 の照合でも `model` として扱います。

### 試験用の資産を指定する `test_only`

パスはリポジトリの先頭からの相対パスで、区切りには `/` を使います。大文字と小文字は区別しません。`*` は `/` を含む文字列にも一致します。例えば `Test/*` はリポジトリ直下の `Test/` 以下に、`*/Test/*` は `Assets/Scripts/Test/` などの下にあるファイルに一致します。配列は空でも構いませんが、欄の省略や空文字の指定はできません。

組み立ての段 1 では次のパスを調べます。

- `raw` の条件に合うすべてのファイル
- 資産セットの JSON と、各項目の論理パス（`logical_path`）、動画が参照する音声の論理パス（`audio_path`）
- 各項目の元ファイル（`source_path`、`skeleton_path`、`role_profile`）と、`extra_sources` に並べたすべてのファイル
- 画像をまとめるときに使う元画像（`orm_ao`、`orm_roughness`、`orm_metallic`、`orm_occlusion`）
- 音声バンクの JSON と、各バンクが参照する音声ファイル

リポジトリ内の元ファイルや元画像は、絶対パスや `.` を含むパスでもリポジトリの先頭からの相対パスにそろえて照合します。

論理パス（`logical_path`、`audio_path`）や音声バンクのクリップのパスを区切ったときに、空の部分や `.`、`..` があると段 1 で止まります。パスの先頭か末尾に空白文字がある場合も段 1 で止まります。

`test_only` と照合するときは大文字と小文字を区別せず、これらのパスの先頭に続く `Assets/` をすべて取り除いてから `Assets/` を 1 回付けます。マニフェストと照合するキーや音声の論理パスを作るときは、大文字と小文字まで一致する `Assets/` を先頭から繰り返し取り除きます。

既定では `Test/` 以下のほか、`Assets/Scenes/M6AngelScriptDemo.scene.json`、`Assets/Scripts/M6Mover.as`、色変換の検査に使う `Assets/Textures/LookLuts/Identity.lut3d` も試験用です。

### `raw` に指定する名前と必須条件

`path` は検索するフォルダ、`include` はファイル名かワイルドカードを並べる必須の配列です。`include` にフォルダ名は書けません。
`recurse` が `true` ならサブフォルダも探します。`recurse` と `optional` の既定値はどちらも `false` です。

```json
{ "path": "Assets/Fonts", "include": ["*.ttf", "*.otf", "*.txt"] }
```

`"include": []` と書くと、ファイルをコピーせずにフォルダだけを作ります。コピー元のフォルダはなくても構いません。配布フォルダの検査では `optional` の値にかかわらず、そのフォルダが必要です。

`include` に名前やワイルドカードを指定した場合は、組み立て時はコピー元、検査時は配布フォルダに対して、同じ決まりで照合します。

- ワイルドカードを含まない名前は、指定したものが 1 つずつ全部必要です。
- 項目全体で 1 ファイル以上が一致すれば、ワイルドカードごとに一致する必要はありません。上の例なら `.ttf` が 1 つあれば、`.otf` と `.txt` がなくても通ります。名前とワイルドカードを混ぜた場合も、名前で指定したファイルはすべて必要です。そのファイルも一致数に含みます。
- `"optional": true` の項目はどちらの必須条件も外れます。一致するファイルがあればコピーします。

`Assets/Cooked/` と `Assets/Shaders/` の中のファイル、`Assets/manifest.json`、パック（`.nvpkg`）、PDB（`.pdb`）、シェーダーのソースは `raw` でコピーできません。
組み立てとフォルダの検査では次の 14 種類の拡張子をシェーダーのソースとして扱います。拡張子の大文字と小文字は区別しません。

`.vert`、`.frag`、`.comp`、`.geom`、`.tesc`、`.tese`、`.glsl`、`.slang`、`.rgen`、`.rmiss`、`.rchit`、`.rahit`、`.rint`、`.rcall`

## 実行に必要な DLL

配布の構成で clang-cl を使ってビルドした Release の `Game.exe` には、直接読み込む DLL が 25 件記録されていました。次の表はその実測値です。

| 提供元 | DLL |
|---|---|
| 実行ファイルの隣に同梱する MSVC ランタイム（4 件） | `MSVCP140.dll`、`MSVCP140_2.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll` |
| GPU ドライバーがインストールする Vulkan ローダー（1 件） | `vulkan-1.dll` |
| Windows（9 件） | `KERNEL32.dll`、`SHELL32.dll`、`ole32.dll`、`USER32.dll`、`dxgi.dll`、`IMM32.dll`、`dbghelp.dll`、`XINPUT1_4.dll`、`api-ms-win-shcore-scaling-l1-1-1.dll` |
| Windows の C ランタイム（11 件） | `api-ms-win-crt-locale-l1-1-0.dll`、`api-ms-win-crt-stdio-l1-1-0.dll`、`api-ms-win-crt-heap-l1-1-0.dll`、`api-ms-win-crt-runtime-l1-1-0.dll`、`api-ms-win-crt-math-l1-1-0.dll`、`api-ms-win-crt-environment-l1-1-0.dll`、`api-ms-win-crt-convert-l1-1-0.dll`、`api-ms-win-crt-filesystem-l1-1-0.dll`、`api-ms-win-crt-string-l1-1-0.dll`、`api-ms-win-crt-time-l1-1-0.dll`、`api-ms-win-crt-utility-l1-1-0.dll` |

Windows と GPU ドライバーが提供する DLL は同梱しません。音声用の XAudio2 は実行中に Windows のシステムフォルダから読み込むため、上の 25 件には含まれません。`XAudio2Backend.cpp` が使う DLL 名は Windows SDK の `XAUDIO2_DLL` で決まります。調べた実行ファイルには `xaudio2_9.dll` という名前が入っていました。

ビルド環境によって必要な DLL や CMake が集める DLL は変わります。Visual Studio でビルドした場合は開発者用 PowerShell で実物を調べます。

```powershell
dumpbin /dependents build/Distribution/cmake/Game/Release/Game.exe
```

### 実行ファイルに残るパス

配布用の C と C++ のコンパイルではソースファイル名を表す `__FILE__` からリポジトリまでのパスを取り除くように設定します。
clang-cl には `/clang:-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.`、MSVC の `cl` には `/d1trimfile:` に続けて Windows 形式のソースディレクトリを指定します。

デバッグ情報のファイル（PDB）は配布物に入れません。実行ファイルには PDB の名前だけを記録します。CMake が Visual Studio のプロジェクトを生成するときは `/PDBALTPATH:$(TargetName).pdb`、それ以外では `/PDBALTPATH:%_PDB%` をリンカーに渡します。配布の構成では Release と RelWithDebInfo の両方に適用します。

clang-cl で作った配布用 Release の `Game.exe` を、ソースツリーとビルド先の絶対パスで検索しました。区切り文字を `/` と `\`、文字コードを UTF-8 と UTF-16LE に変えても、いずれも 0 件でした。MSVC の `/d1trimfile:` の効果は未確認です。

## ライセンスの台帳に追加する手順

[Docs/ThirdParty/licenses.json](../ThirdParty/licenses.json) は外部のライブラリやフォントの台帳です。一番外側の `version` には台帳の形式を示す数値の `1` を指定します。`components` 配列に次の欄を持つ項目を追加します。

| 欄 | 内容 |
|---|---|
| `id` | 他の項目と重ならない英小文字、数字、ハイフンの組み合わせ。`Licenses/` の下のフォルダ名になるので Windows の予約名は使えません。 |
| `name`、`version` | 表記に載せる名前と、取り込んだ版を表す文字列。 |
| `spdx`、`upstream` | ライセンスを識別する SPDX 表記と入手元。 |
| `role` | 実行ファイルに組み込むものは `runtime-linked`、フォントなどは `asset`、ツール専用は `tool-only`、試験専用は `test-only`。表記と原文を配布するのは最初の 2 種類です。 |
| `source` | リポジトリ内の対象フォルダかファイルの相対パス。下記の SDK の 5 件だけは省略できます。 |
| `license_files` | ライセンスや著作権表示の原文への相対パスを 1 件以上並べた配列。同じ項目の中ではファイル名が重ならないようにします。 |
| `notes`（任意） | 選択したライセンス、追加の著作権表示など、表記にも載せる補足の文字列。 |

1. 取り込む版の原文をリポジトリに用意します。例えば TinyEXR では `Library/ThirdParty/tinyexr/LICENSE` と `Library/ThirdParty/tinyexr/NOTICE` の両方を登録しています。原文を別に保存する場合は `Docs/ThirdParty/licenses/` に置きます。
2. `Library/ThirdParty/` 直下のフォルダごとに、そのフォルダ自体を `source` に指定した項目を足します。`Assets/Fonts/` 以下の `.ttf` と `.otf` はファイルごとに `asset` として登録します。
3. 次のコマンドで台帳と原文を照合します。`-CheckOnly` ではファイルを出力しません。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CollectThirdPartyLicenses.ps1 -CheckOnly
```

[CollectThirdPartyLicenses.ps1](../../Scripts/CollectThirdPartyLicenses.ps1) は、配布しない項目も含めて確認します。次のいずれかに当たると終了コード 1 で止まり、組み立て中なら段 5 で失敗します。

- 台帳の形式や必須欄に誤りがある、`components` が空、`id` が重複している。
- `source` や原文のパスがリポジトリ外を指す、指定先がない、原文を読めない、原文が空か空白だけ、同じ項目の原文のファイル名が重複している。
- 外部ライブラリのフォルダやフォントに登録漏れがある。SDK の `shaderc`、`glslang`、`spirv-tools`、`spirv-headers`、`vulkan-headers` のいずれかが `runtime-linked` として登録されていない。
- 生成した表記に対象の名前や原文の全文がない、またはリポジトリの絶対パスが含まれている。

画像やモデルなどの出所と利用条件は別に記録します。台帳の検査だけでは素材を配布できるかは分かりません。[資産の生成元とライセンスの記録](AssetProvenance.md)を参照してください。

## 既知の制限

- 段 1 では資産セットの各項目に直接書いたパスだけを `test_only` と照合します。元ファイルの中にある参照はたどりません。セットを追加するときは元ファイルを開き、glTF が読み込む画像や `.bin`、材質や地形の定義が指す画像などに試験用のファイルがないか確認してください。
- ランチャーには `scenes` に書いていないシーンも並びます。配布の構成では、シーンが必要とするモデル（`.gltf`、`.glb`）と画像（`.png`、`.jpg`）について、論理パス、種別、既定のバリアント（`default`）の組を `Assets/manifest.json` で探します。登録がないかマニフェストを読めなければ「資産が足りません」と表示します。この判定では元のモデルや画像の有無もパックの中身も調べません。それ以外の必要な資産は元のファイルの有無で判定します。
- 場所や天候に応じた画面の後処理の設定（`Assets/PostProcess/`）は同梱しますが、配布の構成では読み込まれない見込みです。`PostProcessLayers` のコンストラクタは `AssetFileReader::GetCompiledDefaultAssetRoot()` から読み込み元を取得します。配布時は `NORVES_ASSET_DIR` を定義しないので、呼び出し先の `RuntimePaths::GetDevelopmentAssetDirectory()` は空の文字列を返します。`Game` と `Library` に `PostProcessLayers::SetAssetRoot` を呼んで設定し直す箇所はありません。
- 反射の計算に使う重み `Assets/Data/disney.ns.bin` は既定の配布一覧に含めていません。`--raster-direct-brdf=neural` を指定したときだけ `Data/disney.ns.bin` を読み、読めなければ数式による計算に切り替えます。
- Slang SDK を使えない環境では、シェーダーの変換時に警告が出て `neural_material_decode.slang` が `Shaders/shaders.nvspv` に入りません。

## 確認できた範囲

先頭か末尾に空白文字を付けたパスは 10 件とも段 1 で止まりました。`-ContentOnly` は `logical_path` の欄名に大文字が混じった 2 件と、値に漢字や制御文字などを含む 4 件を行番号付きで報告しました。

段 1 では先頭に `Assets/` を 2 回付けた試験用の論理パスも検出しました。`-ContentOnly` ではマニフェストの `logical_path` に問題がある 14 行すべてを報告し、同じ行の `cooked_package` にも誤りがあれば両方を報告しました。

一時フォルダでの確認では、段 1 が `orm_occlusion`、`extra_sources` の 2 件目、`skeleton_path`、`role_profile`、`audio_path` に指定した試験用のパスを検出しました。`include` を `["*"]` にした場合も段 1 と `-ContentOnly` の両方が PDB と 14 種類のシェーダーのソースを検出しました。

Linux で PowerShell 7.7.1 と clang-cl を使い、Windows 向けに Release でビルドしました。クックの対象は画像 1 枚と既定の音声バンクで、`raw` と `test_only` は既定のままです。再頒布用 DLL がない環境のため、段 8 の確認だけを省きました。段 9 では 2 パックの 37 項目を検査してエラーはなく、段 10 で ZIP を作成できました。

配布フォルダと ZIP はどちらも 90 ファイルで、`Assets/Scenes/` と `Assets/Scripts/` は空でした。`M6AngelScriptDemo.scene.json`、`M6Mover.as`、`Identity.lut3d` はどちらにもありませんでした。

このフォルダを `-ContentOnly` で調べると、上の表にある MSVC ランタイム 4 件の不足だけを報告して終了コード 1 になりました。別のコピーに同名の空ファイルを 4 つ置くと、94 ファイルを確認して終了コード 0 になりました。空ファイルでは DLL の代わりにならないため、この結果から実行できるとは判断できません。

骨格付きモデル 1 件を指定した `"version": 2` のセットでも、段 4 の照合と段 9 のパック検査が通り、段 10 で ZIP を作成できました。確認に使った環境では Wine で `AssetCook --asset-set` を実行できないため、AssetCook でモデルを個別に変換し、出力されたパックとマニフェストを使いました。セット全体を一括で変換する処理は未確認です。

Windows PowerShell 5.1 での実行、MSVC の `cl` でのビルド、再頒布用 DLL の収集、モデルを含む既定の一覧での組み立てから検査までの一連の処理、完成した配布物の起動は確認していません。

## 別の PC での起動確認

1. 組み立てと検査に成功した配布フォルダを丸ごとコピーします。ZIP もコピーし、先のフォルダとは別の場所に展開します。
2. Process Monitor で `Game.exe` のファイル操作を記録します。コピーしたフォルダと ZIP を展開したフォルダで、それぞれ `Game.exe` を起動します。ランチャーから配布対象のシーンに入り、ランチャーに戻れるかを確認します。
3. 記録のパスを調べ、ビルドした PC のソースツリーを読みに行っていないか、資産とシェーダーをそれぞれの配布フォルダから読んでいるかを確認します。
4. Visual Studio や Vulkan SDK のない Windows Sandbox などでも同じ手順で起動します。Vulkan を使える GPU とドライバーが必要です。仮想環境で Vulkan を使えない場合は、開発環境のない実機で確認します。
