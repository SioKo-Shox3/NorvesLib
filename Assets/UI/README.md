# UI の描画資産

## 図形アトラス

`ui_atlas.png` は、このリポジトリの `Scripts/UI/make_ui_atlas.py` が Pillow 13.0.0 で描いた中立色の図形をまとめた画像です。透明な画素を含めて RGB は白で、アルファは図形が画素を覆う割合を表します。表示色は UI の板に指定する線形色の Tint で付けます。

Pillow のインストール後、リポジトリのルートで画像と領域表を再生成できます。

```sh
python -m pip install --user Pillow
python Scripts/UI/make_ui_atlas.py
```

`ui_atlas.json` の `image` は `Assets/` からの相対パス、`width` と `height` は画像全体の画素数です。領域表から `white` と `panel` を抜き出すと、次のようになります。

```json
{
  "version": 1,
  "image": "UI/ui_atlas.png",
  "width": 256,
  "height": 256,
  "regions": {
    "white": { "rect": [1, 1, 1, 1] },
    "panel": {
      "rect": [8, 0, 48, 48],
      "border": [16, 16, 16, 16],
      "padding": [12, 12, 12, 12]
    }
  }
}
```

- `rect` は画像の左上を原点とする `[x, y, 幅, 高さ]`（px）です。`white` は不透明な白 1 px で、線形補間しても白を保つよう周囲 1 px も同じ白で塗っています。
- `border` は 9 スライスで端に残す枠の幅、`padding` は枠の外端から内容までの余白です。どちらも `[左, 上, 右, 下]` の順で、指定のある領域にだけ含まれます。

## HUD のチャンネル

`ui_hud_policy.json` は `version` が 1 で、`channels` のキーにチャンネル名を使います。初期状態は空のオブジェクトです。たとえば、体力表示を親の左下に配置する設定は次のように書けます。

```json
{
  "version": 1,
  "channels": {
    "health": {
      "visible": true,
      "anchor": {
        "min": [0, 1],
        "max": [0, 1],
        "pivot": [0, 1],
        "offsetDp": [24, -24],
        "sizeDp": [320, 24]
      },
      "fadeInSeconds": 0.2,
      "fadeOutSeconds": 0.3
    }
  }
}
```

チャンネルの各項目は省略できます。`visible` の既定は `true`、`anchor` は指定なしです。表示・非表示への遷移時間を秒で指定する `fadeInSeconds` と `fadeOutSeconds` は、どちらも既定が 0.15 秒です。

`anchor.min` と `anchor.max` は親の矩形内の位置、`pivot` は自分の矩形内の基準点です。いずれも横・縦の順に 0〜1 の割合で指定します。`offsetDp` は位置のずれ、`sizeDp` は幅と高さです。単位の dp は画面の基準高 1080 px における 1 px に相当し、画面の倍率を掛けると描画時の px になります。

同梱の設定には地図の小窓を表示する `minimap` チャンネルがあります。小窓は既定では非表示です。ゲーム側で `SetVisible("minimap", true)` を呼ぶと表示されます。

## 文字スタイル

`ui_text_styles.json` は文字のスタイル表です。起動時に、スタイルごとに `basePx` × UI の倍率で求めたピクセルサイズで文字アトラスを焼きます。
