# 資産の生成元とライセンスの記録

マニフェストの各エントリに、任意のオブジェクト `provenance` を付けると、資産の生成元、使用したツール、ライセンスを後から確認できる。生成時の詳しい記録は別のファイルに置き、パスとハッシュで参照する。

## cook の入力に記録を付ける

生成元の記録は次の 3 通りで指定できる。単体のコマンドや `--asset-set` の設定ファイル（spec）で指定した記録を優先する。指定を省いた資産だけ、ソースと同じフォルダで記録を探す。

| 指定方法 | 読み込む記録 |
|---|---|
| ソースの隣に置く | 拡張子を含むファイル名に `.prov.json` を足す。例えば `mesh.gltf` なら `mesh.gltf.prov.json`。 |
| 単体の cook に `--provenance <file>` を付ける | 指定したファイル。相対パスの起点はコマンドを実行したフォルダ。 |
| `--asset-set` の [spec v2](TextureAssetSetSpec.md#spec-v2-の-provenance-と-provenance_ref) に書く | 資産ごとに `provenance` に直接書くか、`provenance_ref` でファイルを指定する。両方は指定できない。 |

例えば `sample.wav` の隣に `sample.wav.prov.json` を置く。記録ファイルには `provenance` の値にあたるオブジェクトをそのまま書く。

```json
{"schema":1,"origin":"human_made","license":{"id":"Custom","commercial":"unknown"}}
```

```text
AssetCook --input sample.wav --out sample.nvpkg --manifest manifest.json --logical Audio/sample.wav --kind audio --entry sample.nvaud --entry-type Aud0 --format nvaud.v0.pcm16 --variant default
```

別の場所に置く場合は、このコマンドに `--provenance records/sample.json` を足す。記録ファイルは UTF-8 の JSON で、先頭の BOM はあってもよい。上限の 4 MiB には BOM も含む。

自動で探したファイルがなければ記録なしとして扱う。明示したファイルがなければ終了コード 1 で中止する。どちらの方法でも、ファイルが読めない、上限を超える、JSON が壊れている、記録の欄が不正といった場合は終了コード 1 で中止する。

単体用の指定は通常の cook のほか、骨格の分割（`--rig-split`）、動きの移し替え（`--retarget-clip`）、BVH と役割の対応表を使う cook（`--bvh` と `--role-profile`）、ナビゲーション（`--kind world`、`--format nvnav.v0`）でも使える。`--dump-fk` や `--inspect` は記録の指定を受け付けない。

単体の cook では `--input` で指定した主ファイルの隣で記録を探す。`--retarget-clip` では移し元の動き、`--bvh` では動きを適用するモデルが主ファイルになる。

[メッシュ列](AssetCookWorkflow.md#連番の-gltf-から形が変わるメッシュの列を焼く)（`nvvat.v0`）の主ファイルは列の記述ファイルである。例えば `--input sequence.json` なら `sequence.json.prov.json` を探す。各フレームの隣の記録は読まない。
Windows では `output_hash` と照合した記述ファイルを、列の読み込みと変換が終わるまで書き換えられない。
`output_hash` は記述ファイルだけと照合する。マニフェストの `source_hash` には記述ファイルの全バイトに加え、全フレームの番号、空かどうか、各 glTF/GLB 本体と外部バッファのハッシュ、読み込んだ取り込み設定の正規化した値が反映される。

`--usage orm` で元画像を分けて渡すときは、`--orm-ao`（AO）、`--orm-roughness`（粗さ）、`--orm-metallic`（金属度）、`--orm-occlusion`（遮蔽）の順に調べ、最初に指定のある画像を主ファイルとする。引数を書く順序は問わない。記録を探すのは主ファイルの隣だけで、残りの画像の隣にある記録は読まない。残りの画像の出どころは主ファイルの記録の `inputs` に書ける。

`--pack-spec` でも資産ごとに主ファイルの隣の記録（`<ソース>.prov.json`）を読む。通常は `source_path` で指定したファイルが主ファイルになる。`orm_sources` を使うときは AO、粗さ、金属度、遮蔽の順で最初に指定のある画像を主ファイルとする。spec に記録を書く欄はなく、別の場所の記録も指定できない。

### 警告と終了コード

次の警告は標準エラー出力に出る。既定では警告を出して cook を続ける。表の指定を付けると、対応する警告が出たときに終了コード 1 で中止し、単体の cook では何も書き出さない。

| 警告 | 意味 | 中止する指定 |
|---|---|---|
| `PROVENANCE_MISSING logical=…` | この論理パスの入力に記録がない。既存のマニフェストに記録があっても警告する。 | `--require-provenance` |
| `PROVENANCE_STALE logical=… expected=… actual=…` | 記録の `output_hash`（`expected`）と主ファイルから計算した値（`actual`）が違う。 | `--strict-provenance` |

単体の cook と `--asset-set` では両方の指定を併用できる。`--strict-provenance` だけでは記録の有無を問わない。記録に `output_hash` がなければ照合しない。[一括 cook の中止とレポート](ManagedTextureAssetSetCli.md#--require-provenance-と---strict-provenance)も参照。

`--pack-spec` では単体の cook と同じ 2 種類の警告を資産ごとに標準エラー出力に出し、cook を続ける。`--require-provenance` と `--strict-provenance` は使えない。

記録ファイルを読めない、JSON が壊れている、記録の欄が不正といった場合、`--pack-spec` は spec 内の資産の位置（`assets[0]` など）、論理パス、理由を表示して終了コード 1 で中止する。パックもマニフェストも書き換えない。記録ファイルのパスを出力先に指定した場合も、ファイルの有無にかかわらず同じように中止する。

cook に使う主ファイルの中身が `output_hash` と照合した時点と違えば、`--strict-provenance` を指定していなくても終了コード 1 で中止し、何も公開しない。

Windows では地形、草の配置、散布、ナビゲーションの cook 中と、地形の spec から静的モデルを作っている間は、照合済みの主ファイルを書き換えたり差し替えたりできない。

`output_hash` には主ファイルの全バイトから計算した FNV-1a64 を書く。`--orm-*` で元画像を分けて渡す場合も、計算に使うのは主ファイルの画像 1 枚だけである。`--provenance` で記録を指定した場合も同じ主ファイルと照合する。glTF では `.gltf` または `.glb` 本体だけを使い、外部の `.bin` や画像は含めない。マニフェストの `source_hash` には外部ファイルや取り込み設定も反映されることがあるため、`output_hash` と一致するとは限らない。

## 画像の生成記録から cook まで

[Scripts/Provenance](../../Scripts/Provenance/) の道具は Python 3.10 以上の標準ライブラリだけで動く。`normalize` は生成時の JSON から `provenance` に入れる記録（ブロック）を作る。`register` は加工の各段で使った入力と出力を記録する。両方を同じ登録簿に保存すると、`chain` で最後のファイルから元の画像までさかのぼれる。

### ファイルを用意する

例では `Scripts` があるフォルダからコマンドを実行する。`AssetCook.exe` はコマンド名で呼び出せるようにしておく。`work/` に画像 `image.png`、その画像から作った `mesh.glb`、間引き後の `small.glb`、骨格を付けた `rigged.glb` を置く。道具はすでにあるファイルを読み、生成や加工は行わない。

次の 3 ファイルを同じ `work/` に置く。名前や設定値は記入例である。

画像の記録 `image.json`

```json
{"created":"2026-04-12","image":"image.png","models":[{"name":"ImageTool","version":"2.1","license":"Custom"}],"pipeline":"ImageFlow","seed":17,"settings":{"steps":20,"cfg":6}}
```

3D の記録 `record.json`

```json
{"created":"2026-04-13","input_image":"image.png","model":"Hunyuan3D","models":[{"file":"Hunyuan3D.safetensors","page":"https://example.org/Hunyuan3D","license":"unknown"}],"files":{"mesh":"mesh.glb"},"seeds":{"shape":23}}
```

UniRig の記録 `report.json`

```json
{"created_at":"2026-04-14","input_path":"small.glb","output_path":"rigged.glb","model_name":"UniRig","random_seed":31}
```

### 登録して cook する

`--artifact` には生成物を、`normalize --input` にはその生成時の記録を指定する。`register` の `--input` と `--output` には加工前と加工後のファイルを指定する。

```text
python -B Scripts/Provenance/provenance.py normalize --format image --input work/image.json --artifact work/image.png --registry work/registry.json
python -B Scripts/Provenance/provenance.py normalize --format model3d --input work/record.json --artifact work/mesh.glb --registry work/registry.json
python -B Scripts/Provenance/provenance.py register --stage decimate --tool Blender --input work/mesh.glb --output work/small.glb --args ratio=0.5 --registry work/registry.json
python -B Scripts/Provenance/provenance.py register --stage unirig --tool UniRig --input work/small.glb --output work/rigged.glb --args mode=auto --registry work/registry.json
python -B Scripts/Provenance/provenance.py normalize --format unirig-report --input work/report.json --artifact work/rigged.glb --registry work/registry.json
python -B Scripts/Provenance/provenance.py chain --input work/rigged.glb --registry work/registry.json
python -B Scripts/Provenance/provenance.py verify --registry work/registry.json
AssetCook.exe --input work/rigged.glb --out work/rigged.nvpkg --manifest work/manifest.json --logical Models/rigged.glb --kind raw --entry rigged.glb --entry-type Raw --format raw.v0 --variant default --require-provenance --strict-provenance
```

`chain` が作った `work/rigged.glb.prov.json` を AssetCook が読み、`work/manifest.json` の `assets[0].provenance` に写す。この例では `raw` でファイルをそのまま格納する。末尾の 2 つの指定で、記録がないときと出力のハッシュが合わないときに cook を中止する。

### provenance.py の引数と終了コード

| コマンド | 必須の引数 | 任意の引数 |
|---|---|---|
| `normalize` | `--format`（`image`、`model3d`、`unirig-report` のいずれか）と `--input <記録>` | `--artifact <生成物>`、`--registry <登録簿>`（指定時は `--artifact` 必須）、`--base <基準フォルダ>`、`--out <保存先>`、`--dry-run`、下表の項目 |
| `register` | `--registry`、`--stage`（`decimate` 間引き、`rebuild` 張り直し、`unirig` 骨格と重み付け、`retarget` 動きの移し替え、`bake` 焼き込み）、`--tool <名前>`、`--input <入力>...`、`--output <出力>` | `--tool-version`、`--script <ファイル>`、`--args <文字列>`、`--input-kind <種類>`。種類は既定で `model3d`。全入力に共通なら 1 回、異なるなら入力順に 1 件ずつ指定する。 |
| `chain` | `--registry`、`--input <cook の入力>` | `--out <保存先>`、`--dry-run`、下表の資産のライセンス欄 |
| `verify` | `--registry` | なし |

| 補う情報 | 引数と記録先 |
|---|---|
| 資産のライセンス（`normalize` と `chain`） | `--license-id`、`--commercial`（`yes`、`no`、`unknown`）、`--attribution`、`--notes-ref` が `license` の各欄になる。1 つでも指定するとその指定で資産のライセンスを作り、未指定の `id` と `commercial` は `unknown` になる。 |
| 生成日時と道具（`normalize` のみ） | `--created` は記録の日時より優先する。`--tool-name` は道具を補い、`--tool-version` はその名前の道具に版を付ける。名前の指定がなければ全モデルに版を付ける。 |
| 道具のライセンス（`normalize` のみ） | `--tool-license-file <本文>` のパスとハッシュを `records` に加える。本文からライセンスを 1 つに絞れたときだけ、空いている `tools[].license` を補う。 |
| 学習データ（`normalize` のみ） | `--training-data NAME=STATUS[=REF]` を繰り返せる。`STATUS` は `clear`、`terms-apply`、`unverified`。`training_data` に記録し、同名のデータでは `known_models.json` の値より優先する。 |

`normalize` は `--out` を省くと登録時も標準出力に JSON を出す。`chain` は既定で入力のファイル名に `.prov.json` を足して保存する。どちらも `--dry-run` を付けると登録簿や出力ファイルを書き換えず、JSON を標準出力に出す。

`normalize` と `chain` は道具のフォルダ `Scripts/Provenance` 内には保存できない。`--out` の指定先や、`chain` で `--out` を省いたときの保存先がこのフォルダ内なら、登録簿も含めて何も書き込まず、終了コード 1 で中止する。`--dry-run` では保存先を調べない。

`normalize` の `--out` には読み込むファイルや登録簿とは別のファイルを指定する。読み込むファイルには `--input`、`--artifact`、`--tool-license-file` で指定したファイルのほか、生成記録にある名前から見つけた入力画像、入力モデル、生成物も含む。

`--out` がいずれかと同じファイルを指していれば、登録簿も含めて何も書き込まず、終了コード 1 で中止する。相対パスと絶対パスで表記が違う場合や、シンボリックリンクを経由する場合も同じファイルかどうかを調べる。`--dry-run` ではこの判定をしない。

```text
python -B Scripts/Provenance/provenance.py normalize --dry-run --format unirig-report --input work/report.json --artifact work/rigged.glb --registry work/registry.json
python -B Scripts/Provenance/provenance.py chain --dry-run --input work/rigged.glb --registry work/registry.json
```

標準エラーの内容は異なる。`normalize` は保存の有無にかかわらず、転記した欄、欠けた欄、写せなかった欄、ライセンスの判定が要る所を示す。`chain` は入力の登録がないときやライセンスが異なるときなどに個別に警告する。上の例では `chain` の標準エラーは空になる。

| 終了コード | `provenance.py` の意味 |
|---|---|
| 0 | 処理が完了した。欠けた欄や警告があっても 0 の場合がある。 |
| 1 | ファイルの読み書きや記録の検査に失敗した、または生成元までたどれなかった。`verify` で照合するファイルが見つからない場合や、ファイルのハッシュがそのパスに最後に登録した値と異なる場合も含む。 |
| 2 | 引数が不正。登録時の `--artifact` の指定漏れや `--input-kind` の件数違いも含む。 |

### 生成時の JSON と転記先

`normalize` は最上位がオブジェクトの JSON を読み、`schema` を 1、`origin` を `ai_generated` にする。元の JSON は `records[0]` にパスとハッシュだけを残す。`graph` やプロンプトの本文は複製しない。記録内の相対パスは JSON のあるフォルダ、コマンドを実行したフォルダの順に探す。

`normalize --input` で生成記録を読むときだけ、UTF-8 として読めないバイトを置換文字に変え、同じキーが複数あれば最後の値を使う。置換文字を含む文字列や `NaN`、`Infinity`、`-Infinity` が転記対象にあれば、その値を省き、理由を「写せなかった欄」に示す。生成記録や引数の値が空白だけの場合も転記せず、「写せなかった欄」に示す。

| `--format` | 入力と生成物 | 道具と設定 |
|---|---|---|
| `image` | `input_image` があれば `inputs` に種類 `image` で入れる。生成物は `image`。 | `models` を `tools` に入れ、役割を `image` にする。モデルを読めた場合、`pipeline` は `postprocess[0].args` に `pipeline=…` として残す。モデルを読めなければ `pipeline` を `tools` に加え、`--tool-name` の指定もなければ `pipeline` の値を処理名 `postprocess[0].tool` にも使う。 |
| `model3d` | `input_image` は種類 `image`。生成物は `files` の `model`、`output`、`mesh`、`path` の順に探す。配列なら 1 件だけのファイルか、3D ファイルを 1 件に絞れる場合に使う。 | `models` の役割は `shape`。`model` は処理名 `postprocess[0].tool` になり、モデル一覧に該当するものがなければ `tools` にも加わる。`model` 自体が `.glb` などのファイル名なら生成物として優先する。 |
| `unirig-report` | `input_path` などの入力は種類 `model3d`。`output_path` などが生成物。 | `model_name` などから 1 モデルにつき `rig` と `weights` の 2 件を作る。`created_at` は `created`、`random_seed` は `seed` として扱う。 |

`models` はモデル名、オブジェクト、その配列、またはモデル名をキーにした表で指定できる。`name`、`file`、`page`、`license`、`version` は `tools[]` の同名の欄に入る。`name` がなければ配布ページのパスの末尾、次にファイル名を使う。モデルのライセンスと資産の `license` は別に記録する。

生成記録にも `--tool-name` にも道具の名前がないときは、「欠けた欄」に `postprocess[].tool` が出る。処理の引数や入出力のハッシュが 1 つでもあれば、`postprocess` の行にそれらを残し、`tool` を `unknown` にする。残す情報がなければ行を作らない。

`created` は生成日時になる。`seed` は各ブロックの `postprocess` の先頭行の `args` に `seed=17` のように入る。最上位の `seeds`（配列の順序や段の名前を保つ）は、`image` と `model3d` では `seed` より優先し、`unirig-report` では `seed` やその別名で値が見つからないときだけ使う。`steps` と `cfg` も同じ行に入る。画像と 3D では最上位にない場合に `settings` から読む。

`unirig-report` は最上位とその直下のオブジェクトで[候補のキー名](../../Scripts/Provenance/provenance_normalize.py)を順に探す。大文字と小文字、`-` と `_` の違いは無視する。例えば `input_file`、`output_file`、`checkpoint`、`num_steps`、`cfg_scale` も候補になる。見つからない欄は `--artifact`、`--created`、`--tool-name`、`--tool-version` などで補う。元の入力ファイルや seed を直接指定する引数はない。入力との対応は `register` で、既知の seed は `--args` で記録できる。

候補のキー名は実物の UniRig の記録とまだ照合していない。記録に値があるのに該当する項目が「欠けた欄」に出たら、`Scripts/Provenance/provenance_normalize.py` の `_REPORT_KEYS` にその値のキー名を足す。

入力の実ファイルが見つかると `inputs[]` にパスとハッシュが入り、同じ値が `postprocess[0].input_hash` に入る。生成物は `--artifact` を優先し、全バイトから計算した FNV-1a64 を `output_hash` と `postprocess[0].output_hash` に入れる。元の JSON にあるハッシュは流用しない。

### 登録簿の形と追記の決まり

`normalize --registry` と `register` は登録簿がなければ次の形から始める。`schema` は整数の 1 で、`blocks` と `steps` は空でも両方必要になる。

```json
{"schema":1,"blocks":[],"steps":[]}
```

| 配列 | 各行の欄 | 意味 |
|---|---|---|
| `blocks[]` と `steps[]` | `order` | 両方の配列を通した登録順。各行に必須で、1 以上の整数を使う。真偽値は使えない。 |
| `blocks[]` | `path`、`output_hash`、`provenance` | 生成物のパスとハッシュ、`normalize` で作った[ブロック](#記入例)。ブロック内にも `output_hash` があれば行の値と一致する必要がある。 |
| `steps[]` | `stage`、`tool`、任意の `tool_version` | 加工の種類、使った道具の名前と版。 |
| `steps[]` | `inputs[]` | 各入力の `kind`（種類）、`path`、`hash`。1 件以上必要で、先頭が主入力になる。 |
| `steps[]` | `output_path`、`output_hash` | 加工後のパスとハッシュ。どの入力ともハッシュが異なる必要がある。 |
| `steps[]` | 任意の `script` と `script_hash`、任意の `args` | スクリプトのパスとハッシュは対で記録する。`args` は加工時の引数をまとめた文字列。 |

登録簿に記録するファイルのパスは、登録簿のあるフォルダ内ならそこからの相対パス、外なら絶対パスになる。区切りは `/` を使う。絶対パスには利用者名が入ることがある。配る記録に含めたくないときは、素材、生成物、記録、スクリプトを同じフォルダの下に集め、その最上位に登録簿を置く。登録簿を使わない `normalize` では `--base` が基準になり、省略時は実行したフォルダになる。

`order` は 1 から始め、新しい行には `blocks` と `steps` を通した最大値に 1 を足した番号を付ける。読み込み時に、各配列の中で番号が昇順に並び、両方の配列を通して重複がないことを確かめる。`order` は登録簿の行だけに記録する。

出力パスを比べるときは、登録簿のあるフォルダを基準に相対パスを絶対パスに直す。登録簿を読み込むときは、`blocks` に同じ `output_hash` の行が複数あっても出力パスが違えば受け付ける。出力パスと `output_hash` が両方とも同じブロックが 2 件以上あればエラーになる。

再登録するときは `order` を除いて行の内容を比べる。同じ内容の行があり、その出力パスに最後に登録した行の `output_hash` も同じで、次の条件を満たすときは登録簿を書き換えない。

- ブロックの場合はその行より後に同じ `output_hash` のブロックがない。
- 段の場合はその行より後に同じ出力パスか同じ `output_hash` の段がない。

それ以外の場合は新しい番号を付けて、次のように登録する。

- `blocks` では出力パスと `output_hash` が両方とも同じ行だけを置き換え、番号を振り直して末尾に移す。同じ中身のファイルを別のパスで登録しても、前のパスの行は残る。同じパスでもハッシュが変われば古い行を残す。
- `steps` には新しい処理を追記する。同じ内容の段を再登録するときは、行を増やさずに番号を振り直して末尾に移す。

ファイルを移動または改名して新しいパスで登録し直すと、`blocks` でも `steps` でも前のパスの行が残る。`verify` は前のパスについて `PROVENANCE_REGISTRY_MISSING` を出す。ただし、その行の `output_hash` が登録簿で別の処理の入力に使われていれば、前のパスは照合しない。

### chain がまとめる内容

`chain` は cook の入力から求めたハッシュで登録簿の出力を探し、各入力のハッシュをたどる。同じ `output_hash` のブロックが複数あれば、最後に登録したブロックを使う。同じ `output_hash` の段に異なる入力が登録されていれば警告し、最後の段を使う。途中に未登録の入力があればその旨を知らせる。生成元のブロックが 1 件も見つからなければ記録を作れない。

`inputs`、`records`、`tools` は同じ内容を重複させずにまとめる。`register` で登録した道具は `postprocess` に残る。`script` にはパスの後ろに `#fnv1a64=` とハッシュが付く。加工後のファイルに生成元のブロックがない場合や、そのブロックに `tools` がない場合は、段の記録から次の道具を `tools` にも補う。

- `unirig` の段では `rig` と `weights` の 2 件。
- ほかの段では道具の名前が `known_models.json` に一致するもの。役割は `retarget` なら `motion`、それ以外なら `other`。

例の Blender は `postprocess` だけに残り、申告の一覧には出ない。UniRig は `register --stage unirig` と `normalize --format unirig-report --registry` の両方を使う。主入力と出力のハッシュの組が同じなら `postprocess` では 1 行になり、`args` は `mode=auto seed=31` になる。合わせて 1,024 文字を超える場合は警告し、段の引数だけを残す。

| UniRig で片方だけを使った場合 | 欠ける情報 |
|---|---|
| `register` だけ | 道具と役割は残るが、報告ファイルへの参照や、そこにある seed、生成日時、モデルのライセンスは転記されない。 |
| `normalize` だけ | 報告ファイルから読める入力はたどれるが、段に指定するスクリプトや追加の引数は残らない。入力を読めなければ、その前の段までたどれない。 |

`origin` が異なるブロックをまとめると `mixed` になる。`created` には出力側からたどって最初に見つかる日時を使う。資産のライセンスを指定しない場合、全ブロックで一致すればその値を使い、違えば警告して `id` と `commercial` を `unknown` にする。同名の学習データは `unverified`、`terms-apply`、`clear` の順に優先する。

### verify が照合する範囲

`verify` は出力パスごとに、`blocks` と `steps` の中から最後に登録した行（`order` が最大の行）を 1 つ選ぶ。相対パスは登録簿のあるフォルダを基準に絶対パスに直して比べる。選んだ行の `output_hash` が登録簿のどれかの入力（`blocks[].provenance.inputs[].hash` または `steps[].inputs[].hash`）に使われていれば、そのパスのファイルは照合しない。

入力に使われていなければ、現在のファイルのハッシュを選んだ行の `output_hash` だけと比べる。ファイルがなければ `PROVENANCE_REGISTRY_MISSING`、ハッシュが異なれば古い行と一致していても `PROVENANCE_REGISTRY_STALE` を標準エラーに出す。

途中の段だけをやり直し、後の段の出力が古いままでも検出できない。例えば `small.glb` だけを作り直しても、`rigged.glb` が登録時と同じなら、両者の組み合わせが古いことは分からない。

## マニフェストから申告と監査の一覧を作る

[provenance_report.py](../../Scripts/Provenance/provenance_report.py) に `version` が 1 のマニフェストを 1 つ以上、空白で区切って渡す。`--out-md` を省けば Markdown が標準出力に出る。`--out-json` で同じ内容を JSON にも保存できる。入力と各出力には別々のファイルを指定する。

道具のフォルダ `Scripts/Provenance` 内には保存できない。`--out-md` と `--out-json` のどちらか一方でもこのフォルダ内を指すと、親フォルダも作らず、何も書き込まずに終了コード 2 で中止する。

```text
python -B Scripts/Provenance/provenance_report.py work/manifest.json --out-md work/report.md --out-json work/audit.json
```

申告の一覧（`disclosure`）には資産ごとの生成元、生成日、ライセンス、モデルや道具の名前、版、ライセンス、用途が並ぶ。用途は `tools[].role` から、美術（`image`、`texture`）、3D（`shape`、`rig`、`weights`）、モーション（`motion`）、音（`audio`）、その他（`other`）に分ける。申告先の書式には担当者が書き直す。

監査の一覧（`audit`）では資産と道具のライセンス別に件数と資産を示す。確認が必要な項目には旗を付け、同じ資産で同じ旗に当たる欄は `flags[].reasons` にまとめる。上の例では利用条件が不明なため `unknown-license`、Hunyuan3D を使っているため `territory` が付き、一覧を書き出して終了コード 1 を返す。

### 旗の付く条件

資産の `license.id` と道具の `tools[].license` は前後の空白を除いて一覧に載せ、旗の条件と照合する。空白だけのライセンス名は記載なしとして扱う。

| 旗 | 意味と条件 |
|---|---|
| `noncommercial` | 商用利用の制限。`license.commercial` が `no`、または非商用や研究限定などの規則に一致する。RMBG-1.4 も対象。 |
| `unknown-license` | 条件が不明。資産の `license.id` が空白だけ、`license.commercial` が `unknown`、またはライセンス名が `unknown` などの規則に一致する。`ai_generated`・`mixed` では `tools` がない場合やライセンス未記載の道具がある場合にも付く。 |
| `territory` | 利用地域の条項を要確認。Hunyuan3D、MiniMax H3、Hunyuan のコミュニティライセンスなどの規則に一致する。 |
| `attribution-required` | 著作者名などの表示を要確認。`license.attribution` に内容があるか、CC BY などの規則に一致する。 |
| `training-unverified` | 学習データの条件が未確認。`training_data[].status` が `unverified`。 |
| `training-terms-apply` | 学習データに利用条件がある。状態が `terms-apply`、または MoCapAnything・UniMate の Truebones などの規則に該当する。 |
| `missing-provenance` | 資産に `provenance` がない。不正なブロックは読み込みエラーになる。 |

### 許可リストと終了コード

確認を済ませた項目は `--allow` で指定できる。例えば `work/allow.json` に次のように書く。

```json
{"schema":1,"allow":[{"logical_path":"Models/rigged.glb","flag":"territory","reason":"対象地域を確認済み"}]}
```

```text
python -B Scripts/Provenance/provenance_report.py work/manifest.json --allow work/allow.json --out-md work/reviewed.md --out-json work/reviewed.json
```

`logical_path` と `flag` の組は重複できない。`reason` は任意の文字列。同じ論理パスならマニフェストや種類、バリアントが違っても許可が適用される。許可した旗も一覧に残り、未許可の件数から外れる。例では `unknown-license` が 1 件残る。該当する旗がない許可は標準エラーに警告が出る。

| 終了コード | `provenance_report.py` の意味 |
|---|---|
| 0 | 未許可の旗がない。 |
| 1 | 一覧を出力し、未許可の旗が 1 件以上残った。 |
| 2 | 引数、入力の形式、ファイルの読み書きなどに誤りがある。 |

### モデルやライセンスの規則を追加する

[known_models.json](../../Scripts/Provenance/known_models.json) の配列に、次の欄を持つオブジェクトを 1 件加える。複数の規則に一致するとすべてが適用される。

| 欄 | 書き方 |
|---|---|
| `fields` | `name`、`file`、`page`、`license` から照合する欄を 1 つ以上選んだ配列。`file` はファイル名だけ、`page` は URL のパーセント符号化を解いて調べる。一覧では資産の `license.id` も `license` として照合する。 |
| `pattern` | Python の正規表現。ASCII の大文字と小文字を区別せず、指定した欄のどれかで部分一致すれば該当する。 |
| `flags` | 上表の旗の符号を並べた配列。旗を付けない規則なら空配列にする。 |
| `description` | 確認する内容を説明する空でない文字列。旗のある規則に道具が一致すると `normalize` が表示する。 |
| `training_data` | 任意。`name`、`status`、任意の `ref` を持つ行の配列。`normalize` が学習データを補う。一覧では同名のデータに状態の記載があれば、規則の対応する学習データの旗を外し、記録の状態から判定する。 |

## 記入例

次の例はエントリの `provenance` 欄だけを抜き出して改行したもの。

```json
{
  "provenance": {
    "schema": 1,
    "origin": "mixed",
    "created": "2026-04-12",
    "tools": [{"role": "image", "name": "ImageTool", "version": "2.1"}],
    "records": [{"path": "records/image.json", "hash": "ae345823de0471bc"}],
    "inputs": [{"kind": "image", "path": "input.png", "hash": "b74f85d248af3760"}],
    "postprocess": [{"tool": "Resize", "args": "--width 512", "input_hash": "b74f85d248af3760", "output_hash": "2c40739fc35e872a"}],
    "output_hash": "2c40739fc35e872a",
    "license": {"id": "Custom", "commercial": "unknown", "notes_ref": "docs/license.md"},
    "training_data": [{"name": "Images", "status": "unverified"}]
  }
}
```

## 欄と上限

文字列は JSON のエスケープを解いた後で 1 欄につき 1024 文字まで。空白を含む印字可能な ASCII（`0x20`～`0x7e`）だけを使う。日本語のメモは別のファイルに書き、`license.notes_ref` でそのファイルを指す。表の「自由」はこの文字の規則に従う文字列を表す。必須の文字列は空にできない。

配列はそれぞれ 64 要素まで。表の `[]` は配列の各要素を表す。要素はすべてオブジェクトで、要素ごとに必須の欄を指定する。

ハッシュはマニフェストと同じ FNV-1a64 の値を小文字の 16 進数 16 桁（`0`～`9`、`a`～`f`）で書く。マニフェストの読み込み時は表記を検査し、参照先のファイルとは照合しない。

| キー（`provenance` 内） | 型 | 必須 | 意味 | 受け付ける値 |
|---|---|---|---|---|
| `schema` | 整数 | 必須 | 記録形式のバージョン | `1` |
| `origin` | 文字列 | 必須 | 生成元の区分 | `ai_generated`、`human_made`、`third_party`、`mixed` |
| `created` | 文字列 | 任意 | 作成日時 | 自由 |
| `tools` | 配列 | 任意 | 使用したツールやモデル | `tools[]` の各欄 |
| `tools[].role` | 文字列 | 必須 | 用途 | `image`、`shape`、`texture`、`rig`、`weights`、`motion`、`audio`、`other` |
| `tools[].name` | 文字列 | 必須 | 名前 | 自由 |
| `tools[].version` | 文字列 | 任意 | バージョン | 自由 |
| `tools[].file` | 文字列 | 任意 | 使用したファイル | 自由 |
| `tools[].license` | 文字列 | 任意 | ツールやモデルのライセンス | 自由 |
| `tools[].page` | 文字列 | 任意 | 配布ページなどの参照先 | 自由 |
| `records` | 配列 | 任意 | 生成時の記録 | `records[]` の各欄 |
| `records[].path` | 文字列 | 必須 | 記録ファイルのパス | 自由 |
| `records[].hash` | 文字列 | 必須 | 記録ファイルのハッシュ | ハッシュ |
| `inputs` | 配列 | 任意 | 生成に使った素材 | `inputs[]` の各欄 |
| `inputs[].kind` | 文字列 | 必須 | 素材の種類 | 自由 |
| `inputs[].path` | 文字列 | 必須 | 素材のパス | 自由 |
| `inputs[].hash` | 文字列 | 必須 | 素材のハッシュ | ハッシュ |
| `postprocess` | 配列 | 任意 | 生成とその後の加工 | `postprocess[]` の各欄 |
| `postprocess[].tool` | 文字列 | 必須 | 処理に使ったツール | 自由 |
| `postprocess[].script` | 文字列 | 任意 | 実行したスクリプト | 自由 |
| `postprocess[].args` | 文字列 | 任意 | 実行時の引数 | 自由 |
| `postprocess[].input_hash` | 文字列 | 任意 | 処理前のハッシュ | ハッシュ |
| `postprocess[].output_hash` | 文字列 | 任意 | 処理後のハッシュ | ハッシュ |
| `output_hash` | 文字列 | 任意 | 生成した資産のハッシュ | ハッシュ |
| `license` | オブジェクト | 必須 | 資産のライセンス | `license` 以下の各欄 |
| `license.id` | 文字列 | 必須 | ライセンスの識別子 | 自由 |
| `license.commercial` | 文字列 | 必須 | 商用利用の可否 | `yes`、`no`、`unknown` |
| `license.attribution` | 文字列 | 任意 | 著作者などの表示内容 | 自由 |
| `license.notes_ref` | 文字列 | 任意 | メモのファイルへの参照 | 自由 |
| `training_data` | 配列 | 任意 | 学習データ | `training_data[]` の各欄 |
| `training_data[].name` | 文字列 | 必須 | 学習データの名前 | 自由 |
| `training_data[].status` | 文字列 | 必須 | 利用条件の確認状況 | `clear`、`terms-apply`、`unverified` |
| `training_data[].ref` | 文字列 | 任意 | 確認資料の参照先 | 自由 |

## 読み込みと書き出し

マニフェストの `version` が 1 で `assets` が配列であることを確認したら、全エントリの `provenance` をほかの欄より先に検査する。記録のないエントリも読み込める。記録の中ではどの階層でも未知のキー、同じオブジェクト内のキーの重複、型の違いを認めない。`provenance` 自体の重複や、必須欄の欠落、値の規則違反もエラーになる。

記録が 1 件でも不正なら、マニフェスト全体の読み込みに失敗する。同じエントリやそれより前のエントリでほかの欄にも誤りがあっても、記録の不正（`InvalidProvenance`）を報告する。

エラーとログには対象の `logical_path`、`inputs[0].hash` などの欄の位置、理由が出る。`logical_path` がない、文字列でない、空、または印字できる ASCII 以外の文字を含むときは、配列内の位置を 0 から数えて `assets[0]` のように示す。

任意のハッシュ欄は省略できる。ハッシュ欄を指定する場合は、必須・任意を問わず小文字の 16 進数 16 桁が必要で、空文字列は指定できない。

ハッシュ以外の任意の文字列欄に指定した空文字列と、任意の配列欄に指定した空配列は省略と同じ扱いで、書き出すときに省く。`null` は指定できない。各オブジェクトのキーは表の順に並べ、配列の要素は元の順に保ち、記録全体を 1 行で書く。記録がないエントリの出力には何も足さない。

## cook で記録を残す条件

`provenance` は `source_hash`、パッケージのバイト列、作り直すかどうかを判定する指紋のいずれにも含めない。記録だけを変えても資産を作り直す理由にはならない。

`--asset-set` では記録ファイルを依存ファイルの一覧に加える。ソースの隣を探して見つからなかった場合もそのパスを残す。cook 中にファイルの有無や内容が変わると、再確認した時点で失敗する。

単体の cook でも次の処理では記録ファイルを再確認する。最初に読んだときとファイルの有無や内容が違えば、その時点で中止する。

| 単体の cook | 記録ファイルを再確認する時点 |
|---|---|
| 骨格の分割（`--rig-split`）、動きの移し替え（`--retarget-clip`） | 出力フォルダを公開する前 |
| BVH の動きを適用する骨格モデル（`--bvh`） | パッケージを書き込む前と、マニフェストを書き込む前 |
| ナビゲーション、単体 API で出力するスキンメッシュ（`Skm1`）とクリップ集（`Anm1`） | パッケージを書き込む前 |
| 動画 | 動画を変換した後、出力先を確認するとき |
| 静的モデルの `nvmesh.v1.mesh3d.pnt.u32.clustered` 形式 | 出力先を確認するとき（cook の省略を判定する前）。本体や衝突形状を作り直すときは、書き出す前にも確認する。 |

上に挙げたもの以外の単体の cook では記録ファイルを再確認しない。これにはほかの形式の静的モデル、通常の骨格モデル（`--bvh` なしの `Skl0`）、`raw`、テクスチャ、材質、音声、草の配置、散布、地形が含まれる。`--pack-spec` でも資産ごとに記録ファイルを一度だけ読み、cook 中に変更があったかは再確認しない。

これらの処理では cook 中に記録ファイルを変更しても、最初に読んだ記録をマニフェストに書き出す。変更後の記録は次に同じコマンドを実行したときに反映される。単体の cook で `--skip-if-unchanged` を付けて[モデルの cook を省略する場合](#モデルの-cook-を省略する場合)も、記録が異なるエントリの `provenance` だけを更新する。

入力に記録があれば、その入力から今回作ったすべてのエントリに同じ記録を書く。作り直したエントリには今回の入力の記録だけが残り、入力に記録がなければ `provenance` 欄を省く。

エントリのキーは `logical_path`、`kind`、`variant` の組である。同じキーのエントリを作り直すと、形式やハッシュが変わらなくても、古い `metadata` と `provenance` は引き継がない。単体の cook で既存のマニフェストに出力を統合するときは、この順にキーの各欄を比べてエントリを並べる。spec v2 の一括 cook と `--pack-spec` でも同じ順に並べる。

動画、骨格付きモデル、分割した骨格の `metadata` は種類ごとに決められた欄を検査し、その値を書き直す。専用の読み取り処理がない種類では `metadata` の中身を解釈せず、数や文字列の書き方を保つ。ただし、文字列の外の空白は取り除き、ASCII 以外の文字は `\uXXXX` で書く。

| 書き出す処理 | `provenance` の扱い |
|---|---|
| 静的モデル | 本体のほか、同時に作る埋め込み画像や衝突形状にもモデルの記録を書く。 |
| 骨格の分割（`--rig-split`） | 骨格、スキンメッシュ、クリップ集、任意の衝突形状、テクスチャの順に並べ、すべてにモデルの記録を書く。 |
| `--bvh`、`--retarget-clip` | `--bvh` では骨格付きモデルにモデルの記録を、`--retarget-clip` ではクリップ集に移し元の記録を書く。 |
| 管理 store（出力とその状態を管理する保存先） | 各出力の記録をマニフェストと状態ファイルの両方に書く。spec v1 のマニフェストではテクスチャを spec の順に並べ、各記録を `cooked_version` の直前に書く。 |

`--pack-spec` ではモデルから自動で作る画像や衝突形状にもモデルの記録を書く。複数のモデルから同じ画像ができて 1 つにまとまるときは、最初に出力した資産の記録を残す。同じキーの資産を spec に明示した場合はその資産の記録を使い、記録がなければ `provenance` 欄を省く。

### 単体の cook

`--asset-set` などの管理 store を使わずに資産を 1 件ずつ cook するときは、資産の種類と出力の内容によって既存のマニフェストの扱いが変わる。次の表は `--skip-if-unchanged` を付けない場合の処理を示す。

| cook する資産 | 書き出すときの処理 |
|---|---|
| 埋め込み画像や衝突形状も書き出す静的モデル、材質、音声、動画、地形、草の配置（`nvgfld.v0`）、地形上の散布（`nvsct.v0.inst16`）、ナビゲーション（`nvnav.v0`）、メッシュ列（`nvvat.v0`） | 既存のマニフェストに今回の出力を統合する。置き換えも削除もしないエントリには `metadata` と `provenance` が残る。 |
| 同じモデルの古い衝突形状の登録があり、今回は衝突形状を作らない静的モデル | 既存のマニフェストに今回の出力を統合し、古い衝突形状の登録を削除する。 |
| 埋め込み画像も衝突形状も書き出さず、古い衝突形状の登録もない静的モデル | 古い登録の有無を調べるために既存のマニフェストを読む。不正な記録があれば中止する。それ以外は全体を作り直すため、別のキーのエントリやその記録も残らない。 |
| BVH の動きを適用する骨格モデル（`--bvh`） | 既存のマニフェストを読み、エントリが 1 件だけであることを確認する。キー、形式、パッケージのパス、エントリ名・型、`cooked_version` が今回の出力と一致するときだけ、その 1 件を置き換える。 |
| `raw`、単体のテクスチャ、通常の骨格モデル（`Skl0` で `--bvh` なし） | 既存のマニフェストを読まずに全体を作り直す。古い `metadata` と `provenance` は検査せず、引き継がない。 |

既存のマニフェストを読むときに不正な `provenance` が見つかると、何も書き込まずに cook を中止する。標準エラー出力に該当するエントリの `logical_path`（読めないときは `assets` の番号）、不正な欄、理由を表示する。

単体の cook の API（`CookSingleAsset`）でスキンメッシュ（`Skm1`）やクリップ集（`Anm1`）を書き出す場合も、既存のマニフェストを読まずに全体を作り直す。コマンドの `--rig-split` と `--retarget-clip` は新しいディレクトリに書き出すため、出力先がすでにあると中止する。

#### モデルの cook を省略する場合

静的モデル（`nvmesh` v0・v1 の `clustered` 形式）と通常の骨格モデルに `--skip-if-unchanged` を付けると、cook を省略できるか判定するために既存のマニフェストを読む。`lodgraph` 形式や `--generate` と `--skip-if-unchanged` は併用できない。

入力が変わっていても、不正な `provenance` が見つかれば何も書き込まずに中止する。本体、埋め込み画像、衝突形状を再利用するときは、入力の記録とマニフェストの各エントリの記録を比べる。

- 入力に記録があれば、マニフェストで記録が抜けているか内容が異なるエントリの `provenance` だけを更新する。エントリの `metadata` は残し、パッケージは書き直さない。
- 入力に記録がなければ既存の記録を残す。
- 全出力を再利用でき、記録も更新する必要がなければ、どのファイルにも触れない。

静的モデルの衝突形状だけが変わったときは、衝突形状のパッケージと該当エントリを作り直す。作り直したエントリに残るのは今回の入力の記録だけである。衝突形状が不要になったときはその登録を削除する。どちらの場合も再利用する本体と埋め込み画像の記録は上の規則に従う。

マニフェストがない場合や読み込めない場合、JSON が壊れている場合、`version` が 1 でない場合は cook に進む。エントリのほかの欄が不正な場合や内容が一致しない場合に cook に進むのは、すべてのエントリで記録が正しいか、記録がないときに限る。埋め込み画像や衝突形状も書き出す場合は統合のためにマニフェストを再度読むので、既存の JSON が壊れていればそこで中止する。

外部画像を参照する指定（`--model-external-images=reference`）か、クリップ最適化のレポート（`--clip-optimize` と `--clip-report`）があるときは省略の判定を行わず、`--skip-if-unchanged` を付けない場合と同じ処理をする。

### 管理 store の更新

既存のマニフェストか状態ファイルに不正な `provenance` が見つかると、`--force` を付けても更新を中止する。マニフェスト、パッケージ、状態ファイル、管理 store は書き換えない。標準エラー出力に対象の `logical_path`、欄の位置、理由を表示する。マニフェストの `logical_path` が読めないときは `assets` の番号を表示する。

`--run-generators` を付けて生成処理を実行するときは、状態ファイルを読んだ後、生成処理を起動する前にも既存のマニフェストを検査する。この時点で不正な記録が見つかると、生成処理を 1 つも起動せずに中止する。

spec v2 では既存のマニフェストや状態ファイルの記録が不正で中止した場合も `<RuntimeRoot>.reports` の下にレポートを書く。保存にも失敗したときは、中止の理由の後ろにレポートを保存できなかった理由を追加する。spec に直接書いた記録が不正な場合は、レポートを作る前に中止する。

マニフェストの JSON が壊れている場合や、記録以外の欄だけが不正な場合は、更新時にマニフェストを作り直す。

`--force` を付けた場合も含め、作り直す資産には今回の入力の記録だけを使い、古い `metadata` も引き継がない。作り直さない資産については次の順で出力ごとの記録を決める。

1. 入力に記録があれば、その資産のすべての出力に使う。
2. 入力に記録がなければ、状態ファイルの `records[].outputs[].provenance` にある記録を使う。
3. マニフェストにだけ記録があるときは、同じキーでハッシュ、形式、パッケージ、付随情報などの参照内容が一致すれば、次の更新でその記録を引き継ぐ。

spec v2 で `--prune` を付けずに今回の依頼に含まれない資産を残す場合は、2、3 の順で記録を引き継ぐ。

作り直さない資産と依頼に含まれないまま残す資産では、専用の読み取り処理がない種類の `metadata` もマニフェストから引き継ぐ。引き継ぐのは、3 と同じく、同じキーのエントリと参照内容が一致するときに限る。入力や状態ファイルに `provenance` がある場合も同じである。この `metadata` は状態ファイルに書かないため、マニフェストがない場合や壊れている場合は復元できない。

更新を書き込むときは `provenance` を状態ファイルとマニフェストの両方に残す。状態ファイルの上限 16 MiB（`MaximumCookStateBytes`）には記録の分も含める。

次の条件をすべて満たすと、更新なし（`NoChange`）で終了する。この場合、マニフェストだけにある記録は状態ファイルに書き込まれない。

- 全件の cook を省略できる。
- 入力に記録がある資産では、状態ファイルの各出力に同じ記録がある。
- 状態に残す資産の件数と生成ツールの情報が変わらない。
- 出力するマニフェストが既存のものとバイト単位で一致する。
