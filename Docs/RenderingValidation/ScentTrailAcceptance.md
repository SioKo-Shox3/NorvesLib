# 匂いの帯の受け入れ

四足が嗅いでいる間だけ、足元から目的地へ向かう痕跡を地面沿いの帯で示す。暗い背景では帯を明るく、明るい背景では帯を暗くして、背景の輝度に対して ±ΔL の差を付ける。色味は低彩度に抑え、目的地へ流れる破線で進む向きを示す。高さの窓は痕跡からの高低差で決まり、壁の高い所には帯を描かない。

`Ext.AI.ScentTrail` は `PostTonemap` 段の Vignette の後、FXAA の前に入る。パストレーシングではこのパスを使わない。嗅いでいないフレームではパスが無効になり、帯の描画コストと出力はともに 0 になる。

## 描画値

| 項目 | 値 |
| --- | --- |
| 背景からの目標輝度差 ΔL | 0.10（表示用の線形輝度） |
| 帯の全幅 | 1.0 m |
| 描く高さの窓 | 痕跡の高さから −0.3〜+1.5 m |
| 描く長さの窓 | 四足が嗅いだ位置から痕跡に沿って後ろ 5 m、前 40 m |
| 線分数の上限 | 64 本 |
| 破線の流れの速さ | 目的地に向かって 1.2 m/s |

これらは仮の値で、GR100 の指標で調整する。

## スモークの起動とログ

`build\Game\<Configuration>\Game.exe` をリポジトリのルートから起動する。

| 引数 | 動作 |
| --- | --- |
| `--ai-scent-smoke` | ランチャーを飛ばして嗅覚の場面へ入る。他のスモークや `--scene` 系の指定とは併用できない。 |
| `--ai-scent-capture=<PNG の絶対パス>` | 嗅ぎを保持している途中の決まった時刻に 1 枚保存する。`--ai-scent-smoke` が必要。 |
| `--ai-scent-fog=<密度>` | 場面の間だけ高さフォグの密度を変更する。正の有限値を指定する。`--ai-scent-smoke` が必要。 |

`Game.log` のカテゴリは `AIScentSmoke`。撮影を指定すると、帯と参照の 2 点を PNG の画素座標で報告する。帯の点は、撮影要求時の表示線分上で、撮れたフレームのゲーム時刻に破線の塗りが最大になる区間の中央に取る。参照の点は、そこから線分の横に帯の全幅の 2 倍離れた、同じ高さの地面上に取る。

```text
AI_SMOKE mode=scent stage=ready trail_points=<n> fog=<密度 or default>
AI_SMOKE mode=scent stage=sniff_start time=<秒>
AI_SMOKE mode=scent stage=capture path=<png> band=<x>,<y> reference=<x>,<y> size=<幅>x<高さ> band_s=<m> game_time=<秒> dash=<0〜1>
AI_SMOKE mode=scent result=pass time=<秒> segments_max=<n> window_shift=<m> cleared=1 draws=<n>
AI_SMOKE mode=scent result=fail reason=<理由の英語のキー>
```

合格には、嗅いでいる間に `GetActiveScentDisplay` が真になって 2 本以上の線分を返し、四足の移動に合わせて窓の先頭が 1 m 以上動き、嗅ぎ終わりのクールダウン後に偽へ戻ることが必要になる。開発構成（Debug・RelWithDebInfo）では、嗅ぎ始めてから帯のパスが全画面描画を積んだ回数を記録する。回数が増えなければ `not_drawn` で失敗し、合格なら `draws=<n>` に回数を出力する。Release では描画回数の記録も判定も行わない。撮影時に表示の弧長が 3 m に満たないか、帯の点に対応する線分が見つからなければ `capture_window`、破線の塗りの中央でマスクが 0.999 に届かなければ `capture_dash` で失敗する。Game は結果を 1 行出し、合格なら終了コード 0、失敗なら 1 で終了する。

## 晴れと濃霧を比べる

リポジトリのルートで次のいずれかを実行する。1 行目はログで合否を確認する。2 行目は同じ視点・保持時刻で晴れと濃霧を順に撮る。

```powershell
.\Scripts\Test-AIScent.ps1
.\Scripts\Test-AIScent.ps1 -Configuration Debug -CaptureDir .\captures\scent -FogDensity 0.10 -TimeoutSeconds 120
```

`-Configuration` はログを出す `Debug`（既定）または `RelWithDebInfo`。待ち時間の上限は 1 回につき既定 120 秒。晴れは場面の既定値を使い、濃霧だけ密度を指定する。濃霧の既定値 0.10 m⁻¹ は、高さフォグの基準高度での既定密度 0.01 m⁻¹ の 10 倍に当たる。各回とも `--window-background` を使い、終了後に作業ディレクトリの `Game.log` を読む。

撮影先には `clear.png` と `fog.png`、対応する `clear.Game.log` と `fog.Game.log`、集計した `metrics.json` が残る。各画像では `band` と `reference` のそれぞれを中心とする 5×5 画素を読む。各画素の sRGB を線形 RGB に戻し、Rec.709 の輝度 `0.2126 R + 0.7152 G + 0.0722 B` を 25 画素で平均する。

| JSON の項目 | 読み方 |
| --- | --- |
| `configuration`、`failures` | ビルド構成と失敗理由の配列。成功時の配列は空。 |
| `views[].view`、`views[].scene_ready` | 条件名は `clear` と `fog`。その回の撮影行があれば `true`。 |
| `views[].band_luminance`、`views[].reference_luminance` | 撮れたフレームで破線の塗りが最大になる区間の中央（表示線分上）と、そこから横に全幅の 2 倍離れた参照点での平均線形輝度。 |
| `views[].delta_luminance` | 2 点の平均輝度の差の絶対値 ΔL。 |
| `scent.delta_clear`、`scent.delta_fog`、`scent.fog_to_clear_ratio` | 晴れの ΔL、濃霧の ΔL、濃霧の ΔL ÷ 晴れの ΔL。 |

比が 1 なら、測った位置での帯と周囲の明暗差は同じ。1 より小さいほど濃霧で明暗差が弱まっている。比の合格閾値は未設定。晴れの ΔL が 0 なら比は定義できないため `null` とし、失敗理由を記録する。スクリプトは各回の合格行と正常終了を確認し、撮影指定時は両条件で差と比を算出できれば 0、失敗時は理由を表示して 1 を返す。

## 人がゲームで確かめる箇所

- `--ai-scent-smoke` の場面で、嗅いだ直後に四足の足元から前方へ帯が現れ、破線が進行方向へ流れる。
- 地面の起伏に沿って帯が続き、高い壁面や、手前の物に隠れた地面の帯が透けて見えない。
- 四足が嗅ぎ終わると帯が消える。
- 同じ場面に `--ai-scent-fog=0.10` を加えても、足元から延びる帯を周囲の地面と見分けられる。

GPU の数値を読み戻す試験は設けていない。PNG の数値は指定した 2 点の比較に使い、帯全体の見え方、動き、遮蔽、消えるタイミングは人がゲームで確かめる。
