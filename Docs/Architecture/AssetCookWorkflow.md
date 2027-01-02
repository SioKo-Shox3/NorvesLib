# AssetCook Workflow

This workflow separates an asset-set spec from the runtime manifest consumed by the engine.

## Asset-Set Spec

`Assets/AssetSets/Rendering3DTestSilverTextures.json` describes the cook input set. It is source-controlled and contains:

- `version`: spec schema version, currently `1`.
- `name`: human-readable asset-set name.
- `package_root`: relative runtime package directory, currently `Cooked/Silver`.
- `default_variant`: variant used when a texture entry omits `variant`, currently `default`.
- `textures`: source images plus cook metadata for each texture package.

`Scripts/CookTextureAssetSet.ps1` は `SpecPath`、`RuntimeRoot`、`ManifestPath` を絶対パスまたはリポジトリ相対パスとして解決し、リポジトリを `--source-root` に指定する。spec内の `source_path` は絶対パスまたはsource rootからの相対パス。`package_root`、`package_name`、`logical_path`、`entry_name` は空でなく、絶対パス・ドライブ相対パス・UNC・`..` を含まない相対パスにし、native側で `/` に正規化して検証する。

`logical_path` と `entry_name` にはGame向けの `Assets/...` 表記も使える。native側が先頭の `Assets/` を除くため、例えば `Assets/Textures/Silver/silver_albedo.png` はruntime manifestでは `Textures/Silver/silver_albedo.png` になる。

## 煙を連番の絵に焼く

`AssetCook --generate fluid-flipbook:<記述のパス>` で、煙の密度と温度を記録した画像、動きの画像、粒の再生設定を作る。[煙を連番の絵に焼いて粒で再生する](FluidFlipbookBake.md)に、記述の書き方、粒の定義に付ける手順、spec v2 の `generators` から焼く例を示す。

## Runtime Manifest

包みは `AssetCook --asset-set` を1回呼び出す。specの検証、増分判定、全entryを含むmanifestの書き出しはnative側が行う。

The final manifest defaults to:

```text
<RuntimeRoot>/manifest.json
```

`-ManifestPath` を指定するときは、その親を `RuntimeRoot` と一致させる。native CLIを直接呼ぶ場合も `--manifest` にはruntime root直下の絶対パスを渡す。

未所有の既存runtime rootは拒否する。新しいrootの初期化時には、その親に管理情報の `.norves-assetcook` が作られる。同じ入力での再実行は `unchanged` となり、runtimeのbytesと更新時刻を変えない。包みはnativeの標準出力を転送しないため、結果表示は直接呼び出して確認する。復旧が必要な場合は `AssetCook --recover --runtime-root <root>` を実行し、その親workspaceにある保留中の処理を復旧する。

## 一括 cook のレポート

spec v2 の `--asset-set` は実行ごとに、資産の状態・統計・予算・異常を `<RuntimeRoot>.reports/<実行識別子>/cook_report.json` と `cook_report.md` に記録する。`cooked` と `skipped` のどちらでも、nvmesh v0/v1、骨格 v0（nvskel v0）、骨格 v1（nvskel v1 の skinmesh）のパッケージを解析する。対象外の種別や解析できなかった行の `anomalies` は `null` になる。

`cook_report.json` は `assets` の各行の `provenance` 欄に、今回の入力に[生成元の記録](AssetProvenance.md#cook-の入力に記録を付ける)があるかどうかと、ハッシュの照合結果を書く。例えば `"provenance":{"present":true,"stale":null}` は、入力に記録があり、ハッシュを照合していないことを表す。

| 欄 | 値の意味 |
|---|---|
| `present` | 入力に記録があれば `true`、なければ `false`。既存の記録を引き継いだだけなら `false`。 |
| `stale` | 記録の `output_hash` が主ファイルのハッシュと違えば `true`、一致すれば `false`。記録がない場合や `output_hash` がなく照合していない場合は `null`。 |

`cook_report.md` にも `provenance: present=true, stale=null` のように同じ値が出る。`cooked` と `skipped` のどちらの行にも表示する。`--require-provenance` または `--strict-provenance` の条件で中止した場合は、警告のない資産も含めて全行の `status` が `not_completed` になり、各行に `provenance` が残る。

`cook_report.json` の各行には `audio` 欄がある。音声以外の行や音声を解析できなかった行では `null` になる。解析できた v0・v1 の音声では、次の 6 項目を JSON と Markdown の両方に記録する。

- `duration_s`（再生秒数）、`peak_dbfs`（ピーク）、`lufs`（統合ラウドネス）、`seam_diff_rms`（ループの継ぎ目の差分 RMS）は、`cooked` と `skipped` のどちらでもパッケージ内の音声から求める。Vorbis は PCM16 に復号して測る。測れない値やループのない音の `seam_diff_rms` は `null` になる。
- `clipped_samples`（クリップ数）と `trimmed_frames`（トリムしたフレーム数）は WAV の cook 中に数える。WAV の `skipped` 行では出力から復元できないため、両方とも `null` になる。Vorbis では常に両方とも `null` になる。各項目の測り方は [音声のログ](#音声のログ) を参照。

`anomalies` の各欄は次のとおり。件数は対象となる頂点・三角形または texel を数え、利用できない属性の欄は `null` になる。

- `invalid_normals`: 長さが 1 から外れた、または非有限の法線を持つ頂点数。
- `zero_area_triangles`: 面積が 0、または非有限の座標を含む三角形数。面積 0 の判定は、座標の差の丸めと頂点の並び順に左右されない。
- `uv_out_of_range`: UV が `[0,1]` の範囲外または非有限である頂点数。UV がないときは `null`。
- `uv_covered_texels`: UV 三角形が覆う texel 数。`uv_overlapped_texels` は 2 枚以上に覆われた texel 数で、`uv_overlap_ratio` は覆われた texel に対する重複 texel の比率（被覆が 0 のときは 0）。UV がないときは 3 欄とも `null`。texel 中心と top-left 規則でラスタ化し、`[0,1]²` の外は数えない。
- `weight_sum_off` は重みの合計と 1 の差が許容差を超える頂点と、非有限の重みを含む頂点を数える。`zero_influence` は正の重みがない頂点を数える。両者は独立に判定するため、正の重みがない頂点は両方に含まれる。影響データがないときは両方 `null`。
- `max_weight_quantization_error`: 重みを 8 bit の正規化整数に量子化して戻したときの最大絶対誤差。影響データがないときは `null`。
- `lost_weight_sum` と `lost_weight_max` は縮約で失った重みの割合を頂点ごとに求めたときの合計と最大値を示す。骨格 v0・v1 の `cooked` の行に記録する値は、spec v2 の [`settings.skin.influences`](TextureAssetSetSpec.md#spec-v2-の-assetssettings) で決まる。`"reduce"` では実際の cook で求めた値が入り、既定の `"strict"`（`Strict`）では両方とも 0 になる。予算超過で終わっても値は残る。`skipped` の行と nvmesh の行では両方とも `null`。`animation` の行ではリターゲットで頂点を読んだ場合も `anomalies` 自体が `null` になる。

`cook_report.json` の各行には `repair` 欄があり、今回の cook で静的メッシュを修復した結果を記録する。`skipped` の行、修復を指定していない行、対象外の種別では `null` になる。

`repair.input`（修復前）と `repair.output`（修復後）は同じ項目を持つ。成分と辺を数えるときは、UV が異なっても同じ位置の頂点を同一点として扱う。

| `input` と `output` の項目 | 意味 |
|---|---|
| `triangles`、`vertices` | 三角形数と頂点数 |
| `components` | 頂点を共有してつながる成分の数 |
| `boundary_edges` | 三角形が 1 枚だけ接する境界辺の数 |
| `non_manifold_edges` | 三角形が 3 枚以上接する非多様体辺の数 |

| `repair` 直下の項目 | 意味 |
|---|---|
| `rebuilt_normals` | 法線を作り直した頂点数。`unresolved_normals` も含む |
| `unresolved_normals` | 面積のある面が接しておらず、法線に `(0, 1, 0)` を使った頂点数 |
| `removed_degenerate_triangles`、`removed_duplicate_triangles` | 除去した縮退三角形と重複三角形の数 |
| `removed_triangle_area` | 除去した縮退三角形と重複三角形の合計面積 |
| `removed_components` | 除去した小さな成分の数 |
| `removed_component_triangles`、`removed_component_area` | 除去した成分に含まれる三角形の総数と合計面積 |

`cook_report.json` の各行の `simplify` 欄には今回の cook で静的メッシュを[簡略化した結果](#静的メッシュを簡略化してから焼く)を記録する。`skipped` の行、簡略化を行わなかった行、モデル以外の行では `null` になる。

| `simplify` 直下の項目 | 意味 |
|---|---|
| `input`、`output` | 簡略化の前後の値。各項目は上の `repair` の `input` と `output` の表を参照 |
| `target_triangles`、`reached_target` | 目標の三角形数と、`output.triangles` が目標以下になったかどうか |
| `error_absolute`、`error_relative` | 頂点座標と同じ単位で表した簡略化の誤差と、入力の境界ボックスの対角の長さに対する比 |
| `max_normal_angle_degrees`、`max_uv_distance` | 法線の最大変化角（度）と UV0 の最大のずれ |
| `crack` | 同じ位置の頂点を溶接して数えた境界辺が増えたかどうか |
| `milliseconds` | 簡略化とずれの計測にかかった時間（ミリ秒） |

`cook_report.json` の `collision` 欄には今回の cook で[モデルに衝突形状を当てはめた結果](#モデルから衝突形状の資産を作る)を記録する。`skipped` の行、衝突形状を作らなかった行、モデル以外の行では `null` になる。

| `collision` 直下の項目 | 意味 |
|---|---|
| `mode`、`shape_count` | 指定した形状の種類と、実際に作った形の数 |
| `shapes` | 形ごとの種類（`kind`）、[3 成分の寸法](NVCOLv0.md#座標と寸法)（`dimensions`）、凸包の頂点数（`convex_vertices`）と平面数（`convex_planes`）、関節名（`joint`、関節がなければ空文字列）を並べた配列 |
| `solid_volume`、`shape_volume`、`volume_ratio`、`hull_volume_retained`、`milliseconds` | ログ `COLLISION_FIT` と同じ体積、比率、処理時間 |

`cook_report.md` でも形状の種類、数、寸法、凸包の頂点数と平面数、体積、比率、処理時間を確認できる。骨ごとの形に付いた関節名は JSON の `shapes` で確認する。

各行の `missing_textures` には、材質が参照するテクスチャのうち、欠けているものの論理パスを重複なく辞書順に並べる。照合対象は spec に指定した texture、モデルの cook で出力する texture（埋め込み画像や外部画像から作るもの、合成した ORM を含む）、公開済みの manifest にある texture に限る。同じ論理パスが `raw` など別の種別にしかない場合も欠落として扱う。

nvmesh v0・v1 と骨格 v0・v1 のどの行でも、レポートの照合時に入力の glTF/GLB ファイル本体を 1 回読み、サイズとハッシュを計画時の値と比べる。どちらかが計画時と異なる場合や、ファイルを読めない場合は、その行だけ `null` になる。予算超過で終わったときも同じ照合を行う。外部の `.bin` や `.import.json` だけの変化はこの照合の対象にしない。

計画時と一致した行では、材質の参照を集める。nvmesh v1 と骨格 v1 ではパッケージの材質から参照を読み取る。nvmesh v0 のパッケージには参照の一部しか残らず、骨格 v0 のパッケージにはテクスチャの参照が残らない。そのため、どちらの v0 でも照合で読んだ入力の glTF から、メッシュの primitive が使う材質の baseColor・metallicRoughness・normal・occlusion・emissive を調べる。どちらの v0 でも、参照は照合で読んだ glTF/GLB 本体だけから求め、外部の `.bin` は読み直さない。そのため、cook の計画を立てた後に `.bin` だけが短くなったり、なくなったり、中身が変わったりしても、一覧は `.bin` が変わらないときと同じになる。参照を読めない場合も、その行だけ `null` になる。

nvmesh v0 では出力に使った画像を glTF の画像番号で判別し、欠落に数えない。外部画像、1 枚の ORM にまとめた AO と金属度・粗さの画像、用途ごとに名前を分けて出力した画像も含む。

nvmesh v0 の cook は発光（emissive）だけに使う埋め込み画像や外部画像からは texture を作らない。骨格 v0 ではどの画像からも texture を作らない。出力に使わなかった画像は論理パスで照合する。外部画像はモデルの論理パスのフォルダに URI をつなぎ、埋め込み画像はモデルの論理パスに `.img<画像番号>.png` または `.img<画像番号>.jpg` を付ける。一致する texture がなければ欠落として並ぶ。

予算超過で終わっても、処理済みの `cooked` と `skipped` の行には照合結果が残る。初回で manifest がなければ今回の出力計画だけで照合する。欠落がなければ `[]`、対象外の種別や解析・照合ができなかった行は `null` になる。既存の manifest を読み取れない場合や解析できない場合は全行の `missing_textures` が `null` になる。

外部画像の source ファイル自体がない場合は依存関係の収集で cook が失敗し、その画像は `missing_textures` に報告されない。

法線の長さと重みの合計の許容差はそれぞれ `1e-3`、UV ラスタは `1024×1024`、重みの量子化は 8 bit。これらは要件の設計案における**仮の値**である。異常の検出は警告として扱い、終了コードを変えない。予算超過時の終了コード `2` とは別である。

## 音声の cook

AssetCook は WAV と Ogg Vorbis を [NVAUD](NVAUDv1.md) に格納する。単体の cook では `--kind audio` とともに、入力と出力先に合わせて次の組を指定する。

| `--format` | `--entry-type` | 用途 |
| --- | --- | --- |
| `nvaud.v0.pcm16` | `Aud0` | 44.1 または 48 kHz のモノラル・ステレオの PCM16 をそのまま収める。ループは記録しない。 |
| `nvaud.v1.pcm16` | `Aud1` | ビット数やサンプルレートを変換する場合や、WAV のループを残す場合に使う。 |
| `nvaud.v1.vorbis` | `Aud1` | Ogg Vorbis を再エンコードせずに収める。 |

単体の cook では、未対応の形式は `audio_unsupported_format`、形式とエントリ種別の不一致は `audio_entry_type_mismatch` で拒否する。

asset-set の spec v2 では `kind` に `audio` を指定し、`format` に上表の形式名を書く。`source_path` の拡張子が `.ogg`（大文字と小文字を区別しない）なら、`format` を省略すると `nvaud.v1.vorbis` になる。`entry_type` を省略すると `nvaud.v1.` で始まる形式には `Aud1`、それ以外には `Aud0` を使う。明示する場合も表の組に合わせる。

入力ファイルの隣に `<入力名>.wav.import.json` または `<入力名>.ogg.import.json` を置き、[audio 節](ImportSettings.md#audio-節) に設定を書く。単体の cook では `--import-settings <file>` で別のファイルを選び、`--require-sidecar` で設定ファイルを必須にできる。`--no-sidecar` は設定を読まず、ほかの 2 引数とは併用できない。

### Vorbis の cook

44.1 kHz または 48 kHz のモノラルかステレオで、音声ストリームが 1 本の Ogg Vorbis を受け付ける。AssetCook は全フレームを PCM16 に復号してフレーム数を確かめ、音量などを測る。NVAUD の payload にはコメントを含む元の Ogg ファイルをそのまま書く。

次のいずれかに当たると cook に失敗し、パッケージもマニフェストも書き出さない。

| エラー名 | 原因 |
|---|---|
| `audio_vorbis_not_ogg` | 入力の先頭に `OggS` がない |
| `audio_vorbis_open_failed` | Ogg Vorbis を開けない。ページの破損や欠落、複数のストリーム、末尾の余分なバイト、未対応の符号化方式などがある |
| `audio_vorbis_channels` | 開いた音声のチャンネル数が 1 でも 2 でもない |
| `audio_vorbis_sample_rate` | 開いた音声のサンプルレートが 44100 Hz でも 48000 Hz でもない |
| `audio_vorbis_start_offset` | 音声の開始位置が 0 でない。最初の音声ページに書かれた終了位置が、そこまでの音声パケットのフレーム数と合わない |
| `audio_vorbis_page_position` | 2 ページ目以降の音声ページか最終ページに書かれた終了位置が、そこまでの音声パケットのフレーム数と合わない。最終ページでは、最後の音声パケットに収まる末尾の切り詰めだけを認める |
| `audio_vorbis_packet_invalid` | 音声パケットのブロックの種類を読み取れないか、前後のパケットと食い違う |
| `audio_vorbis_decode_failed` | 全フレームを復号できないか、復号したサンプル数が配列の上限を超える |
| `audio_vorbis_out_of_memory` | 復号または NVAUD の作成に必要なメモリを確保できない |
| `audio_size_overflow` | ヘッダを含む NVAUD のサイズが配列の上限を超える |
| `audio_self_validation_failed` | 作成した NVAUD v1 を読み直した結果が書き込んだ内容と一致しない |

#### 取り込み設定とループ

`audio` の `category` と `gain_db` は NVAUD ヘッダに記録する。`gain_db` は波形に掛けない。`meta.source` と `meta.conversion` には元のファイルと変換手順を記録できる。

波形を変更する `trim`、`normalize`、`mono_downmix: true`、正の `loop.crossfade_ms` は `audio_vorbis_waveform_settings` で拒否する。`mono_downmix` は `false`、`loop.crossfade_ms` は `0` なら指定できる。

設定ファイルを読むときに [audio 節の共通の規則](ImportSettings.md#audio-節) を先に確認する。たとえば `none` と正の `crossfade_ms` の組み合わせはこの段階で `InvalidValue` になる。

| `loop.mode` | ループの扱い |
|---|---|
| `loop` 節を省略 | Vorbis コメントの [`LOOPSTART` と `LOOPLENGTH`](NVAUDv1.md#vorbis-コメントで使うループの札) から範囲を決める。両方ともなければループしない |
| `none` | ループの札を読まず、ループしない |
| `manual` | 入力の `[start_frames, end_frames)` を使う。終了位置が総フレーム数を超えると `audio_loop_manual_range`、コメントの範囲と異なると `audio_vorbis_loop_conflict` で失敗する |
| `smpl` | Ogg には WAV の `smpl` チャンクがないため `audio_loop_smpl_missing` で失敗する |
| `auto` | Vorbis ではループを自動検出できないため `audio_vorbis_loop_auto` で失敗する |

`loop` を省いた場合と `manual` の場合はコメントを検査する。コメントヘッダを読み取れないと `audio_vorbis_comment_invalid`、ループの札に重複や値の誤りがあると `audio_vorbis_loop_comment` で失敗する。ループの設定に必要なメモリを確保できない場合は `audio_vorbis_loop_memory` になる。

#### ログとレポート

Vorbis ではクリップ数とトリムしたフレーム数を数えず、正規化もしない。`AUDIO_COOK` の `clipped_samples`、`trimmed_frames`、`normalize_gain_db` は `none` になる。asset-set の JSON と Markdown のレポートでは `clipped_samples` と `trimmed_frames` が `cooked`、`skipped` ともに `null` になる。`normalize_gain_db` はログだけにある。

### WAV の cook

FLAC・MP3 は外部ツールで WAV に変換してから `nvaud.v1.pcm16` の cook に渡し、元のファイルを `audio.meta.source` に、変換手順を `audio.meta.conversion` に記録する。

v0 は RIFF のサイズが正しく、`fmt ` が 16 バイトの整数 PCM（形式タグ `1`）であることを求める。ブロックの大きさや毎秒のバイト数が合わない場合も拒否する。v0 では波形を加工しない。`audio` に設定があれば `audio_settings_require_v1` で拒否する。

#### v1 の処理順

1. WAV を読み、`smpl` のループを検査する。
2. 入力 WAV のフレーム番号で `loop.mode` の指定を反映する。
3. 44.1 kHz と 48 kHz はそのまま使い、ほかのレートは 48 kHz に変換する。
4. `mono_downmix` が `true` ならステレオの左右を平均し、`(L + R) / 2` でモノラルにする。
5. `trim` があれば前後の無音を切り取る。ループが有効な場合と `auto` の場合は切り取らない。
6. `normalize` があれば統合ラウドネスを測り、波形の音量を補正する。
7. `auto` ならループを探す。続いて `crossfade_ms` の指定に従ってクロスフェードを掛ける。
8. 必要に応じてディザを加え、PCM16 に変換する。

#### v1 で受け付ける WAV

モノラルまたはステレオの RIFF WAVE を受け付ける。サンプルレートは 0 Hz を除くすべての値に対応する。整数 PCM（タグ `1`）は 16・24・32 bit、浮動小数点（タグ `3`）は 32・64 bit に対応する。`WAVE_FORMAT_EXTENSIBLE`（タグ `0xFFFE`）では `SubFormat` の GUID でこの 2 形式を識別する。`LIST`・`cue `・`fact` などは読み飛ばす。

RIFF のサイズ欄の値にかかわらず、入力の末尾までチャンクを調べる。宣言された末尾を過ぎても、チャンクの範囲と `fmt `・`data` の重複を確認し、`smpl` を読み取る。

次のチャンクヘッダを読むときに残りが 1〜7 バイトなら、原則としてエラーとする。RIFF のサイズが実際と異なり、かつ `fmt ` と `data` を両方とも読み終えた場合に限り、警告を出して残りを読み飛ばす。

次の場合は変換に失敗し、パッケージもマニフェストも書き出さない。

- 8 bit PCM、A-law、μ-law、Microsoft ADPCM、IMA ADPCM などの未対応形式である。
- チャンネル数が 1 でも 2 でもないか、サンプルレートが 0 Hz である。
- 変換時のフレーム位置が整数の上限を超えるか、変換後のフレーム数やフィルターの係数の総数が配列の上限を超える。
- 変換に必要なメモリを確保できない。
- `fmt ` または `data` がないか重複している。チャンクがファイルの末尾を超える。`data` が空かフレームの途中で終わる。
- `fmt ` が 16 バイト未満、ブロックの大きさが不正、EXTENSIBLE の拡張部の長さが不正、または有効ビット数が格納幅を超える。
- 読み込み時かレート変換後に単精度で表したサンプルが NaN または無限大になる。
- `smpl` のループ数や最初のループ情報が途中で切れている、または前向きループの範囲が不正。

次の場合は警告を標準エラーに 1 件ずつ出して変換を続ける。

- RIFF のサイズが実際の長さと合わない（`0` と `0xFFFFFFFF` を含む）。
- 毎秒のバイト数がサンプルレートとブロックの大きさの積に合わない。
- 最後のチャンクが奇数長で、末尾に詰める 1 バイトがない。

#### v1 のレート変換と量子化

44.1 kHz と 48 kHz ではレート変換を省く。それ以外は Kaiser 窓（β = 10.06）を使った多相 sinc フィルターで 48 kHz に変換する。入力レートを Hz で表すと、トリム前のフレーム数は `ceil(入力フレーム数 × 48000 / 入力レート)` になる。

入力が PCM16 で、レート変換もクロスフェードも行わず、モノラル化・フェード・正規化でサンプルの値が変わらなければディザを加えない。それ以外は PCM16 の最小の刻み幅を 1 LSB とし、2 つの一様乱数の差から作った三角分布のディザ（±1 LSB）を加えて丸める。値は −32768〜32767 に収める。量子化前の振幅の絶対値が 1.0 を超えた場合は、該当するサンプル数を警告する。

[AudioImporter.cpp](../../Tools/AssetCook/AudioImporter.cpp) はファイルごとに乱数のシードとストリーム番号を固定し、フィルターの積和も決まった順序で計算する。同じビルドで入力と設定が同じなら、並列数によらず同じバイト列のパッケージを出力する。

#### v1 のトリムと正規化

`trim` を指定しても、ループが有効な場合や `loop.mode` が `auto` の場合は警告を出してトリムを省く。それ以外では、いずれかのチャンネルでサンプルの絶対値が `10^(threshold_db / 20)` を超える最初と最後のフレームを探す。該当するフレームがなければ、警告を出して波形をそのまま残す。

先頭は最初の該当フレームの手前に `fade_ms` 分の余白を残し、末尾は最後の該当フレームまで残す。長さが `min_keep_ms` に満たなければ、まず末尾を延ばし、足りない分だけ先頭を前に戻す。元の長さを超えて延ばすことはない。時間は出力レートでフレーム数に換算し、四捨五入する。

実際に切った側にだけ、端の振幅がゼロになるように直線的なフェードを掛ける。先頭は余白の範囲でフェードインし、末尾は残した長さの半分を上限にフェードアウトする。どちらも最長で `fade_ms` 分とし、0 なら掛けない。

`normalize` では、`target_lufs` から統合ラウドネスの測定値を引いた値をゲインとする。そのまま補正すると true peak が `true_peak_db` を超える場合は、上限に収まるようゲインを下げ、補正後のラウドネスの見込みを警告に出す。

統合ラウドネスを測れない場合は警告を出し、増幅はしない。true peak が `true_peak_db` を超えた分だけ音量を下げる。上限以下なら音量を変えない。

`gain_db` は `category` とともに [NVAUD v1 ヘッダ](NVAUDv1.md#v1-ヘッダ) に記録し、波形には掛けない。

#### v1 のループ

最初の `smpl` チャンクの最初のループだけを使う。追加のチャンクやループがあれば警告する。前向き以外なら警告してループを無効にする。繰り返し回数が 0 以外なら警告して回数を無視し、無限に繰り返す。

WAV の終点は最後に再生するフレームを指す。終点に 1 を足して、終了位置を含まない `[開始, 終了)` に直す。終点が入力フレーム数と等しい場合は警告し、入力フレーム数を終了位置にする。開始が終点より後、開始が入力フレーム数以上、または終点が入力フレーム数を超える場合は拒否する。

WAV を検査した後、`loop` の指定に応じて範囲を決める。

| `loop.mode` | ループの扱い |
|---|---|
| `loop` 節を省略 | WAV の有効なループを使う。なければループしない |
| `none` | WAV のループを無効にする |
| `smpl` | WAV のループを使う。有効なループがなければ `audio_loop_smpl_missing` で失敗する |
| `manual` | 入力 WAV の `[start_frames, end_frames)` を使う。終了位置が入力のフレーム数を超えると `audio_loop_manual_range` で失敗する |
| `auto` | WAV のループを無効にし、波形の加工後に開始と終了を探す。候補の組が見つからなければ `audio_loop_auto_not_found` で失敗する |

レートを変えるときは `smpl` や `manual` で決まった両端にそれぞれ `48000 / 入力レート` を掛け、四捨五入して出力フレーム数を上限とする。両端が重なった場合は変換に失敗する。

`auto` では全チャンネルのサンプルの合計が負から 0 以上に変わる位置を探す。開始候補は先頭の 10 ms 後から波形全体の 3 分の 1 まで、終了候補は全体の 3 分の 2 から末尾の 10 ms 手前までの範囲で探す。

クロスフェードの長さを N フレームとする。フレーム N 以降の開始候補と終了候補をそれぞれ最大 512 個選ぶ。フレーム N より前に開始候補があれば、そのうち最後の 1 個を別に残し、開始位置をフレーム N まで後ろに移して比べる。

開始位置を決めた後、終了までに N フレーム以上残る組だけを比較する。開始と終了の前後 10 ms ずつを全チャンネルで比べ、波形が最もよく似た組を選ぶ。同点なら移動後のループが長い組を、長さも同じなら開始が早い組を優先する。

#### v1 のクロスフェード

`crossfade_ms` を出力レートでフレーム数に換算し、四捨五入した長さを N とする。N が 0 なら何もしない。ループを `[S, E)` とし、`S < N` なら警告して開始位置を N に移す。移動後も含めて `E − S < N` なら `audio_loop_crossfade_too_long` で失敗する。

末尾 `[E−N, E)` に開始直前の `[S−N, S)` を等パワーで混ぜ、末尾に書き戻す。先頭から n 番目（1〜N）の角度を `θ = nπ / (2N)` とし、末尾側に `cos(θ)`、開始直前の側に `sin(θ)` を掛けて足す。最後のサンプルには開始直前の値をそのまま使う。

クロスフェードは正規化の後に掛かる。継ぎ目付近で振幅が上がり、true peak が `true_peak_db` を超えることがある。16 bit に変換する直前に絶対値が 1.0 を超えたサンプルは、クリップ数（`clipped_samples`）に含まれる。

### 音声のログ

標準エラーの `AssetCook wrote audio package=` で始まる成功時の行には、ループがある場合だけ `loop=[開始,終了)` を付ける。

音声の cook が成功すると、標準エラーに `AUDIO_COOK` で始まる 1 行を出す。文字列は JSON の形式で引用し、値がない欄は `none` とする。再生時間、ピーク、統合ラウドネス、継ぎ目の差分 RMS はレポートと同じく、WAV では書き出した PCM16、Vorbis では復号した PCM16 から求める。

| 項目 | 内容 |
|---|---|
| `path` | 音声の論理パス |
| `duration_s` | 出力フレーム数をサンプルレートで割った再生秒数 |
| `peak_dbfs` | サンプルの絶対値の最大を dBFS で表した値。すべて 0 なら `none` |
| `lufs` | 統合ラウドネス（LUFS）。測れなければ `none` |
| `clipped_samples` | ディザを加える前に絶対値が 1.0 を超えたサンプル数。チャンネルごとに数えて合計する |
| `trimmed_frames` | 出力レートで前後から切り落としたフレーム数の合計 |
| `seam_diff_rms` | ループの末尾と先頭を各最大 64 フレームずつ再生順につなぎ、隣り合う値の差から全チャンネルで求めた二乗平均平方根。ループがなければ `none` |
| `normalize_gain_db` | 正規化で波形に掛けたゲイン（dB）。ラウドネスを測れず true peak の上限に合わせて音量を下げた場合も負の値を記録する。`normalize` を省いた場合やラウドネスを測れず音量を変えなかった場合は `none` |
| `gain_db` | v1 ヘッダのゲイン（dB）。省略時は 0、v0 は `none` |
| `category` | 分類名。未指定なら `none` |
| `loop` | 出力のフレーム番号で表す `[開始,終了)`。ループがなければ `none` |
| `sidecar` | 読み込んだ設定ファイルのパス |
| `meta_source`・`meta_conversion` | `audio.meta.source` と `audio.meta.conversion` に記録した元のファイルと変換手順 |

## Current Silver Texture Formats

The direct Rendering3DTest Silver asset set cooks these five textures from
`Assets/AssetSets/Rendering3DTestSilverTextures.json`:

| Logical path | Cook format |
| --- | --- |
| `Assets/Textures/Silver/silver_albedo.png` | `nvtex.v0.rgba8.srgb` |
| `Assets/Textures/Silver/silver_normal-ogl.png` | `nvtex.v0.rgba8.linear` |
| `Assets/Textures/Silver/silver_metallic.png` | `nvtex.v0.r8.linear` |
| `Assets/Textures/Silver/silver_roughness.png` | `nvtex.v0.r8.linear` |
| `Assets/Textures/Silver/silver_ao.png` | `nvtex.v0.r8.linear` |

`AssetCook` は cook 時の入力画像の復号に `stb_image` を使う。

## NVTEX v0.1（ブロック圧縮と R16）

`CookedTextureFormatV0`（`Library/Core/Public/Asset/CookedTextureFormat.h`）の VersionMinor 1 は、v0.0 の上位互換で PixelFormat を足した版。
ヘッダ・ミップ表のレイアウトと、ミップを全段（フルチェーン）必須とする規則は v0.0 と同じ。ローダーは v0.0 と v0.1 のどちらも読む。

テクスチャのクックで `--usage` を付けずに `--format` だけを指定すると、形式名によって NVTEX の出力バージョンが決まる。
`--asset-set` の spec で画像の `format` に指定した形式名も同じように扱う。

| NVTEX の出力バージョン | 指定できる形式名 |
| --- | --- |
| v0.0（非圧縮の 4 形式） | `nvtex.v0.rgba8.srgb`・`nvtex.v0.rgba8.linear`・`nvtex.v0.rg8.linear`・`nvtex.v0.r8.linear` |
| v0.2（BC と R16 の 5 形式） | `nvtex.v0.2.bc7.srgb`・`nvtex.v0.2.bc5.linear`・`nvtex.v0.2.bc7.linear`・`nvtex.v0.2.bc4.linear`・`nvtex.v0.2.r16.linear` |

`--usage` を指定すると、どの用途でも v0.2 で書く。

| PixelFormat | 値 | 1 ブロック | ColorSpace |
| --- | --- | --- | --- |
| R8UNorm / RG8UNorm / RGBA8UNorm | 1 / 2 / 3 | 1x1 画素（1 / 2 / 4 バイト） | RGBA8 のみ sRGB 可（v0.0 から） |
| BC1 | 4 | 4x4 画素・8 バイト | Linear / sRGB |
| BC4 | 5 | 4x4 画素・8 バイト | Linear のみ |
| BC5 | 6 | 4x4 画素・16 バイト | Linear のみ |
| BC7 | 7 | 4x4 画素・16 バイト | Linear / sRGB |
| R16UNorm | 8 | 1x1 画素・2 バイト | Linear のみ |
| RGBA16F | 9 | 1x1 画素・8 バイト | Linear のみ（v0.1 以降） |
| RG16UNorm | 10 | 1x1 画素・4 バイト | Linear のみ（v0.1 以降） |
| BC3 | 11 | 4x4 画素・16 バイト | Linear / sRGB（v0.2 以降） |
| BC6H | 12 | 4x4 画素・16 バイト | Linear のみ（v0.2 以降） |

- BC1/BC4/BC5/BC7/R16UNorm/RGBA16F/RG16UNorm は VersionMinor 1 以降で有効。v0.0 のヘッダにこれらの値があれば `UnknownPixelFormat` で拒否する。
- BC3 と BC6H は VersionMinor 2 以降でのみ有効。v0.0・v0.1 のヘッダにこれらの値があれば `UnknownPixelFormat` で拒否する。
- BC 形式のミップのデータサイズは、ブロック単位で `ceil(width / 4) * ceil(height / 4) * ブロックのバイト数 * レイヤー数`。
  1x1 や 2x2 のミップも最小 1 ブロック分を持つ。ミップの幅・高さのレコードは画素単位のまま（`max(1, base >> mip)`）。
- 実行時は `MapCookedTextureFormat`（`CookedTextureUpload.cpp`）が RHI の形式（`BC1_UNORM`/`BC1_SRGB`/`BC3_UNORM`/`BC3_SRGB`/`BC4_UNORM`/`BC5_UNORM`/`BC6H_UFLOAT`/`BC7_UNORM`/`BC7_SRGB`/`R16_UNORM`/`R16G16B16A16_FLOAT`（RGBA16F）/`R16G16_UNORM`（RG16UNorm））へ写し、
  ミップごとにブロック単位の行ピッチ・スライスピッチでアップロードする。BC 形式は `textureCompressionBC` に対応しないデバイスで `TextureCreationFailed` になる。
- nvmesh v0 を読む場合と glTF を直接読む場合は、NVTEX に Linear と記録された 1 層の BC7 だけを ORM（ARM）として 1 枚のまま材質の `ORMTexture` に入れる。
  BC7 sRGB や BC3 など、それ以外の圧縮画像は sRGB を Linear に読み替える設定（Game の既定）にかかわらず分割処理に渡り、必ず失敗する。1 層なら失敗の理由は `unsupported pixel format` となる。
  1 層の RGBA8 は設定を適用した後の色空間が Linear なら、mip0 を AO・粗さ・金属度の 3 枚の R8 に分ける。読み替えが有効なら RGBA8 sRGB も分割できる。
- 分割に失敗したときに `DebugAllowLooseFallback` が有効なら、どちらの経路でも元画像を読み、3 枚の R8 に分ける。nvmesh v0 は論理パスしか持たないため、ばらのファイルのルートを基準に元画像の場所を決める。
  元画像がないか、読めないときはモデルの読み込みに失敗する。代用が無効なら分割に失敗した理由をログに出し、モデルの読み込みに失敗する。
- v1 の clustered と骨格モデルは設定を適用した後の色空間で判定し、1 層の RGBA8 Linear か BC7 Linear だけを ORM として受け付ける。読み替えが有効なら BC7 sRGB も受け付ける。条件に合わない場合は `texture_profile` で読み込みに失敗し、元画像で代用しない。

## NVTEX v0.2（タイル配置）

VersionMinor 2 は v0.1 の上位互換で、sparse テクスチャの 1 タイル（64 KiB）ずつをファイルの範囲読みで取り出せるように、
段のデータを標準ブロック形状のタイル単位に並べ、タイルの表を持つ。v0.0・v0.1 も引き続き読む。
`AssetCook --usage ...`（`CookAssets` の起動画面の材質を含む）は v0.2 で書く。前節の BC と R16 の 5 形式を `--format` だけで指定した場合も v0.2 で書く。
用途は `albedo`・`normal`・`orm`・`single`・`height16`・`hdr`・`rg16` を指定できる。

- `--usage albedo` に `--format bc3` を付けると `nvtex.v0.2.bc3.srgb` へ焼く。
- `--usage orm` に `--format bc3` を付けると `nvtex.v0.2.bc3.linear` へ焼く。
- `--usage hdr` は既定で EXR・HDR の浮動小数点データを BC6H（`nvtex.v0.2.bc6h.linear`）に圧縮する。
  BC6H では入力に負の値が含まれるとクックに失敗する。RGB だけを保存するため、アルファは残らない。
  `--format rgba16f` を付けたときだけ、無圧縮の `nvtex.v0.2.rgba16f.linear` へ焼く。どちらの形式でも全ミップを出力し、各ミップは線形空間で平均を取って作る。
- `--usage rg16`: R・G を 16bit で保ち、`nvtex.v0.2.rg16.linear` へ焼く。
- `--usage height16`: `nvtex.v0.2.r16.linear` へ焼く。浮動小数の入力には `--height-range <min>,<max>` が必須。
  2 数は有限で `min < max` とし、この範囲を 0..65535 へ正規化する。範囲外の入力は失敗する。
- `--require-16bit` は `height16`・`rg16` で指定でき、8bit の入力を失敗にする。`--height-range` は `height16` だけで指定できる。

- **ヘッダは 160 バイト**（v0.0・v0.1 は 112 バイト）。112 バイト目から、TileWidth・TileHeight（texel）、FirstTailMip、TileDataBytes（65536）、
  TileTableOffset・TileTableSize、TailOffset・TailSize を持つ（`CookedTextureFormatV0::TiledHeaderOffset`）。
- **ファイルの並び**: ヘッダ（160）→ ミップ表 → タイルの表 → ペイロード。ミップ表はヘッダの直後、タイルの表はミップ表の直後、
  ペイロードはタイルの表の直後から始まる。つまり先頭の PayloadOffset バイトがメタデータの全部で、ここまで読めば本体を読まずに表を引ける。
- **標準ブロック形状**（Vulkan の標準 sparse イメージブロック。形式ごとに 1 つに決まり、デバイスに依らないので、クックの時点で固定できる）:

  | 1 ブロックのバイト数 | タイル（ブロック） | 該当する形式 | タイル（texel） |
  | --- | --- | --- | --- |
  | 1 | 256x256 | R8 | 256x256 |
  | 2 | 256x128 | RG8 / R16 | 256x128 |
  | 4 | 128x128 | RGBA8 / RG16 | 128x128 |
  | 8 | 128x64 | BC1 / BC4 | 512x256 |
  | 8 | 128x64 | RGBA16F | 128x64 |
  | 16 | 64x64 | BC3 / BC5 / BC6H / BC7 | 256x256 |

  どれも 64 KiB。デバイスが標準ブロック形状でないタイルを返す形式は、結び付けの側が VT を使わず全常駐で描く
  （`DeviceCapabilities` の `bStandardBlockShape`）。クックの形状を実行時に変える必要はない。
- **ミップテイル**: 段の幅か高さがタイルより小さい最初の段（FirstTailMip）以降。最後の段（1x1）は必ずタイルより小さいので、テイルは空にならない。
  FirstTailMip はこの規則どおりの値でなければならない（ローダーが形式と大きさから求めて照合する）。デバイスの `imageMipTailFirstLod` との照合は
  結び付けの側の仕事で、食い違う形式・大きさは VT に載せない。
- **ペイロードの並び**: 段の昇順に、FirstTailMip より前の段はタイルを表の順に、それ以降の段は v0.0 と同じ行優先（段の昇順、レイヤーの昇順）で続ける。
  タイルは段を隙間なく分割するので、段のデータサイズ（ミップ表の DataSize）は v0.1 と同じで、ペイロードの全体の大きさも変わらない。
  ミップ表の DataOffset は、タイルの段ではその段のタイルの区間の先頭を指す。
- **タイル 1 枚の中身**: 段の中のタイルの範囲（右端・下端は段の大きさで切り詰める）を、1 行ずつ行優先で詰めたバイト列。行の余白は無く、
  非圧縮は 1 行が（タイルの幅 x 1 画素のバイト数）、ブロック圧縮は 1 行がタイルの幅のブロック分。最大 65536 バイト。
- **タイルの表**（32 バイトの件）: DataOffset・DataSize・MipIndex・LayerIndex・TileX・TileY。並びは「段 → レイヤー → タイルの行 → タイルの列」で、
  件数も各件の値も形式と大きさから決まる。ローダーは全件を照合し、食い違う表（位置・大きさ・番号・件数・タイル形状・ミップテイルの範囲）を
  `TileRecordMismatch`・`TileTableSizeMismatch`・`TileTableOutOfRange`・`InvalidTileShape`・`InvalidFirstTailMip`・`TailRangeMismatch` で拒否する。
  タイルの表はペイロードのハッシュに入らない（ハッシュはペイロードのバイト列だけ）ので、表の食い違いは表の検査が止める。
- **読み込み**: `ParseCookedTexture` は全体を読み、ペイロードのハッシュを検証する。v0.2 は既定で各段を行優先へ展開するので、`GetMipBytes` を
  v0.0 と同じに使える（従来の全常駐のアップロードの経路は変わらない）。ストリーマは `bMaterializeRowMajor = false` で展開を省ける。
  範囲読みは `ReadCookedTextureLayout`（先頭 112 バイトでメタデータの大きさを知り、メタデータだけを読んで表を検証する）→
  `ReadCookedTextureTile`・`ReadCookedTextureMipTail`（表が示す範囲だけを `AssetFileReader::ReadRange` で読む）。パッケージの中の .nvtex は
  baseOffset（エントリのペイロードの位置）を渡す。範囲読みはペイロードのハッシュを検証しない（本体を読まないため）。

## 環境マップの cook

起動画面の環境マップを一覧の資産と一緒に焼くには、リポジトリのルートで次のコマンドを実行します。
`-IncludeEnvironment` を付けると、`CookAssets.ps1` が一覧の処理後に `Assets/Textures/Atmosphere/grasslands_sunset_4k.hdr` を焼きます。
一覧の JSON に項目を追加する必要はありません。

```powershell
.\Scripts\CookAssets.ps1 `
  -AssetCookExe .\build\Tools\AssetCook\RelWithDebInfo\AssetCook.exe `
  -IncludeEnvironment
```

- 全体を焼くときに `-IncludeEnvironment` を省くと、前回登録した環境マップも `manifest.json` から外れます。パッケージのファイルは残ります。
- `-OnlyLogicalPath` で対象を絞るには、既存の `manifest.json` が必要です。原画が登録済みなら `-IncludeEnvironment` を省いても、
  原画の論理パスが指定に合えば変更があったときだけ焼き、対象外なら既存の 3 行を引き継ぎます。
  未登録の環境マップは `-IncludeEnvironment` を付けたときだけ加えます。この場合は対象外でも `cooked_missing_untargeted` を出して処理します。
- `-OnlyLogicalPath Textures/Atmosphere/grasslands_sunset_4k.hdr` に `-Force` を加えると焼き直し、`-CheckStamps` を加えると印だけを照合します。
  どちらも登録済みか `-IncludeEnvironment` を付けた環境マップが対象です。

### 環境マップを単体で焼く

正距円筒図法の画像には `--kind environment`、`--format nvenv.v0.equirect`、`--entry-type Tex0` を組み合わせます。
次の例ではほかの資産の行を残して、指定したマニフェストに環境マップの 3 行を登録します。

```powershell
.\build\Tools\AssetCook\RelWithDebInfo\AssetCook.exe `
  --input Assets/Textures/Atmosphere/grasslands_sunset_4k.hdr `
  --out build/CookedAssets/Environment/grasslands_sunset_4k.nvpkg `
  --manifest build/CookedAssets/manifest.json `
  --logical Textures/Atmosphere/grasslands_sunset_4k.hdr `
  --kind environment --format nvenv.v0.equirect --entry-type Tex0 `
  --entry grasslands_sunset_4k.nvtex --variant default
```

3 行とも `cooked_package` は `Environment/grasslands_sunset_4k.nvpkg`、`variant` は `default` です。

| 画像 | パッケージ内のエントリ名 | マニフェストの論理パス |
| --- | --- | --- |
| 原画（BC6H） | `grasslands_sunset_4k.nvtex` | `Textures/Atmosphere/grasslands_sunset_4k.hdr` |
| 拡散照度（RGBA16F） | `grasslands_sunset_4k.nvtex.diffuse` | `Textures/Atmosphere/grasslands_sunset_4k.hdr.diffuse` |
| 鏡面のプリフィルタ（RGBA16F） | `grasslands_sunset_4k.nvtex.prefilter` | `Textures/Atmosphere/grasslands_sunset_4k.hdr.prefilter` |

AssetCook は原画を浮動小数で読み込み、RGB に輝度倍率を掛けます。拡散照度と鏡面のプリフィルタの計算に使うのは、BC6H に圧縮する前の画像です。
背景には圧縮した原画のミップ 0 を使うため、HDR を直接読んだ場合と比べて量子化による小さな差が出ます。
`CookAssets.ps1` は `-Quality` を指定したときだけ AssetCook に `--quality` を渡します。BC6H の圧縮には指定にかかわらず DirectXTex の既定の品質を使います。

### 実行時に使う画像

各行の `metadata.luminance_scale_nits` は原画に掛けた輝度倍率、`metadata.ibl_version` は環境照明の計算方法のバージョンです。
AssetCook で `--luminance-scale-nits` を省くと、実行時と同じ既定値（`LightingPassSettings` の `EnvironmentLuminanceScaleNits`）を使います。

`LightingPass` は 3 枚すべてを読み込んで GPU に転送できたときだけ、焼いた環境マップを使います。
登録がなければ警告を出さずに HDR から読み込みます。登録があっても、輝度倍率か計算方法のバージョンが実行時と違う場合は
警告を 1 回出して HDR から読み込みます。読み込みや転送に失敗した場合も同様です。HDR から計算した結果がキャッシュにあれば再利用します。

パストレーサーはパッケージとは別に元の `.hdr` を読むため、焼いた後も元のファイルを残してください。
AssetCook は `.exr` も焼けますが、実行時に元の画像から読み直せるのは `.hdr` だけです。

## Direct Runtime Contract

The direct Silver workflow loads texture assets through the runtime manifest and package files before creating RHI textures. For cooked-ready entries the expected runtime profile stages are:

- `texture_asset_resolve`
- `texture_cooked_parse`
- `texture_cooked_upload`

実行時の loose `stb_image` 読み込みは、manifest 未読込、要求 variant 不在、または明示した debug fallback による cooked 読み込み失敗時に限る。

## glTF Prepared Texture Workflow

`Assets/AssetSets/Rendering3DTestSilverGltfTextures.json` describes the model-local Silver fixture used to validate glTF prepared texture loading. The fixture keeps texture URIs below `Assets/Models/Rendering3DTestSilverGltf/` so the cache keys are distinct from the direct Silver texture set:

| Logical path | Cook format | Usage |
| --- | --- | --- |
| `Assets/Models/Rendering3DTestSilverGltf/textures/silver_albedo.png` | `nvtex.v0.rgba8.srgb` | `standard` |
| `Assets/Models/Rendering3DTestSilverGltf/textures/silver_normal-ogl.png` | `nvtex.v0.rgba8.linear` | `standard` |
| `Assets/Models/Rendering3DTestSilverGltf/textures/silver_arm.png` | `nvtex.v0.rgba8.linear` | `arm` |

For glTF model loads, `GLTFAnalyzer` preserves both the logical request path and the resolved loose fallback file path. Worker staging calls `PrepareTextureAssetForWorker()` for the logical path. If the prepared status is `CookedReady`, standard textures skip loose file read and `stb_image` decode on the worker; the main/render side later calls `FinalizePreparedTextureAsset()` and uploads the cooked payload. Packed ARM textures in this fixture use `nvtex.v0.rgba8.linear`; worker staging splits mip 0 into AO, roughness, and metallic R8 data through `texture_prepared_split`.

The expected prepared profile stages are:

- `texture_prepare_asset`
- `texture_prepared_cooked_upload`
- `texture_prepared_finalize`
- `texture_prepared_split`

Prepared cooked loads must not produce `gltf_image_read`, `gltf_image_decode`, or `source=loose_stbi` logs for the model-local cooked source paths. `stb_image` remains part of the cook-time source decode path and loose/debug fallback path, but cooked-ready runtime loads do not use it.

## Cooked Model Opt-In And Four-Entry Fixture

`Scripts/RunCookedModelGameProfile.ps1` は Silver のモデルと付属の画像を実行時に使う 1 つのルートディレクトリにまとめる。
まず `CookTextureAssetSet.ps1` で画像 3 枚をそれぞれパッケージに焼く。次に `AssetCook` に `--model-external-images=reference` を付けて glTF モデルを焼く。
この指定により、モデルのマニフェストにはモデル 1 件だけが入り、材質は先に焼いた 3 枚の論理パス（`Models/Rendering3DTestSilverGltf/textures/silver_*.png`）をそのまま参照する。
画像のマニフェストにモデルの 1 件を加えると、合計 4 件になる。
Game の起動前に、スクリプトはスキーマのバージョンが数値として整数の `1` で、項目がちょうど 4 件あり、`logical_path|kind|variant` の組み合わせに重複がないことを確認する。
各パッケージのパスを正規化し、`..` を含まず実行時のルート内に収まることと、ファイルが存在することを確かめる。
モデルの各項目が所定の値と一致し、glTF の画像 URI から求めた 3 つの論理パスがマニフェストの画像の論理パスと過不足なく一致することも確認する。

Cooked model loading is deliberately opt-in:

```text
--rendering3dtest-use-cooked-model
--texture-asset-root <absolute runtime root>
--texture-asset-manifest <absolute four-entry manifest>
--rendering3dtest-model Assets/Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf
```

The bare opt-in flag requires all three accompanying values and rejects duplicates.
Without it, the same root/manifest/model arguments preserve the existing
`GLTFAnalyzer` path and its `GltfPrepared` texture behavior. With it, only the Boulder
model request is issued through `MegaGeometryResources::LoadModelAsync`; the shared
callback, placeholder replacement, scope tracking, release, and cancellation behavior
remain unchanged, with cancellation returning to the same subsystem that issued the
request.

`SummarizeAssetLoadProfile.ps1 -RequireCompleteCookedModel` validates the cooked model
profile as a correlated contract. It requires worker resolve/parse rows from
`cooked_nvmesh`, the same nonzero request id and normalized path, four successful
main-render finalize stages with matching request/debug/path fields, a matching-debug
GPU upload, and a successful async flush that processed work. It rejects loose glTF
read/parse/buffer/extract/clusterize/staging/flush stages. The legacy
`-RequireCompleteModelFlush` switch remains available for loose GLTF profiles; the two
completeness switches are intentionally incompatible.
The cooked contract also requires external anchors so a self-consistent different
model cannot pass: supply `-ExpectedCookedModelLogicalPath` with the normalized logical
path and `-ExpectedCookedModelDebugName` with the original request/debug name. For the
Silver runner these are respectively
`Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf` and
`Assets/Models/Rendering3DTestSilverGltf/Rendering3DTestSilverGltf.gltf`.

## Validation Commands

Build the cook tool and game:

```powershell
cmake --build build --config Debug --target AssetCook
cmake --build build --config Debug --target Game
```

Cook the Silver set into a standalone runtime root:

```powershell
.\Scripts\CookTextureAssetSet.ps1 `
  -AssetCookExe .\build\Tools\AssetCook\Debug\AssetCook.exe `
  -SpecPath .\Assets\AssetSets\Rendering3DTestSilverTextures.json `
  -RuntimeRoot .\build\CookedAssetSets\Debug\Silver\RuntimeRoot
```

Run the alternating three-pair real-Game model profile:

```powershell
.\Scripts\RunCookedModelGameProfile.ps1 `
  -AssetCookExe .\build\Tools\AssetCook\Debug\AssetCook.exe `
  -GameExe .\build\Game\Debug\Game.exe
```

The default order is `loose,cooked`, `cooked,loose`, `loose,cooked`. Every run gets its
own working directory, `Game.log`, stdout, stderr, and generated summary beneath the
strict child `build/CookedModelGameProfile/Debug/`. `comparison.json` records all
samples and medians together with HEAD/tree, dirty status, tracked-diff and sorted
untracked hashes, input/output paths, configuration, order, timestamps, OS, and GPU.
The runner treats missing logs/markers, skips, timeouts, nonzero exits, contract
failures, or a non-shorter cooked median as failures and retains the evidence.

生成したパッケージ・manifest・ログはビルド出力として `build/` などの管理外の場所に置き、コミットしない。

## 単発の cook の出力先

単発の cook ではアセットの種類にかかわらず、`--out`（パッケージ）と `--manifest`（マニフェスト）に別々のファイルを指定してください。
リンクを含まないパスなら、親フォルダはまだなくてもかまいません。次のいずれかに当てはまると、ファイルもフォルダも作らずに停止します。既存のファイルも変更しません。

- `out/` のようにファイル名がないか、出力先にフォルダなど通常のファイル以外のものがある場合
- パスの途中にフォルダでないものがある場合。たとえば `x.txt` がファイルなら、`x.txt/m.json` も `x.txt/new/m.json` も指定できません。
- 出力先のシンボリックリンクが存在しないフォルダ内のファイルを指す場合。たとえば `m.json` からリンクをたどった先が `data/m.json` なら、`data` が必要です。
- パスの途中にあるシンボリックリンクやジャンクションが存在しないフォルダを指す場合。たとえば `link` が指すフォルダがなければ、`link/m.json` も `link/new/m.json` も指定できません。
- 両方のパスが同じファイルを指すか、一方をもう一方の親フォルダとして使う場合。`a.nvpkg` と `a.nvpkg/m.json` はどちらもまだなくても指定できません。
- ファイル名に使えない文字が含まれるなどの理由で出力先を確認できない場合

リンク先のフォルダがないときは、先にそのフォルダを作るか、別のパスを指定してください。もう一方の出力で同じフォルダを作る予定でも、確認時にフォルダがなければ停止します。
リンク先のファイルだけがまだない場合は、そのリンクを使えます。`link` が既存のフォルダを指していれば、`new` がまだなくても `link/new/m.json` を指定できます。

ただし、`nvmesh.v1.mesh3d.pnt.u32.clustered` と動画では、リンク先が存在していても、`--out` と `--manifest` にシンボリックリンクやジャンクションを含むパスは指定できません。
この制限はモデルの埋め込み画像や衝突形状の出力先にも当てはまります。

モデルの埋め込み画像や衝突形状を別のパッケージに書き出すときは、`--out` から決まる各パッケージの出力先も同じ条件で調べます。
たとえば `--out a.nvpkg` で画像を書き出すとき、`a.nvpkg.img0.nvpkg` がフォルダだったり、その下にマニフェストを置く指定だったりすると、モデル本体を含めて何も書き出しません。
この場合は `--out` に別のパスを指定してください。

次の表の入力ファイルを `--out` か `--manifest` に指定すると、AssetCook は理由を表示し、何も書き出さずに停止します。
[生成元の記録](AssetProvenance.md#cook-の入力に記録を付ける)を読み込んだ場合は、そのファイルも両方の出力先と比べます。
ナビ、環境マップ、動画では、記録ファイルがまだなくても、そのパスを出力先に指定できません。

| 種類 | 両方の出力先と比べる入力 |
|---|---|
| `raw` | `--input` のファイル |
| `audio` | `--input` の音声ファイルと、読み込んだ取り込み設定のファイル |
| `texture` | `--input` の画像。`--usage orm` でチャンネルごとに画像を指定した場合は、`--orm-ao`、`--orm-roughness`、`--orm-metallic`、`--orm-occlusion` に指定したすべての画像 |
| 散布 | `--input` の JSON（散布の設定または配置の一覧）、読み込んだ修正の記録（`.edits.json`）、参照した地形のファイル。地形は `.nvtrn` または下の「地形」に挙げたファイルすべてが対象です。 |
| 草の場 | `--input` の JSON のみ。JSON が参照する種別表、画像、地形などは比べません。 |
| ナビ | `--input` の JSON のみ。JSON が参照する地形、散布、草の場などは比べません。 |
| 地形 | 地形の設定ファイル、地形と外周の高さデータ、各層の計算で読み込んだファイル |
| メッシュ列 | 設定ファイル、読み込んだ取り込み設定のファイル、各フレームの glTF ファイルとその外部バッファ・画像。`--generate fluid-liquid:<記述のパス>` では液体の記述ファイル |
| モデル | `--input` のファイル、読み込んだ取り込み設定のファイル、glTF が参照する外部バッファと画像。地形から生成する場合は参照した地形のファイル、`--bvh` を使う場合は `--bvh` と `--role-profile` のファイルも比べます。 |
| 材質 | `--input` の材質の JSON |
| 環境マップ | `--input` の画像 |
| 動画 | `--input` の動画ファイルと、出力先のマニフェストに残るほかのアセットのパッケージ |

材質の `--out` には、参照先のマニフェストや、そこに載っているパッケージも指定できません。
`--reference-manifest` と `--manifest` に同じファイルを指定することはできます。その場合、パッケージは統合後のマニフェストに残るほかのアセットのものだけを `--out` と比べます。

相対パスと絶対パスの違い、`..` の有無、Windows での大文字と小文字の違いがあっても、同じ場所を指すパスは同じファイルとして扱います。
ハードリンクで同じファイルに別の名前が付いている場合も同様です。
シンボリックリンクやジャンクションを含むパスは、リンクをたどった先のパスで比較します。

## 液体の記述からメッシュの列を焼く

`AssetCook --generate fluid-liquid:<記述のパス>` で液体の動きを計算し、表面の形と頂点の速度を `nvvat` に焼けます。
源や遮る物の書き方とコマごとの出力は[液体の動きを計算して nvvat に焼く](FluidLiquidBake.md)を参照してください。

## 連番の glTF から形が変わるメッシュの列を焼く

流体の計算をほかの道具で済ませ、一定の時間間隔で表面の形を書き出します。
各時刻のファイルを番号順に並べ、ファイル名の規則と再生速度を JSON に書きます。AssetCook にこの JSON を渡すと、列全体を [nvvat.v0 形式](NVVATv0.md) にまとめられます。
フレームごとに頂点数や三角形のつながりが変わってもかまいません。

### フレームを書き出す

1. 1 フレームを 1 個の `.gltf` または `.glb` にします。各時刻の形を確定させ、スキン・モーフ・アニメーションは取り除いてください。
2. 表面を三角形に分け、メッシュ 1 個、その中の描画単位（`primitive`）1 個にまとめます。`mode` は `TRIANGLES`（`4`）にするか省きます。UV と材質は不要です。
3. 上を +Y、長さをメートルにそろえます。異なる軸や単位で書き出す場合は、列に共通の[取り込み設定](ImportSettings.md#メッシュ列の取り込み設定)で変換できます。
4. `f0008.glb`、`f0009.glb` のように番号の左を 0 で埋めます。後で `frames.pattern` に書く `#` の数をこの桁数に合わせてください。

頂点の値をどの型で何個読むかは glTF のアクセサ（`accessors`）で指定します。位置・法線・速さの各成分は有限値にします。

| 項目 | 書き出す値 |
|---|---|
| `POSITION`、`NORMAL` | どちらも `FLOAT` の `VEC3`。頂点は 3 個以上で、各頂点に位置と長さが 0 でない法線が必要です。 |
| 速さの属性（任意） | `FLOAT` の `VEC3`。`POSITION` と同じ順に、頂点ごとに 1 個ずつ書きます。 |
| `indices`（任意） | 頂点番号を `UNSIGNED_BYTE`、`UNSIGNED_SHORT`、`UNSIGNED_INT` のいずれかの `SCALAR` で書きます。番号は 0 以上、頂点数未満で、個数は正の 3 の倍数です。省略すると先頭から 3 頂点ずつが 1 枚の三角形になるので、頂点数を 3 の倍数にします。 |

各アクセサに `bufferView` が必要です。`sparse` は使えません。表の項目では `normalized` を省くか `false` にしてください。
アクセサの `byteOffset` と、これに `bufferView` の `byteOffset` を足した値は、どちらも 1 成分のバイト数の倍数にします。
表の頂点属性で要素間の間隔（`byteStride`）を指定する場合は、12〜252 バイトの 4 の倍数にします。頂点番号の `bufferView` には指定しません。
Draco や meshopt による圧縮を外し、位置や法線を整数に量子化せずに書き出します。`extensionsRequired` は省くか空の配列にしてください。
外部バッファを使う場合は、各 glTF と同じフォルダかその下に置き、glTF からの相対パスで参照します。

### 頂点の速さを渡す

`primitive` の `attributes` に独自の属性を加えます。既定の名前は `_VELOCITY` です。
メッシュの各頂点が動く向きと速さを `POSITION` と同じ座標系の 3 成分で書きます。速さの単位は「入力の長さの単位 ÷ 秒」です。
例えば位置が cm なら速さは cm/s です。位置だけを Y 上向きに直し、独自の属性をそのまま保存する道具では、書き出す前に速さの軸も変換後の位置にそろえてください。

1 フレームあたりの移動量を渡す場合は `velocity.scale` に 1 秒あたりのフレーム数を指定します。例えば毎秒 24 コマなら `24` です。
AssetCook は速さにもノードの回転や拡大縮小、取り込み時の軸と倍率を適用し、`velocity.scale` を掛けます。平行移動は加えません。
前後の形から速さを推定する処理はありません。属性がなければ 0 になります。

### 空のフレームを残す

形がない時刻も 1 フレームに数えます。次のどちらかの方法で残してください。

- ファイルを書き出さない場合は、その番号を `frames.empty` に入れます。その番号にファイルがあるとエラーになります。
- ファイルを書き出す場合は、`meshes` を省くか空の配列にし、番号を `frames.empty` から外します。AssetCook は警告を出して空として扱います。長さ 0 のファイルは読めません。

`frames.empty` にない番号のファイルが見つからないと欠番として停止します。少なくとも 1 フレームにはメッシュが必要です。

### 列の記述ファイルを作る

次の 2 例から入力に合う方を選び、UTF-8 の `sequence.json` として保存します。先頭の BOM はあってもかまいません。
次は同じフォルダにある `f0008.glb` と `f0009.glb` を毎秒 30 コマで再生する最小の例です。

```json
{
  "version": 1,
  "frames": { "pattern": "f####.glb", "first": 8, "last": 9 }
}
```

次はすべての欄を指定する例です。8、9、11、12 番のファイルを用意し、10 番はファイルを置かずに空にします。
再生速度は毎秒 30000/1001 コマで、速さの属性には 1 秒あたりの値を入れます。

```json
{
  "version": 1,
  "frames": {
    "pattern": "f####.glb",
    "first": 8,
    "last": 12,
    "empty": [10]
  },
  "fps": [30000, 1001],
  "material": "refraction",
  "velocity": { "attribute": "_VELOCITY", "scale": 1.0 },
  "limits": {
    "max_vertices": 1000000,
    "max_triangles": 2000000,
    "max_frame_input_bytes": 1073741824,
    "max_output_bytes": 2147483648
  }
}
```

表の `.` はオブジェクトの中の欄を示します。表にない欄や同じ名前の重複はエラーです。整数の欄では小数点や指数を使えません。
`limits` の 4 つの既定値は仮の値です。入力の規模と使えるメモリに合わせてください。

| 欄 | 型と範囲 | 省略時 |
|---|---|---|
| `version` | 整数 `1` | 必須 |
| `frames` | ファイル名と番号をまとめたオブジェクト | 必須 |
| `frames.pattern` | 記述ファイルからの相対パスか絶対パスを表す空でない文字列。NUL は不可。拡張子は `.gltf` か `.glb` で、大文字と小文字は区別しません。ファイル名の 1 か所に `#` を 1〜10 個続けます。 | 必須 |
| `frames.first` | 最初の番号。整数 0〜4294967295 | 必須 |
| `frames.last` | 最後の番号。`first` 以上 4294967295 以下の整数。両端と空のフレームを含めて 1〜65536 件 | 必須 |
| `frames.empty` | `first` から `last` までの重複しない整数の配列 | `[]` |
| `fps` | 毎秒のコマ数。整数または `[分子, 分母]`。各整数は 1〜4294967295 | `30`（30/1） |
| `material` | 列全体の描き方。`"opaque"`（不透明）、`"translucent"`（半透明）、`"refraction"`（屈折） | `"opaque"` |
| `velocity` | 速さの属性名と倍率をまとめたオブジェクト | `{}` |
| `velocity.attribute` | `_` で始まる 2〜64 文字の文字列。空白を除く印字可能な ASCII 文字だけを使い、大文字と小文字を区別します。 | `"_VELOCITY"` |
| `velocity.scale` | 速さに掛ける 0 より大きい有限の数 | `1.0` |
| `limits` | 次の 4 つの上限をまとめたオブジェクト | `{}` |
| `limits.max_vertices` | 1 フレームの頂点数。整数 3〜16777216 | `1000000` |
| `limits.max_triangles` | 1 フレームの三角形数。整数 1〜16777216 | `2000000` |
| `limits.max_frame_input_bytes` | 1 フレームのファイルと外部バッファの合計バイト数。整数 1〜9007199254740991 | `1073741824`（1 GiB） |
| `limits.max_output_bytes` | ヘッダ、フレーム表、余白を含む NVVAT 全体のバイト数。整数 1〜9007199254740991 | `2147483648`（2 GiB） |

`#` の数は最小の桁数です。例えば `f##.glb` の 8 番は `f08.glb`、100 番は `f100.glb` です。フォルダ名の `#` は置き換えません。

### AssetCook を実行する

`sequence.json` のあるフォルダで次のコマンドを実行します。`AssetCook.exe` のあるフォルダが `PATH` に含まれない場合は、実行ファイルのフルパスを指定してください。
`--input` には列の記述ファイルを指定します。`--logical` は資産を参照するときの名前、`--entry` はパッケージ内の名前です。

```powershell
AssetCook.exe --input sequence.json --out motion.nvpkg --manifest manifest.json --logical world/motion.nvvat --kind world --entry motion.nvvat --entry-type Vat0 --format nvvat.v0
```

`motion.nvpkg` には列全体が無圧縮の 1 エントリとして入り、`manifest.json` に登録されます。
`--variant` の既定値は `default` です。単体の cook では入力が同じでも毎回焼き直します。

`--out` と `--manifest` には次のパスを指定できません。どちらかが重なると、AssetCook は何も書き出さずにエラーで停止します。

- 列の記述ファイル、各フレームのファイル、glTF が参照する外部ファイル、読み込んだ取り込み設定のファイル
- `frames.empty` に入れた番号のファイルのパス（上の例では `f0010.glb`）
- 取り込み設定を自動で探すパス。設定ファイルがなくても対象です。

既定では、列の記述ファイルと `frames.empty` にない各フレームの隣で、元のファイル名に `.import.json` を付けた設定ファイルを探します。
`--import-settings` か `--no-sidecar` を付けると自動では探さないため、最後の項目は対象外です。

成功すると終了コードは 0 です。次は 5 フレームの列を焼いたときの標準出力です。

```text
MESH_SEQUENCE_COOKED frames=5 empty=1 max_vertices=6 max_triangles=4 velocity=1 scale=1 bytes=960
```

- `frames` は空も含む総数、`empty` はそのうち空だった数です。
- `max_vertices` と `max_triangles` はそれぞれ 1 フレームに含まれた頂点数と三角形数の最大値です。
- `velocity` は速さの属性を持つフレームが 1 つでもあれば `1`、なければ `0` です。
- `scale` は列全体に適用した長さの倍率です。`velocity.scale` は含みません。取り込み設定を読んだ場合はこの行の前に `sidecar:` と設定ファイルのパスが出ます。
- `bytes` はパッケージ内の NVVAT のバイト数です。パッケージの管理情報は含みません。

### 警告とエラーの読み方

警告は標準エラー出力に出ます。次の 3 行はそれぞれ別の列の例です。番号は元のファイルの番号です。

```text
警告: どのフレームにも属性「_VELOCITY」がないため、速さを 0 とし、速さの情報を持たない列にしました。
警告: 速さの属性がなく、速さを 0 としたフレーム（全 1 件）9。
警告: メッシュがなく、空にしたフレーム（全 1 件）11。
```

1 行目の列は `velocity=0` です。2 行目の列は `velocity=1` で、属性がない 9 番の速さを 0 にします。
3 行目の列では 11 番のファイルにメッシュがありません。`frames.empty` で指定した空のフレームにはこの警告は出ません。
番号は連続する範囲にまとめて 16 範囲まで表示し、残りは件数で示します。

生成元の記録がない場合は `PROVENANCE_MISSING`、記録の `output_hash` が記述ファイルと異なる場合は `PROVENANCE_STALE` が出ます。
既定では処理を続けます。中止する条件は[生成元の記録の警告と終了コード](AssetProvenance.md#警告と終了コード)を参照してください。

エラーがあると終了コード 1 で停止します。1 行目は欠番の例、2 行目は頂点と速さの個数が合わない例です。

```text
AssetCook error: ファイルが見つからない番号（全 1 件）9。最初の欠番に対応するファイル名は「f0009.glb」です。
AssetCook error: フレーム 9（f0009.glb）: 速さの要素数 3 が POSITION の要素数 4 と一致しません。
```

| エラーになる条件 | 確認する箇所 |
|---|---|
| 引数が不足しているか、種別・形式・エントリの型が合わない | `--kind world --format nvvat.v0 --entry-type Vat0` を組み合わせます。`--skip-if-unchanged`、`--model-textures`、`--model-external-images` は使えません。 |
| 記述を読めない、JSON の文法や欄が不正 | 文字コード、必須の欄、型、重複、数値の範囲、`#` の位置と個数を確認します。 |
| 生成元の記録を読めない、照合に失敗する | 指定した記録ファイルの場所と内容、記述ファイルが照合後に変わっていないかを確認します。 |
| 欠番、ファイルの状態が不明、通常のファイルでない、空の指定と実際が違う | 表示された番号とファイル名を照合します。全フレームが空の列も書き出せません。 |
| glTF、GLB やバッファを読めない | コンテナの形式、必須拡張、外部ファイルのパス、バッファの長さ、アクセサが読む範囲とバイト境界を確認します。 |
| 形や頂点の値が不正 | メッシュと `primitive` の個数、三角形への分割、スキン・モーフ・アニメーションの有無、属性の型と個数、有限値、法線の長さ、頂点番号の範囲を確認します。 |
| ノードの変換に失敗する | 親子関係や変換行列を確認します。既定のシーンで同じメッシュを複数のノードから参照したり、軸の倍率を 0 にしたりしないでください。 |
| 取り込み設定を読めない、指定が使えない | 列に共通の設定の場所と内容、フレームごとの設定ファイルの有無、`units.fit` で選んだ軸の長さを確認します。 |
| `limits` の上限を超える | 表示されたフレームまでの出力の累計か、そのフレームの入力サイズ・頂点数・三角形数を確認します。 |
| 変換した値を書き出せない | 位置と速さの各成分は有限で、絶対値はそれぞれ 1,000,000 m、1,000,000 m/s 以下です。単位と倍率、法線を確認します。 |
| 再読み込みに失敗する、途中で内容が変わる | すべてのファイルの書き出しが終わってから焼き直します。 |
| 出力先が重なる、書き込みや読み戻しに失敗する | 入力ファイルのほか、`frames.empty` の番号のパスや取り込み設定を自動で探すパスも出力先から外します。パッケージはマニフェストと同じフォルダかその下に置きます。既存のマニフェストの内容や書き込み権限も確認します。 |

### 入力の読み込みとメモリの目安

AssetCook は列を 2 回読みます。1 回目に列全体の境界、速さの有無、出力サイズを調べます。
2 回目はフレームごとにハッシュ、頂点数、三角形数、速さの属性の有無を 1 回目と照合してから、変換して書き出します。
処理中は外部バッファも含めて入力を変更しないでください。

NVVAT の大きさは先頭の 128 バイトと、フレームごとの表の 80 バイトと本体の合計です。
各フレームの本体は `16 × 頂点数 + 12 × 三角形数` バイトを 16 の倍数に切り上げます。空のフレームにも表の 80 バイトが必要です。
最後に全フレームの本体を保持したまま完成した NVVAT を別に組み立てるため、出力用に NVVAT の約 2 倍を見込みます。
さらに入力 1 フレーム分のファイルや外部バッファ、展開した頂点と頂点番号、JSON の解析などにもメモリを使います。
`limits.max_output_bytes` で制限するのは NVVAT のサイズだけです。

## モデルの取込設定

source隣の `<source>.import.json` をstatic/skeletalのcookとlooseで共有します。
設定の意味・骨格での制約・hashの互換性は [ImportSettings.md](ImportSettings.md) を参照してください。
CLIでは `--import-settings <file>` で正本を指定し、`--require-sidecar` で不在を検出、
`--no-sidecar` で従来の無設定経路を選べます。無効化と前二つは同時指定できません。

診断のみの場合は `AssetCook --inspect <model.gltf|model.glb>` を使います。
元のmesh-local形状、画像の8/16bit整数統計、材質係数を表示し、sourceや設定fileを変更しません。
単一mesh/primitiveの現行static profileが対象です。表示されるforward候補の符号と実寸は手動で決めてください。

### モデルを単体で焼くときの出力先

元のモデルや、そこから参照する外部のバッファ・画像と同じファイルを出力先に指定すると、何も書き出さずに失敗します。
地形の区画や地形本体を焼くときも、出力先が地形スペックやその参照先（高さ画像・外周の高さ画像・ペイント画像）と重なると書き出す前に止まります。
親フォルダを指す `..` を含むなど、glTF の読み込み側が受け付けない URI の参照先は調べません。
モデル・埋め込み画像・衝突形状のパッケージの出力先が重なる場合は `--out` に、マニフェストの出力先が重なる場合は `--manifest` に別のパスを指定してください。

### 高密度の静的メッシュを修復してから焼く

モデルの隣に `<source>.import.json` を置き、次のように書くと既定の設定で修復できます。

```json
{"version":1,"repair":{"weld":true}}
```

`repair` を省略するか `"repair": {}` と書くと修復しません。各キーの値と既定値は [ImportSettings.md の「repair 節」](ImportSettings.md#repair-節) を参照してください。

AssetCook は次の順で処理します。

1. 取り込み時の変換を適用します。
2. 縮退した三角形と重複した三角形を除きます。
3. `dropSmallComponents` を指定した場合は条件に合う成分をすべて除きます。三角形が 1 枚も残らなければ cook は失敗します。
4. `weld` が `true` なら、全属性が一致する頂点を溶接します。作り直す法線も元の値で比べます。その後、残った三角形が使う頂点だけを詰め直します。
5. 無効な法線を作り直します。継ぎ目の両側で同じ位置の法線を作り直すときは、両側の面を使って向きを求めます。
6. `lod` で目標を指定した場合は簡略化します。その後、`clustered` ではクラスタに分け、`lodgraph` では LOD の階層を焼き込みます。

静的モデルをソースから直接読み込む場合（loose）は修復しません。`repair` にキーがあると、読み込みごとに `IMPORT_SETTINGS_COOK_ONLY section=repair path=<設定ファイルのパス>` と 1 回警告します。骨格モデルの cook では中身のある `repair` を指定するとエラーになります。

修復すると標準エラー出力に `MESH_REPAIR` が 1 行出ます。`asset` はモデルの論理パスです。

- `triangles_in` と `triangles_out` は修復前後の三角形数です。`vertices`（頂点数）、`components`（連結成分数）、`boundary_edges`（境界辺数）、`non_manifold_edges`（非多様体辺数）にも同じように `_in` と `_out` が付きます。
- `rebuilt_normals` は法線を作り直した頂点数、`unresolved_normals` はそのうち面から向きを求められなかった頂点数です。
- `removed_degenerate` は除去した縮退三角形の数、`removed_duplicate` は除去した重複三角形の数です。`removed_triangle_area` は両者の合計面積です。
- `removed_components` は除去した小さな成分の数です。その成分に含まれる三角形の総数が `removed_component_triangles`、合計面積が `removed_component_area` です。

[一括 cook のレポート](#一括-cook-のレポート)では修復前後の値を `input` と `output` に分け、`removed_degenerate` と `removed_duplicate` の末尾に `_triangles` を付けます。

### 静的メッシュを簡略化してから焼く

モデルの隣に `<source>.import.json` を置き、次のように書くと、簡略化前の三角形数の 15% を目標にします。

```json
{"version":1,"lod":{"targetRatio":0.15}}
```

枚数で指定する場合は `targetRatio` の代わりに `targetTriangles` を使います。`lod` を省略するか `"lod": {}` と書くと簡略化しません。各キーの範囲と既定値は [ImportSettings.md の「lod 節」](ImportSettings.md#lod-節) を参照してください。

AssetCook は取り込み時の変換を適用し、`repair` の指定があれば修復してから簡略化します。この場合、`targetRatio` の基準は修復後の三角形数です。`clustered` では簡略化したメッシュをクラスタに分けます。`lodgraph` では簡略化したメッシュを最も細かい段として LOD の階層を焼き込みます。

数十万枚の三角形を持つ高密度のメッシュには `--format nvmesh.v1.mesh3d.pnt.u32.lodgraph` を使います。読み込み時に、焼き込んだ階層のうち常駐するフォールバックの段を最も粗い段として追加します。影とレイトレーシングにはこの段の索引範囲を使うので、影専用のメッシュを別に用意する必要はありません。

中身のある `lod` を指定すると、骨格モデルの cook と実行時の読み込みはエラーになります。静的モデルをソースから直接読み込む場合（loose）は、読み込みごとに `IMPORT_SETTINGS_COOK_ONLY section=lod path=<設定ファイルのパス>` と 1 回警告し、簡略化しません。

誤差の上限などで三角形数が目標まで減らなくても cook は成功します。閉じた形のメッシュにごく小さい目標を指定した場合など、簡略化で三角形がすべて消えるときは、1 枚以上残るまで目標の枚数を増やしてやり直します。標準エラー出力の `MESH_SIMPLIFY` の行で、実際に残った三角形数と誤差を確認できます。項目名が `_in` で終わる値は簡略化前、`_out` で終わる値は簡略化後のものです。

| 項目 | 意味 |
|---|---|
| `asset` | モデルの論理パス |
| `target`、`reached` | 目標の三角形数。`triangles_out` が目標以下なら `reached=1`、超えていれば `reached=0` |
| `triangles_in`、`triangles_out` | 三角形数 |
| `vertices_in`、`vertices_out` | 頂点数 |
| `components_in`、`components_out` | 頂点を共有してつながる成分の数 |
| `boundary_edges_in`、`boundary_edges_out` | 三角形が 1 枚だけ接する境界辺の数 |
| `non_manifold_edges_in`、`non_manifold_edges_out` | 三角形が 3 枚以上接する非多様体辺の数 |
| `error_absolute` | meshoptimizer が返す誤差。法線や UV の重みを反映し、頂点座標と同じ単位で表す。元の頂点から簡略化後の面までの最大距離とは異なる |
| `error_relative` | `error_absolute` を境界ボックスの対角の長さで割った値。簡略化前の三角形が使う頂点から境界ボックスを求め、対角の長さが 0 なら 0 とする |
| `max_normal_angle_degrees`、`max_uv_distance` | 法線の最大変化角（度）と UV0 の最大のずれ |
| `milliseconds` | 簡略化とずれの計測にかかった時間（ミリ秒） |

簡略化前の三角形が使う各頂点から簡略化後の各面への最近点を求め、最短距離との差が `error_absolute` ＋ 対角の長さ × `1e-6` 以内の面で、最近点の法線と UV0 を重心座標で補間します。頂点ごとに元の法線との角度と元の UV0 からの距離を別々に最小化し、それぞれ全頂点での最大値を報告します（元の法線がゼロなら角度の集計から除き、補間後の法線がゼロなら 180 度とします）。

成分と辺を数えるときは、UV の継ぎ目でも同じ位置の頂点を溶接して扱います。境界辺が増えると、亀裂が生じた可能性を示す警告 `MESH_SIMPLIFY_CRACK` に `asset`、`boundary_edges_in`、`boundary_edges_out` が出ます。この警告だけで cook が失敗することはありません。

### モデルから衝突形状の資産を作る

たとえば `model.glb` に箱を当てはめるには、モデルの隣に取り込み設定ファイル（sidecar）`model.glb.import.json` を置きます。次の設定を書いてモデルを cook してください。

```json
{"version": 1, "collision": {"mode": "box", "box": {"yawOnly": true}}}
```

この例では箱の回転を上下方向の軸の周りに限ります。形状の種類と設定値は [ImportSettings.md の「collision 節」](ImportSettings.md#collision-節) を参照してください。`collision` を省くか、空のオブジェクトにするか、`mode` を `none` にすると衝突形状を作りません。実行時にソースを直接読み込む場合も作りません。

静的モデルでは取り込み時の座標変換と指定した修復を済ませ、簡略化する前のメッシュに形を当てはめます。骨格つきのモデルでは、メッシュを骨格に結び付けたときの姿勢（バインド姿勢）で、LOD を追加する前に形を当てはめます。

#### 出力先とマニフェスト

衝突形状はモデルとは別のパッケージに保存します。一括 cook では出力 1 件につきパッケージを 1 個ずつ管理します。パッケージを分けておくと、単体の増分 cook では衝突形状だけを更新するときにモデルのパッケージを書き換えずに済みます。

| cook の方法 | 衝突形状のパッケージ | エントリ名（`entry_name`） |
|---|---|---|
| 静的モデル（単体・`--asset-set`） | `<モデルのパッケージ>.collision.nvpkg` | `__collision__` |
| `--asset-set` の骨格つきモデル（`nvskel.v1.skinmesh.pnujiw.u32`） | `<メッシュのパッケージ>.collision.nvpk` | `__collision__` |
| `--rig-split` | 骨格・メッシュ・クリップと同じ `Cooked/Rigs/` に `<source_hash>-<cooked_hash>-4.nvpk` | `<--logical の値>.skinmesh.collision` |

静的モデルと `--asset-set` の骨格つきモデルでは、拡張子を含むパッケージ名の末尾に表の接尾辞を付けます。マニフェストにはメッシュの論理パスに `.collision` を付けた行が加わります。次はその行から種類と形式を示す 3 項目を抜き出した例です。

```json
{"kind": "collision", "format": "nvcol.v0.shapes", "entry_type": "Col0"}
```

`Scripts/CookAssets.ps1` が読む一覧（`textures`・`models`・`worlds`）では、`package_name` の末尾に `.collision.nvpkg` と `.img<番号>.nvpkg` は使えません。
これらはモデルから自動で作る衝突形状と埋め込み画像のパッケージに使うため、`collision` 節の有無にかかわらず、その項目を焼く前に処理が止まります。

#### 設定を変えて再度 cook する

静的モデルの単体 cook で `--skip-if-unchanged` を付けると、モデルと衝突形状を別々に判定します。既存の sidecar で `collision` だけを変更した場合は衝突形状だけを作り直します。衝突形状を無効にすると、マニフェストから古い行を取り除きます。パッケージのファイルは残ります。

静的モデルに初めて sidecar を追加するときは、衝突形状だけを指定してもモデルの `source_hash` が一度変わります。設定ファイルの有無も判定に使うためです。

`--asset-set` は入力一覧の行ごとに変更を判定します。既存の `collision` 節の値だけを変更しても、その行の出力をすべて作り直します。モデルの中身と `source_hash` は変わりません。骨格つきのモデルで節を空にする場合の扱いは [collision 節](ImportSettings.md#collision-節) を参照してください。

`--asset-set` で `collision` 節を外して cook すると、マニフェストと cook の記録から衝突形状の行が消えますが、パッケージのファイルは残ります。そのまま節を書き戻すと、`new_output_requires_absence` で cook が止まります。[CookManagedUpdate.cpp](../../Tools/AssetCook/CookManagedUpdate.cpp) で記録にないファイルの上書きを防いでいるためです。上の表で出力先を確認し、**残っている衝突形状のパッケージだけを削除してから、もう一度 cook してください。**

#### 当てはめの結果とエラー

当てはめに成功すると、標準エラー出力に `COLLISION_FIT` が 1 行出ます。一括 cook では[レポート](#一括-cook-のレポート)にも結果が残ります。該当するモデルの行で `collision` 欄を確認してください。

| 項目 | 意味 |
|---|---|
| `asset`、`mode`、`shapes` | 衝突形状の論理パス、指定した種類、実際に作った形の数 |
| `dimensions` | 形ごとに `;` で区切った値。`box` は X・Y・Z 各辺の長さの半分、`sphere` は半径、`capsule` は半径と両端の半球の中心間距離の半分、`convex` は頂点数と平面数 |
| `solid_volume` | メッシュを小さな立方体に区切って見積もった中身の体積 |
| `shape_volume` | 当てはめた形の体積の合計。重なった部分も形ごとに数える |
| `volume_ratio` | `solid_volume` を `shape_volume` で割った値。分母が 0 なら 0 |
| `hull_volume_retained` | 凸包の頂点を減らした後の体積を減らす前の体積で割った値。上限は 1。凸包以外では 1 |
| `milliseconds` | 形の当てはめから [NVCOL v0](NVCOLv0.md) の書き出しと読み戻しの確認までにかかった時間（ミリ秒） |

次の場合は cook が失敗します。

- 静的モデルに `per_bone_capsules` を指定した場合は、骨格を使わない形状を選んでください。
- 旧 NVSKEL（v0）で衝突形状を指定した場合は、`--rig-split` または `--asset-set` の骨格つきモデル（v1）を使ってください。
- 平らなメッシュで凸包がつぶれる場合は、`convex` から `box` などに変えてください。
- 骨ごとの形が一つも作れない場合は、`perBone.minWeight` を下げてください。
