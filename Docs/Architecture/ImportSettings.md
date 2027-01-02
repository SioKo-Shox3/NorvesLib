# 取り込み設定 v1

取り込み設定は入力ファイルの隣に `<source>.import.json` として置く。この設定ファイルを sidecar と呼ぶ。モデルでは cook と直接読み込み（loose）で設定を共有する。静的な glTF/GLB には下記の geometry 変換を、骨格には一様な scale または fit を適用する。音声の cook では WAV または Ogg Vorbis のファイルごとに [audio 節](#audio-節) を読む。

## 共通の配置と責務

- Library/Core/Private/Resource/ImportSettings.h: 値・列挙・判定結果
- ImportSettings.cpp: 副作用の無い値検証と正規化bytes
- ImportSettingsJson.cpp: 実JsonDocumentによる共有解析
- AssetCookLibとCoreのlooseが共有するため、解析をTools専用には置かない。CoreからToolsへ逆依存しない
- 解析は成功時だけ出力を置換する。失敗時は前の設定を保持する

## JSON契約

rootはobject、version: 1が必須。省略時にv1と推測しない。
未知field・同名fieldの重複・型違いはエラー。JSONは既存JsonDocumentの厳密な文法に従い、JSON5やコメント構文は追加しない。
メモはmeta.noteへ書く。

- units: scale（有限で正、既定1）、またはfit: {axis: up/forward/longest, meters: 有限で正}
  - scaleとfitは同時指定不可。fitを指定したらaxis/metersは両方必須
  - units省略/空objectはscale=1
- axes: up/forwardは +X/-X/+Y/-Y/+Z/-Z、既定+Y/+Z
  - 同じ座標軸の組合せは符号が違っても不可
  - mirrorXはbool、既定false
- origin: modeはkeep/bounds_center/bounds_bottom_center/surface_centroid/custom、既定keep。surface_centroidは静的メッシュで使用でき、骨格では拒否する
  - offsetは有限number3要素、既定[0,0,0]
  - custom以外の非ゼロoffsetは拒否する
- mesh: windingはkeep/flip/auto、既定keep。flipU/flipVはbool、既定false
- ルートの `meta` では `generator` と `note` は文字列、`seed` は 0〜2^53−1 の整数。いずれも省略でき、設定の正規化には含めない。音の `audio.meta` は別に扱う。

`<source>.import.json` に取り込み設定として置くのは、値を変えると再 cook が必要になるものだけとする。音声では波形の加工に加え、分類・音量・変換元の情報も `audio` 節の値として `source_hash` に含める。

モデル・メッシュ列・音声に共通の `version` は必須の形式情報、ルートの `meta` は任意の付随情報である。取り込みの対象に応じて次の節を使う。

- `units`・`axes`・`origin`・`mesh`: 上記の geometry の変換。
- `material`・`materials`: 元の材質の取り込み設定。実装済みで、詳細は [MaterialImportDocument.md](MaterialImportDocument.md) を参照する。
- 骨格の一様 scale: 独立した節はなく、`units` の scale/fit が骨格にも効く。詳細は「骨格の一様scale/fit」を参照する。
- `clip`: クリップの取り込み時の補正。詳細は「clip 節（GR78・GR82）」を参照する。
- `skinnedLod`: スキンメッシュの LOD の取り込み設定。詳細は「skinnedLod 節（GR63）」を参照する。
- `surfaceSamples`: スキンメッシュの表面の標本の取り込み設定。詳細は「surfaceSamples 節（GR60）」を参照する。
- `audio` で NVAUD v1 の音声の加工、分類、音量、変換元の情報を指定する。
- `repair` は静的メッシュの cook 専用の修復設定。詳細は「repair 節」を参照する。
- `lod` は静的メッシュの cook 専用の簡略化設定。詳細は「lod 節」を参照する。
- `collision` でモデルの cook 時に当てはめる衝突形状の種類と調整値を指定する。詳細は「collision 節」を参照する。

アニメーションのイベント・ソケット・IK・モディファイア・ループの範囲・ルート移動は `*.animmeta.json` などの実行時 sidecar で管理する。取り込み設定にも書くと、調整のたびに再 cook が必要になり、設定の管理場所が二つに分かれる。`clip` の `loop`・`analysis` は cook 時の自動判定に使う。判定結果は下書きであり、実行時のループ範囲やルート移動は実行時 sidecar で決める。

旧 `ParseSettings` の経路（`LoadImportSettingsFile` を使う NVMESH v0 の cook・実行時の glTF 読み込み・旧 NVSKEL decoder の自動探索）は `clip` を実装しておらず、非空の `clip` を `UnsupportedFeature` で拒否する。

typed値ではfit未使用時のFitMetersは1、fit使用時のScaleは1に固定する。
正の極端な有限値の読み込みは許すが、geometry変換時の表現可能性は後続の変換層が検証する。

## repair 節

`repair` は静的メッシュの cook で使う。節を省略するか `"repair": {}` と書くと修復しない。
キーを 1 つでも書くと修復を指定したことになり、省略したキーには既定値を使う。すべて既定値で修復するには `"repair": {"weld": true}` と書く。

| キー | 型 | 範囲 | 省略時 |
|---|---|---|---|
| `weld` | bool | `true` / `false` | `true` |
| `removeDegenerate` | bool | `true` / `false` | `true` |
| `recomputeNormals` | string | `"invalid"` / `"off"` | `"invalid"` |
| `dropSmallComponents` | object | 以下の 2 キーが両方必須 | 成分を除去しない |
| `dropSmallComponents.maxTriangles` | 整数 | 1〜4294967295 | 省略不可 |
| `dropSmallComponents.maxAreaRatio` | 数値 | 0 より大きく 1 未満の有限値 | 省略不可 |

- `weld` が `true` なら、同じ primitive 内で全属性が一致する頂点を溶接する。位置・法線・UV0 に加え、入力にある接線・頂点色・UV1 も比べる。作り直す法線は変換前の値で比べる。v1 clustered では接線・頂点色・UV1 を比較にだけ使い、出力には書き込まない。
- `removeDegenerate` が `true` なら縮退した三角形と重複した三角形を除去する。重複の判定でも溶接と同じ属性を比べる。
- `recomputeNormals` が `"invalid"` なら長さが 0.5 未満の法線と非有限の法線を作り直す。`"off"` なら作り直さない。
- `dropSmallComponents` を指定すると、三角形数が `maxTriangles` 以下で、面積の割合が `maxAreaRatio` 以下の成分をすべて除去する。上限と等しい場合も除去する。割合は成分の面積を全体の面積で割った倍精度の値で、全体の面積が 0 なら 0 とする。面積は三角形ごとの値を足して求めるため、加算の丸め誤差の分だけ判定の境目がずれることがある。三角形が 1 枚も残らなければ cook は失敗する。

骨格の cook と実行時の骨格読み込みでは中身のある `repair` を拒否する。
静的メッシュの cook では、`repair` にキーがあり、`recomputeNormals` が `"invalid"`（既定）なら、ノード変換や取り込み変換の前の値で法線を判定する。非有限の法線と長さが 0.5 未満の法線を変換後に作り直す。修復を指定しない場合や `"recomputeNormals": "off"` の場合は、非有限の法線を拒否する。
静的モデルをソースから直接読む場合（loose）は修復しない。取り込み変換では非有限の法線を拒否する。`repair` で法線の作り直しを指定しても、長さ 0 の法線は 0 のまま残る。
中身のある `repair` に対して読み込みごとに 1 回 `IMPORT_SETTINGS_COOK_ONLY section=repair path=<設定ファイルのパス>` を警告として出す。

## lod 節

`lod` は静的メッシュの cook で三角形数を減らすときに使う。節を省略するか `"lod": {}` と書くと簡略化しない。
キーを書く場合は `targetTriangles` と `targetRatio` のどちらか 1 つだけを指定する。`targetRatio` を使うと、簡略化直前の三角形数（修復する場合は修復後の数）に指定した比率を掛け、小数点以下を四捨五入して目標を決める。四捨五入して 0 枚になる場合は 1 枚を目標にする。

| キー | 型と範囲 | 省略時 |
|---|---|---|
| `targetTriangles` | 1〜4294967295 の整数 | `targetRatio` が必須 |
| `targetRatio` | 0 より大きく 1 以下の有限数 | `targetTriangles` が必須 |
| `maxError` | 正の有限数 | `0.01`（仮） |
| `attributeWeights` | object。空でもよく、片方の重みだけでも指定できる | 両方の既定値を使う |
| `attributeWeights.normal` | 0 以上の有限数。法線の重み | `0.2`（仮） |
| `attributeWeights.uv` | 0 以上の有限数。UV の重み | `0.1`（仮） |
| `lockBoundary` | bool | `true` |
| `permissive` | bool | `false` |

`lod` と `attributeWeights` は object とする。未知のキーは `UnknownField`、重複は `DuplicateField`、型違いは `InvalidType`、値の範囲や目標の指定に誤りがあれば `InvalidValue` になる。

`maxError` は誤差の上限を境界ボックスの対角の長さに対する比で指定する。上限に達すると簡略化を終え、三角形数が目標まで減っていなくても cook は成功する。この上限を保証するのは、簡略化直前のメッシュで境界ボックスの対角の長さが 1e-6 以上 1e6 以下、座標の絶対値が 1e6 以下の場合に限る（範囲は仮の値）。
`lockBoundary` が `true` なら、開いた縁の頂点を動かさない。`permissive` が `true` なら、UV などの継ぎ目をまたぐ頂点の統合を許す。

骨格の cook と実行時の骨格読み込みでは中身のある `lod` を拒否する。
静的モデルを直接読む場合（loose）は簡略化しない。中身のある `lod` に対して読み込みごとに 1 回 `IMPORT_SETTINGS_COOK_ONLY section=lod path=<設定ファイルのパス>` を警告として出す。

次の例では修復後の三角形数の半分を目標にする。法線の重みは既定のまま、UV の重みを 0.25 にする。

```json
{
  "version": 1,
  "repair": {"weld": true},
  "lod": {
    "targetRatio": 0.5,
    "attributeWeights": {"uv": 0.25}
  }
}
```

## collision 節

モデルの cook で `collision` に形状を指定すると、モデルと同じフォルダーに[衝突形状のパッケージ](AssetCookWorkflow.md#モデルから衝突形状の資産を作る)を作る。
静的モデルでは取り込み時の座標変換と指定した修復を済ませ、簡略化する前のメッシュに形を当てはめる。
骨格つきのモデルでは `--rig-split` または `--asset-set` の skinmesh（NVSKEL v1）を使う。LOD を追加する前のバインド姿勢のメッシュに形を当てはめる。旧 NVSKEL（v0）の cook で `mode` に `none` 以外を指定するとエラーになる。
節を省略するか、`"collision": {}` または `"collision": {"mode": "none"}` と書くと、衝突形状を作らない。

`collision` にキーを書く場合は、文字列の `mode` で形状を選ぶ。表の「使える欄」はすべて省略できる。`collision` と各欄は JSON オブジェクトで書く。選んだ形状で使えない欄は空の `{}` でも指定できない。

| `mode` | 形状 | 使える欄 |
|---|---|---|
| `none` | 作らない | なし |
| `box` | 箱 | `box` |
| `capsule` | カプセル | `capsule` |
| `sphere` | 球 | なし |
| `convex` | 凸包 | `convex` |
| `compound` | 複数の形状の組み合わせ | `compound` |
| `per_bone_capsules` | 骨ごとのカプセル。骨格付きのモデル専用 | `perBone` と `capsule`（`radiusPercentile` のみ） |
| `triangle_mesh` | 三角形メッシュ。静的なモデル専用 | `triangleMesh` |

次の表の既定値は仮の値。使える欄やその中のキーを省くと、該当する既定値を使う。

| キー | 型と範囲 | 既定値 | 意味 |
|---|---|---|---|
| `mode` | 上の表の文字列 | 節を省くか空にした場合は `none` | 衝突形状の種類 |
| `box.yawOnly` | 真偽値 | `false` | 箱を上下方向の軸の周りでだけ回転させる |
| `box.aabb` | 真偽値 | `false` | 箱の辺を座標軸に平行にする |
| `capsule.axis` | 文字列 `up` または `pca` | `up` | 軸を上方向に向けるか、点の広がりが最大になる方向（主軸）に向ける |
| `capsule.radiusPercentile` | 0 より大きく 1 以下の数 | `0.9` | 軸からの距離を小さい順に並べたとき、半径に使う値の位置を割合で指定する |
| `compound.maxParts` | 1〜32 の整数 | `8` | 分割後の形状の数の上限 |
| `compound.minVolumeRatio` | 0 より大きく 1 以下の数 | `0.8` | 形状の体積に対して中身が占める割合がこの値を下回ると、分割の候補になる |
| `convex.maxVertices` | 4〜256 の整数 | `64` | 凸包の頂点数の上限 |
| `perBone.minWeight` | 0 以上 1 未満の数 | `0.3` | その骨の重みがこの値を超える頂点を使う |
| `triangleMesh.maxTrianglesPerChunk` | 1〜65536 の整数 | `65536` | 1 つの塊に入れる三角形の数の上限。超える分は別の塊に分ける |
| `triangleMesh.maxQuantizationStep` | 0 より大きく 1 以下の数（m） | `0.002` | 頂点の位置を丸める格子の間隔の上限。広い塊は格子の間隔がこの値に収まるまで分ける |
| `triangleMesh.maxLeafTriangles` | 1〜16 の整数 | `4` | 衝突判定に使う木で、末端の各節に入れる三角形の数の上限 |
| `triangleMesh.surface` | 空文字列または表面の名前 | `""` | `surfaces` にない材質と、材質のない三角形に使う表面。空なら実行時の既定の表面を使う |
| `triangleMesh.surfaces` | オブジェクト（最大 1023 件） | `{}` | glTF の材質の名前をキーにして、表面の名前を指定する |

`box.yawOnly` と `box.aabb` を同時に `true` にはできない。`per_bone_capsules` では骨ごとに主軸を求めるので、`capsule.axis` は指定できない。割合、重み、`maxQuantizationStep` は単精度に変換した後も表の範囲に収まる必要がある。

表面の名前には ASCII の英数字と `_` だけを使い、長さは 1〜64 バイトとする。`surface` だけは空文字列も使える。`surfaces` のキーには空でない文字列を使う。材質の名前には表面の名前の制限はない。`surfaces` は既定の表面と合わせて 1024 件に収まるように、最大 1023 件とする。

`triangle_mesh` では glTF の材質の `doubleSided` にかかわらず、三角形を片面として扱う。骨格つきのモデルに指定すると、出力の一覧だけを求めた場合もエラーになる。

衝突の表は描画の表に合わせる。各三角形の表の向きを 3 頂点の法線の和と比べ、過半数が逆向きならモデルごとに 1 行の警告を出し、cook を続ける。法線の和がゼロの面と面積がゼロの面は数えない。警告が出たら `mesh.winding` を確認する。`axes.mirrorX` で左右を反転するときは `mesh.winding` を `auto` にすると、描画と衝突の両方で頂点順も反転する。

`surfaces` のキーは glTF の `materials` にある名前と UTF-8 のバイト列で照合する。同じ名前の材質には全て同じ表面を使う。一致する材質が 1 件もなければ、そのキーを示して cook を中止する。材質があれば、このメッシュで使っていなくてもよい。材質の指定がない三角形と、材質名がキーにない三角形には `surface` を使う。保存する三角形を順にたどり、表面の名前が初めて現れたときだけ表に加える。

1 枚の三角形が塊に収まらないと `TriangleTooLarge`、頂点が原点から遠すぎて格子の間隔を保てないと `CoordinatesTooFar` になる。必要な間隔が 1 m 以下なら、エラーに示された値を `triangleMesh.maxQuantizationStep` に指定できる。1 m を超える場合は間隔の設定では直せない。大きな三角形は分割するかモデルを縮小し、原点から遠いモデルは原点の近くに移す。

`surfaces` 内の材質名を除き、表にないキーは `UnknownField` になる。同じキーを 2 回書くと、材質名の場合も含めて `DuplicateField` になる。型の誤りは `InvalidType`、`mode` の指定漏れ、範囲外の値、名前の規則に合わない文字列、使えない欄や組み合わせは `InvalidValue` になる。

次の例では骨ごとにカプセルを当てはめる。骨の重みが 0.4 を超える頂点を使い、軸からの距離を小さい順に並べて 95% の位置にある値を半径にする。

```json
{
  "version": 1,
  "collision": {
    "mode": "per_bone_capsules",
    "capsule": {"radiusPercentile": 0.95},
    "perBone": {"minWeight": 0.4}
  }
}
```

次の例では静的なモデルに三角形メッシュを指定する。材質が `Rock` なら表面は `Stone`、`Sand` なら `Sand` になる。それ以外の材質や材質のない三角形には実行時の既定の表面を使う。

```json
{
  "version": 1,
  "collision": {
    "mode": "triangle_mesh",
    "triangleMesh": {
      "maxTrianglesPerChunk": 65536,
      "maxQuantizationStep": 0.002,
      "maxLeafTriangles": 4,
      "surface": "",
      "surfaces": {"Rock": "Stone", "Sand": "Sand"}
    }
  }
}
```

衝突形状の資産の `source_hash` には衝突設定を含める。既存の `collision` 節の値だけを変えてもモデルの `source_hash` は変わらない。ただし、設定ファイルの有無も判定に使うため、静的モデルに初めて設定ファイルを追加するとモデルの `source_hash` が変わる。
骨格つきのモデルでは、設定ファイルから中身のある `collision` 節だけを除いたバイト列を使う。`"collision": {}` は空の節として残るため、節を省いた場合とモデルの `source_hash` が異なる。

実行時にソースを直接読む場合は、静的モデルも骨格つきのモデルも衝突形状を作らない。静的モデルで `mode` が `none` 以外なら、読み込みごとに 1 回 `IMPORT_SETTINGS_COOK_ONLY section=collision path=<設定ファイルのパス>` という警告を出す。骨格つきのモデルでは `collision` の書式と値を検査し、正しければこの警告を出さずにモデルを読み込む。

## clip 節（GR78・GR82）

`clip` はクリップの取り込み時の補正を指定する。`--rig-split`、asset-set の skeletal（`kind: model`、`RigSplitCook`）と animation（`RigSingleCook`）が読み込む。キー・既定値は `RigClipAnalysisOptions`（`Library/Core/Private/Animation/RigClipAnalysis.h`）に対応する。

| キー | 型・値 | 省略時の既定 | `--rig-split` の CLI |
|---|---|---|---|
| `root_joint` | string。空でない関節名、UTF-8 で 4096 byte 以下 | 骨格の根の最初の子。子が無ければ根 | `--root-joint <name>` |
| `loop` | `"auto"`・`"true"`・`"false"` の文字列、または bool | `auto` | `--loop auto\|true\|false` |
| `loop_threshold` | number。有限で 0 以上 | 0.01 | なし |
| `authored_fps` | number。有限で正 | 補正なし | `--authored-fps <fps>` |
| `source_fps` | number。有限で正 | 補正なし | `--source-fps <fps>` |
| `time_scale` | number。有限で正 | 1 | `--time-scale <factor>` |
| `analysis` | bool | true | `--no-analysis`（false に当たる） |

未知のキー・重複・型違いはエラーとする。空 object（`"clip": {}`）は省略と同じ。

- fps の補正には `authored_fps` と `source_fps` の両方が必要で、片方だけの指定は `InvalidValue`。時刻の倍率は `time_scale * authored_fps / source_fps`。
- `analysis: false` は単独でだけ指定でき、他のキーと一緒なら `InvalidValue`。CLI の `--no-analysis` も他の解析の指定と併用できない。
- CLI と sidecar の同じキーの値が異なる場合は、対応する理由の名前 `clip_conflict_<キー>` で拒否する。黙ってどちらかを優先しない。値が同じなら受け、片方だけにあるキーはその値を使う。CLI のキーは、既定と同じ値を指定した場合も含め、指定したものを明示とみなす。
- 衝突の理由は `clip_conflict_root_joint`・`clip_conflict_loop`・`clip_conflict_loop_threshold`・`clip_conflict_authored_fps`・`clip_conflict_source_fps`・`clip_conflict_time_scale`・`clip_conflict_analysis`。`loop_threshold` に CLI はなく、ライブラリの呼出側が既定と異なる値を渡したときだけ衝突する。
- 重ねた結果で解析が無効なのに解析の指定がある場合は `clip_analysis_disabled`、fps の片方だけが決まる場合は `clip_fps_pair` で拒否する。
- `root_joint` の名前が骨格に無い場合は、`--rig-split` と asset-set の model では `split_clip_root_not_found`、asset-set の animation では `clip_root_not_found` で拒否する。
- リターゲット（`--retarget-clip`、asset-set の animation の `skeleton_path`/`role_profile`）は非空の `clip` を `retarget_clip_settings` で拒否する。補正は Role Profile の `output_fps`・`loop_mode` が持つ。
- 静的モデル（NVMESH v1 の clustered cook）は非空の `clip` を拒否し、材質の計画の読み込みで `static_model_clip_settings` を返す。旧経路は上記のとおり `UnsupportedFeature` で拒否する。

## audio 節

たとえば `sample.wav` の分類だけを指定する場合は、`sample.wav.import.json` に次のように書く。

```json
{"version": 1, "audio": {"category": "sfx"}}
```

`audio` とその中の `trim`・`normalize`・`loop`・`meta` はいずれも省略できる JSON オブジェクトである。表のドットは入れ子を表す。数値は有限とし、`〜` で示した範囲は両端を含む。

`nvaud.v1.vorbis` では `trim`、`normalize`、`mono_downmix: true`、正の `loop.crossfade_ms` を指定できない。`loop` を指定する場合、`mode` は `none` または `manual` に限る。コメントとの照合やエラー名は [Vorbis の cook](AssetCookWorkflow.md#vorbis-の-cook) を参照。

| `audio` 内のキー | 型と範囲 | 必須の組み合わせと省略時の動作 |
|---|---|---|
| `category` | 文字列 `sfx`・`ambience`・`footstep`・`music`・`ui` | 未指定 |
| `gain_db` | 数値 −120〜120 dB | 0。ヘッダに記録し、波形には掛けない |
| `mono_downmix` | 真偽値 | `false`。`true` ならステレオをモノラルにする |
| `trim.threshold_db` | 数値 −120 以上 0 未満（dBFS） | `trim` があれば必須。節を省くと切り取らない |
| `trim.min_keep_ms` | 数値 0〜600000 ms | 0 |
| `trim.fade_ms` | 数値 0〜10000 ms | 0 |
| `normalize.target_lufs` | 数値 −70〜0 LUFS | `normalize` があれば必須。節を省くと正規化しない |
| `normalize.true_peak_db` | 数値 −60〜0 dBTP | 0。正規化時の true peak の上限 |
| `loop.mode` | 文字列 `none`・`smpl`・`manual`・`auto` | `loop` があれば必須。節を省くと WAV では `smpl`、Vorbis ではコメントからループを読み取る。入力にループがなければ繰り返さない |
| `loop.start_frames`・`loop.end_frames` | 入力音声のフレーム番号を小数点や指数のない整数で指定。`0 ≤ start_frames < end_frames ≤ 2^53−1`。終端は含まない | `manual` では両方必須。他のモードではどちらも指定できない |
| `loop.crossfade_ms` | 数値 0〜60000 ms | 0。`none` では正の値を指定できない |
| `meta.source`・`meta.conversion` | それぞれ空でない文字列。UTF-8 で各 4096 バイト以下 | どちらも任意。元のファイルと変換手順を記録する |

`audio` 内で未知のキーは `UnknownField`、重複は `DuplicateField`、型違い（オブジェクトが必要な箇所も含む）は `InvalidType` で拒否する。範囲外の値、必須キーの欠落、組み合わせの違反は `InvalidValue` になる。設定ファイルの診断には `InvalidSettings:InvalidValue` のように理由が付く。

モデル用の sidecar では `audio` を省くか `{}` にする。それ以外は `UnsupportedFeature` になる。音声用の sidecar では、`units`・`axes`・`origin`・`mesh`・`material`・`clip`・`skinnedLod`・`surfaceSamples`・`repair`・`lod`・`collision` は空のオブジェクト、`materials` は空の配列だけを許す。これらの節に中身があれば `UnsupportedFeature`、型が違えば `InvalidType` になる。

`audio` を省くか `{}` にすると、出力のバイト列と `source_hash` はどちらも設定ファイルがない場合と同じになる。`nvaud.v0.pcm16` で音の設定を指定すると `audio_settings_require_v1` で拒否する。WAV の内容に応じたループのエラーと加工の順序は [音声の cook](AssetCookWorkflow.md#音声の-cook) を参照。

## skinnedLod 節（GR63）

`skinnedLod` はスキンメッシュの LOD の取り込み設定を指定する。読むのは `--rig-split` と asset-set の skeletal（`kind: model`、`RigSplitCook`）だけである。

| キー | 型・値 | 省略時の既定 |
|---|---|---|
| `parts` | 整数 2 つの配列 `[min, max]`。1 ≤ min ≤ max ≤ 256 | `[16, 64]` |
| `targets` | number の配列、1〜8 個。先頭は 1、狭義の減少、各値は有限で 0 より大きく 1 以下。LOD ごとの三角形数の LOD0 に対する比 | `[1, 0.4, 0.12, 0.03]` |
| `thetaRef` | number。有限で 0 < θ ≤ π（3.141592653589793）。スキンの変位の誤差に使う基準の回転角（rad） | `0.5` |

節が object なら取り込みを要求する（`bRequested = true`）。空 object（`"skinnedLod": {}`）も既定値で要求する。節を省略した場合は要求しない。既定値はすべて仮であり、データに応じて変える。

object 以外は `InvalidType`、未知のキーは `UnknownField`、重複は `DuplicateField`。各値の型違いは `InvalidType`、配列の要素数・値の範囲・順序の違反と整数でない `parts` は `InvalidValue`。解析は成功時だけ出力を置き換える。
旧 `ParseSettings` の経路では空 object だけを受理し、非空または他の型は `UnsupportedFeature` で拒否する。

節があると cook が部位に分けて LOD を焼き、NVSKEL の SkinnedMesh に `LODS`・`PART` を足す。書式は [RigSplitV1Wire.md](RigSplitV1Wire.md) を参照する。
LOD を焼くと stderr に `skinned_lod_report=` に続く JSON を 1 行出す。`parts` は部位数、`zero_weight_vertices` は重みの合計が 0 の頂点数、`degenerate_triangles` と `duplicate_triangles` は除去した退化三角形数と重複三角形数である。`lods` は LOD 順の配列で、各要素の `triangles`・`target_triangles` は実際と目標の三角形数、`max_error` は `position_error`（位置誤差）と `skin_error`（スキン誤差）の大きい方を表す。

節が無い cook の出力と `source_hash` は従来と同じである。節を変えると sidecar の bytes が `source_hash` に入っているため再 cook になる。節があるときは算法の印 `norves.skinned-lod.v1` に続けて `MinParts`・`MaxParts`・`Targets` の数・各 `Targets`・`ThetaRef` をこの順で `source_hash` に連結する。印は長さ付き文字列、数と各値の bit 列は 64 bit little endian で、`Targets` と `ThetaRef` は IEEE 754 binary64 を使う。
`skinnedLod` は geometry の正規化 bytes には入れず、hash は sidecar の bytes と cook が足す算法の印で決まる。

## surfaceSamples 節（GR60）

`surfaceSamples` はスキンメッシュの表面の標本を指定する。読むのは `--rig-split` と asset-set の skeletal（`kind: model`、`RigSplitCook`）だけである。

| キー | 型・値 | 省略時の既定 |
|---|---|---|
| `count` | 整数。1〜1048576 | `16384`（仮） |

節が object なら取り込みを要求する（`bRequested = true`）。空 object（`"surfaceSamples": {}`）も既定値で要求する。節を省略した場合は要求しない。
object 以外と `count` の型違いは `InvalidType`、未知のキーは `UnknownField`、重複は `DuplicateField`、範囲外や整数でない `count` は `InvalidValue`。解析は成功時だけ出力を置き換える。旧 `ParseSettings` の経路では空 object だけを受理し、非空または他の型は `UnsupportedFeature` で拒否する。

LOD0 の三角形をバインド姿勢の面積に比例して層別に選ぶ。面積の累積和は double で計算し、固定文字列 `NorvesLib.SurfaceSamples.v1` の FNV-1a 64 を種にした SplitMix64 の上位 53 bit を一様乱数へ変換する。点 i は `(i + r) / count` で三角形を選び、面内は平方根を使った一様な重心座標で選ぶ。同じ入力・設定では決定的な表になる。面積 0 の三角形は選ばず、三角形が無い場合や総面積 0 は失敗する。

重心座標は unorm16 に丸め、合計が 65535 を超えた場合は第 2 成分を補正する。UV はこの量子化後の座標で補間し、各軸を `uv - floor(uv)` で繰り返して、幅・高さを掛けた値の `floor` を texel の座標にする。三角形のサブメッシュの材質 slot から、元の基本色の画像と bake 前の RGB 係数を選ぶ。画像が無ければ白（RGBA 各 255）を使い、係数が 1 でない成分は基本色の cook と同じ sRGB→線形→係数→sRGB の順で焼く。アルファは元 texel の値を保持する。

標本は頂点番号・量子化した重心座標・R が最下位バイトの RGBA8 を持つ 16 byte の record として、NVSKEL role2 の任意節 `SURF` に書く。LOD の表と併用でき、選択に使う索引は LOD0 だけである。

`surfaceSamples` は geometry の正規化 bytes には入れない。hash は sidecar の bytes と算法の印 `norves.surface-samples.v1`、続く `count` で決まる。印は長さ付き文字列、`count` は 64 bit little endian で、`skinnedLod` の hash の後に連結する。節が無い cook の 3 つの payload の出力と `source_hash` は従来とバイト一致する。

## 正規化bytes

モデルの geometry の設定は基本部分の 52 byte に続けて、`repair`（20 byte）、`lod`（42 byte）の順に書く。省略した節と空の object は書かない。
全体の長さは指定がなければ 52 byte、`repair` だけなら 72 byte、`lod` だけなら 94 byte、両方なら 114 byte になる。
構造体のメモリ表現やパディングを直接ハッシュしない。
整数はlittle endian、doubleはIEEE754 binary64のbit列をlittle endianにする。全ての-0を+0へ正規化する。

| offset | 内容 | byte |
|---:|---|---:|
| 0 | schema version u32 = 1 | 4 |
| 4 | Scale binary64 | 8 |
| 12 | Fit: None=0 / Up=1 / Forward=2 / Longest=3 | 1 |
| 13 | FitMeters binary64 | 8 |
| 21 | Up: +X=0 / -X=1 / +Y=2 / -Y=3 / +Z=4 / -Z=5 | 1 |
| 22 | Forward（同じaxis番号） | 1 |
| 23 | mirrorX 0/1 | 1 |
| 24 | Origin: Keep=0 / BoundsCenter=1 / BoundsBottomCenter=2 / SurfaceCentroid=3 / Custom=4 | 1 |
| 25 | OriginOffset X/Y/Z binary64 | 24 |
| 49 | Winding: Keep=0 / Flip=1 / Auto=2 | 1 |
| 50 | flipU 0/1 | 1 |
| 51 | flipV 0/1 | 1 |

`repair` にキーがある場合は次の 20 byte を加える。

| offset | 内容 | byte |
|---:|---|---:|
| 52 | 修復設定のバージョン（`ImportSettingsRepairVersion`）u32 = 1 | 4 |
| 56 | weld u8 0/1 | 1 |
| 57 | removeDegenerate u8 0/1 | 1 |
| 58 | recomputeNormals u8（off = 0 / invalid = 1） | 1 |
| 59 | dropSmallComponents u8（省略 = 0 / 指定 = 1） | 1 |
| 60 | maxTriangles u32（dropSmallComponents 省略時は 0） | 4 |
| 64 | maxAreaRatio binary64（dropSmallComponents 省略時は 0） | 8 |

次の表の offset は `lod` 節の先頭からの位置を示す。節の先頭は `repair` の指定がなければ全体の offset 52、あれば offset 72 になる。

| 節内の offset | 内容 | byte |
|---:|---|---:|
| 0 | 簡略化設定のバージョン（`ImportSettingsLodVersion`）u32 = 1 | 4 |
| 4 | targetTriangles u32（省略時は 0） | 4 |
| 8 | targetRatio binary64（省略時は 0） | 8 |
| 16 | maxError binary64 | 8 |
| 24 | attributeWeights.normal binary64 | 8 |
| 32 | attributeWeights.uv binary64 | 8 |
| 40 | lockBoundary u8 0/1 | 1 |
| 41 | permissive u8 0/1 | 1 |

無効なtyped値は正規化結果Size=0。JSONの空白・キー順・meta変更はbytesへ影響しない。
sidecar無しと明示的な恒等設定は呼出側で区別する。無しなら従来source_hashへ何も連結しない。
cook algorithm versionと長さ前置きのhash連結は後続の接続層で行う。

### collision 節の正規化 bytes

`EncodeCanonicalCollisionSettings` はモデルとは別に衝突設定のバイト列を作る。`none`（節の省略と空のオブジェクトを含む）なら空の列を返す。
それ以外は版番号（u32、値は 1）、`mode`（u8）、下表の値の順に並べる。省略したキーには既定値を使う。

| `mode` | u8 の値 | 続けて書く値（左から順に） |
|---|---:|---|
| `box` | 1 | `yawOnly`、`aabb`（各 u8、偽は 0、真は 1） |
| `capsule` | 2 | `axis`（u8、`up` は 0、`pca` は 1）、`radiusPercentile`（binary64） |
| `sphere` | 3 | なし |
| `convex` | 4 | `maxVertices`（u32） |
| `compound` | 5 | `maxParts`（u32）、`minVolumeRatio`（binary64） |
| `per_bone_capsules` | 6 | `radiusPercentile`（binary64）、`minWeight`（binary64） |
| `triangle_mesh` | 7 | 組み立て方の版番号（u32、値は 1）、`maxTrianglesPerChunk`（u32）、`maxQuantizationStep`（binary64）、`maxLeafTriangles`（u32）、`surface`（文字列）、`surfaces` の件数（u32）、材質名と表面名の組（各文字列） |

三角形メッシュの組み立て方を変えるときは、この形状の資産だけを作り直せるように、共通の版番号を保ったまま組み立て方の版番号を上げる。
文字列は UTF-8 のバイト数（u32）に続けて、そのバイト列を終端の 0 なしで書く。`surfaces` は材質名の UTF-8 のバイト順に並べ、各組を材質名、表面名の順に書く。JSON に書いた順だけが違っても、正規化したバイト列は同じになる。

`AppendCollisionImportSettingsHash` は FNV-1a 64 の計算に、列の長さ（u64、リトルエンディアン）と列の本体を順に加える。空の列なら長さも加えず、入力のハッシュをそのまま返す。

### clip 節の正規化 bytes

geometry の bytes とは別の列とする。`clip` 節が無い場合と空 object の場合は空（0 byte）で、hash に何も連結しない。同じ入力に対して、clip 用の連結が追加される前と `source_hash` は同じである。

並びは little endian とし、double は IEEE754 binary64 の bit 列、`-0` は `+0` に正規化する。

1. schema version: u32 = 1。
2. `Keys`: u32。指定されたキーのビットを立てる。`root_joint = 1 << 0`、`loop = 1 << 1`、`loop_threshold = 1 << 2`、`authored_fps = 1 << 3`、`source_fps = 1 << 4`、`time_scale = 1 << 5`、`analysis = 1 << 6`。
3. 以下は指定されたキーだけをビットの順に並べる。
   - `root_joint`: u32 の byte 長 + UTF-8 の bytes。
   - `loop`: u8（auto = 0 / true = 1 / false = 2）。
   - `loop_threshold`・`authored_fps`・`source_fps`・`time_scale`: それぞれ binary64。
   - `analysis`: u8（0 / 1）。

`AppendClipImportSettingsHash`（公開ヘッダ `Library/Core/Public/Resource/ClipImportSettings.h`）は、非空の節があるときだけ、u64 LE の byte 長と上記 bytes を FNV-1a 64 で連結する。`--rig-split`・asset-set の model は解析の設定の後に、asset-set の animation は依存の指紋（sidecar の bytes を含む）の後に連結する。節を変えると `source_hash` が変わり、再 cook になる。空の節が clip 用の追加連結を生じさせないことと、animation の依存指紋に含まれる sidecar の bytes の変更が別に影響することは区別する。

### audio 節の正規化 bytes

`EncodeCanonicalAudioSettings` は、版（u32 の 1）、指定したキーを示す `Keys`（u32）、次の表でビットが立っている行の値を上から順に並べる。既定値と同じ値を明示してもビットは立つ。複数バイトの数はリトルエンディアンで、浮動小数点数は IEEE 754 binary64 とし、`-0` は `+0` にそろえる。

| ビット | キー | 書き込む値と順序 |
|---:|---|---|
| 0 | `category` | u8。`sfx` = 1、`ambience` = 2、`footstep` = 3、`music` = 4、`ui` = 5 |
| 1 | `gain_db` | binary64 |
| 2 | `mono_downmix` | u8。`false` = 0、`true` = 1 |
| 3 | `trim` | `threshold_db`、`min_keep_ms`、`fade_ms` の順に各 binary64 |
| 4 | `normalize` | `target_lufs`、`true_peak_db` の順に各 binary64 |
| 5 | `loop` | `mode` は u8（`none` = 0、`smpl` = 1、`manual` = 2、`auto` = 3）。続いて `start_frames` と `end_frames` を各 u64、`crossfade_ms` を binary64 |
| 6 | `meta.source` | UTF-8 のバイト数（u32）、文字列のバイト列 |
| 7 | `meta.conversion` | UTF-8 のバイト数（u32）、文字列のバイト列 |

`trim`・`normalize`・`loop` の中で省いた値には 0 を書く。`Keys` が 0 なら版も含めて 0 バイトとなる。`audio` の省略、`"audio": {}`、`"audio": {"meta": {}}` がこれに当たる。

v1 の `source_hash` は入力の WAV または Ogg ファイル全体から FNV-1a 64 で求める。`AppendAudioImportSettingsHash` はその計算に、正規化した設定のバイト列の長さ（u64、リトルエンディアン）とバイト列本体を順に加える。バイト列が空なら長さも加えない。`audio.meta.source` と `audio.meta.conversion` の変更はハッシュに反映する。ルートの `meta`、JSON の空白やキーの順序は反映しない。[依存の判定](CookDependencySnapshot.md) では設定ファイル全体を使う。

## 共有geometry変換（GR78）

ImportTransformはinterleaved頂点の位置float3・法線float3・UV float2とuint32 indexを受けるprivateな無確保処理。
strideとfield offsetでlayoutを渡し、他のfieldやpaddingは変更しない。頂点/indexの全spanは非交差で、呼出中は不変入力とする。

- up/forwardをtargetの+Y/+Zへ写す右手直交基底を作り、mirrorXはtarget Xへ別に掛ける
- units.fitは軸変換後boundsのup=Y、forward=Z、longest=最大extentでmetersへ合わせる。選択軸のextentが0なら失敗
- bounds_centerはbounds中心、bounds_bottom_centerはXZ中心とminYを原点へ移す。surface_centroidは面積重みの重心を原点へ移す（方式は「表面重心の精度」を参照）。総面積0はDegenerateSurfaceで失敗する
- custom.offsetは軸/scale適用後に加える平行移動量。ソース内のpivot指定ではない
- 演算はdouble。P' = (R×P − Pivot) × Scale + Offset と評価し、巨大な中間平行移動行列を作らない。floatへは最後に一度だけ変換する
- 法線は正の一様scaleで逆転置のscale成分が正規化時に消えるため、直交rotation/mirrorを適用して単位化する。3 成分がすべて 0 の法線は、`repair` で法線の作り直しを指定したときだけ (0, 0, 0) のまま通し、それ以外は拒否する。非有限の法線は常に拒否する。
- UVはflipU/flipVに応じ1−u / 1−v。windingは既存glTF→engineの反転後を基準とし、keepは追加反転なし、flipは常に追加、autoはmirrorX時だけ追加する
- 全layout/index/位置/変換後のfloat表現可能性を検証してから書込passへ進む。失敗時は頂点もindexも非変更。位置の非ゼロ値が乗算またはfloat変換で0へunderflowする場合も拒否する
- 非整列byte storageはmemcpyで読み書きする

骨格のIBM/animation等の一様scaleと静的cooker/looseへの挿入は、下記の接続契約に従う。

表面重心は静的メッシュのcookとlooseで有効。骨格ではSupportsSkeletalScaleImportがOrigin == Keepを要求するため拒否する。

## 表面重心の精度

原点は軸/鏡像変換後・scale前の空間で求める。適用順はbounds_centerと同じく、
P' = (R×P − Pivot) × Scale + Offset とする。ImportTransformOutcome::SurfaceAreaは同じ空間の総面積を返す。

- ExactSumは2^-1074を単位とする2の補数の多倍長整数。uint64のlimb 34本（2176ビット）の固定配列で、binary64の全範囲と2^64回分の加算の余裕を持ち、追加確保はない。加算順に依らず正確な和を保持し、doubleへ戻すときだけround-to-nearest-evenで1回丸める。
- SurfaceWeightは各面の外積の各成分を6つの積の正確な和から1回だけ丸め、w = hypot(|cx|, |cy|, |cz|)を求める。float×floatの積はdoubleで正確で、wは面積の2倍。頂点の巡回は同じ6項の並べ替え、巻きの反転は符号の反転になるため、wはビット単位で一致する。
- 各軸のモーメントΣ w·vは、各面の3頂点について積とfmaの残差の2項を正確に足す。float座標の範囲では残差も正確に表せる。3·Σwも同じ方式で正確に足す。
- 原点 = round(Σ w·v) ÷ round(3·Σw)、総面積 = round(Σw) / 2。面の順・面内の巡回・巻きの反転によらず、原点・総面積・変換後の頂点がビット単位で一致する。
- 総面積0（全ての面が縮退）はDegenerateSurfaceで失敗し、bounds_center等へ置き換えない。和や丸めの結果が非有限、またはdoubleへ戻せない場合はUnrepresentableで失敗する。失敗時は頂点もindexも変更しない。

和そのものの誤差は0。累算後の丸めはΣw・Σ w·v・3·Σwの各1回と原点の最後の割り算1回で、
原点の相対誤差の目安は約1.5 ulp。相殺で原点が小さくなる場合も、モーメントを丸めるときの相対誤差0.5 ulpが
そのまま効くため、原点の大きさに対して数ulpとなる。ここでroundはdoubleへの丸めを表す。

これとは別に残る誤差は、面ごとの重みwの丸め（外積の各成分で0.5 ulp、hypotで約1 ulp）。
各面の重みの相対誤差をε（数ulp）とすると、原点の移動は高々ε × max|v − 原点| ≲ ε × 2·max|座標|。
したがって絶対誤差の上限の目安は「最大の座標の大きさ × 数ulp」となる。

表面重心は、面順・巡回・巻きの反転で原点・総面積・変換後頂点のビットを変えない。
総面積0では失敗し、頂点/indexを変更しない。

## 設定file選択とsource_hash連結の基盤

ImportSettingsFileはソース全名へ.import.jsonを追加する。拡張子を置き換えない。
明示OverridePathがあればそちらを使用し、不在なら失敗。bRequiredも不在を拒否する。
bDisabledは読込をせず恒等設定へ戻すが、required/overrideと同時指定した場合はInvalidOptions。
自動探索のfile不在だけを恒等として扱い、権限/状態取得失敗・directory・dangling linkは無視しない。

設定fileは通常fileか確認し、最大1MiBまで読む。UTF-8 BOMは除去し、NUL・切断/読込時の増大・不正JSON・不正設定を拒否する。
失敗時はLoadedImportSettingsを変更しない。確保例外は伝播する。
symlink先の通常fileは許すが、競合書換えに対するatomic snapshotやfilesystem sandboxではない。
読み込んだPath/bPresentを返すので、接続層が採用設定をログへ示せる。

`AppendImportSettingsHash` は既存の FNV-1a 64 の状態に、正規化 bytes の長さ（u64 LE、52、72、94、114 のいずれか）、その長さの正規化 bytes、`ImportCookAlgorithmVersion`（u32 LE、値は 1）を順に連結する。
既存hash値自体をもう一度byte化してhashし直す処理ではない。
sidecar無しでは設定やalgorithm versionに依らず既存hashをそのまま返す。
有りの不正typed設定は失敗する。将来algorithmの意味が変わるときはversionを更新する。

Windowsの自動不在判定はraw system errorのFILE_NOT_FOUND/PATH_NOT_FOUNDだけを許可する。
MSVCのfile_type::not_found/errc写像は不正名やnetwork path障害も含むため、それだけでは設定無しと判断しない。
根拠: Microsoft STLのfilesystem（symlink_statusはraw errorを保持）とxfilesystem_abi.hの不在分類。
https://github.com/microsoft/STL/blob/main/stl/inc/filesystem
https://github.com/microsoft/STL/blob/main/stl/inc/xfilesystem_abi.h


## 静的cook/looseへの接続

静的モデルのgeometry抽出後、cluster/bounds生成前に同じLoadImportSettingsFileとApplyImportTransformを呼ぶ。
sidecar無しまたはdisabledは変換を一切呼ばず、旧geometryとsource_hashを保持する。
明示的な恒等sidecarはgeometryを共有変換へ通し、設定有りとしてhashを連結する。

CookGltfToNvmeshとprivate CPU staging入口の末尾optional optionsでoverride/disabled/requiredを渡せる。
通常GLTFAnalyzerのsync/asyncは自動探索を使う。これらは同期呼出中にだけoptionsを借用し保持しない。
既存の静的モデルcookは自動sidecarを読み、下記のCLI設定選択で上書き/必須化/無効化できる。
cooker結果は採用path/present/settings hashを所有し、Mainはsidecar診断を出す。looseはgltf_import_settingsへ同じ情報を記録する。

新しいmodel source_hashは元source/外部bufferの旧FNV stateに設定を連結する。
geometryだけの設定では埋込み画像bytesとtexture source_hashは変えない。
NVMESH形式と既存材質は変更しない。失敗時はcandidateを公開しない。
設定適用後に既存float演算でbounds/coneが非有限になる場合も、looseは公開前に拒否する。

glTF/GLBとも、設定無し/恒等/disabledではpayloadを維持する。修復も簡略化も指定しない場合は cook と loose で設定適用後の頂点・index・bounds を揃える。
metaや書式だけの変更ではhashを変えない。不正scale・fit退化・巨大scaleの拒否時は既存出力を保持する。

自己完結GLB/data URIのcook APIはsource locatorが空でも従来どおり使用できる。
その場合auto探索は設定無しとし、旧payload/hashを保つ。requiredは失敗し、明示overrideは読み込む。
通常file loader自体の「空source/overrideはInvalidOptions」という契約は変更しない。

## 設定正本の上書き防止

音声・モデル・メッシュ列の cook では、読み込んだ sidecar と同じファイルをパッケージやマニフェストの出力先に指定できない。自動で見つけたファイルも `--import-settings` で指定したファイルも保護する。静的モデルでは派生テクスチャのパッケージも検査する。
メッシュ列では `--out` と `--manifest` の両方を、列の記述ファイル、各フレームのファイル、そこから参照する外部バッファや画像とも照合する。外部ファイルは glTF の読み込みで使える相対 URI が指す既存の通常ファイルが対象になる。

書き込む前に `weakly_canonical` で正規化したパスを比較する。Windows では大文字と小文字を区別しない。ハードリンクで同じファイルを指す場合も `filesystem::equivalent` で検出する。検査と書き込みの間に別の処理がパスを差し替えた場合は、上書きを防げないことがある。

## メッシュ列の取り込み設定

[連番の glTF から形が変わるメッシュの列を焼く](AssetCookWorkflow.md#連番の-gltf-から形が変わるメッシュの列を焼く)ときは、必要に応じて列の記述ファイルの隣に `<記述ファイル名>.import.json` を 1 つ置く。例えば `--input sequence.json` なら `sequence.json.import.json` を読む。次は cm で書き出した列をメートルに直す例である。

```json
{
  "version": 1,
  "units": { "scale": 0.01 }
}
```

各フレームのノードの変換を反映してから、すべてのフレームに同じ `axes`、`units`、`origin`、`mesh.winding` の設定を適用する。
軸を変換した後、全フレームの頂点を囲む箱を求める。空のフレームは境界に影響しない。
`units.fit` はこの箱の寸法から列全体の倍率を一度だけ決める。指定した軸の長さが 0 なら失敗する。
`origin.mode` が `bounds_center` ならこの箱の中心、`bounds_bottom_center` なら底面の中心が列全体の原点になる。
速さにも軸の変換と長さの倍率を適用する。原点の移動は加えない。

- `origin.mode` には `surface_centroid` を指定できない。`mesh.flipU` と `mesh.flipV` は有効にできない。
- `repair`、`lod`、`material`、`clip`、`audio`、`skinnedLod`、`surfaceSamples` は省くか空のオブジェクトにする。`materials` は指定できない。列の描き方は列の記述ファイルの `material` で選ぶ。
- `collision` は省くか空のオブジェクトにする。`mode` を書く場合は `"none"` だけを指定できる。

自動探索では `f0008.glb.import.json` のようなフレームごとの設定があると停止する。設定の有無を確認できない場合も停止する。
`--require-sidecar` だけを付けた場合も自動探索する。`--import-settings` で列の設定を明示した場合と `--no-sidecar` で設定を無効にした場合は、フレームの隣を調べない。

## 静的モデルの最小設定例

Dog.glbの隣のDog.glb.import.jsonへ置く例。sourceの上/前方向が+Y/+Zである場合に限る。
高さを0.6mへ合わせ、XZ中心と足元を原点へ移す。headの向きの符号はモデルを見て作者が決める。

```json
{
  "version": 1,
  "units": { "fit": { "axis": "up", "meters": 0.6 } },
  "axes": { "up": "+Y", "forward": "+Z", "mirrorX": false },
  "origin": { "mode": "bounds_bottom_center" },
  "mesh": { "winding": "auto", "flipU": false, "flipV": false }
}
```


## 骨格の一様scale/fit

現行NVSKEL形式を変えず、骨格decoder（raw GLB/JSON・legacy String・AnalyzeSkeletal）とcookerへ同じ設定を適用する。
対応は正の一様scale/fitだけ。up=+Y/forward=+Z、mirrorX=false、origin=keep、winding=keep、UV反転無しを要求し、
他の指定は未対応として拒否する。表面重心は引き続き拒否する。

- 頂点位置XYZをs倍
- 全jointの逆バインド行列の平行移動（flat index12〜14）をs倍
- 全clipのTranslationチャンネルのXYZをs倍。time/WとRotation/Scaleチャンネルは不変
- MeshNodeGlobalTransformの平行移動をs倍。全行列の線形成分は不変
- 法線・UV・joint名/階層/indices/weightsは不変

これは行ベクトル規約の単位変更に相当する。変換中のdataは未公開candidateなので、途中のoverflow/underflowで部分結果を返さない。
scale/fitの倍率式とfloatへの安全な倍率変換は共有primitiveを使う。
fitはmesh-nodeの線形変換後に測ったasset内boundsのextentを使い、平行移動は除外する。
Scene上の所有Entityのworld変換は含めない。非identityのmesh-node scaleも二重適用しない。

cookerは設定を一度だけ読み、同じLoadedImportSettingsをdecoderへ渡してgeometryとhashの食違いを防ぐ。
Core decoderは呼出中のみ借用し、結果へ設定pointerを保持しない。引数省略時はsource隣を自動探索する。
空source locatorの自己完結入力はauto設定無し、cookerのrequiredは失敗、明示overrideは採用する。
設定無し/disabledは旧payload/hashを維持する。Mainの骨格出力も採用sidecarへのaliasを事前に拒否する。

raw/legacy/loose/GLB/cookerで設定の意味を揃え、恒等/disabledやmetaのみの変更ではpayload/hashを変えない。
fitではmesh-node scaleを考慮し、対象外のfieldと拒否時の既存出力を保持する。
一様scaleは各時刻の変形結果へ1回適用し、法線を変えない。CLIは設定正本をpackage/manifestで上書きする要求を拒否する。

## CLIの設定選択

単体の cook では `--kind model`、`--kind audio`、`--kind world --format nvvat.v0` で次の 3 引数を使える。ほかの種別での指定、同じ引数の重複、空のパス、フラグへの値の指定は拒否する。

- `--import-settings <file>` または `--import-settings=<file>` で自動探索に代えて読むファイルを指定する。相対パスは作業ディレクトリを基準とし、指定したファイルがなければ失敗する。
- `--require-sidecar` を付けると自動探索でも設定ファイルが必須になる。`--import-settings` と併用できる。
- `--no-sidecar` は設定ファイルを読まない。ほかの 2 引数とは併用できない。

静的モデル・骨格・音声・メッシュ列の cook はこの 3 引数で指定した条件を共通の設定ファイル読み込み処理に渡す。

`--skip-if-unchanged` は `--kind model` 専用で、下記の cook 前の入力照合を使う。`--inspect <file>` は書き込みを伴わない診断専用の指定で、cook 用の引数とは併用できない。

## cook前の入力照合

`FingerprintModelCookSource` は JSON、コンテナ、バッファ、設定を検証し、入力の指紋を計算する。
通常の cook と同じ方法で設定ファイルを選び、正規化した設定を使う。
ハッシュの計算には BOM を含む入力ファイル全体と、宣言した長さを超える分も含む外部バッファ全体を使う。

- nvmesh v0 では材質が参照する画像を調べ、既定では外部画像も読む。AO と金属度・粗さが別の画像なら、両方を復号して ORM（AO・粗さ・金属度を 1 枚に詰めた画像）を作る。AO の画像しかない場合は、AO を復号し、粗さと金属度の係数を使って ORM を作る。ただし、どちらの場合も `--model-external-images=reference` を指定し、AO の画像か金属度・粗さの画像のどちらかが外部画像なら、ORM を作らず、画像も復号しない。AO と金属度・粗さが同じ画像の場合や、金属度・粗さの画像しかない場合は復号しない。
- nvmesh v1 の clustered では外部画像も読み、ORM に使う AO と金属度・粗さの画像を復号する。OPAQUE 材質の基本色を BC7 で焼く場合は、基本色の画像も復号してアルファを調べる。`--model-textures=rgba8` を指定すると、基本色のアルファを調べるための復号は行わない。ただし、同じ画像を ORM にも使う場合は、ORM を決めるために復号する。
- 旧 NVSKEL の骨格モデルでは材質が参照する画像を特定せず、復号もしない。

静的モデルでは通常の cook と同じ方法で出力する全画像を特定し、各画像の index、論理パス、形式、source hash だけを結果に保存して返す。画像のバイト列は返さない。
どの形式でも形状の展開・変換・クラスタ化や package の生成は行わない。
そのため成功は入力modelのcook可能性を保証せず、cache missなら通常cookの検証が必要。
失敗時は既存結果を保持する。sourceと設定は安定したfilesystemを前提とし、競合変更のatomic snapshotではない。

既存native束へglTF/GLB/data URI・設定有無/変更/meta/disabled・外部buffer余剰・骨格・
embedded画像のcook結果との照合と失敗保持を追加する。これらはWindows依存により未実行で、
native実行でのhash同値確認は別途必要。

## 未変更モデルの再cook省略

modelの `--skip-if-unchanged` は上記preflightの後、既存manifestの同じlogical_path/kind/variantを照合する。
既存のマニフェストに不正な `provenance` があると、該当する `logical_path` と理由を標準エラー出力に表示し、何も書き込まずに中止する。
source hashだけでなくformat・entry name/type・cooked version・要求package pathも一致が必要。
実packageを全量読み、NVPACK構造/entry hash/実payload hashとNVMESH/NVSKELの内部構造を確認する。
モデルの cook が出力する全画像（埋め込み画像、既定で焼く外部画像、合成などで作る派生画像）を照合する。
派生画像には合成した ORM やアルファを 255 にそろえた `.opaque.rgba8` がある。
各画像について、manifest の source hash、形式、variant（`default`）、画像番号から決まる package のパスを照合する。
NVTEX の内部構造に加え、manifest の形式に対応する画素形式（BC7・BC5・RGBA8 など）と色空間を確認する。
画像やモデルが欠けているか破損していれば、通常の cook に戻る。

nvmesh v0 に `--model-external-images=reference` を指定すると、外部画像は焼かない。
この場合は `--skip-if-unchanged` を付けても指紋を計算する前に照合を打ち切り、モデルを必ず焼き直す。

モデルの再 cook を省略するときは `AssetCook skipped unchanged model` を表示する。
省略が決まる前に、上の節で述べた指紋の計算で画像を復号することがある。
形状の cook とクラスタ化は行わない。衝突形状も更新する必要がなければ、package と manifest には書き込まず、更新時刻を保ったまま終了コード 0 を返す。
衝突形状の package だけが古いか欠けていれば、その package と manifest を書き換え、衝突形状が不要になった場合は manifest から参照だけを削除する。
miss時の既存manifest保護や出力path衝突規約は従来のcookへ引き継ぐ。
FNV64と安定したfilesystemを前提とするcache照合であり、競合変更/攻撃的hash衝突への認証機構ではない。

cache本体とCLIはWindows依存により未実行。

## 幾何診断の計測契約

診断kernel `InspectGeometry` は、変換前のpositions/normalsと三角形indexからbounds・軸長・最長軸、
頂点/三角形/位置溶接後頂点/成分/ゼロ法線の数を返す。最長軸が同値ならX→Y→Zの順で選ぶ。
溶接はfloatの数値完全一致（+0/-0は同じ）で、epsilon丸めはしない。成分は三角形の頂点共有による連結を数え、
未参照の溶接頂点も孤立成分に含める。ゼロ法線は3成分が厳密に0の場合だけで、微小値はゼロ扱いしない。
sourceは不変で、独立workspaceを用いてsort/union-by-rankとpath compressionを行う。
非有限値、不正index、workspace不足/重複は拒否し、失敗時の計測結果を保持する。

診断kernelは下記CLIから共有する。

## 画像診断の計測契約

`InspectImage` はPNG/JPEGを既存stbで展開し、幅/高さ/decoded channel数/8または16bitと、
各channelの整数sampleのmin/max/meanを返す。16bit PNGは16bitとして取得し、8bitへの縮約や
色空間の線形化を行わない。JPEGはstbのdecoded色成分に対する統計で、元の圧縮成分の統計ではない。
画像は1枚ずつ処理し、展開前のinfoで最終pixel payloadの512MiB上限を検査する。stb内部の作業領域/IDAT inflateを含む
総メモリの制限や敵対入力のsandboxではない。decoded storageは呼出中だけ所有し、
失敗時の出力は保持する。対応外形式は明示拒否し、source画像に書き込まない。


## --inspect の使用と範囲

`AssetCook --inspect <model.gltf|model.glb>` または `--inspect=<file>` は、cookの必須引数なしで診断する独立mode。
余分な引数/cook出力先/設定指定との混在は拒否する。source、外部buffers/画像だけを読み、sidecarは読まない。
package、manifest、sidecarの作成/変更は行わず、全診断が成功した場合だけstdoutへ値を出す。

現行static profileと同じ単一mesh/primitiveのindexed TRIANGLES、float POSITION/NORMAL/UV、u16/u32 indicesが対象。
sparse/圧縮/必須拡張/複数primitiveなどの未対応入力は明示拒否する。診断空間はmesh-localの変換前であり、
node/worldやimport設定の適用後ではない。全images/materialsを配列順に診断し、未使用項目も含める。
外部画像は共有URI/containment規則でsource隣から読み、PNG/JPEGだけを診断する。

材質はcore PBRのbaseColor/metallic/roughness/emissive、alphaMode/alphaCutoff/doubleSided、normal scale/occlusion strength、
任意のKHR_materials_emissive_strength係数を原値/規定値として表示する。描画やcookへの材質取り込みを有効化する変更ではない。
他拡張の見た目全体を再現する診断やglTF完全validatorではない。
値域と規定値はKhronosの [material schema](https://github.com/KhronosGroup/glTF/blob/main/specification/2.0/schema/material.schema.json) と
[PBR schema](https://github.com/KhronosGroup/glTF/blob/main/specification/2.0/schema/material.pbrMetallicRoughness.schema.json) に合わせる。
alphaCutoffは1超も受理し、normal scaleは有限の負値もそのまま表示する。

+Yを仮のupとした水平X/Zのforward候補を軸長順で2つ示すが、符号はmanualと明記する。
stdoutのimport.json叩き台は恒等設定のみで、実寸と向きは作者の目視/指定で埋める。source隣へ自動保存しない。

native統合はWindows.hにより未確認、実物4本も未配置のため未照合。
