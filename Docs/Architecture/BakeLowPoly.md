# 高密度メッシュから低ポリメッシュへのベイクと後処理、AssetCook 用の spec

`bake` 段は高密度メッシュ（A）の色や細かな凹凸を、低ポリメッシュ（B）の UV に合わせて画像に焼く。Blender の Cycles で焼いた画像を仕上げ、静的な glTF と PNG 3 枚、AssetCook にまとめて渡すファイル一覧（spec）を作る。骨格やアニメーションは出力しない。

## bake 段の起動

リポジトリのルートから実行する。Blender は 5.2 系を使う。`pipeline.py` を実行する Python には設定の検査に numpy が必要で、`--dry-run` でも同じである。Blender の実行ファイルは環境変数 `NORVESLIB_BLENDER` または `--blender` で指定できる。

```sh
python -B Scripts/Blender/pipeline.py --config Scripts/Blender/configs/bake_fixture.json --out baked --texture-formats rgba8
```

`bake_fixture.json` では `"stages": ["bake"]` で段を選び、`settings.bake.target_triangles` で目標を 4000 三角形にしている。コマンドラインで選ぶ場合は `--stages bake` とする。`bake` は単独でのみ選べ、段の指定を省くと骨格用の 5 段が選ばれる。`--texture-formats` は `bake` 専用で、`settings.bake.texture_formats` を上書きする。一括で cook する場合は `rgba8` を使う。

設定ファイルの `input` に A、`logical` に出力の名前を書く。A と別に B を用意する場合は `settings.bake` の `target_triangles` を削り、`"low": "low.glb"` のように指定する。A と B のどちらにも `.glb`・`.gltf`・`.blend` を使える。位置、向き、縮尺はあらかじめそろえておく。

設定内の相対パスは設定ファイルのあるフォルダ、コマンドラインのパスは実行時の作業フォルダを基準にする。`--dry-run` を付けると起動するコマンドを表示して終わり、入力モデルや実行ファイルの存在確認も出力先の作成もしない。通常は起動前に入力、スクリプト、Blender、指定した `low` と `profile`、共通の骨格仕様（既定は `Scripts/Blender/skeleton_spec.json`）の存在を確認する。`--spec` はこの骨格仕様の指定で、AssetCook 用の spec は焼いた後に別途作る。

### Blender から直接起動する場合

次の JSON を `bake.json` として保存する。`input`、`output`、`record` は必須で、`output` の末尾は `.gltf` にする。設定は `settings` の直下に書く。直接起動では JSON 内の相対パスも作業フォルダから解決する。

```json
{
  "stage": "bake",
  "input": "Assets/Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf",
  "output": "baked/bake/bake_fixture.gltf",
  "record": "baked/bake/record.json",
  "settings": { "target_triangles": 4000 }
}
```

```sh
blender --background --factory-startup --python-exit-code 1 --python Scripts/Blender/bake_lowpoly.py -- bake.json
```

`blender` は必要に応じて実行ファイルのパスに置き換える。`--` の後には JSON ファイルのパスか JSON オブジェクトの文字列を 1 個渡す。

### 出力先

`pipeline.py` では `<out>/bake/`、直接起動では `output` の親フォルダに次のファイルを作る。上の例ではどちらも `baked/bake/` で、`<名前>` は `bake_fixture` になる。入力ファイルと出力先を重ねず、資産ごとに別の出力先を使う。

| ファイル | 内容 |
|---|---|
| `work/<名前>.gltf`、`work/<名前>.bin` | Blender が書き出す後処理前の B と外部バッファ |
| `<名前>.gltf`、`<名前>.bin` | 材質と画像参照を整えた B と外部バッファ |
| `tex/<名前>_albedo.png` | アルベド（照明を含まない拡散色） |
| `tex/<名前>_normal.png` | 接空間の法線 |
| `tex/<名前>_arm.png` | AO（環境遮蔽）、粗さ、金属度を 1 枚にまとめた画像 |
| `<名前>.assetset.json` | [AssetCook に渡す spec](#assetcook-への渡し方) |
| `bake_record.json` | 中間 glTF とバッファ、元の入力、予算、画像の統計、焼きと後処理の詳細 |
| `record.json` | 段の記録。直接起動では `record` の指定先に書く。入力は A と別途読んだ B、出力は完成したモデルとバッファ、PNG 3 枚、`bake_record.json`、spec。正規化した設定と Blender の版も残す |

`pipeline.py` はさらに `<out>/record.json` に全体の結果、起動引数、子プロセスの終了コード、段の出力一覧などを記録する。

`pipeline.py` は Blender の起動前に、全体の記録先 `<out>/record.json` と `bake` 段の記録先 `<out>/bake/record.json` を確認する。既存のファイルが[記録の形式](BlenderRigPipeline.md#記録)に合わない場合や、記録先がシンボリックリンクやフォルダの場合は、どちらの記録も消さず、書き込まずに終了する。書きかけで壊れた古い `record.json` も自動では消さないので、別の `--out` を選ぶか、該当するファイルを退けてから実行し直す。

## bake の設定

`Scripts/Blender/bake_core.py` の `BAKE_FIELDS` にある欄を `settings.bake` に指定する。数値は有限で、範囲は両端を含む。文字列とパスは空にしない。`null` は指定なしを表す。

| 鍵 | 型・範囲 | 既定値 | 意味 |
|---|---|---|---|
| `low` | パスまたは `null` | `null` | 用意した B のファイル |
| `high_object` | 文字列または `null` | `null` | A から選ぶメッシュのオブジェクト名 |
| `low_object` | 文字列または `null` | `null` | `low` から選ぶメッシュのオブジェクト名 |
| `target_triangles` | 整数、4〜10000000 または `null` | `null` | A の複製を間引くときの目標三角形数 |
| `bbox_tolerance` | 数値、0〜0.005 | `0.005` | A の境界ボックスの対角の長さに対して許すずれの割合（最大 0.5%） |
| `unwrap` | `auto` / `always` / `never` | `auto` | UV を展開し直す条件 |
| `max_stretch` | 正の数 | `4.0` | UV の伸びを判定する上限 |
| `unwrap_angle_deg` | 数値、1〜89 | `66` | 自動展開で面を分ける角度（度） |
| `island_margin` | 数値、0〜0.25 | `0.004` | UV の島どうしの余白の割合 |
| `texels_per_meter` | 正の数 | `1024` | 1 m あたりの目標テクセル数 |
| `min_texture_size` | 整数、16〜8192 | `256` | 自動で決める一辺の下限（画素） |
| `max_texture_size` | 整数、16〜8192 | `2048` | 自動で決める一辺の上限（画素） |
| `texture_size` | 整数、16〜8192 または `null` | `null` | 一辺を固定する場合の画素数 |
| `bake_samples` | 整数、1〜4096 | `16` | AO と当たり判定を除くサンプル数 |
| `ao_samples` | 整数、1〜4096 | `128` | AO のサンプル数 |
| `bake_seed` | 整数、0〜2147483647 | `0` | Cycles の固定シード |
| `bake_margin` | 整数、0〜64 | `16` | 焼くときに島の縁から広げる画素数 |
| `cage_extrusion` | 数値、0〜1 | `0.02` | 光線を出すために B の表面を外へ押し出す距離の割合 |
| `max_ray_distance` | 数値、0〜10 | `0.05` | 光線の最大距離の割合 |
| `ao_distance` | 正の数 | `1.0` | AO の距離の割合 |
| `transfer_roughness` | 真偽値 | `false` | A から粗さを転写する |
| `transfer_metallic` | 真偽値 | `false` | A から金属度を転写する |
| `roughness` | 数値、0〜1 | `0.85` | 転写しないときの粗さ |
| `metallic` | 数値、0〜1 | `0.0` | 転写しないときの金属度 |
| `delight` | `off` / `ao` / `sh` | `off` | アルベドに焼き込まれた陰影の補正方式 |
| `delight_strength` | 数値、0〜1 | `1.0` | `ao` で補正する強さ |
| `profile` | パスまたは `null` | `null` | 予算を上書きする JSON。省略時は `prop` の予算 |
| `strict_budget` | 真偽値 | `false` | 予算の警告があれば保存後に失敗とする |
| `logical_root` | 文字列または `null` | `null` | spec の論理パスの親フォルダ |
| `texture_formats` | `rgba8` / `bc` | `rgba8` | spec で指定するテクスチャ形式。画像はどちらも PNG |

`validate_bake_settings` は欄どうしの組み合わせも調べる。

- `low` と `target_triangles` はどちらか一方だけを指定する。
- 一辺を指定する 3 欄はすべて 2 のべき乗とし、`min_texture_size ≤ max_texture_size` とする。`texture_size` を指定すると自動計算の上下限にかかわらずその値を使う。
- `cage_extrusion`、`max_ray_distance`、`ao_distance` はそれぞれ B の境界ボックスの対角の長さに対する割合で、`bake_distances` が実際の距離に直す。`max_ray_distance` は 0 または `cage_extrusion` より大きい値にする。

## bake 段の処理順

### 1. メッシュをそろえて境界ボックスを比べる

`bake_lowpoly.py` は `rig_core.py` の `GLTF_STATIC_EXPORT_TABLE` で Blender のバージョンと書き出しオプションを確認し、予算 JSON を調べる。出力先が A、B、予算 JSON、またはモデルの参照先と同じファイルなら、書き出す前に止まる。作業用ファイルと記録も出力に含む。

`bake_core.referenced_files(path)` は `.gltf` と `.glb` の JSON だけを読み、外部バッファと画像のうち実在するファイルを返す。URI の `%20` などを元に戻し、相対パスはモデルのフォルダを基準にする。埋め込みデータは除く。`.blend` は読み込み後に `bpy_stage.check_blend_paths` で外部ファイルと出力先を照合する。

各ファイルから名前で指定したメッシュを選び、名前を省略した場合は全メッシュを結合する。親を外してもワールド座標を保ち、移動・回転・拡大縮小を適用する。

`low` を省いた場合は変換を適用した A を複製し、三角形数が目標を超えていれば Decimate の `COLLAPSE` で間引く。複製側のカスタム法線と辺・面のシャープ指定を除く。読み込んだ場合も複製した場合も B を三角形に分ける。

`bounds_deviation` は A と B の境界ボックスの最小点どうし、最大点どうしで X・Y・Z の差を取る。6 個の差の絶対値の最大を A の対角の長さで割った値が `bbox_deviation` である。A の対角が 0 の場合や、ずれが `bbox_tolerance` を超えた場合は焼く前に止まる。

### 2. UV を決めて画像の一辺を求める

B の材質を外し、全ての面を 1 つの材質にまとめる。UV は最初の層（UV0）だけを使う。`unwrap_reasons` は次の 5 点を調べ、該当する理由の一覧と測定値を返す。UV がなければ測定値は空になる。

| 理由 | 条件 |
|---|---|
| `missing_uv` | UV がない |
| `stretch` | 三角形ごとの 3D 面積と UV 面積の比を全体の面積比で割った最大値が `max_stretch` を超える |
| `outside_uv` | U または V が 0〜1 の外に `1e-6` を超えてはみ出す |
| `zero_uv` | 3D 面積が正なのに UV 面積が 0 の三角形がある |
| `overlap` | UV 上で三角形の内部どうしが重なる。包含や隣の面への折り返しも含む |

UV が重なると複数の面に同じ画素の色が付く。両方の三角形の各辺に垂直な方向で食い込みの深さを測り、最小値が UV 座標で `1e-5`（2048 画素四方で約 0.02 画素）を超えると重なりと判定する。辺や頂点で接するだけの面や UV 面積が 0 の面は数えない。この判定は予算の測定や警告には使わない。

`auto` はどれかに該当したとき、`always` は毎回展開し直す。`never` は元の UV0 を使い、UV がなければ失敗する。`never` で残した問題も、再展開後に残った問題も `remaining_reasons` に記録し、`WARNING` を出す。

再展開には Blender の Smart UV Project（`smart_project`）を使い、`pack_islands` で回転と拡大縮小を許して島を配置する。展開と配置には同じ `island_margin` を渡す。焼いた色に頂点カラーが重ねて掛からないように B のカラー属性は削除する。

`texture_size_for` は B の 3D 面積の合計を S、UV 面積の合計を U、目標密度を D として、正方形の一辺を次のように求める。S と U はともに正でなければならない。

1. 必要な一辺 `D × √(S / U)` の底 2 の対数を e とする。
2. `2^floor(e + 0.5)` に丸め、指定の下限と上限の間に収める。対数上の中点では大きい方を取る。
3. 一辺を固定した場合も含め、決まった一辺 N から実際の密度 `N × √(U / S)` を求める。

### 3. 光線の当たりを調べて画像を焼く

`bake_cycles.py` は Cycles を CPU と固定シードで動かし、シードのアニメーション、デノイズ、適応サンプリングを切る。A を選択し、B を焼き先としてアクティブにする。B の表面を押し出したケージから光線を飛ばし、UV0 に焼く。通常の余白には `EXTEND` を使う。

最初に A の材質を白い発光に差し替え、1 サンプル、余白 0 で `EMIT` を焼く。赤成分が 0.5 を超える画素を当たりとする。UV の三角形が中心を覆う画素のうち、当たった画素だけを後処理の被覆マスクに残す。`miss_ratio` は UV 内の外れの数を UV 内の画素数で割った値で、当たりが 1 画素もなければ失敗する。

| 焼くもの | 方法 |
|---|---|
| アルベド | `DIFFUSE` の `COLOR` だけを sRGB で焼く。A の材質を複製し、Principled BSDF の金属度・反射・透過・コート・Sheen・表面下散乱の寄与を 0、アルファを 1 にする。Principled BSDF がなければ警告し、元の材質で焼く |
| 法線 | `NORMAL` を接空間の OpenGL 規約（R が +X、G が +Y、B が +Z）で焼く |
| AO | A の形から `AO` を焼く。距離は `ao_distance` から求め、サンプル数はこの間だけ `ao_samples` にする |
| 粗さ | 既定は定数。転写時は `ROUGHNESS` を焼く |
| 金属度 | 既定は定数。転写時は Principled BSDF の `Metallic` 入力を発光色に接続するか、その定数を使って `EMIT` を焼く。Principled BSDF がなければ失敗する |

差し替えた A の材質は処理ごとに戻す。アルベド以外は色変換をせず、AO・粗さ・金属度は赤成分を使う。

### 4. 接線付きで書き出して仕上げる

B の焼き先の材質を外し、書き出し用に材質を 1 つ作る。裏面を描くかどうかは、別に読んだ B があれば元の B、間引いた場合は A の材質に従う。スロットが 1 個以上あり、全スロットに材質が入っていて全てが裏面を除く設定のときだけ裏面を除く。それ以外は両面を描く。後処理ではこの `doubleSided` を引き継ぐ。

B だけを +Y が上の glTF Separate で `work/` に書き出す。`POSITION`、`NORMAL`、`TANGENT`（接線）、`TEXCOORD_0` のどれかが欠けると失敗する。`bake_core.bake` が陰影の検出と指定した補正、膨張、法線の正規化、ARM の作成、画像と glTF の保存、予算の照合を行う。最後に `bake_lowpoly.py` が spec を保存する。

## ログと終了コード

標準出力の各行はタグに続けて `key=value` を空白で区切る。

| タグ | 内容 |
|---|---|
| `BLENDER_VERSION` | Blender の版 `version` と書き出し表の版 `table` |
| `MESH_STATS` | `stage=bake`、`high_triangles`、`low_triangles`、`bbox_deviation`、`bbox_tolerance`。ずれの判定前に出る |
| `BAKE` | `device=CPU` と `bake_record.json` の `blender` 欄の値。焼いた後、書き出し前に出る |
| `BAKE_BUDGET` | 予算名 `profile`、測定値、警告件数 `warnings` |
| `BAKE_BUDGET_WARNING` | 予算を外れた項目ごとに `metric`、`value`、`limit` |
| `WARNING` | BC 形式の指定、UV に残った問題、拡散色を焼くときに Principled BSDF がない場合の警告 |
| `STAGE_RESULT` | 段の記録を書いた後の `stage`、`status`、`exit_code`、`record` |
| `PIPELINE_STAGE`、`PIPELINE_RESULT` | `pipeline.py` が出す段の開始・終了と全体の結果 |

| 終了コード | Blender の bake 段 | pipeline.py |
|---|---|---|
| 0 | 成功。通常は予算の警告があっても成功 | 成功。`--dry-run` で設定を検査できた場合も含む |
| 1 | 表にない Blender の版、書き出しオプションの不足、境界ボックスのずれの超過、焼きや保存の失敗など。`strict_budget=true` で予算の警告がある場合も 1 | 起動前のファイル確認、段の実行、記録の失敗。子の終了コードが 0 以外なら 1 |
| 2 | 段に渡した JSON や設定の誤り | 引数や設定の誤り。`bake` の設定検査に必要な numpy がない場合も含む |

`strict_budget` が対象にするのは `BAKE_BUDGET_WARNING` で、出力と記録を保存してから失敗を返す。境界ボックスのずれなどで処理が途中で止まると、段の記録や `STAGE_RESULT` が残るとは限らない。

## 焼いた画像の後処理だけを実行する

焼いた画像と低ポリメッシュが既にあれば、Python の標準ライブラリと numpy だけで glTF と PNG 3 枚を仕上げられる。このコマンドでは spec と段の `record.json` は作らない。

```sh
python -B Scripts/Blender/bake_core.py --gltf input/low.gltf --name sample --out baked --albedo input/base.png --normal input/normal.png
```

入力には外部の `.bin` を使う glTF Separate と、8 ビットでパレットもインターレースも使わない PNG を用意する。アルベドは sRGB、接空間の法線は線形の RGB で、どちらも RGBA を渡せる。法線のアルファは読み捨てる。出力先には入力と重ならないパスを選ぶ。入力の検査が済むまでファイルは作らない。

| オプション | 指定する値 | 既定値 |
|---|---|---|
| `--ao`、`--roughness`、`--metallic` | AO（環境遮蔽）、粗さ、金属度の PNG または 0〜1 の定数 | 順に 1、0.85、0 |
| `--coverage` | 被覆マスクの PNG | UV0 から計算 |
| `--profile` | `prop` または予算を上書きする JSON ファイルのパス | `prop` |
| `--strict-budget` | 予算の警告があれば終了コードを 2 にする | 無効 |
| `--delight` | アルベドに焼き込まれた陰影の補正方式。検出だけの `off`、AO を使う `ao`、法線の向きを使う `sh` | `off` |
| `--delight-strength` | `ao` の補正の強さ k（0〜1） | 1 |
| `--seed`、`--device` | 焼いたときのシード（整数）とデバイス名。記録にだけ使う | 0、`null` |

通常は予算の警告があっても終了コード 0 を返す。`--strict-budget` を指定して警告が出たときだけ、出力と記録を保存してから 2 を返す。引数・設定・入力の誤りや読み書きの失敗は 1 になる。

標準出力には結果を `BAKE_RESULT`、予算の測定値を `BAKE_BUDGET`、個々の警告を `BAKE_BUDGET_WARNING` で 1 行ずつ出す。補正前に陰影を検出したときは `off` でも `BAKE_DELIGHT` に相関と判定を出す。

### Python からの呼び出し

`Scripts/Blender` をモジュールの検索先に加え、画像の配列か PNG のパスを渡す。`bake` は保存した記録を辞書で返す。予算の警告は `record["budget"]["warnings"]` で読める。

```python
import bake_core

record = bake_core.bake(
    "input/low.gltf", "sample", "baked", "input/base.png", "input/normal.png",
    ao=1.0, roughness=0.85, metallic=0.0, coverage=None, profile="prop",
    delight_mode="off", delight_strength=1.0, seed=0, device=None,
)
```

配列を渡す場合、アルベドは `uint8`、法線と ARM の各成分は `uint8` または 0〜1 の実数とする。`profile` には予算の辞書も渡せる。

元の資産も記録するには `sources` にパスの列を、焼いたときの条件を残すには `details` に辞書を渡す。

### 画像の大きさと被覆

画像の行 0 は上端で、右に進むと列番号が、下に進むと行番号が増える。幅と高さはそれぞれ 1〜8192 とする。アルベド、法線、ARM の大きさは別々に選べる。ARM に使う画像は同じ大きさにそろえ、3 成分とも定数ならアルベドの大きさを使う。ARM の各成分と被覆マスクを PNG で渡すときは先頭のチャネルを読む。

被覆マスクを省略すると、画像の大きさごとに 1 回ずつ UV0 から被覆を求める。マスクを渡す場合は、マスクとすべての画像の幅と高さが一致しなければ処理を止める。

`uv_coverage(triangles, uvs, shape)` は三角形の添字と UV0 から、`shape=(高さ, 幅)` の真偽値の被覆マスクを返す。

画像の形は高さ H、幅 W、チャネル数 C の順に `(H,W,C)` とする。被覆マスク `coverage` は `(H,W)` の非負の配列で、正の値は UV の島の内側、0 は未被覆を表す。被覆済みのテクセルがなければ例外 `BakeError` が発生する。統計には補った部分を含めない。`map_stats` は各チャネルの平均・最小・最大を入力の単位で返す。

`write_png` はグレー・RGB・RGBA の `uint8` 画像を保存する。グレーは `(H,W)` でもよい。PNG には時刻を含めず、各行のフィルタを 0 に固定する。`read_png` は `fur_maps_core.read_png` で読み、読み込み時の例外を `BakeError` にそろえる。

## 膨張で UV の島の外を埋める

島の外に黒い背景が残ると、ミップを作るときに背景まで平均に入り、島の縁が暗くなる。
`dilate(values, coverage, srgb=False)` はプッシュプル法で未被覆部分を埋める。値は `uint8` または実数で渡す。被覆済みのテクセルは元のビット列を保つ。

1. 値と被覆の積と、被覆そのものを別々に 2×2 ずつ合計して縮小する。幅や高さが奇数なら最後の列や行は 1 回だけ数える。すべての区画に被覆があれば、積の和を被覆の和で割って平均を求める。
2. 粗い段から順に、テクセルの中心を基準に双線形補間する。同じ段の 3×3 の範囲に被覆があれば、その範囲の被覆で重み付けした平均を優先する。こうして島のすぐ外には近くの色を、離れた所には広い範囲の平均色を補う。

アルベドには `srgb=True` を指定する。`Tools/AssetCook/TextureCooker.cpp` の `BuildNextMip` と同じく、RGB は sRGB から線形光に戻して平均し、最後に sRGB へ変換する。アルファと ARM には色変換をかけない。法線には膨張と再正規化をまとめて行う `normalize_normals` を使う。

## ARM のチャネル

`pack_arm(ao, roughness, metallic, shape=None)` は `(H,W,4)` の `uint8` 画像を返す。`ModelStaging.cpp` が各成分を読み出す順に詰める。

| R | G | B | A |
|---|---|---|---|
| AO | 粗さ | 金属度 | 255 |

各成分には同じ大きさの `(H,W)` 画像か、0〜1 の定数を渡す。画像が `uint8` なら値をそのまま使い、0〜1 の実数と定数は `floor(255 * x + 0.5)` で量子化する。すべて定数なら `shape=(H,W)` を指定する。

## 接空間の法線と緑の向き

`normalize_normals(normal, coverage)` は RGB の法線マップと被覆マスクを受け取り、正規化した `uint8` 画像と統計を返す。`uint8` の RGB は 255 で割り、0〜1 の実数はそのまま使う。`n = 2 * RGB - 1` でベクトルに戻して膨張し、長さを 1 にそろえてから `(n + 1) / 2` を量子化する。8 ビットでゼロベクトルを表すと、復号後の長さは最小でも `√3 / 255` になる。この誤差を考慮し、長さが 0.01 未満なら `(0,0,1)` に置き換える。

被覆部分の法線を正規化する前に統計を取り、`bake_record.json` の `maps.normal` に記録する。`length_mean` は各法線の長さの平均で、`mean_vector_length` は法線を成分ごとに平均したベクトルの長さを表す。各法線の長さが同じでも、向きのばらつきが大きいほど `mean_vector_length` は小さくなる。長さの最小値、Z 成分が正の割合、置き換えた法線の数も記録する。

緑の向きは次の手順で推定する。判定だけで G は反転しない。

- 高さ場の傾きを `p = -nx/nz`、`q = -ny/nz` とする。2×2 の 4 点がすべて被覆され、各点で `nz > 0.1` のときだけ差分を取る。
- OpenGL 規約の +V は画像の上向きなので、左右の辺で p の「上 − 下」、上下の辺で q の「右 − 左」を計算する。それぞれ 2 辺の差分を足し、両者のピアソン相関を `green_curl_correlation` とする。高さを `h(x,y) = xy` とすると `p = y`、`q = x` で、両方の差分が正になる。G を反転すると q の差分だけが負になる。
- 有効な区画が 16 個未満、またはどちらかの差分が一定なら `green_convention` は `undetermined` とする。それ以外は相関が 0.3 以上なら `opengl`、−0.3 以下なら `directx`、絶対値が 0.3 未満なら `undetermined` とする。これらの判定に使う閾値は仮の値である。

## デライト（焼き込まれた陰影の検出と補正）

`bake` は膨張前に、低ポリメッシュの頂点法線を UV0 上で三角形の重心座標を使って補間する。接空間の法線マップにある細かな凹凸は陰影の判定にも補正にも使わない。AO が定数なら輝度との相関は 0 になる。AO の画像がアルベドと異なる大きさなら、アルベドの各テクセルの中心に最も近い AO を読む。その位置が未被覆なら遮蔽なしの 1 とする。

`delight(albedo, ao, object_normals, coverage)` は既定の `mode="off"` で陰影を検出し、画像はそのまま返す。素材本来の色が AO や面の向きと相関する場合もあり、自動で補正すると本来の明暗まで失う恐れがある。補正する場合は膨張の前に方式を指定する。

アルベドは sRGB の RGB または RGBA の `uint8`、AO は `(H,W)` の `uint8` または 0〜1 の実数で渡す。`object_normals` にはオブジェクト空間の符号付きベクトルを `(H,W,3)` で渡す。法線と上向きの軸 `up_axis` をそれぞれ単位化し、内積を上向き成分とする。軸の既定値は glTF の +Y である。

被覆部分の線形 RGB から Rec.709 の輝度 `L = 0.2126 R + 0.7152 G + 0.0722 B` を求める。輝度と AO、輝度と上向き成分のピアソン相関を計算し、どちらかの量が一定ならその相関を 0 とする。

| 検出結果 | 真になる条件 |
|---|---|
| `ao_flag` | AO との相関が `DELIGHT_AO_CORRELATION_THRESHOLD` を超える |
| `up_flag` | 上向き成分との相関が `DELIGHT_UP_CORRELATION_THRESHOLD` を超える |
| `flag` | いずれかが真 |

両方の閾値は仮の値で、いずれも 0.3 に固定する。

- `mode="ao"` は線形 RGB の輝度を `1 + k * (AO - 1)` で割る。補正の強さ k は 0〜1 で、既定値は 1。AO が 1 または k が 0 なら利得は 1 になる。AO が 0 で k が 1 のときは分母が 0 になり、元の明るさを求められないため、利得を 1 として入力の色を残す。AO がごく小さい所では利得が大きくなり、8 ビットの量子化誤差も広がるので、誤差が気になるときは k を下げる。
- `mode="sh"` は法線の向きによる輝度の変化を、2 次までの実球面調和関数 9 項で最小二乗近似する。法線の向きが偏り、係数が一意に決まらないときは最小ノルム解を使う。平均輝度を M、近似した輝度を F とし、利得を `M / max(F, M / 1.4)` として 0.7〜1.4 に制限する。M が 0 なら利得は 1 とする。

線形 RGB には同じ利得を掛ける。最大成分が 1 を超える場合は、その成分が 1 になるまで共通の利得を下げて色の比を保つ。利得が 1 のテクセルと未被覆のテクセルは入力のバイトを保ち、アルファも変えない。

画像とともに返す辞書の `before` と `after` には補正前と量子化後の輝度の平均・標準偏差、2 つの相関と検出結果を入れる。`gain_min` と `gain_max` は被覆部分で実際に使った利得の最小値と最大値を示す。

## glTF の入出力

`rewrite_gltf(path, name, out_dir)` は Blender が glTF Separate で書き出した `.gltf` を読み、出力した `<名前>.gltf` のパスを返す。資産名は `[A-Za-z0-9_][A-Za-z0-9_.-]*` とする。外部バッファが 1 個なら `<名前>.bin`、複数なら `<名前>_0.bin`、`<名前>_1.bin` の順にコピーする。入力と同じファイルを指す出力が 1 つでもあれば、書き込み前に処理を止める。

メッシュとプリミティブは各 1 つとし、描画モードは `TRIANGLES`（4）にそろえる。バッファの内容、各属性の読み方を指定する `accessor`、頂点属性はそのまま保つ。`TANGENT`、`COLOR_0`、`TEXCOORD_1` も残る。

出力の材質は 1 つで、元のプリミティブが使う材質から名前と `doubleSided` だけを引き継ぐ。発光、アルファの設定、材質の拡張は捨てる。`baseColorFactor` は白の `[1,1,1,1]`、`metallicFactor` と `roughnessFactor` は 1 とする。画像とテクスチャは各 3 つに絞り、すべての参照で `texCoord` を 0 にする。PNG は呼び出し側で保存する。

| 材質の欄 | テクスチャ番号 | 出力した glTF からの相対パス |
|---|---|---|
| `pbrMetallicRoughness.baseColorTexture` | 0 | `tex/<名前>_albedo.png` |
| `pbrMetallicRoughness.metallicRoughnessTexture` と `occlusionTexture` | 1 | `tex/<名前>_arm.png` |
| `normalTexture` | 2 | `tex/<名前>_normal.png` |

### 書き出し直す必要がある入力

契約に合わない入力には `BakeError` で理由と書き出し方を伝える。

#### ファイルとパス

GLB は拡張子を `.gltf` に変えても受け付けない。バッファと画像に data URI は使えない。バッファには外部の `.bin` を指す URI が必要で、空白のない印字可能な ASCII の相対パスを `/` で区切る。絶対パス、空の区間、`.`、`..`、末尾がピリオドの区間、`\`、`:`、`%` 符号化は使えない。差し替える画像の元の名前には空白があってもよい。

#### 拡張

`extensionsRequired` は省略するか空の配列にする。頂点や画像の符号化を変える拡張は `extensionsUsed` での宣言だけでも実体だけでも拒む。対象には `KHR_draco_mesh_compression`、`EXT_meshopt_compression`、`KHR_mesh_quantization`、`KHR_texture_basisu`、`EXT_texture_webp` がある。そのほかの拡張は差し替える材質・テクスチャ・画像・サンプラーの中でだけ許す。出力には両方の拡張一覧を残さない。

#### 頂点と添字

位置 `POSITION` と法線 `NORMAL` は `VEC3`、UV0 `TEXCOORD_0` は `VEC2` で、いずれも 32 ビット浮動小数点数を頂点数だけ用意する。`indices` は三角形ごとに 3 個の 16 または 32 ビット符号なし整数とする。疎な accessor、バッファの範囲や境界を守らない属性、範囲外の添字、有限でない値は使えない。

#### 変形と配置

スキンとモーフターゲットは重みも含めて除く。ノードの親の重複、循環、不正な参照、既定シーンでの同じメッシュの複数配置は許さない。`matrix` と移動・回転・拡大の指定を併用せず、長さ 0 の回転四元数や逆行列のない変換を避ける。

### 形の読み込み

`load_geometry(path)` は書き直し前後のどちらのファイルも読める。戻り値は三角形の添字 `(T,3)`、位置 `(N,3)`、法線 `(N,3)`、UV0 `(N,2)` の順に並ぶ numpy 配列で、T は三角形数、N は頂点数を表す。

AssetCook と同じく、既定シーンの根からメッシュまでの変換を順に掛ける。`scene` を省略すると先頭のシーンを使い、シーンの定義もなければすべての根をたどる。該当するノードがなければ位置と法線をそのまま使う。

位置には移動を含む変換を掛ける。変換の線形部分が単位行列なら法線を保ち、それ以外では逆転置行列を掛けて長さを 1 にそろえる。ゼロベクトルは 0 のまま残す。三角形の頂点順は cook 時に合わせ、線形部分の行列式が正なら 2 番目と 3 番目の添字を入れ替える。

## 形状とテクスチャの予算

`bake` ではアルベドの幅と高さで UV 被覆率を測る。分母は幅と高さの積で、被覆マスクを渡した場合も予算には UV0 から求めた被覆を使う。

`measure_budget(triangles, positions, uvs, image_sizes, resolution)` は測定値の辞書と被覆マスクを返す。最初の 3 引数には `load_geometry` が返す添字、変換後の位置、UV0 を渡す。

- `triangles` は全三角形数で、そのうち 3D 面積が 0 の数を `degenerate_triangles` にも数える。
- `texture_bytes(image_sizes)` は各画像の `(幅, 高さ)` から RGBA8 の総バイト数を求める。元の段から 1×1 まで各段の `4 × 幅 × 高さ` を足す。次の段は幅・高さをそれぞれ 2 で割って切り捨て、最小値を 1 とする。測定値の鍵は `texture_bytes` で、共有する ARM は 1 枚として渡す。
- `measure_budget` の `uv_coverage` は UV の三角形が中心を覆うテクセル数を `resolution²` で割った値とする。正方形の一辺 `resolution` は 1〜8192 の整数で指定する。重なりは 1 回だけ数え、範囲外は切り取る。返されるマスクは真偽値の正方配列で、膨張に使える。U または V が 0〜1 の範囲から `1e-6` を超えて外れた頂点を持つ三角形の数を `uv_outside_triangles` に記録する。
- `max_stretch` は各三角形の 3D 面積を A、UV 面積を B として、`(A / B) / (ΣA / ΣB)` の最大値とする。両方の和にはすべての三角形を含める。B が 0 の面は最大値の候補から外し、`zero_uv_triangles` に数える。どちらかの面積の合計が 0 なら最大値を 0 とする。予算の `zero_uv_triangles` には、再展開の判定と違い、3D 面積も 0 の三角形を含める。

### プロファイルと警告

`budget_profile(overrides)` は辞書で指定した欄だけを `DEFAULT_PROFILE` に上書きしたコピーを返す。未知の鍵や範囲外の値は `BakeError` とする。既定の閾値は仮の値である。

| 鍵 | 既定値 | 指定できる値 |
|---|---|---|
| `name` | `prop` | 空白以外の文字を含む名前 |
| `max_triangles` | `null` | 正の整数または上限なしの `null` |
| `max_texture_bytes` | 67,108,860（2048² の 3 枚分、ミップ込み） | 正の整数 |
| `min_uv_coverage` | 0.6 | 0〜1 の数 |
| `max_stretch` | `null` | 正の有限の数または上限なしの `null` |

`compare_budget(metrics, profile=None)` は上限を超えた項目と下限を下回った項目ごとに、項目名 `metric`、測定値 `value`、限度 `limit` を持つ辞書をリストにして返す。限度と等しい値には警告を出さない。`uv_outside_triangles` と `zero_uv_triangles` は常に上限 0 とする。警告がなければ空のリストを返す。

## 記録

出力先の `bake_record.json` は `common.make_record` の形式で、`stage` は `bake` になる。

| 欄 | 内容 |
|---|---|
| `inputs`、`outputs` | 入力の glTF、外部バッファ、指定した PNG・予算 JSON・元の資産と、出力の glTF、外部バッファ、PNG 3 枚のパスと SHA-256。記録自体と spec は含めない |
| `config`、`config_sha256` | 実際に使った設定とその SHA-256。直接渡した配列は形、型、画素の SHA-256 を `config.maps` に残す |
| `metrics`、`budget` | 三角形数、ミップ込みのバイト数、UV 被覆率、最大ストレッチなどの測定値と、予算のプロファイル・警告 |
| `maps` | 出力ごとの幅・高さ、処理に使った被覆率、被覆部分のチャネルごとの平均・最小・最大（0〜255）。法線には長さと緑の向きの判定も含む |
| `delight` | 補正方式と強さ、補正前後の輝度・相関・判定と利得の範囲 |
| `seconds` | 後処理の各工程の秒数と合計 `total`。`bake_core.bake` の開始から記録ファイルを書き始める直前までを測る |
| `seed`、`device` | 焼いたときのシードとデバイス名 |
| `blender` | `details` を渡したときだけ残す焼きの詳細。段の `record.json` にある `blender_version` は版だけを示す |

`bake_core.bake` は `sources` に指定したモデルと、そのモデルが参照する外部バッファや画像のパスと SHA-256 を `inputs` に記録する。`bake` 段は A と、別に読み込んだ B を渡す。`.blend` の場合は Blender が読み込み後に列挙した外部ファイルも渡す。`details` の内容は `blender` にまとめて記録する。

| 欄 | 内容 |
|---|---|
| `version`、`high_triangles`、`low_triangles`、`bbox_deviation`、`bbox_tolerance` | Blender の版、A と B の三角形数、境界ボックスのずれと許容値 |
| `unwrap`、`unwrapped`、`unwrap_reasons`、`remaining_reasons` | 展開の設定、展開し直したか、最初に見つかった問題と処理後も残った問題 |
| `texture_size`、`texels_per_meter` | 実際の一辺と密度 |
| `cage_extrusion`、`max_ray_distance`、`ao_distance`、`miss_ratio` | 割合から換算した 3 つの距離と UV 内の光線の外れ率 |
| `bake_samples`、`ao_samples`、`seed`、`margin` | サンプル数、固定シード、余白の画素数 |
| `seconds` | 当たり判定 `hit`、`albedo`、`normal`、`ao` と、転写した場合の `roughness`、`metallic` の秒数 |

## AssetCook への渡し方

Windows で `AssetCook.exe` を実行する。次は冒頭の例の出力を使う場合である。

```sh
build/Tools/AssetCook/RelWithDebInfo/AssetCook.exe --asset-set baked/bake/bake_fixture.assetset.json --source-root baked/bake --runtime-root baked/runtime
```

`--asset-set` に spec、`--source-root` に完成した glTF と `tex/` が入ったフォルダ、`--runtime-root` に cook 後の保存先を指定する。`--source-root` を省くと作業フォルダが基準になる。既定では `--runtime-root` の直下に `manifest.json` ができる。

`asset_set_spec` が作る spec は `version` が 2、`name` が出力の名前、`package_root` が `Cooked/Generated/<名前>`、`default_variant` が `default` である。`assets` には次の 4 件が入る。外部バッファはモデルと一緒に読み込まれる。

| `source_path` | `kind` | `entry_type` | `format`（`rgba8`） | `format`（`bc`） |
|---|---|---|---|---|
| `<名前>.gltf` | `model` | `Msh0` | `nvmesh.v0.mesh3d.pnt.u32.clustered` | 同左 |
| `tex/<名前>_albedo.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.srgb` | `nvtex.v0.2.bc7.srgb` |
| `tex/<名前>_normal.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` | `nvtex.v0.2.bc5.linear` |
| `tex/<名前>_arm.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` | `nvtex.v0.2.bc7.linear` |

- `logical_path` は `<logical_root>/<source_path>` とする。`logical_root` の既定は `Models/Generated/<名前>`。変更する場合は Windows で使える印字可能な ASCII の相対パスを `/` で区切り、空の区間、`.`、`..`、末尾の空白やピリオド、予約名を避ける。
- `package_name` はファイル名の拡張子を `.nvpkg` に替えたもの。`tex/` は付けない。
- `entry_name` は `logical_path` の拡張子をモデルなら `.nvmesh`、画像なら `.nvtex` に替えたもの。

既定の `rgba8` で作った spec を `--asset-set` に渡すと、`<runtime-root>/Cooked/Generated/<名前>/` に計 7 個のパッケージができる。spec の 4 件（モデル 1 件、画像 3 件）に加え、モデルの cook で glTF が参照する外部画像 3 枚も BC 形式で焼く。材質が参照するのは次の 3 件で、spec に並べた画像 3 件は参照しない。

| 画像 | パッケージのファイル名 | 論理パス | 形式 |
|---|---|---|---|
| アルベド | `<名前>.nvpkg.img0.nvpkg` | `<logical_root>/<名前>.gltf.img0.png` | `nvtex.v0.2.bc7.srgb` |
| ARM | `<名前>.nvpkg.img1.nvpkg` | `<logical_root>/<名前>.gltf.img1.png` | `nvtex.v0.2.bc7.linear` |
| 法線 | `<名前>.nvpkg.img2.nvpkg` | `<logical_root>/<名前>.gltf.img2.png` | `nvtex.v0.2.bc5.linear` |

### 個別に cook する場合

`sample.gltf` と外部バッファを同じディレクトリに置き、その下の `tex/` に PNG 3 枚を置く。モデルの論理パスを `Models/Sample/sample.gltf` とした場合、AssetCook には次の 4 件を渡す。

| 入力（出力先からの相対パス） | `--logical` | `--kind` | `--entry-type` | `--format` |
|---|---|---|---|---|
| `sample.gltf` | `Models/Sample/sample.gltf` | `model` | `Msh0` | `nvmesh.v0.mesh3d.pnt.u32.clustered` |
| `tex/sample_albedo.png` | `Models/Sample/tex/sample_albedo.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.srgb` |
| `tex/sample_arm.png` | `Models/Sample/tex/sample_arm.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` |
| `tex/sample_normal.png` | `Models/Sample/tex/sample_normal.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` |

個別に cook するときは、各行に `--input` で入力ファイル、`--out` と `--manifest` で別々のパッケージとマニフェストを指定する。`--entry` はモデルなら `model.nvmesh`、テクスチャなら `albedo.nvtex` などとし、`--variant default` を指定する。外部バッファはモデルと一緒に読み込まれる。

個別に焼いた画像 3 件を材質から参照するには、モデルの cook に `--model-external-images=reference` を付ける。省略するとモデルの cook で外部画像も焼き、材質はそこで焼いた画像を参照する。

`reference` を指定した場合、材質の参照先はモデルの論理パスのディレクトリに glTF の画像 URI をつないだ値になる。この値はモデルのマニフェストが指す NVMESH の材質表と文字列表で確認できる。各テクスチャのマニフェストの `logical_path` をこの値に合わせる。AO と粗さ・金属度は同じ ARM を参照する。

## 同じ条件で 3 枚を描いて見比べる

`render_compare.py` は Blender から直接起動する。冒頭の例で焼いた後、次の設定を `compare.json` として保存する。相対パスは作業フォルダを基準にする。カメラの位置と注視点はモデルに合わせて指定する。

```json
{
  "high": "Assets/Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf",
  "baked": "baked/bake/bake_fixture.gltf",
  "output_dir": "baked/compare",
  "record": "baked/compare/record.json",
  "camera": { "location": [0, -4, 1.5], "target": [0, 0, 0.4] }
}
```

```sh
blender --background --factory-startup --python-exit-code 1 --python Scripts/Blender/render_compare.py -- compare.json
```

### 描画の設定

ルートに次の欄と `camera` を書く。`sun`、`world` はオブジェクトごと省略できる。数値は有限で、範囲は両端を含む。

| 鍵 | 型・範囲 | 既定値 | 意味 |
|---|---|---|---|
| `high` | パス | 必須 | 高密度モデル（`.glb`、`.gltf`、`.blend`） |
| `decimated` | パスまたは `null` | `null` | 間引きだけのモデル。形式は `high` と同じ |
| `baked` | パス | 必須 | 焼き込み済みの `.gltf` |
| `output_dir` | パス | 必須 | PNG 3 枚の出力先フォルダ |
| `record` | パス | 必須 | 設定と入出力を残す段の記録ファイル |
| `target_triangles` | 整数、1 以上または `null` | `null` | 比較用に `high` を間引くときの目標三角形数 |
| `width` | 整数、16〜8192 | `1024` | 画像の幅（画素） |
| `height` | 整数、16〜8192 | `1024` | 画像の高さ（画素） |
| `samples` | 整数、1〜4096 | `64` | Cycles のサンプル数 |
| `seed` | 整数、0〜2147483647 | `0` | 固定シード |

`decimated` と `target_triangles` は併用できない。両方を省くと焼き込み済みモデルの実際の三角形数を目標に `high` を間引く。各入力の全メッシュを結合して変換を適用するため、焼くときに名前で一部だけを選んだ場合は比較する範囲に注意する。

PNG 3 枚と `record` にはそれぞれ別の保存先を指定する。`high`、`decimated`、`baked` の本体や参照先と重なると、出力先のファイルを置き換える前に止まる。`.gltf` と `.glb` の参照先は設定の検査時に、`.blend` の参照先はモデルの読み込み直後に調べる。

### camera

| 鍵 | 型・範囲 | 既定値 | 意味 |
|---|---|---|---|
| `location` | 有限数 3 個の配列 | 必須 | カメラの位置 |
| `target` | 有限数 3 個の配列 | 必須 | 注視点。`location` とは別の位置 |
| `fov_deg` | 数値、1〜170 | `40` | 水平画角（度） |

座標と方向は Blender のワールド座標（X、Y、Z）で指定する。glTF の上方向 +Y は取り込み時に Blender の +Z になる。設定値は変換しない。カメラは局所 −Z 軸を注視点へ向ける。水平面では +Y を正面とし、真上・真下を見るときは画面の右を +X にする。

### sun

| 鍵 | 型・範囲 | 既定値 | 意味 |
|---|---|---|---|
| `direction` | 有限数 3 個の配列 | `[1, 1, -2]` | 光の進む方向。太陽光の局所 −Z 軸を向ける。長さ 0 は不可 |
| `strength` | 数値、0 以上 | `3` | 太陽光の強さ |
| `angle_deg` | 数値、0〜180 | `1` | 太陽の見かけの直径を表す角度（度） |

### world

| 鍵 | 型・範囲 | 既定値 | 意味 |
|---|---|---|---|
| `color` | 有限数 3 個の配列 | `[0.5, 0.5, 0.5]` | 背景の RGB。各成分は 0〜1 |
| `strength` | 数値、0 以上 | `0.5` | 背景の強さ |

### 比較画像と記録

モデルごとにシーンを初期化し、同じカメラ、照明、Cycles の CPU 設定で描く。表示は sRGB、変換は Standard、露出 0、ガンマ 1 で、背景を含む 8 ビット RGB の PNG を保存する。3 枚がそろってから `output_dir` に移す。

| ファイル | 描くモデル |
|---|---|
| `high.png` | 高密度の入力 |
| `decimated.png` | 間引きだけのモデル |
| `baked.png` | 焼き込み済みのモデル |

`RENDER_COMPARE` にモデルごとの `model`、`triangles`、`seconds` を出し、`record` に `stage=render_compare` の記録を保存する。終了コードは成功 0、読み込み・描画・保存の失敗 1、設定の誤り 2。画像の差や一致度は計算しない。3 枚の見た目は人が比較する。

## 制限と未確認の範囲

- `AssetCook --asset-set` は spec の画像の `format` に BC 形式を受け付けない。`TextureAssetSetCook.cpp` から呼ぶ形式の検査では `TextureCooker.cpp` の `IsSupportedTextureCookFormat` が非圧縮の 4 形式だけを許す。`bc` を選んでも PNG と spec は作るが、その spec の一括 cook は失敗する。この制限はモデルの cook で焼く外部画像には適用されない。
- BC5 の法線は X と Y だけを持つ。静的モデルを読み込むとき、`ModelStaging.cpp` は法線テクスチャの形式が `BC5_UNORM` なら `bNormalTwoChannel` を真にする。この値が真のとき、`PbrMaterialEvaluation.glsl` は `Z = √max(1 − X² − Y², 0)` として Z を復元する。
- 静的モデルの v0 では、cook 済みの ARM が 1 層で線形の BC7 なら、AO・粗さ・金属度をまとめた ORM 画像 1 枚のまま使う。それ以外は 3 枚に分けようとするが、分けられるのは 1 層で有効な先頭ミップを持つ線形の `RGBA8UNorm` だけである。分けられないとモデルの読み込みは失敗する。ただし、`DebugAllowLooseFallback` のときだけ元画像の読み込みを試みる。
- `MeshCooker.cpp` は接線を v0 の NVMESH の追加頂点データに格納し、`CookedMeshLoader.cpp` は `VertexExtras` に読み戻す。`ModelAssetLoader.cpp` の `BuildModelStagingFromCookedMesh` は位置・法線・UV0 だけを移し、`VertexExtras` を渡さない。この経路では焼きに使った接線が描画まで届かない。頂点の接線がないとき、`MegaGeometryFragment.glsl` は法線、ワールド位置、UV から接空間の基底を求める。
- UV の展開には Blender の標準機能を使い、専用の展開ライブラリは使っていない。展開の質は `metrics.max_stretch` と `metrics.uv_coverage` で見る。展開し直す基準の `max_stretch` と、予算の警告を出すプロファイルの同名の欄は別に設定する。
- Blender 上での焼きと比較描画、AssetCook での cook までを通した動作はまだ確認していない。
