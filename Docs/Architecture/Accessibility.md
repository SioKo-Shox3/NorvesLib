<!-- 描画時の色覚の補正と開発時の閃光の検査について、設定、計算方法、使い方と限界を説明する。 -->
# 描画のアクセシビリティ

`AccessibilityRenderSettings` の色覚の補正は、利用者が見分けにくい色に合わせてシーンの色を変える。開発時にはフレームごとの色の変化を調べ、閃光の頻度と面積が閾値を超える箇所を探す。検査で実行時の映像は変わらない。

## 描画効果の調整

各設定の適用方法は該当する描画パスのコードを参照。

| 欄 | 範囲 | 既定 | 調整するもの |
|---|---|---|---|
| `MotionBlurScale` | 0〜1 | 1 | 動きぼけのシャッター開放時間 |
| `FilmGrainScale` | 0〜1 | 1 | フィルムグレインの強さ |
| `BloomScale` | 0〜1 | 1 | ブルームの強さ |
| `VignetteScale` | 0〜1 | 1 | ビネットの強さ |
| `FlashReduction` | 0〜1 | 0 | 閃光を抑える度合い。値が大きいほど自動露出の順応を遅くする |
| `ContrastGain` | 0.5〜2 | 1 | コントラストの倍率 |

## 色覚の補正

### 設定画面と JSON

設定画面の「アクセシビリティ」で「色覚の補正」を押すたびに、`ColorVisionMode` が表の順に切り替わり、最後の項目の次は「なし」に戻る。

| 画面の表示 | `AccessibilityColorVisionMode` | JSON の `mode` |
|---|---|---|
| なし（既定） | `None` | `"none"` |
| 赤が見分けにくい（1 型） | `Protan` | `"protan"` |
| 緑が見分けにくい（2 型） | `Deutan` | `"deutan"` |
| 青が見分けにくい（3 型） | `Tritan` | `"tritan"` |

「色覚の補正の強さ」のスライダーで `ColorVisionStrength` を 0〜1 の範囲で 0.1 刻みに調整する。0 で補正を無効にし、既定の 1 で補正をすべて適用する。モードと強さは個別に変更できる。

アクセシビリティ設定の JSON では最上位に `colorVision` を置く。既定値を指定する例を示す。

```json
{
  "colorVision": { "mode": "none", "strength": 1.0 }
}
```

省略した欄には既定値を使う。`colorVision` がオブジェクトでない場合、`mode` が表にない場合、または `strength` が数値でない場合は読み込みに失敗する。

C++ の `SanitizeAccessibilityRenderSettings` は未定義のモードを `None` に戻す。強さが有限なら 0〜1 に収め、NaN または ±∞ なら 1 に戻す。`ComputeAccessibilityColorVisionMatrix` はこの処理を済ませてから行列を作る。`MakeColorVisionCorrectionMatrix` を直接呼ぶ場合は NaN を 0 とし、それ以外は 0〜1 に収める。

### 色覚を模擬する行列 S

`MakeColorVisionSimulationMatrix` は、Machado らの重症度（severity）1.0 の係数を使う。入力は表示用の線形 Rec.709（sRGB と同じ原色）の RGB 列ベクトルで、表の各行が出力の 1 成分に対応する。利用者が調整する強さは、後述の補正量に掛ける。

| モード | 出力 | 入力 R | 入力 G | 入力 B |
|---|---|---:|---:|---:|
| Protan | R | 0.152286 | 1.052583 | -0.204868 |
| Protan | G | 0.114503 | 0.786281 | 0.099216 |
| Protan | B | -0.003882 | -0.048116 | 1.051998 |
| Deutan | R | 0.367322 | 0.860646 | -0.227968 |
| Deutan | G | 0.280085 | 0.672501 | 0.047413 |
| Deutan | B | -0.011820 | 0.042940 | 0.968881 |
| Tritan | R | 1.255528 | -0.076749 | -0.178779 |
| Tritan | G | -0.078411 | 0.930809 | 0.147602 |
| Tritan | B | 0.004733 | 0.691367 | 0.303900 |

表の係数は小数第 6 位までに丸めてあるため、行の和が 1 からわずかにずれる。各係数をその行の和で割り、和を 1 にそろえた行列を S とする。`None` のときは単位行列 I を使う。

出典は G. M. Machado、M. M. Oliveira、L. A. F. Fernandes の [A Physiologically-based Model for Simulation of Color Vision Deficiency](https://doi.org/10.1109/TVCG.2009.113)（IEEE Transactions on Visualization and Computer Graphics、15 巻 6 号、2009 年）。

### 色の差を振り分ける補正行列 M

元の色を C とすると、模擬した色は S × C で、両者の差は (I − S) × C になる。daltonize はこの差を行列 E で見分けやすい成分へ振り分け、強さ s を掛けて元の色に足す。補正後の色は M × C で求める。

```text
M = I + s × E × (I − S)
```

| モード | E の第 1 行（R） | 第 2 行（G） | 第 3 行（B） | 振り分け方 |
|---|---|---|---|---|
| Protan・Deutan | (0.0, 0.0, 0.0) | (0.7, 1.0, 0.0) | (0.7, 0.0, 1.0) | 赤の誤差を緑と青へ加える |
| Tritan | (1.0, 0.0, 0.7) | (0.0, 1.0, 0.7) | (0.0, 0.0, 0.0) | 青の誤差を赤と緑へ加える |

Protan と Deutan は Onur Fidaner、Poliang Lin、Nevran Ozguven の [Analysis of Color Blindness](https://acorn.stanford.edu/psych221/projects/2005/ofidaner/colorblindness_project.htm)（2005 年）の手順に基づく。Tritan の係数はこのエンジンで定めた。

白を表す列ベクトル W = (1, 1, 1) に対して、S の各行の和が 1 なので S × W = W となる。振り分ける差 (I − S) × W が 0 になり、どの強さでも白は白のままになる。

### 描画順と補正の範囲

`ToneMappingPass` は補正の有無と M をユニフォームバッファ（UBO）に書き込む。C++ の `GPUToneMappingParams` とシェーダーの `ToneMappingParams` は同じ配置で、全体は 256 バイト。

| 欄 | 先頭からのバイト数 | 内容 |
|---|---:|---|
| `colorVisionEnabled` | 200 | 補正が有効なら 1.0、無効なら 0.0 |
| `colorVisionRow0` | 208 | M の第 1 行 |
| `colorVisionRow1` | 224 | M の第 2 行 |
| `colorVisionRow2` | 240 | M の第 3 行 |

各行の `xyz` に係数を入れ、`w` は 0 にする。`tonemapping.frag` はトーンマップ、グレーディング、3D LUT の処理後にビネット、フィルムグレイン、ディザを順に掛ける。色覚の補正は `outColor` への出力の直前に行う。表示用の線形 RGB（Rec.709）と各行の `xyz` の内積を取り、負の成分は 0 に切り、上限は設けない。

`None` または強さ 0 では単位行列を渡し、`colorVisionEnabled` が 0.0 になる。シェーダーが補正の分岐に入らないため、ほかの設定が同じなら補正を加える前と画素単位で一致する。`bBypass` が有効な場合も入力の色をそのまま出力する。

色の少ないシーンでは効果が小さい。マーカーや操作の案内をシーン内に描く場合は色の区別に役立つが、トーンマップの後に描く UI やオーバーレイには補正が掛からない。マーカーや案内をその UI に描く場合も対象外になる。

## 開発時の閃光の検査

画面の白飛び、強い光、赤い明滅などが閾値を超えるかを調べる。この検査は WCAG 2.2 の閃光の定義を画素の塊で近似したもので、開発時の目安として使う。C++ では同じ領域の色を時系列で渡し、Python では表示用の PNG 連番を渡す。どちらも CPU で判定する。自動露出の速さを抑える描画設定 `FlashReduction` とは独立している。

### WCAG 2.2 の基準

[一般の閃光と赤の閃光の閾値の定義](https://www.w3.org/TR/WCAG22/#dfn-general-flash-and-red-flash-thresholds)と[達成基準 2.3.1 の解説](https://www.w3.org/WAI/WCAG22/Understanding/three-flashes-or-below-threshold.html)に基づく。明るくなってから暗くなる場合のように、向きが反対の変化 2 回で閃光 1 回になる。

- 一般の閃光では、各変化の相対輝度差が最大値 1.0 の 10% 以上で、暗い側の相対輝度が 0.80 未満であることを条件とする。
- 赤の閃光では、飽和した赤（線形 RGB の `R/(R+G+B) ≥ 0.8`）とそれ以外の色との間で、色度差が `Δu'v' > 0.2` となる変化を調べる。この検査の既定では `R+G+B = 0` の完全な黒だけを色がないものとして扱う。

どの 1 秒間でも一般と赤がそれぞれ 3 回以下なら基準内となる。回数が多くても、同時に光る部分の合計が画面上のどの 10 度の視野でも 25%（0.006 sr）以下なら基準内となる。10 度の視野の目安は 1024×768 画素の画面で 341×256 画素の長方形。白色雑音や一辺が視角 0.1 度未満の市松模様など、細かく明暗の釣り合った模様は除外する。

### 相対輝度と色度の計算

sRGB の各成分の符号化値 c を 0〜1 にそろえ、`SrgbEncodedToLinear` で線形の R、G、B に戻す。相対輝度 L と CIE 1976 UCS 色度図上の座標 u'、v' は次の式で求める。a と b は変化の両端のフレームを表す。

```text
linear(c) = c / 12.92                     (c ≤ 0.04045)
          = ((c + 0.055) / 1.055)^2.4     (c > 0.04045)
L = 0.2126R + 0.7152G + 0.0722B
X = 0.4124564R + 0.3575761G + 0.1804375B
Y = 0.2126729R + 0.7151522G + 0.0721750B
Z = 0.0193339R + 0.1191920G + 0.9503041B
u' = 4X / (X + 15Y + 3Z)
v' = 9Y / (X + 15Y + 3Z)
Δu'v'(a, b) = √((u'[a] − u'[b])² + (v'[a] − v'[b])²)
```

`MakeFlashFrameSample` は線形 RGB の負の値を 0 にし、`FlashFrameSample` に L（`RelativeLuminance`）、赤の割合（`RedRatio`）、u' と v'（`ChromaticityU`、`ChromaticityV`）、領域が画面全体に占める割合（`ScreenArea`、0〜1）を格納する。入力の NaN は 0 として扱う。

完全な黒（`R+G+B = 0`）では赤の割合を 0 とし、色度には D65 の白（線形 RGB がすべて 1）の座標を使う。`NeutralRgbSum` を正の値に設定すると、`R+G+B` がその値未満の色も同じ扱いになる。輝度は元の色から求めた値を保つ。

### FlashRiskSettings の既定値

| 欄 | 既定値 | 出典と用途 |
|---|---:|---|
| `FramesPerSecond` | 60 | エンジンの固定時間刻み 1/60 秒 |
| `MaxFlashesPerSecond` | 3 | WCAG 2.2 達成基準 2.3.1 の 1 秒あたりの上限 |
| `MinLuminanceChange` | 0.1 | WCAG の相対輝度差の下限（以上） |
| `MaxDarkerLuminance` | 0.8 | WCAG の暗い側の相対輝度の上限（未満） |
| `SaturatedRedRatio` | 0.8 | WCAG の飽和した赤の割合（以上） |
| `MinRedChromaticityChange` | 0.2 | WCAG の色度差の閾値（超える） |
| `MinFlashAreaOfField` | 0.25 | WCAG の視野に占める面積の閾値（超える） |
| `FieldScreenFraction` | 87296.0 / 786432.0 | WCAG の注にある (341×256) / (1024×768) |
| `NeutralRgbSum` | 0 | 色がないものとして扱う線形 RGB の合計の閾値 |
| `SimultaneousSeconds` | 0.05 秒 | Python の塊ごとの方式だけで使う、変化を同時とみなす時間。WCAG に数値の指定がないため、このエンジンで定めた |

### 1 領域の判定規則

一般と赤を別々に調べる。始まりのフレームと比べてすべての条件を初めて満たしたフレームにだけ変化を記録する。各フレームの値を調べる前に、前の向きを忘れるかどうかを判定する。C++ では配列の添字、Python ではファイル名から求めた番号を使い、差が `FramesPerSecond` 以上なら 1 秒以上たったとみなす。C++ ではフレームレートが非有限または 0 以下なら 60 を使う。

1. **一般の変化を追う。** 相対輝度の最小値と最大値の差が `MinLuminanceChange` 以上になったら、先に現れた方を始まりとする。上昇中は最高値、下降中は最低値を追い、同じ値が続けば最初のフレームを残す。そこから逆向きに `MinLuminanceChange` 以上動いたら、その山または谷を次の始まりとして向きを反転する。
   向きが決まったら、始まりと各フレームを比べる。輝度差の絶対値が `MinLuminanceChange` 以上で、暗い側の輝度が `MaxDarkerLuminance` 未満なら、規則 3 の面積も確かめる。向きが反転するか、向きを忘れるまでに記録する変化は最大 1 回とする。
   最後に向きが決まった時点（反転を含む）と最後に変化を記録した時点のうち、遅い方から 1 秒以上たったら向きを忘れる。直前のフレームの輝度を最小値と最大値の両方に設定し、今のフレームから判定を続ける。向きが決まっていない間はこの設定を繰り返さない。
2. **赤の変化を追う。** `RedRatio ≥ SaturatedRedRatio` なら飽和した赤とする。飽和した赤になる変化と、飽和した赤でなくなる変化を交互に記録する。最後に変化を記録してから 1 秒以上たったら前の向きを忘れ、初回と同じくどちらの向きでも数える。
   直前に赤の変化を記録したフレーム（初回は先頭）以降の過去のフレームのうち、今のフレームとの時間差が 1 秒未満のものをすべて始まりの候補とする。新しい順に調べ、今のフレームと候補の片方だけが飽和した赤で、色度差 `Δu'v'` が `MinRedChromaticityChange` を超え、規則 3 も満たす組があれば 1 回と数える。
3. **面積を確かめる。** 視野に占める領域の割合を `A = min(1, ScreenArea / FieldScreenFraction)` とする。一般と赤のどちらも、始まりと今のフレームのうち大きい方の A が `MinFlashAreaOfField` を超えることを条件とする。
4. **直近 1 秒の変化を数える。** 各時点 t で区間 `(t − 1 秒, t]` にある変化を数える。ちょうど 1 秒前は含めない。回数が初めて `2 × max(0, MaxFlashesPerSecond)` を超えたフレームを違反の開始とする。既定では 7 回目の変化（閃光 3.5 回）で違反になる。

一般と赤のどちらかが違反なら `FlashRiskReport::HasViolation()` が真を返す。

### C++ で同じ領域を調べる

`Rendering/FlashRiskAnalyzer.h` を読み込む。例の `frames` は同じ領域を等間隔で記録した列で、各要素に線形 RGB の平均色と画面全体に対する面積の割合を持つ。`fps` に入力のフレームレートを渡す。

```cpp
#include "Rendering/FlashRiskAnalyzer.h"
#include "Container/VariableArray.h"

using namespace NorvesLib::Core::Rendering;
FlashRiskReport AnalyzeRegion(const auto& frames, float fps)
{
    FlashRiskSettings settings;
    settings.FramesPerSecond = fps;
    NorvesLib::Core::Container::VariableArray<FlashFrameSample> samples;
    for (const auto& frame : frames)
    {
        samples.push_back(MakeFlashFrameSample(
            frame.R, frame.G, frame.B, frame.ScreenArea, settings));
    }
    return AnalyzeFlashRisk({samples.data(), samples.size()}, settings);
}
```

戻り値の `General` と `Red` にある `TransitionCount` は列全体で数えた変化の総数、`MaxTransitionsInOneSecond` は 1 秒間の最大数、`MaxFlashesPerSecond` はその半分を表す。`bViolation` が真なら `FirstViolationFrame` は先頭を 0 とした最初の違反位置で、違反がなければ −1 になる。

### Python で PNG 連番を調べる

Python 3、NumPy、Pillow を使う。同じ大きさで同じ視点の `<視点>-f<番号>.png` を 2 枚以上用意する。例えば `frames` 内の `view-f120.png`、`view-f121.png` などを調べるには、リポジトリのルートで次のように指定する。

```sh
python3 Scripts/Accessibility/check_flash_risk.py frames --pattern "view-f*.png" --fps 60 --json risk.json
python3 Scripts/Accessibility/check_flash_risk.py frames --pattern "view-f*.png" --fps 60 --whole-frame
```

| 引数 | 意味 |
|---|---|
| `inputs` | PNG ファイルまたはフォルダを 1 つ以上指定する |
| `--pattern` | フォルダ内のファイル名を絞る。既定は `*.png` |
| `--fps` | 1 秒あたりのフレーム数。正の有限値を指定する。既定は 60 |
| `--cell-px` | 正方形の塊の一辺の画素数。1 以上の整数で、既定は `max(1, 画像の幅 // 192)` |
| `--whole-frame` | 画面全体の平均色を使う。この場合は塊に分けない |
| `--json PATH` | 画面への報告に加え、結果を JSON ファイルに保存する |
| `-h`、`--help` | 使い方を表示する |

拡張子を除いた名前の末尾の数字をフレーム番号として数値順に並べる。数字の前の部分が異なる画像は混在できない。番号のない画像があれば、ファイル名順に 0 から番号を振る。PNG のアルファは合成せずに捨て、RGB を 8 ビットで読み、各画素を線形に戻してから平均する。

**塊ごとの方式（既定の `cells`）** では画像を左上から正方形に区切り、右端と下端の余りを除く。各塊の平均色から規則 1 と 2 で一般と赤の変化を別々に調べる。塊ごとに最後に変化した番号と向き、直近 1 秒の変化の回数を記録する。

同時に変化したとみなす範囲は、今のフレームを含む直近の `max(1, floor(SimultaneousSeconds × FramesPerSecond + 0.5))` 枚とする。今の番号と最後に変化した番号の差がこの枚数未満の塊だけを面積に含める。既定の 0.05 秒では 60 fps なら直近 3 枚、24 fps なら今の 1 枚が対象になる。

10 度の視野に相当する長方形を格子上で動かし、位置ごとに次の 2 通りで変化を数える。長方形の縦横の塊数は各方向の塊数に `√FieldScreenFraction` を掛けて四捨五入し、最小 1、最大はその方向の塊数とする。面積の閾値は視野内の塊の数に `MinFlashAreaOfField`（既定で 25%）を掛けた値で、ちょうど閾値に等しい変化は数えない。

- **（ア）広い側の向きが変わった回数。** 同時に変化した塊を最後の変化の向きで二つに分け、面積を比べる。一般では明るくなる側と暗くなる側、赤では飽和した赤になる側とそうでなくなる側を比べる。同じ広さなら明るくなる側、赤では飽和した赤になる側を選ぶ。
  広い側の面積が閾値を超え、前に数えた向きと逆なら 1 回と数え、その向きと番号を記録する。初回と、最後に数えてから 1 秒以上たった後はどちらの向きでも数える。新しい変化がなくても古い変化が対象から外れると広い側が入れ替わるため、毎フレーム調べる。規則 4 と同じく直近 1 秒の回数を合計する。
- **（イ）同じ塊が繰り返し変化した回数。** 同時に変化した塊のうち、直近 1 秒の区間 `(t − 1 秒, t]` に k 回以上変化した塊の面積を、向きにかかわらず合計する。合計が閾値を超える最大の k をそのフレームの回数とする。該当する k がなければ 0 回とする。

視野の位置ごとに（ア）と（イ）を別々に数え、どちらかが規則 4 の上限を超えれば違反となる。一般と赤のそれぞれについて、すべての位置と両方の数え方を比べ、最も早い違反のフレームと 1 秒間の変化の最大数を報告する。

**画面全体の方式（`--whole-frame`）** では、全画素の平均色を `ScreenArea = 1` の 1 領域として扱い、C++ と同じ順で規則 1〜4 を適用する。画面の一部だけが光る場合、全体で平均すると変化が小さくなり、検出できないことがある。

### JSON の読み方と終了コード

| JSON の欄 | 内容 |
|---|---|
| `mode`、`cell_px` | `cells` と塊の一辺の画素数、または `whole-frame` と `null` |
| `fps`、`frame_count` | フレームレートと読み込んだ枚数 |
| `first_frame`、`last_frame`、`missing_frames` | 最初と最後のフレーム番号、欠番の総数 |
| `settings` | 判定に使った `FlashRiskSettings` の全項目 |
| `General`、`Red` | 一般と赤の判定結果 |
| `HasViolation` | どちらかが違反なら `true` |

`General` と `Red` はそれぞれ次の欄を持つ。

| 欄 | 方式 | 内容 |
|---|---|---|
| `Violation` | 共通 | 違反の有無 |
| `FirstViolationFrame` | 共通 | 最初の違反のフレーム番号。違反がなければ −1 |
| `MaxTransitionsInOneSecond` | 共通 | 面積の条件を満たした変化の 1 秒間の最大数 |
| `MaxFlashesPerSecond` | 共通 | `MaxTransitionsInOneSecond` の半分 |
| `TransitionCount` | 画面全体 | 列全体で数えた変化の総数 |

終了コードは違反なしで `0`、違反ありで `1`、引数や入出力の誤りで `2` となる。

### 検査の限界

- 番号が飛ぶと Python は欠番を警告し、番号の差を使って経過時間を数える。抜けたフレームの間に起きた閃光は検出できない。
- Python が読むのは表示用に sRGB で符号化した PNG だけである。[R8 の EXR 連番](../RenderingValidation/R8Acceptance.md)は表示変換を施して PNG にしてから、元のフレームレート（`--fps 24`）で調べる。HDR 表示の絶対輝度（cd/m²）に基づく基準は扱わない。
- 10 度の視野は画面に占める割合で近似する。画面の実寸や見る距離は考慮せず、視角 0.1 度未満の模様を個別に識別して除外する処理もない。
- C++ は検査する領域が 1 つの視野に収まるとみなす。
- 1 秒より短い間に同じ向きへ 2 段階で進む変化は、最初に条件を満たしたフレームの 1 回だけを数える。
- Python の塊ごとの方式は、隣り合う領域でも変化の時点が既定の 0.05 秒より長くずれると面積を足し合わせない。
- 光る場所が移り続け、明るくなる面積と暗くなる面積が釣り合い、どの塊も 1 秒に 6 回を超えて変化しない動きは、既定の設定では違反として検出できない。
- ほぼ黒の領域では、8 ビットの RGB 値が 1 段階だけ上下しても赤の閃光と数えることがある。
- 閃光の閾値は WCAG の定義に基づく。検査結果だけで作品の演出を採用するかどうかは決まらない。
