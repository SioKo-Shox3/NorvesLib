# カットシーンの動画書き出しと色の規約

`Scripts/EncodeCutsceneVideo.ps1` はカットシーンを EXR 連番に書き出し、表示用の色に変換して
AV1 で符号化する。再生側が受け取るのは、表示変換を済ませた SDR 映像を収めた NVVID v0 である。

## 工程とファイルの置き場

`<Shot>` は拡張子を除いたカットシーンの ID、`<OutDir>` は連番と動画の出力先を表す。
台本に渡す相対パスはリポジトリのルートを基準にする。

| 工程 | 道具と入力 | 出力 |
|---|---|---|
| 書き出し | `Game.exe` が `Assets/Cutscenes/<Shot>.cutscene.json` のタイムラインに従って描画する。 | `<OutDir>/<Shot>_frame000000.exr` から始まる連番。番号は 0 始まりで最低 6 桁。 |
| 表示変換 | `ExrToDisplay.exe` が番号順に EXR を読み、`Assets/ColorManagement/Aces20SdrRec709.lut3d` を使う。 | 標準出力に `rgb48le` を書く。台本がバイト列のまま ffmpeg の標準入力に渡す。 |
| 符号化 | 外部の `ffmpeg.exe` が RGB を YUV に変換し、`libsvtav1` で符号化する。 | `<OutDir>/<Shot>.ivf`（映像のみ）と再利用の条件を記した `<OutDir>/<Shot>.ivf.json`。 |
| cook | `AssetCook.exe --kind video` が IVF から AV1 の各フレームを取り出し、ヘッダと索引を付ける。 | `-Manifest` で指定したファイルと同じディレクトリに `<Logical>.nvpkg` を作り、manifest を更新する。 |

既定のパッケージは `build/CookedAssets/Video/<Shot>.nvpkg`。
中のエントリ名は論理パスの末尾に `.nvvid` を付けたもの（既定は `<Shot>.nvvid`）で、
型は `Vid0`、形式は `nvvid.v0.av1.yuv420p10`、バリアントは `default`。
音声を指定した場合は別の音声資産（NVAUD）の論理パスと映像からの時間差をヘッダに記録する。
音声のデータは動画に含めない。

## 符号化と再生の色の規約

**BT.709 を使うのは原色と変換行列で、伝達関数には区分的 sRGB を使う。**
この組み合わせと色差の位置はエンジンの規約であり、コンテナのタグから推定しない。
`Tools/AssetCook/VideoCooker.cpp` は `Library/Core/Public/Asset/CookedVideoFormat.h` の
`CookedVideoFormatV0` の定数をヘッダに書く。cook で映像の色を変換する処理はない。

| 項目 | ffmpeg への指定 | NVVID v0 の値 |
|---|---|---|
| 原色 | `-color_primaries bt709` | `ColorPrimaries = 1` |
| 伝達関数 | `-color_trc iec61966-2-1`（区分的 sRGB） | `TransferCharacteristics = 13` |
| RGB と YUV の変換行列 | `out_color_matrix=bt709`、`-colorspace bt709` | `MatrixCoefficients = 1` |
| 値域 | `in_range=full:out_range=limited`、`-color_range tv` | `ColorRange = 0`（limited） |
| 色差の間引きとビット深度 | `-pix_fmt yuv420p10le`（4:2:0、各成分 10 bit） | `ChromaFormat = 1`、`BitDepth = 10` |
| 色差の位置 | `-chroma_sample_location left`、`out_h_chr_pos=0:out_v_chr_pos=128` | 位置を記録する欄はない。`left` に固定する。 |

再生側は AV1 の復号後、次の順で表示用の線形 RGB に戻す。

1. 4:2:0 の色差を各画素に補間する。`left` では輝度 2×2 画素の左列と同じ水平位置、上下 2 行の中間に色差の標本がある。
2. 10 bit の limited レンジを展開し、BT.709 の逆行列で YUV（Y′CbCr）を RGB（R′G′B′）に戻す。この段階の RGB はまだ sRGB の符号値である。
3. 各成分の符号値を `c` として、`c ≤ 0.04045` なら `c / 12.92`、それ以外は `((c + 0.055) / 1.055)^2.4` で線形に戻す。

BT.709 の伝達関数で線形に戻すと階調が変わる。ここで得た RGB にはカメラの露出と ACES の表示変換がすでに反映されているため、再生時にもう一度掛けない。

## EXR の画素と表示変換

PT（パストレーシング）とラスタ描画はどちらも、カメラの露出（`PreExposure`）を掛けた線形 Rec.709 の
`SceneColor` を使う。`WriteSequenceExrFrame` は RGB を各成分 32 ビット浮動小数点で保存する。
露出で割って放射輝度に戻す処理はない。

`ExrToDisplay` の `--exposure` は LUT を適用する前に掛ける追加の倍率である。
EXR にカメラの露出が反映されているので既定は `1.0` で、台本もこの引数を省く。
`ApplyAcesOutputLut` が ACES 2.0 SDR の変換表（LUT）で表示用の線形 RGB を求め、
`EncodeSrgb` が各成分を 0～1 に収めて区分的 sRGB に変換する。
各成分に 65535 を掛けて整数に丸め、R、G、B の順に各 16 ビットのリトルエンディアンで出力する。

連番に使う `SceneColor` はブルームを掛ける前の画像である。ラスタの被写界深度は有効なら残る。
その後のブルーム、グレーディング（露出補正や Look LUT を含む）、ビネット、色収差やレンズの汚れなどの
レンズ効果、ディザ、FXAA、画面のフェード、レターボックスは EXR に入らず、動画にも反映されない。
台本の `-FilmGrain` は符号化時に指定する粒状感で、カメラの粒状感の設定とは独立している。

## 描画方式の選び方

| 方式 | 画面に入るものと試料の集め方 |
|---|---|
| `raster` | ラスタ専用の草（`GrassPass`）、遠景の雨（`RainCurtainPass`）、半透明の合成が必要なときに使う。時刻と画素内の位置をずらして描いた `SceneColor` を平均する。 |
| `pt` | 光線を追跡して画素ごとに指定数の試料を蓄積する。ラスタ専用の描画パスは通らない。静的な場面など、光線の追跡対象で構成できる映像に向く。 |

`RenderingCoordinator.cpp` の `BuildFrameSnapshot` は通常のメッシュに加え、
不透明描画の条件を満たすスキンメッシュも光線の追跡対象に含める。重ね描き用のスキンや不透明度が 1 未満のスキンは除く。
MegaGeometry もレイトレーシングが有効で選択されたものは PT の対象になる。

## ラスタで 1 枚を作るまで

タイムラインの `ticksPerSecond` は 48000、`frameRate`（以下 `fps`）は 48000 を割り切る正の整数とする。
1 フレームは `48000 / fps` tick で、出力枚数は正の `duration` をこの値で割って切り上げる。
フレーム番号 `f` の時刻は `t = f / fps` 秒である。

### 刻みとシャッター

`RasterAccumulationPlan` は 1 枚の試料数を `K`、シャッターを開く秒数を `S = a/b` として、
1 フレームの描画回数 `N` と 1 回の刻みを次のように決める。

```text
N = 2 × K / (fps × S) = (2 × K × b) / (fps × a)
--fixed-frame-dt=1/(fps × N)
```

`0 < S ≤ 1/fps` で、`N` が整数になり、`fps × N` が 10 億以下になる組み合わせを使う。
既定の `S = 1/(2 × fps)` なら `N = 4 × K` になる。

シャッターを開く区間はフレームの時刻 `t` で終わる過去側の `[t − S, t]` である。
最後の `2 × K` 刻みを K 等分し、それぞれの中央で撮る。刻みを 1 から数えると、
`N − 2 × K + 1` から `N − 1` まで 2 刻みごとに撮影し、直後の刻みで受け取る。
撮影しない刻みも再生と描画を進める。タイムラインの時刻は最も近い整数 tick に丸める。

たとえば 30 fps、`-Samples 4`、`-Shutter 1/60` なら `N = 16`、`--fixed-frame-dt=1/480` となる。
9、11、13、15 刻み目で撮り、16 刻み目で最後の画像を受け取る。

先頭フレームの負の時刻は 0 にそろえる。カット直後のフレームでは最初の試料から
タイムラインの時刻を `t` に固定し、前のカットの画像を混ぜない。
画素内のずれ（ジッタ）はその間も変える。各フレームで Halton 列の 1～K 番を使い、
横は底 2、縦は底 3 の値からそれぞれ 0.5 を引いた量だけ画素単位で投影をずらす。
`RasterFrameAccumulator` は線形 RGBA の各成分を倍精度で合計し、K 枚がそろったときだけ平均を単精度で返す。

### 準備と助走

`CutsceneRasterSequence` は読み込みとカメラの切り替えを合わせて実時間で 10 分まで待つ。
準備が終わると出力範囲の先頭の 1 フレーム前（先頭が 0 なら時刻 0）に移動する。
タイムラインをそこに保ったまま World とカメラを 2 秒分（`2 × fps × N` 回）進めてから撮影に入る。

書き出し中は動きぼけの後処理と TAA を切り、描画倍率を 1 にする。前面とバックグラウンドの
フレームレート上限を外し、フォーカスを失っても一時停止しない。これらの変更は設定ファイルに保存しない。
窓の最小化などで描画が省略された場合や、次の描画で撮影結果を受け取れない場合は失敗で終わる。
要求番号、描画番号、寸法が違う画像も平均に含めず、その場で止める。

## プレビューと再開

Windows で `libsvtav1` を含む外部の `ffmpeg.exe` を PATH に置くか、`-FfmpegPath` で指定する。
ffmpeg は配布物に含めない。台本は描画前に実行ファイルとエンコーダの有無を調べ、見つからなければ停止する。
`<Configuration>` に対応する実行ファイルを次の場所から使う。

```text
build/Game/<Configuration>/Game.exe
build/Tools/ExrToDisplay/<Configuration>/ExrToDisplay.exe
build/Tools/AssetCook/<Configuration>/AssetCook.exe
```

次の例はリポジトリのルートからプレビューを作り、IVF までで止める。

```powershell
.\Scripts\EncodeCutsceneVideo.ps1 -Shot showcase_basic -Preview -SkipCook
```

`-Preview` は指定を省いた引数だけを「台本の引数」表のプレビュー値に変える。出力先と論理パスも別々に既定値が切り替わる。
`-SkipCook` を外せばプレビューでもパッケージを作る。

### 中断後に同じ引数で実行したとき

Ctrl+C で中断すると台本は実行中の子プロセスを終了させる。終了コードは中断が 130、失敗が 1、成功が 0。
再開時は出力先に残ったファイルを工程ごとに調べる。

Game は起動ごとに、最初の EXR を保存する直前に描画条件の記録（manifest）を一度だけ書く。
一時ファイルに書き終えてから `<Shot>_manifest_frames<開始>-<終了>.txt` という名前で公開する。
記録に失敗した場合は EXR を保存せずに終了する。すべての画像が保存済みで再生だけ行う場合は、
manifest を書き換えない。

manifest の範囲はその起動で描画する予定の範囲で、両端の番号を含む。番号は最低 6 桁で表す。
台本はショット、描画方式、寸法、時刻、試料数などを照合する。条件が違う場合、
重なる範囲の `cut_frames` が食い違う場合、記録の範囲外に EXR がある場合は処理を断る。
シャッターの秒数は文字列で比べるので、同じ長さでも分数の表記が違うと一致しない。

台本は空でない EXR の番号から保存済みのフレームを判断する。0 バイトの EXR は欠番として扱う。
空でない EXR は破損していても撮り直さない。

| 方式 | 再開時の処理 |
|---|---|
| PT | 連続する欠番を `-ChunkFrames` 枚以下に分けて撮影する。再開時にこの枚数を変えても保存済みの EXR は使える。 |
| ラスタ | 欠番を含むカットの先頭（境界の記録がなければ 0）から、そのカット内の最後の欠番まで再生し直す。撮影して保存するのは欠番だけ。 |

ラスタでは保存済みのフレームも同じ刻みで画素の位置をずらして描くため、再生だけでも描画の時間がかかる。
カットより前の World の状態は復元しない。雨や粒子など World の時刻で動くものは、
保存済みのフレームと再開後に撮影したフレームの間で動きがつながらないことがある。
気になる場合は、そのカットの EXR をすべて削除して同じ引数で実行すると、カット全体を撮り直せる。

台本は Game 本体、タイムライン、素材の内容をハッシュで照合しない。これらを変えたときは別の `-OutDir` を使う。

連番がそろうと台本は IVF の形式、寸法、枚数、表示時刻を調べる。
次のすべてが `<Shot>.ivf.json` の記録と一致する場合に限り、完成済みの IVF を再利用する。

- 描画条件、表示変換と符号化の引数、ffmpeg の版
- 各 EXR のハッシュ（フレーム番号順）、LUT、ExrToDisplay、ffmpeg、IVF 自体の各ハッシュ

再利用できない場合は全フレームを変換し直し、一時ファイルの検査後に IVF と記録を置き換える。
`-SkipCook` がなければ IVF を再利用した場合も AssetCook を呼ぶ。

Game は保存のたびに `<OutDir>/<Shot>_frames.txt` にフレーム番号と試料数を追記する。
台本は各工程の所要時間、保存と再生の枚数、ファイルの容量、終了コードを `<Shot>-summary.jsonl` に追記する。
`rendered_frames` は今回の実行で `_frames.txt` に追記した行数を表す。
`replayed_frames` は撮影せずに再生したフレーム数で、範囲内の EXR がすべてそろったことを確認してから加算する。
保存先は `<OutDir>` と `.harness/runs/<日付>-cutscene-video/`（日付は `yyyyMMdd`）の 2 か所で、
各ツールのログは後者に置く。

## 台本の引数

| 引数 | 既定値 | 意味と制約 |
|---|---|---|
| `-Shot` | 必須 | 登録済みのカットシーン ID。半角英数字、`_`、`-` を使える。 |
| `-Renderer` | `raster` | `raster` または `pt`。 |
| `-Configuration` | `RelWithDebInfo` | `Debug` も指定できる。 |
| `-Preview` | オフ | 幅、高さ、試料数、出力先、論理パスの既定値を切り替える。 |
| `-Width`、`-Height` | 1920、1080 | 幅 64～7680、高さ 64～4320。ともに偶数。プレビューは 640、360。 |
| `-Samples` | 16 | ラスタの K。1～256。プレビューは 4。 |
| `-Spp` | 1024 | PT の 1 画素あたりの総試料数。1～65536 で `-SamplesPerFrame` の倍数。プレビューは 16。 |
| `-SamplesPerFrame` | 64 | PT の 1 描画あたりの試料数。1～1024。プレビューは 8。 |
| `-Seed` | 0 | PT の試料列を選ぶ番号。0～255。 |
| `-Shutter` | `1/(2 × fps)` 秒 | ラスタは正の整数か分数。PT は 0 以上の整数、小数か分数。 |
| `-ChunkFrames` | 24 | PT で 1 回の起動につき描く枚数の上限。1～2147483647。 |
| `-OutDir` | `build/CutsceneVideo/<Shot>` | プレビューは `build/CutsceneVideo/<Shot>-preview`。 |
| `-FfmpegPath` | PATH から検索 | `ffmpeg.exe` のパス。 |
| `-Crf` | 18 | 符号化の品質指定。0～63。 |
| `-Preset` | 6 | SVT-AV1 のプリセット。0～13。 |
| `-FilmGrain` | 8 | 粒状感の強さ。0～50。`film-grain-denoise=0`。 |
| `-Logical` | `Video/<Shot>` | 映像の論理パス。プレビューは `Video/<Shot>-preview`。 |
| `-Manifest` | `build/CookedAssets/manifest.json` | cook の登録先。ローカルドライブ上の ASCII パス。動画 1 本の上限は 1048576 フレーム。 |
| `-AudioLogical` | 音声なし | 音声の論理パス。128 文字以内。映像・音声ともに `/` 区切りの ASCII 相対パスを使う。 |
| `-AudioOffsetUs` | 0 | マイクロ秒単位で前後 1 時間以内。正なら音声を遅らせ、負なら先頭を飛ばす。0 以外は `-AudioLogical` が必要。 |
| `-SkipCook` | オフ | パッケージ作成と manifest の更新を省く。AssetCook は不要。 |

## Game の起動引数

`--cutscene-export` は開発ビルドで使う。従来の `--render-cutscene` や `--capture-sequence` などの撮影指定とは併用できない。
下表の既定値は Game を直接起動するときの値で、台本は描画方式や試料数を明示して渡す。

| 引数 | 用途と条件 |
|---|---|
| `--cutscene-export=<id>` | 必須。登録された場面名かカットシーン ID。出力名には ID を使う。 |
| `--cutscene-export-out=<dir>` | 必須。相対パスなら Game のコンテンツのルートから解決する。台本は絶対パスを渡す。 |
| `--cutscene-export-frames=<first>-<last>` | 0 始まりで両端を含む。省略時は全フレーム。 |
| `--cutscene-export-renderer=<mode>` | `pt`（既定）または `raster`。 |
| `--cutscene-export-existing=<mode>` | ラスタ専用。`overwrite`（既定）は上書きする。`keep` は空でない EXR を残し、そのフレームは再生だけ行う。台本は `keep` を指定する。PT では `--cutscene-export-frames` で欠番を指定する。 |
| `--cutscene-export-width=<w>`、`--cutscene-export-height=<h>` | 幅と高さは対で指定し、`--window-size=<w>x<h>` も同じ寸法にする。省略時は描画結果の寸法を使う。 |
| `--window-background` | 台本は窓を前面に出さずに起動する。 |
| `--render-thread=st` | 両方式で必須。単一スレッドで描画する。 |
| `--fixed-frame-dt=<秒>` | 必須。ラスタは `1/(fps × N)`、PT は `1/fps`。計算した分数を渡す。 |
| `--renderer=raster`、`--frames-in-flight=1` | ラスタでは `--renderer` を省略できる。`--frames-in-flight=1` は必須。 |
| `--cutscene-export-samples=<K>`、`--cutscene-export-shutter=<秒>` | ラスタ専用。既定は 16 枚と `1/(2 × fps)` 秒。 |
| `--no-gpu-timing`、`--taa-geometry-lod-scale=1` | 台本はラスタで GPU 計測を切り、ジッタ時の形状の LOD 判定倍率を 1 にする。 |
| `--renderer=path-tracing`、`--path-tracing-frame-duration=<秒>` | PT で両方必須。フレームの長さは `1/fps`。 |
| `--cutscene-export-spp=<数>`、`--path-tracing-samples-per-frame=<数>` | PT の総試料数と 1 描画あたりの試料数。既定は 64 と 1。 |
| `--path-tracing-sample-batch=<番号>`、`--path-tracing-shutter=<秒>` | PT の試料列とシャッター。既定は 0 と 1/48 秒。 |
| `--path-tracing-aperture=<値>`、`--path-tracing-focus-distance=<m>` | PT の絞り値は正、ピント距離は 0 以上。省略時はカメラの値を使う。 |

## ExrToDisplay の引数

引数名と値を空白で区切る。`--exposure` 以外は必須で、進捗とエラーは標準エラーに出す。

| 引数 | 台本が渡す値 |
|---|---|
| `--input-dir`、`--name` | `<OutDir>` と `<Shot>`。 |
| `--first`、`--count` | 開始番号 0 と全フレーム数。 |
| `--width`、`--height` | EXR の幅と高さ。欠番や寸法違いがあれば変換を止める。 |
| `--lut` | `Assets/ColorManagement/Aces20SdrRec709.lut3d`。 |
| `--exposure` | 省略。直接指定する場合は正の有限値。 |
