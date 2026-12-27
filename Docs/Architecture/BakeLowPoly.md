# 低ポリメッシュに焼いた画像の後処理

## コマンド

Blender の Cycles で高密度メッシュから低ポリメッシュへ焼いた画像を、`Scripts/Blender/bake_core.py` で仕上げる。Python の標準ライブラリと numpy だけで、AssetCook に渡す glTF と PNG 3 枚を作れる。リポジトリのルートから次のように実行する。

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

### 画像の大きさと被覆

画像の行 0 は上端で、右に進むと列番号が、下に進むと行番号が増える。幅と高さはそれぞれ 1〜8192 とする。アルベド、法線、ARM の大きさは別々に選べる。ARM に使う画像は同じ大きさにそろえ、3 成分とも定数ならアルベドの大きさを使う。ARM の各成分と被覆マスクを PNG で渡すときは先頭のチャネルを読む。

被覆マスクを省略すると、画像の大きさごとに 1 回ずつ UV0 から被覆を求める。マスクを渡す場合は、マスクとすべての画像の幅と高さが一致しなければ処理を止める。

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
- `measure_budget` の `uv_coverage` は UV の三角形が中心を覆うテクセル数を `resolution²` で割った値とする。正方形の一辺 `resolution` は 1〜8192 の整数で指定する。重なりは 1 回だけ数え、範囲外は切り取る。返されるマスクは真偽値の正方配列で、膨張に使える。U または V が 0〜1 の外にある頂点を持つ三角形の数を `uv_outside_triangles` に記録する。
- `max_stretch` は各三角形の 3D 面積を A、UV 面積を B として、`(A / B) / (ΣA / ΣB)` の最大値とする。両方の和にはすべての三角形を含める。B が 0 の面は最大値の候補から外し、`zero_uv_triangles` に数える。どちらかの面積の合計が 0 なら最大値を 0 とする。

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
| `inputs`、`outputs` | 入力の glTF、外部バッファ、指定した PNG・予算 JSON と、出力の glTF、外部バッファ、PNG 3 枚のパスと SHA-256。記録自体は含めない |
| `config`、`config_sha256` | 実際に使った設定とその SHA-256。直接渡した配列は形、型、画素の SHA-256 を `config.maps` に残す |
| `metrics`、`budget` | 三角形数、ミップ込みのバイト数、UV 被覆率、最大ストレッチなどの測定値と、予算のプロファイル・警告 |
| `maps` | 出力ごとの幅・高さ、処理に使った被覆率、被覆部分のチャネルごとの平均・最小・最大（0〜255）。法線には長さと緑の向きの判定も含む |
| `delight` | 補正方式と強さ、補正前後の輝度・相関・判定と利得の範囲 |
| `seconds` | 段ごとの秒数と合計 `total`。記録ファイルを書き始める直前までを測る |
| `seed`、`device` | 焼いたときのシードとデバイス名 |

## AssetCook への渡し方

`sample.gltf` と外部バッファを同じディレクトリに置き、その下の `tex/` に PNG 3 枚を置く。モデルの論理パスを `Models/Sample/sample.gltf` とした場合、AssetCook には次の 4 件を渡す。

| 入力（出力先からの相対パス） | `--logical` | `--kind` | `--entry-type` | `--format` |
|---|---|---|---|---|
| `sample.gltf` | `Models/Sample/sample.gltf` | `model` | `Msh0` | `nvmesh.v0.mesh3d.pnt.u32.clustered` |
| `tex/sample_albedo.png` | `Models/Sample/tex/sample_albedo.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.srgb` |
| `tex/sample_arm.png` | `Models/Sample/tex/sample_arm.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` |
| `tex/sample_normal.png` | `Models/Sample/tex/sample_normal.png` | `texture` | `Tex0` | `nvtex.v0.rgba8.linear` |

個別に cook するときは、各行に `--input` で入力ファイル、`--out` と `--manifest` で別々のパッケージとマニフェストを指定する。`--entry` はモデルなら `model.nvmesh`、テクスチャなら `albedo.nvtex` などとし、`--variant default` を指定する。外部バッファはモデルと一緒に読み込まれる。

材質の参照先はモデルのマニフェストが指す NVMESH の材質表と文字列表にある。モデルの論理パスのディレクトリに glTF の画像 URI をつないだ値が、各テクスチャのマニフェストの `logical_path` と一致するようにする。AO と粗さ・金属度は同じ ARM を参照する。
