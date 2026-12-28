# NVCOLv0 衝突形状

NVCOL v0 は、取り込み時にモデルへ当てはめた衝突形状（球・箱・カプセル・凸包）を格納する。描画用の NVMESH から分けることで、メッシュの簡略化、LOD、クラスタの再構築と独立して衝突形状を更新できる。静的な形状と骨ごとのカプセルを同じ形式で扱え、NVMESH の版を上げずに済む。

すべての数値はリトルエンディアン。位置とサイズの単位はバイトで、ファイル内の絶対位置は NVCOLv0 本体の先頭から数える。浮動小数点数は IEEE 754 の単精度（`f32`）。

## パッケージでの運び方

| 項目 | 値 | 内容 |
|---|---|---|
| エントリの FourCC | `Col0` | `CookedCollisionFormatV0::PackageEntryType` |
| マニフェストの `format` | `nvcol.v0.shapes` | `CookedCollisionFormatV0::ManifestFormat` |
| 論理パス | `<モデルの論理パス>.collision` | 対応するモデルの論理パスに `.collision` を付ける |
| マニフェストの `kind` | `collision` | `AssetKind::Collision` に割り当てる番号は 9 |

衝突形状はモデルとは別のパッケージに格納する。静的モデルと `--asset-set` の骨格つきモデルではエントリ名を `__collision__` とし、`--rig-split` では衝突形状の論理パス（`<メッシュの論理パス>.collision`）をそのまま使う。

エントリには NVCOLv0 本体を丸ごと格納する。`ParseCookedCollision` と `SerializeCookedCollision` はこの本体のバイト列を扱う。

## 実行時の読み込み

GameThread で `LoadCollisionAsset(registry, assets, logicalPath)` を呼ぶと、クック済みの衝突形状を同期で読み込む。初回の読み込みでマニフェストに該当する `collision` の行がなければ、ばらのファイルを読まずに `NotCooked` を返す。`LoadCollisionAsset` は `InvalidPath` と `NotCooked` では警告を出さず、それ以外の失敗では `COLLISION_ASSET_LOAD_FAILED` を 1 回出す。

`ResourceRegistry` のキーには `AssetPath::Normalize` で正規化した論理パスを使う。同じパスの形状が読み込み済みなら、ファイルを読まずに同じ `CollisionAssetResource` の共有ポインタを返す。`Unload()` 後も登録が残っていれば、同じリソースに形状を読み直す。読み込みに失敗すると、戻り値の `Resource` は null になり、登録簿に新しい項目は残らない。読み直しに失敗したリソースは空のままになる。

`GetShapes()` は `JointName` が空の形状を、`GetBoneShapes()` は関節名が付いた骨ごとの形状を返す。どちらも資産内の順序を保つ。凸包の頂点と平面はそれぞれ `GetConvexVertices(shape)` と `GetConvexPlanes(shape)` で参照できる。

各 `Span` はリソースが生きていて `Unload()` されるまで有効。すべての呼び出し側が共有ポインタを手放すと、`CollectGarbage()` がリソースを解放して登録簿から外す。

## 散布の種での使い方

種の表で `ScatterSpeciesBinding::CollisionAsset` に衝突形状の資産の論理パスを指定する。同じ種に NVSCT で手書きした形も指定すると、`ScatterSystem::Load` は失敗する。

物理では骨に属さない形だけを使い、個体の位置・向き・等方拡大に合わせて配置する。凸包の頂点数が実行時の上限（64 頂点）を超える場合、その資産は使えない。ナビの足跡は NVSCT で手書きした形だけから作るため、資産を指定した種は対象外となる。

衝突形状の資産を使えないときは、その種に当たりを付けない。散布を読み込んでから外すまで、資産の読み込みは種ごとに 1 回だけ試みる。警告も読み込み側と散布側を合わせて種ごとに 1 回だけ出す。通知の受け手を外して戻しても、別の受け手に替えてから元に戻しても、同じ受け手を付け直しても、読み込みと警告は繰り返さない。散布側は `SCATTER_COLLISION_ASSET_UNAVAILABLE` を種ごとに 1 回記録する。読み込み側がすでに警告を出した場合は情報（`INFO`）、それ以外は警告（`WARNING`）として記録する。資産システムの準備が整う前に登録されたチャンクの種も同じ扱いになる。

物理モジュールは散布を外したときと、通知の受け手を外すか替えたときに、使えた資産の共有ポインタを手放す。元の受け手が戻ると、チャンクの登録時にその資産を読み直す。受け手がいない間に散布を外すと、その散布で資産を使えなかった種の記録は物理モジュールをエンジンから外すまで残る。物理モジュールを外すと使えなかった種の記録はすべて消え、入れ直すと読み込みと警告の回数を種ごとに数え直す。

## 座標と寸法

形状の値は、取り込み時の変換（拡大を含む）を焼き込んだ資産空間で持つ。骨格つきのモデルでは、骨ごとの形状も含め、バインド姿勢のメッシュの座標系で位置と向きを表す。実行時の Entity の拡大に取り込み時と同じ拡大を含めると二重に掛かるため、取り込み時の拡大は一度だけ適用する。

`Position` は資産空間での形の中心。`Rotation` は成分順 `(x, y, z, w)` の四元数 `q`。`Math::Quaternion::operator*(Vector3)` が局所ベクトルを資産空間の向きへ回す。単位四元数では `q v q⁻¹` であり、演算子は `q` の共役を使う。形の局所座標 `p` は `Position + Rotation * p` で資産空間に移す。

| `Kind` | 値 | `Dimensions` の `(x, y, z)` |
|---|---:|---|
| `Sphere` | 0 | `(radius, 0, 0)`。半径は正 |
| `Box` | 1 | 局所 X・Y・Z 軸それぞれの半寸法。全成分が正 |
| `Capsule` | 2 | `(radius, halfHeight, 0)`。半径は正、半高は 0 以上 |
| `Convex` | 3 | `(0, 0, 0)`。形状は頂点と平面で表す |

カプセルの軸は局所 +Y。`halfHeight` は形の中心から両端の半球の中心までの距離で、局所 Y 方向の全長は `2 * (halfHeight + radius)`。

関節名は骨ごとの形状を関節に結び付ける。骨ごとのカプセル当てはめで球に切り替わった場合、その球にも関節名が付く。空の名前は関節なしを表す。読み手・書き手は形の種類を問わず有効な名前を受理する。

## ヘッダ（96 バイト）

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | u8[8] | Magic | `N V C O L v 0` の 7 文字と終端の 0 |
| 8 | u32 | HeaderSize | 96 |
| 12 | u16 | VersionMajor | 0 |
| 14 | u16 | VersionMinor | 0 |
| 16 | u32 | EndianMarker | `0x01020304` |
| 20 | u32 | Flags | 予約。0 |
| 24 | u64 | FileSize | ファイル全体の実バイト数 |
| 32 | u64 | PayloadHash | 位置 96（HeaderSize）からファイルの終端（FileSize）までのペイロードの FNV-1a64。ヘッダは含めない |
| 40 | u32 | ShapeCount | 形の件数。1..4096 |
| 44 | u32 | ShapeRecordSize | 72 |
| 48 | u32 | ConvexVertexCount | 凸包の頂点の総数 |
| 52 | u32 | ConvexPlaneCount | 凸包の平面の総数 |
| 56 | u32 | StringTableSize | 文字列表のバイト数 |
| 60 | u32 | Reserved0 | 予約。0 |
| 64 | u64 | ShapeTableOffset | 形の表の絶対位置。96 |
| 72 | u64 | ConvexVertexOffset | 凸包の頂点表の絶対位置 |
| 80 | u64 | ConvexPlaneOffset | 凸包の平面表の絶対位置 |
| 88 | u64 | StringTableOffset | 文字列表の絶対位置 |

`ComputeCookedCollisionPayloadHash` は、ヘッダの直後からファイルの終わりまでの範囲 `[HeaderSize, FileSize)` に FNV-1a64 を適用する。初期値 `0xcbf29ce484222325` に各バイトをファイル順に XOR し、その都度 `0x100000001b3` を掛けて下位 64 ビットを保つ。区画間の詰め物と区画内の予約欄を含み、ヘッダの欄はすべて対象外とする。

## 形の表（1 件 72 バイト）

位置は各レコードの先頭から数える。添字は 0 から始まる。

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | u8 | Kind | `CookedCollisionShapeKind` の値 |
| 1 | u8[3] | Reserved0 | 予約。全バイト 0 |
| 4 | u32 | JointNameOffset | 文字列表の先頭からの位置。名前が空なら 0 |
| 8 | u32 | JointNameLength | 名前の UTF-8 バイト数。名前が空なら 0 |
| 12 | f32[3] | Position | 中心の `(x, y, z)` |
| 24 | f32[4] | Rotation | 四元数の `(x, y, z, w)` |
| 40 | f32[3] | Dimensions | 種別ごとの寸法の `(x, y, z)` |
| 52 | u32 | ConvexVertexFirst | 頂点表の開始添字。`Convex` 以外は 0 |
| 56 | u32 | ConvexVertexCount | 頂点数。`Convex` 以外は 0 |
| 60 | u32 | ConvexPlaneFirst | 平面表の開始添字。`Convex` 以外は 0 |
| 64 | u32 | ConvexPlaneCount | 平面数。`Convex` 以外は 0 |
| 68 | u32 | Reserved1 | 予約。0 |

## 区画の配置

ヘッダ、形の表、凸包の頂点表、凸包の平面表、文字列表の順に並ぶ。`align16(x)` は x 以上の最小の 16 の倍数。件数や文字列表の長さが 0 の区画にも同じ式を使う。

```text
ShapeTableOffset   = 96
ShapeEnd           = ShapeTableOffset + ShapeCount * 72
ConvexVertexOffset = align16(ShapeEnd)
VertexEnd          = ConvexVertexOffset + ConvexVertexCount * 12
ConvexPlaneOffset  = align16(VertexEnd)
PlaneEnd           = ConvexPlaneOffset + ConvexPlaneCount * 16
StringTableOffset  = align16(PlaneEnd)
FileSize           = StringTableOffset + StringTableSize
```

表の開始位置は 16 バイト境界にそろえる。区画間の詰め物はすべて 0。ファイルは文字列表の終端で終わる。

## 凸包の頂点と平面

頂点と平面は形の局所空間で持つ。頂点は連続する `f32[3]`（`x, y, z`）で 1 件 12 バイト。平面は連続する `f32[4]`（`nx, ny, nz, d`）で 1 件 16 バイト。平面の式は `n·p + d = 0`。法線 `n` は外向きの単位ベクトルで、内側は `n·p + d ≤ 0`。

各表は `Convex` のレコード順に、各形の範囲を先頭からすき間なく並べる。最初の形の開始添字は 0 で、後続の形の開始添字は同じ表を参照する直前の凸包の開始添字と件数の和。最後の範囲の終端は表の件数と一致する。

## 文字列表

名前は終端の 0 を付けない厳密な UTF-8。各レコードがバイト位置と長さで参照する。書き手は空でない名前を形の順に詰めて書き、空の名前の位置と長さを両方 0 にする。読み手の検査は参照ごとに行い、範囲が有効なら別の名前との重なり、参照順の入れ替わり、参照されないバイトを許す。

## 読み手の検査順

`ParseCookedCollision` は次の順に検査し、最初に該当する `CookedCollisionParseStatus` を返す。

1. **ヘッダ**。入力長が 96 未満なら `HeaderTooSmall`、96 以上でデータポインタが null なら `InvalidBlob`。続いて `Magic`、版、`EndianMarker`、`HeaderSize`、`Flags`、`FileSize`、`ShapeRecordSize` を検査する。不一致の状態は順に `BadMagic`、`UnsupportedVersion`、`EndianMismatch`、`HeaderSizeMismatch`、`UnknownFlags`、`FileSizeMismatch`、`RecordSizeMismatch`。
2. **件数と区画の配置**。形の数が 0 または `MaxShapeCount`（4096）超、頂点総数が `ShapeCount * MaxConvexVerticesPerShape`（1 形あたり 256）超、平面総数が `ShapeCount * MaxConvexPlanesPerShape`（1 形あたり 512）超なら `CountOutOfRange`。4 区画の開始位置または式で求めたファイル長が一致しなければ `TableLayoutMismatch`。
3. **ヘッダの予約欄と詰め物**。`Reserved0` または区画間の詰め物に 0 以外があれば `ReservedFieldNonZero`。
4. **ハッシュ**。`PayloadHash` が `ComputeCookedCollisionPayloadHash` の計算値と一致しなければ `PayloadHashMismatch`。
5. **形レコードの予約欄**。全レコードについて `Reserved0` と `Reserved1` を検査し、0 以外があれば `ReservedFieldNonZero`。
6. **形の中身**。形の順に次を検査する。
   1. `Kind` が 0..3 の範囲外なら `UnknownShapeKind`。`Position`・`Rotation`・`Dimensions` に非有限値があれば `NonFiniteValue`。
   2. `Rotation` の長さと 1 の差の絶対値が `1e-3` を超えれば `InvalidRotation`。上の寸法表と食い違えば `InvalidDimensions`。
   3. `Convex` 以外の形で凸包の範囲を表す 4 欄のいずれかが 0 以外なら `ConvexRangeMismatch`。`Convex` の開始添字が表の連続性と食い違う、件数が頂点 4..256 または平面 4..512 の範囲外、または終端が表をはみ出す場合も `ConvexRangeMismatch`。
   4. `Convex` の全頂点の有限性を先に検査し、続いて平面ごとに各成分の有限性、法線の長さ、全頂点と平面の位置関係を検査する。非有限値は `NonFiniteValue`。法線の長さと 1 の差の絶対値が `1e-3` を超えるか、いずれかの頂点で `n·p + d > maxCoordinate * 1e-4 + 1e-6` なら `InvalidConvexHull`。`maxCoordinate` はその凸包の全頂点の全成分の絶対値の最大。長さと平面の式は倍精度で計算する。
   5. 全形状の検査後、頂点表または平面表に未使用の末尾があれば `ConvexRangeMismatch`。
7. **名前**。形の順に参照と UTF-8 を検査する。長さが `MaxJointNameBytes`（256 バイト）を超える、長さ 0 で位置が 0 以外、または参照が表の範囲外なら `StringOutOfRange`。参照先が不正な UTF-8 または U+0000 を含む場合は `InvalidString`。

成功時の状態は `Success`。検査済みの形状データと `PayloadHash` を返す。

## 書き出し

`SerializeCookedCollision` は最初に出力を空にし、件数、形状、名前、出力サイズを順に検査して `CookedCollisionWriteStatus` を返す。読み手が拒否する内容は書き出さず、失敗時の出力は空のまま。

| 状態 | 条件 |
|---|---|
| `CountOutOfRange` | 形の件数、頂点または平面の総数が読み手と同じ上限・下限に違反する |
| `UnknownShapeKind`、`NonFiniteValue`、`InvalidRotation`、`InvalidDimensions`、`ConvexRangeMismatch`、`InvalidConvexHull` | 形の中身の検査で、読み手と同じ条件に該当する |
| `InvalidString` | 名前の入力コード単位数または UTF-8 でのバイト数が 256 を超えるか、名前の符号化に失敗する |
| `IntegerOverflow` | 文字列表の総バイト数が `u32` に収まらないか、ファイル長が出力配列の `max_size()` を超える |
| `Success` | ファイル全体の出力が完了した |

凸包の範囲は入力の添字と件数のまま検査し、その値を書き出す。レコードと凸包の配列は入力順を保ち、予約欄と詰め物は 0 で埋める。同じ入力から同じバイト列を出力する。書き出したバイト列を読み戻すと、各値のビット列と関節名が元どおりに戻る。
