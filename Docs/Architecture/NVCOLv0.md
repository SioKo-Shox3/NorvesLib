# NVCOLv0 衝突形状

NVCOL v0（版 0.0）は衝突形状として球、箱、カプセル、凸包、静的な当たり判定用の三角形メッシュを格納する。どの形を当たり判定に使えるかは物理の側で決まる。

衝突形状は描画用の NVMESH と分けて保存するため、メッシュの簡略化、LOD、クラスタの再構築とは独立に更新できる。静的な形状と骨ごとのカプセルを同じ形式で扱え、NVMESH の版を上げずに済む。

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

各 `Span` はリソースが生きていて `Unload()` されるまで有効。すべての呼び出し側がリソースの共有ポインタを手放すと、`CollectGarbage()` がリソースを解放して登録簿から外す。

`GetShapes()` から得た三角形メッシュの形を `GetTriangleMesh(shape)` に渡すと、変更不可の共有ポインタ `Container::TSharedPtr<const Math::TriangleMesh>` が値で返る。形の種類が違うか、番号が範囲外なら null を返す。資産は `Unload()` でメッシュを手放すが、呼び出し側が共有ポインタを持つ間はそのメッシュを参照できる。`GetMemorySize()` は資産が保持する各メッシュの使用量を 1 回ずつ数える。

## 散布の種での使い方

種の表で `ScatterSpeciesBinding::CollisionAsset` に衝突形状の資産の論理パスを指定する。同じ種に NVSCT で手書きした形も指定すると、`ScatterSystem::Load` は失敗する。

物理では骨に属さない形だけを使い、個体の位置・向き・等方拡大に合わせて配置する。凸包の頂点数が実行時の上限（64 頂点）を超える場合、その資産は使えない。ナビの足跡は NVSCT で手書きした形だけから作るため、資産を指定した種は対象外となる。

衝突形状の資産を使えないときは、その種に当たりを付けない。散布を読み込んでから外すまで、資産の読み込みは種ごとに 1 回だけ試みる。警告も読み込み側と散布側を合わせて種ごとに 1 回だけ出す。通知の受け手を外して戻しても、別の受け手に替えてから元に戻しても、同じ受け手を付け直しても、読み込みと警告は繰り返さない。散布側は `SCATTER_COLLISION_ASSET_UNAVAILABLE` を種ごとに 1 回記録する。読み込み側がすでに警告を出した場合は情報（`INFO`）、それ以外は警告（`WARNING`）として記録する。資産システムの準備が整う前に登録されたチャンクの種も同じ扱いになる。

物理モジュールは散布を外したときと、通知の受け手を外すか替えたときに、使えた資産の共有ポインタを手放す。元の受け手が戻ると、チャンクの登録時にその資産を読み直す。受け手がいない間に散布を外すと、その散布で資産を使えなかった種の記録は物理モジュールをエンジンから外すまで残る。物理モジュールを外すと使えなかった種の記録はすべて消え、入れ直すと読み込みと警告の回数を種ごとに数え直す。

## 座標と寸法

形状の値は取り込み時の変換（拡大を含む）を焼き込んだ資産空間で持つ。骨格つきのモデルでは、骨ごとの形状も含め、バインド姿勢のメッシュの座標系で位置と向きを表す。実行時の Entity の拡大に取り込み時と同じ拡大を含めると二重に掛かるため、取り込み時の拡大は一度だけ適用する。

`Position` は形の局所原点を資産空間で表した位置。`Rotation` は成分順 `(x, y, z, w)` の四元数 `q`。`Math::Quaternion::operator*(Vector3)` が局所ベクトルを資産空間の向きへ回す。単位四元数では `q v q⁻¹` であり、演算子は `q` の共役を使う。形の局所座標 `p` は `Position + Rotation * p` で資産空間に移す。

| `Kind` | 値 | `Dimensions` の `(x, y, z)` |
|---|---:|---|
| `Sphere` | 0 | `(radius, 0, 0)`。半径は正 |
| `Box` | 1 | 局所 X・Y・Z 軸それぞれの半寸法。全成分が正 |
| `Capsule` | 2 | `(radius, halfHeight, 0)`。半径は正、半高は 0 以上 |
| `Convex` | 3 | `(0, 0, 0)`。形状は頂点と平面で表す |
| `TriangleMesh` | 4 | `(0, 0, 0)`。形状は三角形メッシュの区画に置く |

カプセルの軸は局所 +Y。`halfHeight` は形の中心から両端の半球の中心までの距離で、局所 Y 方向の全長は `2 * (halfHeight + radius)`。

関節名は骨ごとの形状を関節に結び付ける。骨ごとのカプセル当てはめで球に切り替わった場合、その球にも関節名が付く。空の名前は関節なしを表す。三角形メッシュは静的な当たり判定専用で、関節名は空に限る。

## ヘッダ（96 バイト）

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | u8[8] | Magic | `N V C O L v 0` の 7 文字と終端の 0 |
| 8 | u32 | HeaderSize | 96 |
| 12 | u16 | VersionMajor | 0 |
| 14 | u16 | VersionMinor | 0 |
| 16 | u32 | EndianMarker | `0x01020304` |
| 20 | u32 | Flags | bit0 は三角形メッシュの区画があれば 1、なければ 0。ほかのビットはすべて 0 |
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
| 12 | f32[3] | Position | 局所原点の資産空間での `(x, y, z)` |
| 24 | f32[4] | Rotation | 四元数の `(x, y, z, w)` |
| 40 | f32[3] | Dimensions | 種別ごとの寸法の `(x, y, z)` |
| 52 | u32 | ConvexVertexFirst | 頂点表の開始添字。`Convex` 以外は 0 |
| 56 | u32 | ConvexVertexCount | 頂点数。`Convex` 以外は 0 |
| 60 | u32 | ConvexPlaneFirst | 平面表の開始添字。`Convex` 以外は 0 |
| 64 | u32 | ConvexPlaneCount | 平面数。`Convex` 以外は 0 |
| 68 | u32 | TriangleMeshIndex / Reserved1 | `TriangleMesh` のときはメッシュの番号。ほかの種類では予約で 0 |

形の表で `TriangleMesh` だけを順にたどると、番号は 0、1、2、… と続く。各形が 1 つのメッシュを指し、すべてのメッシュをちょうど 1 回ずつ使う。

## 区画の配置

ヘッダ、形の表、凸包の頂点表、凸包の平面表、文字列表の順に並び、`Flags` の bit0 が 1 のときだけ三角形メッシュの区画が続く。`align16(x)` は x 以上の最小の 16 の倍数。件数や文字列表の長さが 0 の区画にも同じ式を使う。

```text
ShapeTableOffset   = 96
ShapeEnd           = ShapeTableOffset + ShapeCount * 72
ConvexVertexOffset = align16(ShapeEnd)
VertexEnd          = ConvexVertexOffset + ConvexVertexCount * 12
ConvexPlaneOffset  = align16(VertexEnd)
PlaneEnd           = ConvexPlaneOffset + ConvexPlaneCount * 16
StringTableOffset  = align16(PlaneEnd)
StringEnd          = StringTableOffset + StringTableSize
```

bit0 が 0 なら `FileSize = StringEnd`。文字列表の後ろに詰め物も区画も置かない。bit0 が 1 なら、次の式で区画の見出しと 6 表の絶対位置を求める。各表の件数には区画の見出しの総数を使う。

```text
MeshHeaderOffset = align16(StringEnd)
MeshOffset       = MeshHeaderOffset + 64
ChunkOffset      = align16(MeshOffset + MeshCount * 48)
SurfaceOffset    = align16(ChunkOffset + ChunkCount * 48)
MeshVertexOffset = align16(SurfaceOffset + SurfaceCount * 8)
TriangleOffset   = align16(MeshVertexOffset + MeshVertexCount * 6)
NodeOffset       = align16(TriangleOffset + TriangleCount * 20)
FileSize         = NodeOffset + NodeCount * 16
```

各表の先頭はファイルの先頭から数えて 16 バイト境界にそろえ、詰め物はすべて 0 にする。三角形メッシュの区画があるファイルは節の表の終端で終わる。

## 凸包の頂点と平面

頂点と平面は形の局所空間で持つ。頂点は連続する `f32[3]`（`x, y, z`）で 1 件 12 バイト。平面は連続する `f32[4]`（`nx, ny, nz, d`）で 1 件 16 バイト。平面の式は `n·p + d = 0`。法線 `n` は外向きの単位ベクトルで、内側は `n·p + d ≤ 0`。

各表は `Convex` のレコード順に、各形の範囲を先頭からすき間なく並べる。最初の形の開始添字は 0 で、後続の形の開始添字は同じ表を参照する直前の凸包の開始添字と件数の和。最後の範囲の終端は表の件数と一致する。

## 文字列表

名前は終端の 0 を付けない厳密な UTF-8 で、1 件につき最大 256 バイト。U+0000 は使えない。名前の位置は文字列表の先頭から数え、空の名前は位置も長さも 0 にする。

書き手は空でない関節名を形の順に詰める。三角形メッシュの区画があれば、その後に空でない表面名をメッシュの順、各メッシュの表面の順に詰める。読み手は区画があるときだけ、この順で文字列表をすき間なく使い切ることを確認する。区画がなければ、関節名の参照範囲が有効な限り、名前の重なり、参照順の入れ替わり、参照されないバイトを許す。

## 三角形メッシュの区画

### 静的モデルからの作り方

取り込み時の座標変換と修復を済ませ、簡略化する前のメッシュから形を 1 つ作る。描画では索引順に求めた外積の逆側が表になる。衝突用には全ての三角形で描画用の索引の 2 番目と 3 番目を入れ替え、外積を描画の表に向ける。`mesh.winding` で描画の頂点順を変えると衝突の表も変わる。頂点法線は表を決める基準にしない。

頂点数、三角形数、広がりのいずれかが上限を超える塊は、三角形の重心が最も広く分布する軸に沿って半分ずつに分ける。広がりの上限は `maxQuantizationStep` 以下で最大の単精度の値の 65534 倍とする。全ての塊に共通の格子を使い、各軸の最小座標を原点にする。間隔は次の 2 値の大きい方を単精度に切り上げて決める。

- 全ての塊と軸のうち最大の広がりを 65534 で割った値
- 頂点の座標の絶対値の最大を 4194303（2²² − 1）で割った値

格子上で面積が 0 の三角形を除く。格子上で面積があっても、単精度に復元した 3 頂点から倍精度で求めた外積の全成分が 0 なら、その三角形も除く。

同じ 3 点を同じ向きにたどる三角形は入力順で最初の 1 枚を残す。塊をまたぐ辺も含めて隣を調べ、辺を使う三角形が 1 枚だけ、3 枚以上、または 2 枚で向きが同じ場合は隣を決めない。

### 見出し（64 バイト）

位置は区画の先頭から数える。各表にはメッシュの順にレコードをすき間なく並べる。塊から節までの各表では、メッシュごとの件数を足した値が見出しの総数と一致する。

| 位置 | 型 | 内容 |
|---:|---|---|
| 0 | u32 | 見出しの大きさ。64 |
| 4 | u32 | メッシュの数 `MeshCount`。1 以上 |
| 8 | u32 | 塊の総数 `ChunkCount` |
| 12 | u32 | 表面の総数 `SurfaceCount` |
| 16 | u32 | 頂点の総数 `MeshVertexCount` |
| 20 | u32 | 三角形の総数 `TriangleCount` |
| 24 | u32 | 節の総数 `NodeCount` |
| 28 | u32 | メッシュ 1 件の大きさ。48 |
| 32 | u32 | 塊 1 件の大きさ。48 |
| 36 | u32 | 表面 1 件の大きさ。8 |
| 40 | u32 | 頂点 1 件の大きさ。6 |
| 44 | u32 | 三角形 1 件の大きさ。20 |
| 48 | u32 | 節 1 件の大きさ。16 |
| 52 | u32[3] | 予約。すべて 0 |

### メッシュ（48 バイト）と塊（48 バイト）

位置は各レコードの先頭から数える。

| 位置 | メッシュ | 塊 |
|---:|---|---|
| 0 | `Origin` f32[3] | `GridMin` u32[3] |
| 12 | `Step` f32 | `VertexFirst` u32 |
| 16 | 塊の数 u32 | `VertexCount` u32 |
| 20 | 表面の数 u32 | `TriangleFirst` u32 |
| 24 | 頂点の数 u32 | `TriangleCount` u32 |
| 28 | 三角形の数 u32 | `NodeFirst` u32 |
| 32 | 節の数 u32 | `NodeCount` u32 |
| 36 | 予約 u32[3]。すべて 0 | 予約 u32[3]。すべて 0 |

メッシュは 1 個以上の塊に分かれる。各 `First` はそのメッシュの表の先頭を 0 とする開始番号で、各 `Count` はその塊に含まれる件数。頂点、三角形、節はそれぞれ塊の順に重複もすき間もなく表全体を使う。1 つの塊には頂点と三角形をそれぞれ 1～65536 個、節を 1～`2 * TriangleCount - 1` 個入れる。

### 表面（8 バイト）

先頭の `u32` に文字列表内の名前の位置、次の `u32` に名前のバイト数を置く。メッシュごとに 1～1024 件の表面を持つ。同じ表面番号を持つ三角形が 1 つの組になり、その組に名前が 1 つ付く。空の名前は既定の表面を表す。NVCOL では名前が登録済みかどうかを調べない。

### 頂点（6 バイト）と座標の復元

頂点は塊の `GridMin` からの格子点の差を `u16[3]` で持つ。格子はメッシュ全体で 1 つで、原点は `Origin`、3 軸に共通の刻みは `Step`。各軸で `GridMin + 頂点の値` を 64 ビット整数で求め、これを `g` とする。`Origin + g * Step` を倍精度で計算し、最後に 1 回だけ単精度へ丸める。別の塊でも同じ格子点なら同じ整数から同じ座標に戻るので、塊の境にすき間ができない。復元した局所座標を形の `Position` と `Rotation` で資産空間へ移す。

### 三角形（20 バイト）

位置 0 に塊内の頂点番号 `Vertices`（u16[3]）、位置 6 にメッシュ内の表面番号 `Surface`（u16）、位置 8 に隣の三角形の番号 `Neighbors`（u32[3]）を置く。単精度に復元した頂点を順に a、b、c とする。表の単位法線は `(b - a) × (c - a)` を倍精度で求めて正規化したもの。

`Neighbors[k]` は `Vertices[k]` から `Vertices[(k + 1) % 3]` へ向かう辺に対応する。ちょうど 2 枚が同じ辺を逆向きに使うとき、互いの三角形をメッシュ内の通し番号で指す。塊が違っても格子上の両端が一致すれば同じ辺とする。隣がない辺、3 枚以上が使う辺、2 枚が同じ向きに使う辺には「無し」を表す `0xFFFFFFFF` を入れる。

### 節（16 バイト）

各塊に境界の箱をまとめた二分木が 1 本ある。位置 0 の `Min` と位置 6 の `Max` はそれぞれ塊内の格子座標（u16[3]）で、箱は両端を含む。位置 12 の `Data`（u32）は最上位ビットで枝と葉を区別する。

- 枝は bit31 が 0 で、`Data` の値が塊内での右の子の番号。左の子は枝のすぐ次にある。
- 葉は bit31 が 1。bit0～15 は塊内の最初の三角形の番号、bit16～19 は三角形の枚数から 1 を引いた値（1～16 枚を格納）、bit20～30 は予約で 0。

節は `NodeFirst` の根から、親、左の部分木、右の部分木の先行順で並べる。根の深さを 1 とし、上限は 64。葉を順にたどると塊内の全三角形が番号順に 1 回ずつ現れる。枝の箱は子の箱を、葉の箱はその葉の三角形の全頂点を含む。

## 読み手の検査順

`ParseCookedCollision` は次の順に検査し、最初に該当する `CookedCollisionParseStatus` を返す。

1. **ヘッダ**。入力長が 96 未満なら `HeaderTooSmall`、96 以上でデータポインタが null なら `InvalidBlob`。続いて `Magic`、版、`EndianMarker`、`HeaderSize`、`Flags`、`FileSize`、`ShapeRecordSize` を検査する。不一致の状態は順に `BadMagic`、`UnsupportedVersion`、`EndianMismatch`、`HeaderSizeMismatch`、`UnknownFlags`、`FileSizeMismatch`、`RecordSizeMismatch`。
2. **件数と区画の配置**。形の数が 0 または `MaxShapeCount`（4096）超、凸包の頂点総数が `ShapeCount * MaxConvexVerticesPerShape`（1 形あたり 256）超、平面総数が `ShapeCount * MaxConvexPlanesPerShape`（1 形あたり 512）超なら `CountOutOfRange`。ヘッダにある 4 表の開始位置が式と異なるか、bit0 が 0 で文字列表の終端がファイル長と異なれば `TableLayoutMismatch`。
   bit0 が 1 なら、区画の見出しが収まらない、見出しやレコードの大きさが違う、メッシュ数が 0、節の表の終端がファイル長と違う、または表の総数がメッシュごとの件数の和と違う場合に `TriangleMeshSizeMismatch` を返す。位置と件数の和は `u64` で計算し、すべての大きさを確認してから配列を確保する。
3. **予約欄と詰め物**。ヘッダの `Reserved0`、三角形メッシュの区画の見出し・メッシュ・塊の予約欄、文字列表の直後を含むすべての詰め物のいずれかに 0 以外があれば `ReservedFieldNonZero`。
4. **ハッシュ**。`PayloadHash` が `ComputeCookedCollisionPayloadHash` の計算値と一致しなければ `PayloadHashMismatch`。
5. **形レコードの予約欄**。全レコードの `Reserved0` と位置 68 の `Reserved1` を検査し、0 以外があれば `ReservedFieldNonZero`。bit0 が 1 で種類が 4 のときだけ位置 68 をメッシュの番号として扱う。
6. **形の中身**。形の順に次を検査する。
   1. `Kind` が 0..3（bit0 が 1 なら 0..4）の範囲外なら `UnknownShapeKind`。`Position`・`Rotation`・`Dimensions` に非有限値があれば `NonFiniteValue`。
   2. `Rotation` の長さと 1 の差の絶対値が `1e-3` を超えれば `InvalidRotation`。上の寸法表と食い違えば `InvalidDimensions`。
   3. `TriangleMesh` の番号が順番と違うか範囲外なら `TriangleMeshReferenceMismatch`。関節名の長さが 0 以外なら `TriangleMeshJointNotAllowed`。
   4. `Convex` 以外の形で凸包の範囲を表す 4 欄のいずれかが 0 以外なら `ConvexRangeMismatch`。`Convex` の開始添字が表の連続性と食い違う、件数が頂点 4..256 または平面 4..512 の範囲外、または終端が表をはみ出す場合も `ConvexRangeMismatch`。
   5. `Convex` の全頂点の有限性を先に検査し、続いて平面ごとに各成分の有限性、法線の長さ、全頂点と平面の位置関係を検査する。非有限値は `NonFiniteValue`。法線の長さと 1 の差の絶対値が `1e-3` を超えるか、いずれかの頂点で `n·p + d > maxCoordinate * 1e-4 + 1e-6` なら `InvalidConvexHull`。`maxCoordinate` はその凸包の全頂点の全成分の絶対値の最大。長さと平面の式は倍精度で計算する。
   6. 全形状の検査後、凸包の頂点表または平面表に未使用の末尾があれば `ConvexRangeMismatch`。未使用のメッシュがあれば `TriangleMeshReferenceMismatch`。
   7. メッシュの順に `Math::ValidateTriangleMesh` で中身を調べる。格子上の面積は頂点・表面・隣の番号を調べた直後に検査する。復元後の面積は、全ての塊で根の箱の座標が有限で、刻みが座標に対して細かすぎないと確認した後に検査する。失敗時は下表の状態を返す。
7. **名前**。形の順に関節名を、続いてメッシュの順に各表面名を検査する。長さが `MaxJointNameBytes`（256 バイト）を超える、長さ 0 で位置が 0 以外、または参照が表の範囲外なら `StringOutOfRange`。bit0 が 1 で文字列表の詰め方が規則と違う場合も `StringOutOfRange`。参照先が不正な UTF-8 または U+0000 を含む場合は `InvalidString`。

成功時の状態は `Success`。検査済みの形状データと `PayloadHash` を返す。

### 三角形メッシュの中身に関する状態

`Math::TriangleMeshStatus` の失敗名に `TriangleMesh` を付けた状態を返す。隣の番号については、指定された相手が逆向きの辺で元の三角形を指すことを確認する。「無し」とされた辺の相手を探したり、各辺を使う三角形の総数を数え直したりはしない。

| 状態 | 条件 |
|---|---|
| `TriangleMeshCountOutOfRange` | 塊がないか、表面数または塊内の頂点数・三角形数・節数が範囲外 |
| `TriangleMeshChunkRangeMismatch` | 塊の開始番号や件数が表の連続性または総数と合わない |
| `TriangleMeshInvalidQuantization` | 原点や刻みが非有限、刻みが正でない、`GridMin` の成分が `UINT32_MAX - UINT16_MAX` を超える、復元した根の箱の座標が非有限、または刻みが各塊の根の箱から求めた座標の最大絶対値の 2⁻²² 倍未満 |
| `TriangleMeshVertexIndexOutOfRange` | 頂点番号が塊の範囲外 |
| `TriangleMeshSurfaceIndexOutOfRange` | 表面番号がメッシュの範囲外 |
| `TriangleMeshNeighborIndexOutOfRange` | 隣の番号が範囲外か自分自身を指す |
| `TriangleMeshDegenerateTriangle` | 格子上で面積が 0、または単精度に復元した 3 頂点から倍精度で求めた外積の全成分が 0 |
| `TriangleMeshNeighborMismatch` | 指定された隣に、逆向きで元の三角形を指す辺がない |
| `TriangleMeshInvalidNodeData` | 葉の予約ビットが 0 以外か、箱の最小値が最大値を超える |
| `TriangleMeshNodeIndexOutOfRange` | 子の番号または葉が指す三角形の範囲が塊の外にある |
| `TriangleMeshTreeCycle` | 木をたどると訪問済みの節に戻る |
| `TriangleMeshTreeTooDeep` | 木の深さが 64 を超える |
| `TriangleMeshTreeCoverageMismatch` | 先行順で節を飛ばすか、節または三角形を順に 1 回ずつ使い切れない |
| `TriangleMeshTreeBoundsMismatch` | 子の箱が親の箱からはみ出すか、三角形の頂点が葉の箱からはみ出す |

## 書き出し

`SerializeCookedCollision` は最初に出力を空にし、件数、形状、名前、出力サイズを順に検査して `CookedCollisionWriteStatus` を返す。読み手が拒否する内容は書き出さず、失敗時の出力は空のまま。

| 状態 | 条件 |
|---|---|
| `CountOutOfRange` | 形の件数、凸包の頂点または平面の総数が読み手と同じ上限・下限に違反する |
| `UnknownShapeKind`、`NonFiniteValue`、`InvalidRotation`、`InvalidDimensions`、`ConvexRangeMismatch`、`InvalidConvexHull` | 形の中身の検査で、読み手と同じ条件に該当する |
| `InvalidString` | 名前の入力コード単位数または UTF-8 でのバイト数が 256 を超えるか、名前の符号化に失敗する |
| `InvalidTriangleMesh` | メッシュ番号と形の対応が違う、ほかの種類の形に 0 以外のメッシュ番号がある、三角形メッシュに関節名がある、または `Math::ValidateTriangleMesh` が失敗する |
| `IntegerOverflow` | 三角形メッシュの区画のいずれかの件数または文字列表の総バイト数が `u32` に収まらないか、ファイル長が出力配列の `max_size()` を超える |
| `Success` | ファイル全体の出力が完了した |

凸包の範囲は入力の添字と件数のまま検査し、その値を書き出す。形、凸包、三角形メッシュの各表は入力順を保ち、予約欄と詰め物は 0 で埋める。同じ入力から同じバイト列を出力する。書き出したバイト列を読み戻すと、各値のビット列と関節名、表面名が元どおりに戻る。
