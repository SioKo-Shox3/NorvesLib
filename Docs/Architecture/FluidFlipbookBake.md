# 煙を連番の絵に焼いて粒で再生する

`AssetCook --generate fluid-flipbook` は、2 次元の煙の流れを計算し、各時刻の煙をコマにして 2 枚の画像に並べる。1 枚には密度と温度、もう 1 枚には次のコマまでの動きを記録する。粒の定義に付けると、粒が生まれてからの時間に合わせて連番の絵（フリップブック）を再生できる。煙の濃さや発光色は焼き直さずに調整できる。

## 記述を書いて焼く

`Assets/Particles/SmokePuff.fluid.json` は、丸い煙の塊が上がりながら薄れる例。0.08 秒の助走を入れ、計算開始から 0.24 秒で煙の発生を止める。`SmokePuff.vfx.json` ではカメラを向く粒を 1 つ出し、32 コマを 2 秒で再生する。煙の動きや濃さを調整する数値は仮の値。

必須の欄だけで始めるには、次の最小例を UTF-8 の JSON として `Assets/Particles/Smoke.fluid.json` に保存する。下辺に近い中央から煙が上がる 1 秒間を 16 コマに分け、縦横に 4 コマずつ並べる。

```json
{
  "format": "norves.fluid_flipbook", "version": 1, "name": "Smoke", "seed": 0,
  "domain": {"width_meters": 2},
  "time": {"duration_seconds": 1},
  "atlas": {"columns": 4, "rows": 4, "frame_count": 16, "frame_width": 64, "frame_height": 64},
  "sources": [{"center_meters": [1, 0.25], "radius_meters": 0.15, "density_rate": 1}],
  "buoyancy": {"temperature_mps2": 0, "density_mps2": -2},
  "vorticity": {"confinement": 0},
  "dissipation": {"density_rate": 0, "temperature_rate": 0, "velocity_rate": 0}
}
```

コマンドの書式は次のとおり。角括弧で囲んだ引数は省略できる。

```text
AssetCook --generate fluid-flipbook:<記述のパス> [--out <フォルダ>] [--threads <1〜64>]
```

リポジトリのルートで上の例を焼く。

```text
AssetCook --generate fluid-flipbook:Assets/Particles/Smoke.fluid.json
```

`--generate=fluid-flipbook:<記述のパス>` とも書ける。`--out` を省くと記述と同じフォルダに書き出す。`--threads` を省くと、その機械で同時に実行できるスレッド数を 1〜64 の範囲に収めて使う。終了コードは成功が 0、処理の失敗が 1、コマンドの使い方の誤りが 2。

## 出力を粒の定義に付ける

ファイル名の `<name>` は記述の `name` で、上の例では `Smoke` になる。

| ファイル | 内容 |
|---|---|
| `<name>_density_temperature.png` | R は密度、G は温度。どちらも線形の 0〜1 |
| `<name>_motion.png` | R は横、G は縦の移動量。右と下が正で、8 ビット値の 128 が静止 |
| `<name>.flipbook.json` | 粒の定義ファイル（`.vfx.json`）の `flipbooks` 配列に入れる 1 要素 |

1. `Smoke.flipbook.json` の中のオブジェクトを丸ごと `flipbooks` に追加する。名前（`name`）、画像のパス（`texture`、`motion_texture`）、列数と行数（`columns`、`rows`）、コマ数（`frame_count`）、毎秒のコマ数（`frames_per_second`）、開始コマ（`start_frame` は 0）、繰り返し（`loop`）、絵の種類（`content` は `DensityTemperature`）、動きの倍率（`motion_scale`）が入っている。
2. 画像の出力先が `Assets` の下なら、パスは絶対パスの中で最後に現れる `Assets` からの相対パスになる。たとえば主画像は `Particles/Smoke_density_temperature.png` になる。ほかの場所に出力するとファイル名だけが入るので、画像を `Assets` の下に置き、両方のパスを置き場所に合わせる。
3. 煙を出す `emitters` の要素を選び、`modules` 内の `SpriteRenderer` または `GpuSpriteRenderer` に `"Flipbook": "Smoke"` を加える。ここには `name` と同じ名前を書く。粒が生まれると再生が始まり、繰り返しが無効なら末尾で止まる。例の 1 秒間を通して見るには粒の寿命を 1 秒以上にする。
4. 濃さは `flipbooks` に加えた要素の `density_scale`、発光の明るさは `emission_intensity` で調整する。温度に応じて発光色を変えるには、`color_keys` に温度の位置（`position`）と色（`color`）の組を温度の低い順に並べる。

両方の画像とも左上がコマ 0 で、右端まで進むと次の行の左端に移る。コマの間は動きの絵に従って読む位置をずらし、前後の密度と温度を混ぜてから色を決める。詳しくは[絵の並びと符号化](GpuLayoutRegistry.md#絵の並びと符号化)を参照。

## 記述の欄

先頭の BOM はあってもよい。表にない欄や同じ欄の重複は誤りになる。エラーには最初に見つかった誤りの場所が `sources[0].radius_meters` のように出る。配列の番号は 0 から数える。

数値は有限の数に限る。整数には小数点や指数を使えない。`[x, y]` は数値 2 個の配列で、範囲は各成分に適用する。「〜」は両端を含む。必須欄の既定は「なし」。任意のオブジェクトの中で「必須」とした欄は、そのオブジェクトを書くときに必要になる。

### 最上位

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `format` | 文字列 | 必須 | なし | `norves.fluid_flipbook` | — | 記述の形式 |
| `version` | 整数 | 必須 | なし | 1 | — | 記述形式のバージョン |
| `name` | 文字列 | 必須 | なし | 半角英数字と `_`、`-` の 1〜63 文字 | — | 出力名と粒から参照する名前 |
| `seed` | 整数 | 必須 | なし | 0〜4294967295 | — | ゆらぎと乱れの模様を決める種 |
| `domain` | オブジェクト | 必須 | なし | 下表 | — | 計算する範囲と四辺の扱い |
| `time` | オブジェクト | 必須 | なし | 下表 | — | 再生時間と計算の刻み |
| `atlas` | オブジェクト | 必須 | なし | 下表 | — | コマの配置と大きさ |
| `sources` | オブジェクトの配列 | 必須 | なし | 1〜64 | 個 | 煙の発生源 |
| `buoyancy` | オブジェクト | 必須 | なし | 下表 | — | 温度と密度による上下の力 |
| `vorticity` | オブジェクト | 必須 | なし | 下表 | — | 渦の強調 |
| `turbulence` | オブジェクト | 任意 | 無効 | 下表 | — | 流れに加える乱れ |
| `dissipation` | オブジェクト | 必須 | なし | 下表 | — | 密度、温度、速度の減衰 |
| `pressure` | オブジェクト | 任意 | 各欄の既定 | 下表 | — | 圧力計算の精度と回数 |
| `loop` | オブジェクト | 任意 | 無効 | 下表 | — | 繰り返し再生 |
| `output` | オブジェクト | 任意 | 各欄の既定 | 下表 | — | 画像の値の範囲と縁の処理 |

### 計算範囲 `domain`

左下を原点として右が X の正、上が Y の正。長さはメートルで指定する。升目が正方形になるように、高さは `width_meters × frame_height ÷ frame_width` で決まる。`open` の辺からは煙が外に流れ、`wall` の辺は流れを遮る。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `width_meters` | 数値 | 必須 | なし | 0 より大きく 10000 以下 | m | 計算範囲の幅 |
| `left` | 文字列 | 任意 | `open` | `open`、`wall` | — | 左辺 |
| `right` | 文字列 | 任意 | `open` | `open`、`wall` | — | 右辺 |
| `bottom` | 文字列 | 任意 | `open` | `open`、`wall` | — | 下辺 |
| `top` | 文字列 | 任意 | `open` | `open`、`wall` | — | 上辺 |

### 時刻 `time`

計算を始めた時刻が 0 秒。助走の間は煙を計算するだけで、助走の終わりがコマ 0 の基準時刻になる。コマ数を `N = frame_count` とすると、コマの間隔は `Δt = duration_seconds ÷ N`、毎秒のコマ数は `N ÷ duration_seconds`（上限 240）。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `duration_seconds` | 数値 | 必須 | なし | 0 より大きく 600 以下 | 秒 | 1 回の再生時間 |
| `warmup_seconds` | 数値 | 任意 | 0 | 0〜600 | 秒 | 助走の長さ |
| `max_step_seconds` | 数値 | 任意 | 1/60（仮の値） | 0 より大きく 1 以下 | 秒 | 1 回の計算で進める時間の上限 |
| `cfl` | 数値 | 任意 | 1（仮の値） | 0 より大きく 4 以下 | 升 | 流れの速さから時間刻みを決めるときの移動距離 |

### コマの配置 `atlas`

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `columns` | 整数 | 必須 | なし | 1〜64 | 列 | 横に並べるコマ数 |
| `rows` | 整数 | 必須 | なし | 1〜64 | 行 | 縦に並べるコマ数 |
| `frame_count` | 整数 | 必須 | なし | 1〜`columns × rows` | コマ | 先頭から使うコマ数 |
| `frame_width` | 整数 | 必須 | なし | 4〜2048 | 画素 | 1 コマの幅 |
| `frame_height` | 整数 | 必須 | なし | 4〜2048 | 画素 | 1 コマの高さ |
| `cells_per_pixel` | 整数 | 任意 | 2（仮の値） | 1〜8 | 升/画素 | 1 画素の一辺を何升に分けて計算するか |

画像全体の幅 `frame_width × columns` と高さ `frame_height × rows` は各 8192 画素以下にする。計算に使う格子の幅 `frame_width × cells_per_pixel` と高さ `frame_height × cells_per_pixel` は各 4096 升以下にする。

コマの幅と高さにはそれぞれ 2 の累乗を勧める。複数のコマが並ぶ方向では、コマの画素数を 2 で割り切れる回数だけ縮小段を使える。奇数だと元の大きさの画像しか使えず、遠くでちらつきやすい。1 コマの間の移動が大きいと動きの補間が崩れる。同じ再生時間でコマ数を増やすと、移動を記録する間隔が短くなる。

### 発生源 `sources[]`

発生源は円形で、半径を大きくすると煙の出る範囲が広がる。時刻は助走も含めて計算の始まりから数える。少なくとも 1 つの発生源で、発生期間と計算期間が正の長さで重なる必要がある。終了と開始が同時では足りない。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `center_meters` | [x, y] | 必須 | なし | 有限 | m | 円の中心 |
| `radius_meters` | 数値 | 必須 | なし | 0 より大きい | m | 円の半径 |
| `edge_softness` | 数値 | 任意 | 0.5（仮の値） | 0〜1 | 割合 | 半径のうち、縁に向かって発生を弱める幅 |
| `start_seconds` | 数値 | 任意 | 0 | 0 以上 | 秒 | 発生を始める時刻 |
| `end_seconds` | 数値 | 任意 | 計算終了まで | `start_seconds` 以上 | 秒 | 発生を止める時刻 |
| `density_rate` | 数値 | 必須 | なし | 0 以上 | 1/s | 毎秒加える密度 |
| `temperature_rate` | 数値 | 任意 | 0 | 0 以上 | 1/s | 周囲との温度差に毎秒加える量 |
| `velocity_mps` | [x, y] | 任意 | [0, 0] | 有限 | m/s | 源の中の流れが近づく目標速度 |
| `velocity_rate` | 数値 | 任意 | 0 | 0 以上 | 1/s | 目標速度に近づける速さ。0 なら速度を変えない |
| `noise` | オブジェクト | 任意 | 無効 | 下表 | — | 加える密度と温度のゆらぎ |

### 発生量のゆらぎ `sources[].noise`

`noise` と `turbulence` では、計算範囲の長辺を 100 万で割った長さが `scale_meters` の下限になる。計算上 0 に丸まっても正の値が必要になる。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `amount` | 数値 | 必須 | なし | 0〜1 | 割合 | 密度と温度のゆらぎの大きさ |
| `scale_meters` | 数値 | 必須 | なし | 長辺の 100 万分の 1 以上 | m | ゆらぎの模様の格子幅 |
| `rate` | 数値 | 必須 | なし | 0〜1000 | 1/s | 模様の変化率。0 なら模様は固定 |

### 浮力 `buoyancy`

上向きの加速度は `温度差 × temperature_mps2 − 密度 × density_mps2`。最小例では `density_mps2` が負なので、密度が高いほど強く上昇する。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `temperature_mps2` | 数値 | 必須 | なし | 有限 | m/s² | 温度差 1 あたりの上向き加速度 |
| `density_mps2` | 数値 | 必須 | なし | 有限 | m/s² | 密度 1 あたりの下向き加速度 |

### 渦の強調 `vorticity`

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `confinement` | 数値 | 必須 | なし | 0 以上 | 無次元 | 大きいほど流れの渦を強め、煙の巻き込みを目立たせる。0 で無効 |

### 流れの乱れ `turbulence`

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `strength_mps2` | 数値 | 必須 | なし | 0 以上 | m/s² | 流れを乱す加速度。大きいほど煙が揺れる |
| `scale_meters` | 数値 | 必須 | なし | 長辺の 100 万分の 1 以上 | m | 乱れの格子幅。小さいほど模様が細かい |
| `rate` | 数値 | 必須 | なし | 0〜1000 | 1/s | 乱れの模様の変化率 |

### 煙の消え方 `dissipation`

各値は時間とともに指数関数的に減る。係数が大きいほど早く減り、0 なら減衰しない。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `density_rate` | 数値 | 必須 | なし | 0 以上 | 1/s | 煙が薄くなる速さ |
| `temperature_rate` | 数値 | 必須 | なし | 0 以上 | 1/s | 温度が周囲に近づく速さ |
| `velocity_rate` | 数値 | 必須 | なし | 0 以上 | 1/s | 流れが弱まる速さ |

### 圧力 `pressure`

圧力で流れを補正し、煙が局所的に膨らんだり縮んだりするのを抑える。許容値を小さくすると、補正に必要な回数が増えることがある。上限までに許容値に収まらなければ計算は失敗する。

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `tolerance` | 数値 | 任意 | 0.0001（仮の値） | 0 より大きく 0.1 以下 | 無次元 | 1 刻みで許す体積変化率 |
| `max_iterations` | 整数 | 任意 | 4000（仮の値） | 1〜100000 | 回 | 1 刻みで圧力を補正する回数の上限 |

### 繰り返し `loop`

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `enabled` | 真偽値 | 任意 | `false` | `true`、`false` | — | 末尾から先頭に戻って再生する |
| `blend_frames` | 整数 | 有効時は必須 | 無効時は 0 | 有効時は 2〜`frame_count`（`frame_count` が 1 なら 1）、無効時は 0 | コマ | 末尾の続きと先頭を混ぜる長さ |

繰り返さない場合は `warmup_seconds + (N − 1) × Δt` 秒まで計算する。1 コマだけなら正の長さの助走が必要になる。最後のコマの動きは静止とする。

繰り返す場合は `end_seconds` を省いて煙が出続けるようにし、助走を設けて煙が広がってから記録する。`B = blend_frames` とすると、計算は `warmup_seconds + (N + B) × Δt` 秒まで続く。助走後の `i × Δt` 秒の状態を `S[i]` とし、`S[0]` から `S[N+B]` までを使って N コマを作る。

```text
0 ≤ i < B    w = i ÷ B
             out[i] = (1 − w) × S[N+i] + w × S[i]
B ≤ i < N    out[i] = S[i]
```

再生は末尾の続きにあたる `S[N]` で始まり、助走直後の煙の割合が少しずつ増える。2 回分の煙の違いは、先頭から `B` 回のコマの切り替わりに分かれて現れる。動きは両方の移動量を「混ぜる割合 × 密度」で重み付けして平均する。重みの合計が 0 なら混ぜる割合だけを使う。

`B` が 1 だと、先頭のコマが `S[N]` に置き換わるだけで、煙の飛びは先頭と次のコマの間に移る。このため、2 コマ以上の繰り返しでは 1 を指定できない。`B` が 2 や 3 でも切り替わりが目に付くことがある。`blend_frames` の目安は `N` の 4 分の 1 以上（仮の値）。値を増やすと継ぎ目が目立ちにくくなる一方で、2 つの煙が重なって見える時間が延びる。

### 画像への書き出し `output`

| 欄 | 型 | 必須か | 既定 | 範囲 | 単位 | 意味 |
|---|---|---|---|---|---|---|
| `density_max` | 数値 | 任意 | 0 | 0 以上 | 密度 | 画像の 1 に対応する密度。0 は自動 |
| `temperature_max` | 数値 | 任意 | 0 | 0 以上 | 温度差 | 画像の 1 に対応する温度差。0 は自動 |
| `motion_scale` | [x, y] | 任意 | [0, 0] | 0〜4 | 倍 | 横はコマの幅、縦は高さに対する移動量の倍率。0 の軸は自動 |
| `edge_fade` | 数値 | 任意 | 0 | 0〜0.5 | 割合 | コマの短辺に対して縁をぼかす幅。0 で無効 |

煙がコマの縁で切れて見えるときは `edge_fade` を指定する。縁に向かって密度だけを滑らかに 0 にする。密度と温度の上限を自動にすると、コマを混ぜて縁をぼかした後の全コマの最大値をそれぞれ使う。指定した上限を超える値は 1 にそろえる。温度差がなければ G は 0 になる。密度がどこにもなければ焼き付けに失敗するので、源の位置、発生期間、`density_rate` を確認する。

動きは画素の中心から次のコマまで流れに乗って進む距離を横と縦に分けて記録する。画像では下が正なので計算時と縦の符号が逆になる。倍率を自動にすると、煙が見える画素の最大移動量を収める倍率を軸ごとに選ぶ。下限は 1/1024 で、4 を超えると失敗する。

## 資産の一覧から焼く

一覧（asset-set の spec v2）の `generators` に生成コマンドを書き、`assets` に PNG 2 枚を登録する。どちらも値を線形のまま読むため、形式には `nvtex.v0.rg8.linear` を使う。次の例を `Smoke.assets.json` としてリポジトリのルートに保存する。

```json
{
  "version": 2,
  "name": "Smoke",
  "package_root": "Cooked/Particles",
  "default_variant": "default",
  "generators": [
    {
      "name": "bake_smoke",
      "command": ["AssetCook.exe", "--generate", "fluid-flipbook:Assets/Particles/Smoke.fluid.json"],
      "inputs": ["Assets/Particles/Smoke.fluid.json"],
      "outputs": [
        "Assets/Particles/Smoke_density_temperature.png",
        "Assets/Particles/Smoke_motion.png",
        "Assets/Particles/Smoke.flipbook.json"
      ],
      "cwd": "."
    }
  ],
  "assets": [
    {
      "kind": "texture",
      "logical_path": "Particles/Smoke_density_temperature.png",
      "source_path": "Assets/Particles/Smoke_density_temperature.png",
      "format": "nvtex.v0.rg8.linear",
      "package_name": "Smoke_density_temperature.nvpkg",
      "entry_name": "Smoke_density_temperature.nvtex"
    },
    {
      "kind": "texture",
      "logical_path": "Particles/Smoke_motion.png",
      "source_path": "Assets/Particles/Smoke_motion.png",
      "format": "nvtex.v0.rg8.linear",
      "package_name": "Smoke_motion.nvpkg",
      "entry_name": "Smoke_motion.nvtex"
    }
  ]
}
```

`AssetCook.exe` にパスが通った状態で、リポジトリのルートから実行する。`--run-generators` を付けると、画像をパッケージにまとめる前に必要な生成処理が走る。省くと既存の画像を使う。

```text
AssetCook --asset-set Smoke.assets.json --source-root . --runtime-root build/SmokeRuntime --run-generators
```

`inputs`、`outputs`、`source_path` は `--source-root` からの相対パス。コマンド内の引数は作業フォルダ（`cwd`）からの相対パスで、この例の `"."` は同じルートを指す。`logical_path` は粒の定義から読む画像のパスに合わせる。[生成コマンドの記述](TextureAssetSetSpec.md#spec-v2-の-generators)と[実行条件](ManagedTextureAssetSetCli.md)も参照。

## 再現できる範囲と制限

同じ機械で同じビルドと記述を使うと、スレッド数を変えても出力のバイト列は一致する。画像のパスが JSON に入るため、出力先もそろえる。[決定論の方針](Determinism.md)の Level 0 と同じく、別の機械や別のビルドでの一致は保証しない。

計算は 2 次元で、煙は画面に向いた板として見せる。計算範囲の中に流れを遮る物は置けない。煙を描く粒は影を落とさない。
