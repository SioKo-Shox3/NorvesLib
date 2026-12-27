<!-- 入力グリフの出所、再生成方法、入力割当からの参照方法を説明する。 -->
# 入力プロンプトのグリフ

`input_glyphs.png` は、キーボード、マウス、汎用ゲームパッドの入力を表す透明背景の RGBA アトラスです。このリポジトリの [生成スクリプト](../../../Scripts/UI/make_input_glyphs.py) が Pillow 13.0.0 で自作の図形と刻印を描き、4 倍の解像度から縮小しています。生成 AI、プラットフォーム公式のボタン画像、商標の記号は使用していません。

## 刻印と図形

英字と数字には [Inter Regular](../../Fonts/Inter-Regular.ttf)、日本語と記号には [Noto Sans JP](../../Fonts/NotoSansJP.ttf) を使っています。どちらのフォントも刻印の太さは Regular（400）です。両フォントのライセンスは SIL Open Font License 1.1 です。[Inter のライセンス](../../Fonts/OFL-Inter.txt)・[Noto Sans JP のライセンス](../../Fonts/OFL-NotoSansJP.txt)

グリフは形、明度、刻印で区別できます。キーには明るい面と暗い下縁があり、左右の修飾キーやテンキーには補助刻印が付きます。マウスは押す領域を暗く塗り、移動とスクロールは矢印で示します。パッドの正面ボタンでは、位置名と、菱形に並ぶ四つの丸のうち塗りつぶした丸が同じ方向を指します。十字キーでは該当する腕を塗り、ショルダーとトリガーは横長と縦長の形で、スティック押し込みは円内の下向き矢印で示します。

## 再生成

リポジトリのルートで実行します。

```sh
python -m pip install Pillow==13.0.0
python Scripts/UI/make_input_glyphs.py
```

画像と JSON の既定の出力先は `Assets/UI/InputGlyphs` です。`--output-dir` で別のディレクトリを指定できます。

## 入力割当からセルを引く

`input_glyphs.json` の `version` は 1 です。`atlas` は `Assets/` からの相対パス、`width` と `height` は画像全体の画素数です。`glyphs` の各要素に `id`、`family`、`cell`、プロンプトに表示する `label` が入ります。未割当の表示には `unassigned_label` の `(未割当)` を使います。

| 入力 | family | id の規則 |
| --- | --- | --- |
| キーボード | `keyboard` | `kb.` に [KeyNames](../../../Library/Core/Public/Input/InputBindingNames.h) の名前を大文字小文字も含めてそのまま付けます（例 `kb.Space`）。 |
| マウス | `mouse` | `mouse.` にボタン名を付けます。移動は両軸とも `mouse.move`、ホイールは縦横とも `mouse.wheel` です。 |
| 汎用ゲームパッド | `gamepad_generic` | 正面の A・B・X・Y は順に `pad.south`、`pad.east`、`pad.west`、`pad.north` です。ほかは `pad.dpad_up` などの部位名を使います。スティックの両軸は左右それぞれの `*_stick`、押し込みは `*_thumb`、トリガーは `*_trigger` に対応します。 |

セルは `cell_width` × `cell_height`（64 × 64 画素）です。`cell` は画像左上を原点とする 0 始まりの `[列, 行]` で、セルの左上は `(列 × 64, 行 × 64)` 画素です。キーボード、マウス、ゲームパッドの順に 16 列で詰め、画像の高さを 2 の累乗に切り上げています。
