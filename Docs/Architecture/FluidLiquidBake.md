# 液体の動きを計算して nvvat に焼く

液体を出す場所（源）と時刻、流れを遮る物を JSON に書きます。AssetCook は液体の動きを計算し、コマごとに粒から表面のメッシュを作ります。
表面の形と頂点の速度を [nvvat.v0 形式](NVVATv0.md) にまとめるので、実行時は焼いた列を再生するだけです。

## 水の塊が崩れる様子を焼く

次の JSON を UTF-8 で `Column.liquid.json` に保存します。先頭の BOM はあってもかまいません。
`"once"` で箱の中を一度だけ水で満たします。箱は水の初めの形を決めるだけなので、水は重力で崩れて底に広がります。

```json
{
  "format": "norves.fluid_liquid",
  "version": 1,
  "name": "Column",
  "domain": { "width_meters": 2, "cells": [32, 24, 24] },
  "time": { "warmup_seconds": 0.01, "duration_seconds": 1 },
  "sources": [
    {
      "shape": "box", "mode": "once",
      "center_meters": [0.5, 0.6, 0.75],
      "half_extents_meters": [0.25, 0.6, 0.4]
    }
  ]
}
```

時刻 0 にはまだ粒がないため、`warmup_seconds` で 0.01 秒の助走を入れて最初のコマから水が見えるようにします。
記述を保存したフォルダで `build` フォルダを用意し、次の 1 行を実行します。`AssetCook` のあるフォルダが `PATH` にない場合は実行ファイルのフルパスを指定してください。

```powershell
AssetCook --generate fluid-liquid:Column.liquid.json --out build/Column.nvpkg --manifest build/Column.manifest.json
```

パッケージ `Column.nvpkg` に `Column.nvvat` が入り、一覧 `Column.manifest.json` に `world/Column.nvvat` として登録されます。
リポジトリ内の記述を焼くときは、リポジトリの最上位から実行し、`--out` と `--manifest` の両方に Git が無視する `build/` などの出力先を指定してください。

`--generate fluid-liquid:` の直後に記述のパスを書きます。`<N>` はファイル名の最初の `.` より前の部分です。JSON の `name` は出力名に使いません。

| 引数 | 用途 | 省略時 |
|---|---|---|
| `--out` | パッケージ | 記述と同じフォルダの `<N>.nvpkg` |
| `--manifest` | 資産の一覧 | 記述と同じフォルダの `<N>.manifest.json` |
| `--logical` | 資産を参照する論理パス | `world/<N>.nvvat` |
| `--entry` | パッケージ内の名前 | `<N>.nvvat` |
| `--variant` | 同じ論理パスの資産を区別する名前 | `default` |
| `--threads` | スレッド数。整数 1〜64。1 なら直列 | CPU の並列数から自動で決定 |

種別は `world`、形式は `nvvat.v0`、エントリの種類は `Vat0` に固定です。`--input` や取り込み設定の引数は併用できません。

## 座標と時刻

記述の座標がそのままメッシュの物体座標になります。上は +Y、長さは m、速さは m/s、時間は秒です。
領域の最小の角から X、Y、Z の正の向きに、立方体の升目を `cells` の `[nx, ny, nz]` 個ずつ並べます。
升目の幅は `h = width_meters ÷ nx`、領域の高さは `h × ny`、奥行きは `h × nz` です。上の例では h は 0.0625 m、領域は幅 2 m、高さ 1.5 m、奥行き 1.5 m です。

源が初めて粒を出すのは、放出開始時刻から計算を 1 歩進めたときです。助走 `warmup_seconds` が 0 ならコマ 0 は必ず空です。

- コマ数は `duration_seconds × fps` を四捨五入した整数で、空のコマを含めて 1〜65536 です。上の例は毎秒 30 コマで計 30 コマです。
- 0 から数えてコマ `i` の計算時刻は `warmup_seconds + i ÷ fps`、再生時刻は `i ÷ fps` です。源の開始と終了は助走を含め、計算の始まりから数えます。

## 記述の欄

表の `.` はオブジェクトの中の欄を示します。数はすべて有限とし、整数には小数点や指数を使いません。
「3 成分」は数の配列 `[x, y, z]` です。範囲の「〜」は両端を含みます。表にない欄や同じ欄の重複はエラーです。

| 欄 | 型と範囲 | 省略時 |
|---|---|---|
| `format` | 文字列 `"norves.fluid_liquid"` | 必須 |
| `version` | 整数 `1` | 必須 |
| `name` | 半角英数字と `_`、`-` だけの文字列。1〜64 文字 | 必須 |
| `seed` | 粒の位置をずらす乱数の種。整数 0〜4294967295 | `0` |
| `domain` | 計算する領域のオブジェクト | 必須 |
| `domain.min_meters` | 領域の最小の角。3 成分 | `[0,0,0]` |
| `domain.width_meters` | X 方向の幅。0 より大きい数。h は正で、領域の最大の角は各成分が有限 | 必須 |
| `domain.cells` | 各軸の升目の数。整数 4〜1024 の配列 `[nx, ny, nz]`。積は 134217728 以下 | 必須 |
| `domain.gravity_mps2` | 重力加速度（m/s²）。3 成分 | `[0,-9.81,0]` |
| `domain.boundaries` | 領域の 6 面の境界条件をまとめたオブジェクト | `{}` |
| `domain.boundaries` 内の `min_x`、`max_x`、`min_y`、`max_y`、`min_z`、`max_z` | 各面に `"wall"`（壁）か `"open"`（開いた境） | 各面とも `"wall"` |
| `time` | 助走と再生時間のオブジェクト | 必須 |
| `time.warmup_seconds` | 助走。0 以上の数 | `0` |
| `time.duration_seconds` | 再生する長さ。0 より大きい数。コマ数の範囲も満たすこと | 必須 |
| `time.fps` | 毎秒のコマ数。整数または `[分子, 分母]`。各整数は 1〜4294967295 | `30` |
| `sources` | 源のオブジェクトを 1 個以上含む配列 | 必須 |
| `obstacles` | 固定した遮る物を表すオブジェクトの配列 | `[]` |
| `material` | `"opaque"`（不透明）、`"translucent"`（半透明）、`"refraction"`（屈折） | `"refraction"` |

壁は粒を通しません。開いた境の外は圧力 0 の空気で、外へ出た粒は消えます。例えば上だけ開けるには `domain` に `"boundaries": {"max_y": "open"}` を加えます。

### 源と遮る物

表の各欄は `sources` か `obstacles` の配列要素に書きます。対象の形や放出方法で使わない欄は書けません。

| 欄 | 型と範囲 | 省略時 |
|---|---|---|
| `shape` | `"box"`（箱）、`"sphere"`（球）。遮る物には `"capsule"`（カプセル）も使えます | 必須 |
| `center_meters` | 箱と球の中心。3 成分 | 必須 |
| `half_extents_meters` | 箱の各辺の長さの半分。各成分が 0 より大きい 3 成分 | 必須 |
| `radius_meters` | 球とカプセルの半径。0 より大きい数 | 必須 |
| `start_meters`、`end_meters` | カプセルの軸の始点と終点。各 3 成分 | 両方必須 |
| `direction` | 源が粒を出す向き。箱では遮る物も含めて箱の +Z 軸。長さが 0 でない 3 成分 | `speed_mps` が正なら必須。ほかは箱が `[0,0,1]`、源の球が `[0,-1,0]` |
| `up` | 箱の +Y 軸の目安。長さが 0 でなく、`direction` と平行でない 3 成分 | `[0,1,0]` |
| `mode` | 源だけ。`"once"`（一度だけ満たす）か `"continuous"`（繰り返し満たす） | `"continuous"` |
| `speed_mps` | 源から出す速さ。0 以上の数 | `0` |
| `start_seconds` | 源が放出を始める時刻。0 以上の数 | `0` |
| `end_seconds` | `"continuous"` の源だけ。`start_seconds` 以上の数 | 計算の終わりまで |

`"continuous"` では計算の各歩の開始時刻が `start_seconds` 以上、`end_seconds` 未満の間だけ粒を補います。両方が同じ時刻なら粒を出しません。

### 箱の向きと辺の長さ

`half_extents_meters` は箱自身の X、Y、Z 軸に沿って中心から各面までの距離を並べます。
箱の +Z は `direction`、+Y は `up` から +Z に平行な成分を除いた向き、+X は +Y と +Z の外積の向きです。
源も遮る物も同じ決まりです。下向きに出すときは、既定の `up` が `direction` と逆向きで平行になるので、`up` も指定します。

最初の例の箱に次の欄を加えると、同じ `[0.25, 0.6, 0.4]` でも辺の向きが変わります。

| 使い方 | 源に加える欄 | 箱の +X、+Y、+Z が向く方向 | 幅・高さ・奥行き（m） |
|---|---|---|---|
| 置くだけ | なし | +X、+Y、+Z | 0.5、1.2、0.8 |
| 下向きに出す | `"speed_mps": 1, "direction": [0,-1,0], "up": [0,0,1]` | +X、+Z、−Y | 0.5、0.8、1.2 |
| 横向きに出す | `"speed_mps": 1, "direction": [1,0,0]` | −Z、+Y、+X | 0.8、1.2、0.5 |

### 粒の計算・表面・出力

`solver`、`surface`、`mesh`、`limits` は省略できるオブジェクトです。省くと `{}` と同じです。
升目 1 個あたりの粒の目標数を `P = particles_per_cell_axis³` とします。既定では P は 8 です。

| 欄 | 型と範囲 | 省略時 |
|---|---|---|
| `solver.particles_per_cell_axis` | 升目の 1 辺あたりの粒の数。整数 1〜4 | `2` |
| `solver.min_particles_per_cell` | 升目ごとの下限。整数 0〜P。0 なら `3P ÷ 8` を切り上げ | `0`（自動） |
| `solver.max_particles_per_cell` | 升目ごとの上限。整数 0 または P〜4294967295。0 なら `2P` | `0`（自動） |
| `solver.max_particles` | 粒の総数の上限。整数 1〜4294967295 | `8388608` |
| `solver.cfl` | 1 歩で粒が進む升目の数の上限。0 より大きく 5 以下の数 | `1` |
| `solver.max_step_seconds` | 計算の 1 歩の上限。0 より大きい数 | 1/60 秒 |
| `solver.min_step_seconds` | 刻みの下限。0 より大きく `max_step_seconds` 以下の数 | `0.00001` |
| `solver.pressure_tolerance` | 圧力の計算で許す相対残差。0 より大きく 1 未満の数 | `0.000001` |
| `solver.pressure_max_iterations` | 圧力の計算の反復上限。整数 1〜4294967295 | `400` |
| `surface.samples_per_cell` | 表面を求めるときの升目の 1 辺あたりの分割数。整数 1〜4 | `2` |
| `surface.kernel_radius_cells` | 周りの粒を平均する半径（h の倍数）。0.5 より大きく 4 以下の数 | `1.5` |
| `surface.particle_radius_cells` | 平均位置から表面までの半径（h の倍数）。0 より大きく 2 以下、かつ `kernel_radius_cells` 未満の数 | `0.43` |
| `surface.smoothing_iterations` | 表面を滑らかにする回数。整数 0〜32 | `2` |
| `mesh.max_triangles` | 1 コマの三角形の上限。整数 4〜16777216 | `50000` |
| `limits.max_output_bytes` | nvvat 全体のバイト数の上限。整数 1〜9007199254740991 | `2147483648`（2 GiB） |

升目ごとの上限を超えた分の粒は消えます。下限まで補うのは液体の内側で、各軸の両隣の粒数が平均で P 以上のときだけです。
壁と遮る物は P 個と数えます。空気や開いた境に面する升目には足しません。

この表の既定値は、升目ごとの粒数の上下限を自動で決める 2 欄を除き、すべて仮の値です。

## 升目の細かさと出力の大きさを決める

- まず粗い升目で短い時間を焼きます。領域の大きさを保って 3 軸の升目の数を各 2 倍にすると、升目の総数は 8 倍になり、計算時間も必要なメモリも増えます。
- 遮る物は最も薄い所でも厚みを `2h` 以上にしてください。これより薄いと位置や向きによって穴が開いたり、物が消えたりします。厚くできなければ升目を細かくします。
- 表面だけを細かくするには `samples_per_cell` を増やします。標本の間隔は `h ÷ samples_per_cell` です。しぶきが遠くまで飛ぶと、粒を囲む格子が広がります。メモリが足りないときは分割数を下げます。
- `max_triangles` を超えるコマだけを簡略化します。つながりを保ったまま上限に収まらないときは、小さなかけらから消えます。しぶきを残したいときは `source_triangles` を見て上限を上げます。

1 コマの本体は `16 × 頂点数 + 12 × 三角形数` バイトです。16 の倍数に切り上げて表の 80 バイトを足すと、そのコマの `bytes` になります。空なら 80 バイトです。
`limits.max_output_bytes` はヘッダ 128 バイトと全コマの `bytes` の合計に適用します。パッケージの管理情報や計算用メモリは含みません。
出力が大きすぎるときは `duration_seconds` を短くするか、`mesh.max_triangles` を下げます。

## 標準出力と警告

標準出力にはコマごとに 1 行、最後に列全体の集計が出ます。

```text
FLUID_LIQUID_FRAME index=<番号> seconds=<計算の時刻> particles=<粒> vertices=<頂点> triangles=<三角形> source_triangles=<簡略化の前> bytes=<このコマが nvvat に足す長さ>
MESH_SEQUENCE_COOKED frames=… empty=… max_vertices=… max_triangles=… velocity=1 scale=1 bytes=<nvvat 全体>
```

`index` は 0 からのコマ番号、`seconds` は助走を含む計算時刻、`particles` は粒の数です。
`vertices` と `triangles` は書き出す頂点数と三角形数で、`source_triangles` は簡略化する前の三角形数です。

`frames` は総コマ数、`empty` はそのうち空のコマ数です。`max_vertices` と `max_triangles` は各コマで実際に書き出した数の最大値です。
`velocity=1` は頂点に速度があること、`scale=1` は長さの倍率が 1 であることを示します。

| 標準エラー出力の警告 | 見直す箇所 |
|---|---|
| 圧力の計算が収束しなかったコマ数 | `pressure_max_iterations` を増やします。 |
| 総数の上限で足せなかった粒の数 | メモリに余裕があれば `max_particles` を増やします。 |
| 簡略化したコマ数と最大誤差（m） | 細部が必要なら `mesh.max_triangles` を増やします。 |
| 空のコマの番号、領域と重ならない源 | 源の位置と大きさ、放出時刻、助走を確認します。 |
| 薄い遮る物 | 厚みと升目の幅を比べます。 |

記述のエラーでは `sources[0].up` のように示された欄を確認します。配列の番号は 0 からです。
全コマが空の場合や、出力が上限を超える場合は焼けません。計算中のエラーはコマ番号と計算時刻を手がかりにします。
出力先は入力と分け、パッケージは一覧と同じフォルダかその下に置いてください。

## 計算と再生の限界

同じ記述から焼いた nvvat はスレッド数を変えてもバイト単位で一致します。液体の密度は一定で、表面張力と粘りは計算しません。遮る物は動かせません。
表面は壁や遮る物に粒の半径ほど食い込みます。場面には計算に使った遮る物と同じ形の物を同じ位置と向きに置いてください。

[再生時](NVVATv0.md#再生時刻と描画範囲)は次のコマまで各頂点を記録した速度で動かします。コマが切り替わると三角形のつながりも変わります。
繰り返し再生では最後から先頭に切り替わるだけで、つなぎ目の形や速度は自動でそろいません。

## 段を落ちる水の例

`Assets/TerrainSpecs/GrasslandWorld/StepFall.liquid.json` は、上の源から出た水が段を落ちて開いた境から流れ出る例です。
