# NVTRN v0 地形形式

## 目的と範囲

NVTRN v0 は、地形の高さとタイルごとのレイヤを格納する cook 済み形式。
高さは `HGT0` の生の `uint16` 標本として、ほかのレイヤは NVTEX v0 のファイル全体として埋め込む。
外周の「穴」は近景が入る中央の抜けを指し、「地表の穴」は近景のメッシュから三角形を取り除く升目を指す。

cook の使い方と処理は下の「cook（AssetCook --kind world）」に記す。
実行時の描画は[地表の穴の蓋の表示](#実行時の地表の穴)だけを扱う。範囲読みはこの文書の範囲外。

定数・型・入口は [CookedTerrainFormat.h](../../Library/Core/Public/Asset/CookedTerrainFormat.h)、
書き出しは [CookedTerrainWriter.cpp](../../Library/Core/Private/Asset/CookedTerrainWriter.cpp) にある。
読み取りと検査は [CookedTerrainLoader.cpp](../../Library/Core/Private/Asset/CookedTerrainLoader.cpp) で行う。
名前空間は `NorvesLib::Core::Asset`、形式の定数は `CookedTerrainFormatV0` に置く。

## 識別と数値の表現

| 項目 | 値 |
| --- | --- |
| `Magic` | `{'N','V','T','R','N','v','0','\0'}`（8 バイト、末尾 NUL を含む） |
| `VersionMajor` / `VersionMinor` | 地表の穴があれば外周の有無にかかわらず 0 / 2。なければ外周なしで 0 / 0、外周ありで 0 / 1 |
| `EndianMarker` | `0x01020304` |
| `HeaderSize` | 192 バイト |
| `LayerRecordSize` | 32 バイト |
| `TileRecordHeadSize` / `TileLayerRangeSize` | 80 / 24 バイト |
| `OuterRingBlockSize` / `OuterTileRecordSize` | 80 / 104 バイト（外周あり） |
| `SurfaceHoleTableHeaderSize` / `SurfaceHoleRecordSize` / `SurfaceHoleSpanSize` | 16 / 48 / 12 バイト（v0.2） |
| `PayloadAlignment` | 64 バイト |
| `MaxLodCount` / `MaxLayerCount` / `MaxSemanticBytes` | 8 / 16 / 255 |
| `LayerEncodingRawHeight16` / `LayerEncodingEmbeddedNvtex` | 1 / 2 |

数値はすべてリトルエンディアン。整数は符号なし、`float` は IEEE-754 binary32、
`double` は IEEE-754 binary64。C++ 構造体のメモリ配置をそのまま保存する形式ではない。
FourCC のバイト順は `MakeAssetPackageFourCC` と同じ。
位置は、相対と明記した欄を除き、ファイル先頭からの絶対バイトオフセット。

## ファイルの並び

ヘッダと各表を次の順に隙間なく並べる。外周の有無は `Flags` の `HeaderFlagOuterRing` で判定する。
外周がなければ外周の記述と外周タイル表を省き、両方の大きさを 0 として計算する。
`TileCount = TileCountX * TileCountZ` とし、外周の記述にある欄には `OuterRing.` を付けて示す。

| 領域 | 先頭 | 大きさ |
| --- | --- | --- |
| ヘッダ | 0 | 192 |
| 外周の記述（外周あり） | 192 | 80 |
| レイヤ表 | `LayerTableOffset`（外周なしは 192、ありは 272） | `LayerTableSize = LayerCount * 32` |
| 近景タイル表 | `TileTableOffset = LayerTableOffset + LayerTableSize` | `TileTableSize = TileCount * TileRecordSize` |
| 外周タイル表（外周あり） | `OuterRing.TileTableOffset = TileTableOffset + TileTableSize` | `OuterRing.TileTableSize` |
| 文字列表 | `StringTableOffset = TileTableOffset + TileTableSize + OuterRing.TileTableSize` | `StringTableSize` |
| 地表の穴の表（v0.2） | `StringTableOffset + StringTableSize` | `SurfaceHoleTableSize` |
| ペイロード | `PayloadOffset = AlignUp(StringTableOffset + StringTableSize + SurfaceHoleTableSize, 64)` | `PayloadSize = FileSize - PayloadOffset` |

`AlignUp(value, 64)` は 64 の倍数への切り上げ。
最後の表の終端からペイロード先頭までと、ペイロード内のレイヤ間の隙間は 0 で埋める。
`PayloadOffset + PayloadSize == FileSize` であり、writer は最後のレイヤの終端をファイル末尾とする。

### ヘッダ（192 バイト）

オフセットは `HeaderOffset` の各定数に対応する。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint8[8]` | `Magic` | `NVTRNv0\0` |
| 8 | `uint32` | `HeaderSize` | 192 |
| 12 | `uint16` | `VersionMajor` | 0 |
| 14 | `uint16` | `VersionMinor` | 0、1（`VersionMinorOuterRing`）、2（`VersionMinorSurfaceHoles`） |
| 16 | `uint32` | `EndianMarker` | `0x01020304` |
| 20 | `uint32` | `Flags` | 外周は `HeaderFlagOuterRing = 1`、地表の穴は `HeaderFlagSurfaceHoles = 2`。v0.0 は 0、v0.1 は 1、v0.2 は 2（外周なし）か 3（外周あり） |
| 24 | `uint64` | `FileSize` | ファイル全体のバイト数、入力 blob の大きさと一致 |
| 32 | `uint64` | `PayloadHash` | この欄の 8 バイトを除くファイル全体の FNV-1a64 |
| 40 | `uint32` | `CellCountX` | 地形全体の x 方向のセル数、正 |
| 44 | `uint32` | `CellCountZ` | 地形全体の z 方向のセル数、正 |
| 48 | `uint32` | `TileCells` | タイルの一辺のセル数、正 |
| 52 | `uint32` | `TileCountX` | `CellCountX / TileCells`、割り切れること |
| 56 | `uint32` | `TileCountZ` | `CellCountZ / TileCells`、割り切れること |
| 60 | `uint32` | `LodCount` | 1..8 |
| 64 | `float` | `CellSizeM` | セルの一辺 [m]、有限で正 |
| 68 | `uint32` | `Reserved0` | 予約、0 |
| 72 | `double` | `OriginX` | 全体の標本 (0,0) の世界座標 x [m]、有限 |
| 80 | `double` | `OriginY` | 高さの基準 [m]、有限 |
| 88 | `double` | `OriginZ` | 全体の標本 (0,0) の世界座標 z [m]、有限 |
| 96 | `float` | `HeightMinM` | 標本値 0 の高さ [m]、有限、OriginY を含まない |
| 100 | `float` | `HeightMaxM` | 標本値 65535 の高さ [m]、有限で HeightMinM 以上 |
| 104 | `uint32` | `LayerCount` | 1..16 |
| 108 | `uint32` | `LayerRecordSize` | 32 |
| 112 | `uint32` | `TileRecordSize` | `80 + LayerCount * 24` |
| 116 | `uint32` | `Reserved1` | 予約、0 |
| 120 | `uint64` | `LayerTableOffset` | レイヤ表の絶対位置、外周なしは 192、ありは 272 |
| 128 | `uint64` | `LayerTableSize` | `LayerCount * 32` |
| 136 | `uint64` | `TileTableOffset` | レイヤ表の直後の絶対位置 |
| 144 | `uint64` | `TileTableSize` | `TileCountX * TileCountZ * TileRecordSize` |
| 152 | `uint64` | `StringTableOffset` | 最後のタイル表の直後の絶対位置 |
| 160 | `uint64` | `StringTableSize` | 意味の文字列を連結したバイト数 |
| 168 | `uint64` | `PayloadOffset` | 最後の表の終端を 64 バイト境界へ切り上げた絶対位置 |
| 176 | `uint64` | `PayloadSize` | ペイロード先頭からファイル末尾までのバイト数 |
| 184 | `uint64` | `SurfaceHoleTableSize` | v0.2 は地表の穴の表の総バイト数。v0.0・v0.1 は予約、0 |

## 外周の記述（v0.1・外周のある v0.2）

外周の記述はヘッダ直後の 80 バイト。各オフセットはこの記述の先頭からの相対位置。

| オフセット | 型 | 項目 | 意味 |
| ---: | --- | --- | --- |
| 0 / 4 | `uint32` | `CellCountX` / `CellCountZ` | 外周格子のセル数 |
| 8 | `uint32` | `TileCells` | タイルの一辺のセル数 |
| 12 / 16 | `uint32` | `TileCountX` / `TileCountZ` | 外周格子のタイル数 |
| 20 / 24 | `uint32` | `HoleTileMinX` / `HoleTileMinZ` | 穴の最小タイル座標 |
| 28 / 32 | `uint32` | `HoleTileCountX` / `HoleTileCountZ` | 穴の各方向のタイル数 |
| 36 | `float` | `CellSizeM` | 外周セルの一辺 [m] |
| 40 / 48 | `double` | `OriginX` / `OriginZ` | 外周標本 (0,0) の世界座標 [m] |
| 56 / 64 | `uint64` | `TileTableOffset` / `TileTableSize` | 外周タイル表の絶対位置とバイト数 |
| 72 | `uint64` | `Reserved` | 0 |

`CellCountX = TileCountX * TileCells`（z も同じ）。`TileCells` は 2..1024 の 2 の冪、
`CellSizeM` は有限で正、原点は有限とする。標本 (i,j) の世界 x/z は
`(OriginX + i*CellSizeM, OriginZ + j*CellSizeM)`。高さの原点と写像はヘッダの
`OriginY`・`HeightMinM`・`HeightMaxM` を共用する。

### 穴と近景との一致

穴はタイル座標の半開矩形 `[HoleTileMinX, HoleTileMinX+HoleTileCountX)` ×
`[HoleTileMinZ, HoleTileMinZ+HoleTileCountZ)`。各方向の個数は 1 以上で、矩形は格子の範囲内とし、
外周タイルを 1 枚以上残す。穴の世界座標の原点と幅は近景の原点と幅に一致する。
各値の差の許容は `1e-6 * max(1, abs(近景の値))` m。

外周と近景のセル寸法の比から `R = round(外周 CellSizeM / 近景 CellSizeM)` を求める。
`R >= 1`、比との差は `1e-6 * R` 以下。穴の縁に乗る外周 HGT0 標本は、
同じ位置を持つ近景 HGT0 の `uint16` 標本と一致する。近景のタイル境界に同じ位置の標本が
複数ある場合はすべてと一致させる。穴の角に点だけ接する外周タイルの標本も含む。

### 外周タイル表と共有辺

穴の外の全タイルがちょうど 1 回ずつ現れる。件数は
`TileCountX*TileCountZ - HoleTileCountX*HoleTileCountZ` で 1 以上。
各 104 バイトのレコードは近景と同じ 80 バイトの先頭と、HGT0 の 24 バイトの区間 1 本からなる。
座標は外周のタイル座標、AABB はヘッダの近景原点からの相対座標。高さ・AABB・LOD 誤差は
近景と同じ規則で、未使用 LOD とオフセット 76 の予約欄は 0。
オフセット 40 は外周表だけ `Flags` として使い、近景では予約欄の 0 のままとする。

| ビット | 定数 | 意味 |
| ---: | --- | --- |
| 1 | `OuterTileFlagOuter` | 外周タイルには必ず立つ |
| 2 | `OuterTileFlagSharedNegZ` | -Z 辺が穴と接する |
| 4 | `OuterTileFlagSharedPosX` | +X 辺が穴と接する |
| 8 | `OuterTileFlagSharedPosZ` | +Z 辺が穴と接する |
| 16 | `OuterTileFlagSharedNegX` | -X 辺が穴と接する |

共有辺のビットは位置から求めた 1 本以下で、角で点だけ接するタイルには立たない。
他のビットは 0。外周は `(TileCells+1)²` 個の `uint16` を持つ HGT0 だけを格納し、
法線・マスク・スプラット・環境のレイヤは持たない。writer は外周も z 昇順、各行 x 昇順に並べる。
読み手は表の順を問わず座標から番号を引く表を作り、穴には `0xFFFFFFFF` を入れる。

### 外周区画の NVMESH 生成

`AssetCook --kind model --format nvmesh.v1.mesh3d.pnt.u32.lodgraph
--generate terrain-tile:nvtrn:outer:<x>,<z>` は、NVTRN または地形 spec から外周の区画を焼く。
番号は外周タイルの座標で、外周のない入力・穴の中・範囲外は拒否する。

粗い頂点は外周全格子の `(TileCells+1)²` 点で、座標は double の原点と番号・間隔から float に丸める。
高さは外周全格子の高さ場、法線は外周セルの半分の間隔で採取する。穴の縁に乗る頂点は角も含め、
近景の格子番号・座標式・高さ場・法線の採取間隔を使う。矩形の端で float の丸めにより採取点が外へ出た場合は、
近景の区画と同じく最も近い内側の float に寄せる。これにより共有する位置・高さ・法線がビット一致する。
UV は世界座標の x・z を 4 m で割る。

共有辺の印がある辺には `R*TileCells+1` 個の近景頂点を置く。その辺に沿う最初の 1 升の帯は、
細かい辺の列と 1 升内側の粗い列をジッパーでつなぐ。辺に沿った位置の比が小さい側を進め、
同点では細かい側を先に進める。帯の両端は隣の外周区画と共有する粗い辺で閉じる。
ほかの升目は外周全格子の列・行に対する `UsesMainDiagonal` で分割し、XZ の外積の Y が負の巻き方にそろえる。
面積 0 の三角形は拒否する。`CookLodGraphMesh` の `bLockOpenBoundary=true` により、
近景との共有辺と外周区画どうしの境界の頂点を LOD の全段で固定する。

SourceHash は NVTRN 全バイト・外周の識別子・タイル番号・TileCells・テクスチャの広さ・版から作る。
標準出力の `TERRAIN_NVTRN_OUTER_TILE` は、区画番号・外周の区画数・頂点数・三角形数・
`edge_vertices`（共有辺の細かい頂点数、共有辺なしは 0）を報告する。

## 近景の区画と地表の穴の蓋の NVMESH 生成

地形スペックまたは `.nvtrn` を入力にし、外周区画と同じ `--kind model` と
`--format nvmesh.v1.mesh3d.pnt.u32.lodgraph` を指定する。

| 焼くもの | 指定 | 三角形を作る升目 |
| --- | --- | --- |
| 近景の区画 | `--generate terrain-tile:nvtrn:<x>,<z>` | 指定したタイルのうち、地表の穴に含まれない升目だけ |
| 蓋 1 枚 | `--generate terrain-tile:nvtrn:hole-lid:<id>` | 指定した番号の地表の穴に含まれる全升目。複数のタイルにまたがっても 1 枚にまとめる |

`<id>` には作者が決めた穴の番号を 10 進数で指定する。
`--logical` が地表の穴の表にある蓋の論理パスと違えば処理を止める。
蓋の頂点の位置・法線・UV と升目の対角線は、地表の穴がないときの区画と同じにする。材質も区画と同じものを使う。

地表の穴の縁は区画の外周と同じく開いた辺になる。区画と蓋の両方で縁の頂点を LOD の全段で固定する。
近景と外周の全区画（地表の穴の有無にかかわらない）と蓋では、クラスタのグループごとに簡略化の候補を調べる。真上から見て三角形の向きが
1 枚でも反転する候補は採らない。どの候補も採れないグループだけは元の三角形を次の段へ引き継ぐ。

## レイヤ表と文字列表

レイヤレコードは 32 バイト。`LayerRecordOffset` は各レコード先頭からの相対位置。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `FourCC` | レイヤ識別子、重複不可 |
| 4 | `uint32` | `Encoding` | 1 = RawHeight16、2 = EmbeddedNvtex |
| 8 | `uint32` | `PixelFormat` | `CookedTexturePixelFormat` の既知の値 |
| 12 | `uint32` | `ColorSpace` | `CookedTextureColorSpace::Linear` または `SRGB` |
| 16 | `uint32` | `SemanticOffset` | 文字列表先頭からの相対バイト位置 |
| 20 | `uint32` | `SemanticSize` | 意味の文字列のバイト数、1..255、NUL を含まない |
| 24 | `uint64` | `Reserved` | 予約、0 |

レイヤ 0 は `FourCC = HGT0`、`Encoding = 1`、`PixelFormat = R16UNorm`（8）、
`ColorSpace = Linear`（1）に固定する。
レイヤ 1 以降は `FourCC != HGT0`、`Encoding = 2`。
埋め込む NVTEX の形式・色空間はレイヤ表の宣言と一致させる。

文字列表はレイヤの意味を表す文字列を NUL 終端なしで連結する。
各文字は印字可能 ASCII（0x20..0x7E）に限り、参照区間は文字列表の内側に収める。
writer はレイヤ表の順に文字列を連結し、各 SemanticOffset を記録する。

## 地表の穴の表（v0.2）

地表の穴の表は文字列表の直後に置く。同じ z の行で x 方向に連続する升目をまとめた区間を span と呼ぶ。
表の先頭 16 バイトに続けて、全件の記録、全件の span、全件の文字をこの順に隙間なく詰める。
`ComputeSurfaceHoleTableSize` で求める表の大きさは
`16 + 48 * HoleCount + 12 * SpanCount + StringBytes` バイトで、ヘッダの `SurfaceHoleTableSize` と一致する。
以下のオフセットはそれぞれ表、記録 1 件、span 1 件の先頭からの相対バイト位置。

### 表の先頭（16 バイト）

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `HoleCount` | 穴の記録の件数。1 以上 |
| 4 | `uint32` | `SpanCount` | 全記録の span の合計件数。`HoleCount` 以上 |
| 8 | `uint32` | `StringBytes` | 全記録の名前と蓋の論理パスの合計バイト数 |
| 12 | `uint32` | `Reserved` | 予約、0 |

### 穴の記録（1 件 48 バイト）

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `Id` | 1 以上。記録は番号の昇順で重複不可 |
| 4 / 8 | `uint32` | `NameOffset` / `NameSize` | 最後の span の直後を 0 とした名前の相対バイト位置と名前のバイト数 |
| 12 / 16 | `uint32` | `LidPathOffset` / `LidPathSize` | `NameOffset + NameSize` と蓋の論理パスのバイト数 |
| 20 | `uint32` | `FirstSpan` | span の配列でこの穴が使う最初の添字（0 から数える） |
| 24 | `uint32` | `SpanCount` | この穴が使う連続した span の件数。1 以上 |
| 28 / 32 | `uint32` | `CellMinX` / `CellMinZ` | この穴の全升目の x・z の最小値 |
| 36 / 40 | `uint32` | `CellCountX` / `CellCountZ` | 穴の外接矩形の幅と高さ（升目の数） |
| 44 | `uint32` | `Reserved` | 予約、0 |

### span（1 件 12 バイト）と文字

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `CellX` | 区間の先頭の升目の x |
| 4 | `uint32` | `CellZ` | 区間の行の z |
| 8 | `uint32` | `CellCount` | 連続する升目の数。1 以上 |

座標は近景全体で数える。`CellZ` はヘッダの `CellCountZ` 未満とし、
`[CellX, CellX + CellCount)` をヘッダの `[0, CellCountX)` に収める。
穴ごとに z 昇順、同じ行では x 昇順に並べる。同じ穴の同じ行では区間の重複も隣接も認めない。
別の穴と同じ升目を使うことはできない。記録の外接矩形は全 span を囲む最小の矩形と一致させる。

文字は記録ごとに名前、蓋の論理パスの順に NUL 終端なしで連結する。
どちらも 1..255 バイトの印字可能 ASCII（0x20..0x7E）とし、名前どうし、論理パスどうしの重複を認めない。
span と文字はそれぞれ記録順に先頭から末尾まで使い切り、隙間や重複を認めない。

### 升目の印 `HOL0`

地表の穴の表と `HOL0` は必ず対で格納する。各タイルの `HOL0` は一辺 `TileCells + 1` の単層 NVTEX。
mip0 では升目の四隅のうち x・z がともに最小の角の標本 (x, z) に、その升目の印を書く。
表の span に含まれる升目は 255、ほかは 0。
タイルの共有辺では隣のタイルの升目を参照する。近景全体の右端と下端には対応する升目がないので 0 とする。
粗いミップの各画素は、縮小元の範囲に 255 が 1 つでもあれば 255、なければ 0 とする。

## タイル表とレイヤ区間

タイルレコードは `80 + LayerCount * 24` バイト。
先頭 80 バイトは `TileRecordOffset` の固定部分、その後にレイヤ表と同じ順で区間レコードを置く。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `TileX` | x 座標、TileCountX 未満 |
| 4 | `uint32` | `TileZ` | z 座標、TileCountZ 未満 |
| 8 | `float` | `HeightMinM` | 写像後のタイルの最小高さ [m]、OriginY を含まない |
| 12 | `float` | `HeightMaxM` | 写像後のタイルの最大高さ [m]、OriginY を含まない |
| 16 | `float[3]` | `AabbMin` | 原点 (OriginX, OriginY, OriginZ) からの相対最小座標 [m] |
| 28 | `float[3]` | `AabbMax` | 原点からの相対最大座標 [m] |
| 40 | `uint32` | `Reserved0` | 予約、0 |
| 44 | `float[8]` | `LodMaxErrorM` | 各 LOD の最大誤差 [m] |
| 76 | `uint32` | `Reserved1` | 予約、0 |
| 80 | 区間レコードの配列 | `LayerRanges` | LayerCount 件、1 件 24 バイト |

高さの min/max と AABB の各成分は有限で min <= max。
`LodMaxErrorM[lod]` は `lod < LodCount` なら有限で非負、それ以外は 0 とする。
タイルは `TileCountX * TileCountZ` 件で、全座標がちょうど 1 回ずつ現れる。
writer は入力順によらず TileZ 昇順、各行で TileX 昇順に書く。
読み手はタイル表の順を問わず、座標からタイル番号への表を作る。

レイヤ番号を i とすると、区間レコードはタイル先頭の `80 + i * 24` にある。
`TileLayerRangeOffset` はその区間レコード先頭からの相対位置。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint64` | `DataOffset` | データの絶対バイト位置、64 の倍数 |
| 8 | `uint64` | `DataSize` | 正のバイト数、HGT0 は `(TileCells + 1)² * 2` |
| 16 | `uint64` | `DataHash` | このタイル・レイヤのデータ全体の FNV-1a64 |

各区間 `[DataOffset, DataOffset + DataSize)` は `[PayloadOffset, FileSize)` の内側に収める。

### ペイロード

writer はタイル表の順 × レイヤ表の順に、各データの開始を 64 バイト境界へ切り上げて配置する。
読み手もペイロードをタイル表の順 × レイヤ表の順に 64 バイト境界へ詰めた並びとして求め、違えば TableLayoutMismatch とする。
HGT0 は生の高さ標本、それ以外は NVTEX v0 のヘッダとペイロードを含むファイル全体を格納する。
外周があれば近景の全データの後に、外周タイル表の順で各 HGT0 を同様に 64 バイト境界へ詰める。
DataSize は前後のアラインメント用の隙間を含まない。
LodCount は誤差欄の有効数であり、HGT0 の標本列を LOD ごとに複数格納する指定ではない。

## 16bit の埋め込みレイヤ

1 チャンネルの 16bit レイヤは `R16UNorm`・`Linear` の単層 NVTEX v0.1 以上で格納する。
1 タイルの標本は `HGT0` と同じくセルの角に置き、格子の点数は `(TileCells + 1)²` とする。
mip0 は各点の `uint16` 標本をそのままリトルエンディアンで持つ。

`BuildCookedTerrainLayerR16(samples, samplesPerSide, outBytes)` は一辺を `TileCells + 1` とし、
z 行ごとに x 昇順に並べた標本から行優先の NVTEX v0.1 を作る。出力はそのまま
`CookedTerrainTileDesc::LayerBytes` の該当レイヤに渡せる。

下の段は直前の段の一辺を 2 で割って端数を切り捨て、1×1 まで作る。
縮小前の一辺を S、縮小後を D とすると、
各軸の位置 i に対応する範囲は `[floor(i*S/D), floor((i+1)*S/D))`。
x と z の範囲に入る 16bit 標本の合計を sum、個数を n とし、領域平均を整数除算
`(sum + n/2) / n` で丸める。

`CookedTerrainData::ReadLayerR16(tileIndex, layerIndex, outSamples)` は v0.1 の行優先と
v0.2 のタイル配置のどちらも読み、mip0 の `uint16` 標本を入力と同じ行優先で返す。
作成・読み出しに失敗したときは出力配列を空にして `false` を返す。

## 高さの標本と世界座標

1 タイルに `(TileCells + 1)²` 個の uint16 リトルエンディアン標本を格納する。
z 行ごとに x 昇順の行優先で、標本 (sampleX, sampleZ) のバイト位置は次になる。

```text
DataOffset + 2 * (sampleZ * (TileCells + 1) + sampleX)
```

両座標の範囲は 0..TileCells。隣接タイルは境界の標本を共有する。
ファイル上は各タイルが端の標本をそれぞれ持つため、右端と隣の左端、下端と隣の上端には同じ値を格納する。

ヘッダの HeightMinM/HeightMaxM を使い、標本値 v を次のように高さ [m] へ写像する。
タイルレコードの min/max を写像の範囲として使わない。

```text
heightM = HeightMinM + (HeightMaxM - HeightMinM) * v / 65535
worldX = OriginX + (TileX * TileCells + sampleX) * CellSizeM
worldY = OriginY + heightM
worldZ = OriginZ + (TileZ * TileCells + sampleZ) * CellSizeM
```

`CookedTerrainData::DecodeHeightM` は heightM だけを返し、OriginY は使う側が加算する。
HeightMinM == HeightMaxM も有効で、全標本は同じ高さに写る。

## ハッシュ

FNV-1a64 の初期値は `14695981039346656037`、素数は `1099511628211`。
各バイトについて XOR 後に素数を掛け、64 ビットの桁あふれは 2^64 を法として扱う。

- `PayloadHash`: ファイルの先頭から末尾までのうち、オフセット 32..39 の自分自身の 8 バイトだけを
  入力から除く。0 として入力する処理ではない。ヘッダのほかの値、表、文字列、隙間、全データを含めるため、
  ヘッダの値の改変も検出対象になる。
- `DataHash`: 各タイル・各レイヤの `[DataOffset, DataOffset + DataSize)` 全体を対象とする。
  HGT0 は生の標本列、埋め込み NVTEX はヘッダを含むファイル全体。前後の隙間は含めない。

全体ハッシュは `ComputeCookedTerrainFileHash`、各レイヤのハッシュは
`ComputeCookedTexturePayloadHash` で計算する。
`ComputeCookedTerrainFileHash` は 40 バイト未満の入力では全バイトを対象とするが、有効な NVTRN は 192 バイト以上。
FNV-1a64 は暗号学的な真正性を保証するものではない。

## 拒否の種別と検査順

`CookedTerrainParseStatus` の列挙順は次のとおり。`Success` は全検査が成功した結果を表す。

| 種別 | 条件 |
| --- | --- |
| `Success` | 成功 |
| `InvalidBlob` | 無効または空の blob |
| `HeaderTooSmall` | 192 バイト未満 |
| `BadMagic` | Magic が不一致 |
| `UnsupportedVersion` | 主版が 0 以外、副版が 3 以上、副版 1 で `Flags` が 1 以外、または副版 2 で `Flags` が 2、3 のいずれでもない |
| `EndianMismatch` | EndianMarker が不一致 |
| `HeaderSizeMismatch` | HeaderSize が 192 以外 |
| `FileSizeMismatch` | 宣言したファイル長と実際の長さが不一致（切り詰めを含む） |
| `ReservedFieldNonZero` | ヘッダ・レイヤ・タイルの予約欄、または未使用 LOD 欄が 0 以外 |
| `PayloadHashMismatch` | ファイル全体のハッシュが不一致 |
| `InvalidDimensions` | セル数・TileCells が 0、割り切れない、TileCount が不一致、セル寸法・高さの写像・原点が不正 |
| `InvalidLodCount` | LodCount が 1..8 の外 |
| `InvalidLayerCount` | LayerCount が 1..16 の外 |
| `RecordSizeMismatch` | LayerRecordSize または TileRecordSize が不一致 |
| `TableLayoutMismatch` | 表の配置・大きさ、64 バイト境界、隙間の 0 埋め、ファイル長との整合が不正。副版 2 で `SurfaceHoleTableSize` が 16 未満の場合も含む |
| `IntegerOverflow` | 大きさ・位置などの整数演算や格納可能な件数を超過 |
| `InvalidLayerRecord` | レイヤの規則または意味の文字列が不正 |
| `DuplicateLayerFourCC` | レイヤの FourCC が重複 |
| `TileIndexOutOfRange` | タイル座標が範囲外、または外周タイルが穴の中 |
| `DuplicateTile` | タイル座標が重複 |
| `InvalidTileBounds` | 高さ・AABB が非有限または min > max、有効 LOD 誤差が非有限または負 |
| `LayerRangeOutOfRange` | データ区間がペイロード外、開始が 64 バイト境界以外、または大きさが 0 |
| `HeightSizeMismatch` | HGT0 の大きさが `(TileCells + 1)² * 2` と不一致 |
| `LayerHashMismatch` | DataHash が不一致 |
| `EmbeddedTextureInvalid` | `ParseCookedTexture(sub, false)` の失敗、または形式・色空間がレイヤ表と不一致 |
| `InvalidOuterRing` | 外周の寸法・穴・倍率・原点・予約欄・表の位置や大きさ、タイルの印・共有辺が不正 |
| `OuterEdgeMismatch` | 外周の穴の縁で外周と近景の HGT0 標本が不一致 |
| `InvalidSurfaceHoles` | 副版と `HOL0` の有無が不一致、地表の穴の表の内容（予約欄を含む）が不正、または `HOL0` の形式・意味・寸法・升目の印が不正 |

検査は次の順に行う。整数演算の桁あふれは、その値を使う前に検査する。
表の予約欄と未使用 LOD 欄はその表を読む段階で検査する。パッケージで検証済みの blob は
`PayloadHash` と `DataHash` の再計算を省く。

1. blob が無効・空でないこと、ヘッダ長、Magic、版、EndianMarker、HeaderSize、FileSize、
   ヘッダの予約欄の順に検査する。副版 1・2 の `Flags` 不一致は版の段階で `UnsupportedVersion`。
   副版 0 の `Flags`、副版 0・1 の `SurfaceHoleTableSize` が 0 以外なら予約欄の段階で `ReservedFieldNonZero`。
2. PayloadHash を検査する。
3. 近景の寸法・原点・高さの写像、LodCount、LayerCount、レコード長の順に検査する。
   外周があれば続いて外周の記述の大きさ・寸法・穴・倍率・原点・予約欄を検査する。
4. 大きさ・位置の整数演算の桁あふれを検査し、外周があれば外周表の位置・大きさを検査する。
   続いて表の配置・大きさ・64 バイト境界・ファイル末尾との整合、副版 2 で地表の穴の表が 16 バイト以上あること、
   最後の表の終端からペイロードまでの 0 埋めを検査する（TableLayoutMismatch）。
   続いて、タイル番号と各配列に格納できる件数の上限を検査する（IntegerOverflow）。
5. レイヤ表は全件の予約欄を先に検査する。次に各件の規則と意味の文字列を検査し、
   文字列が先頭から連続して詰まり、印字可能 ASCII であることを求める。
   その後、文字列の合計と文字列表の大きさの一致、FourCC の重複の順に検査する。
6. 近景、外周の順に全件の予約欄と未使用 LOD 欄を先に検査する。
   続いて、近景と外周の座標の範囲、近景と外周の重複、外周の印、
   高さ・AABB・使用する LOD の誤差、各区間の範囲、HGT0 の大きさ、DataHash、
   埋め込み NVTEX の順に、それぞれ近景と外周の全件を検査してから次へ進む。
7. 正常な区間がタイル表の順 × レイヤ表の順に、各開始を 64 バイト境界へ切り上げて
   隙間なく詰まり、整列の隙間が 0 で、最後の区間の終端がファイル末尾であることを検査する
   （TableLayoutMismatch。切り上げの桁あふれは IntegerOverflow）。
   近景に続く外周 HGT0 の順と隙間も検査する。
8. 外周があれば外周の穴の縁で外周と近景の標本を照合する（`OuterEdgeMismatch`）。
9. 最後に `HOL0` が副版 2 のときだけ存在することを確かめる。副版 2 では地表の穴の表の大きさと件数、
   各記録の参照範囲、span と文字の総量、各穴の番号・文字・区間・外接矩形を検査する。表の先頭と各記録の予約欄もここで調べる。
   次に `HOL0` の画素形式・色空間・意味の文字列を確かめ、全 span から升目の重複を調べる。
   各タイルの `HOL0` を `ParseCookedTexture(blob, true)` で展開し、層数・寸法と mip0 のバイト数を確かめ、
   共有辺を含む全標本を表の印と照合する。この段階の不一致は `InvalidSurfaceHoles`。

## manifest との結び付き

| manifest の項目 | 値 |
| --- | --- |
| `kind` | `"world"`（`AssetKind::World = 7`） |
| `entry_type` | `"Trn0"`（`CookedTerrainFormatV0::PackageEntryType`） |
| `format` | `"nvtrn.v0.height16"`（`CookedTerrainFormatV0::ManifestFormat`） |

World は地形・草の場・散布で共用する種別。草の場は `Gfd0`、散布は `Sct0` を使う。

## cook（AssetCook --kind world）

地形スペックの UTF-8 JSON を入力し、NVTRN を 1 件の `Trn0` エントリとしてパッケージへ格納し、
manifest を作成・更新する。コマンドの形は次のとおり（パスは用途に合わせて指定する）。

```powershell
build/Tools/AssetCook/RelWithDebInfo/AssetCook.exe --kind world --format nvtrn.v0.height16 --entry-type Trn0 --input <spec> --out <package.nvpkg> --manifest <manifest.json> --logical Terrain/Example/Example.nvtrn --entry Terrain/Example/Example.nvtrn
```

地形を `--kind world` で焼くときは `--format nvtrn.v0.height16` と `--entry-type Trn0` を使う。
`Raw` など別の entry type は拒否される。既存の manifest があるときは対象の参照を統合する。

### CookAssets の一覧

[CookAssets.ps1](../../Scripts/CookAssets.ps1) は `Assets/AssetSets/*.json` の省略可能な
`worlds` 配列から同じ cook を呼ぶ。各項目は次の欄を持つ。

| 欄 | 指定内容 |
| --- | --- |
| `logical_path` | 地形の論理パス。`Assets/` 接頭辞は正規化で除く |
| `source_path` | 地形スペックのパス。リポジトリのルートを基準に解決する |
| `package_name` | 一覧の `package_root` 以下に作るパッケージの相対パス |
| `entry_name` | パッケージ内のエントリ名。`Assets/` 接頭辞は正規化で除く |
| `format` | 省略時 `nvtrn.v0.height16` |
| `variant` | 省略時は一覧の `default_variant` |

実例は [GrasslandTerrain.json（一覧）](../../Assets/AssetSets/GrasslandTerrain.json)。
`worlds` の地形の変更検出にはスペック自身と `height_source.path` の入力を使う。
外周の高さ入力（`outer_ring.height_source.path`）、ペイント画像（`recipe.paint[].path`）、
地表の穴の PNG（`holes.items[].path`）も指定があれば含める。

蓋を一緒に焼くには `models` に穴ごとに 1 件ずつ `"generate": "terrain-tile:nvtrn:hole-lid:<id>"` を指定し、
`logical_path` をその穴の `lid` に合わせる。`source_path` と `extra_sources` は近景の区画と同じにする。
スペックから焼く場合は、地表の穴に使う PNG も区画と蓋の両方の `extra_sources` に加える。

対象を絞る場合は次のように実行する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CookAssets.ps1 -AssetCookExe build/Tools/AssetCook/Debug/AssetCook.exe -OnlyLogicalPath "Terrain/Grassland/*"
```

`-OnlyLogicalPath` は対象外の項目を既存の `build/CookedAssets/manifest.json` から引き継ぐため、
対象外の参照がそろった manifest が必要。入力と印が一致する項目は省略し、`-Force` を加えると対象を焼き直す。

### スペック

ルートはオブジェクトで、`version` は整数 `1`。
ルート・`height_source`・`height_mapping`・`outer_ring`（その高さ入力・写像を含む）の未知のキーは拒否する。
登録した層の節名（`SpecKey`）もルート直下のキーとして受け付け、節の中のキーは各層の `ParseSpec` で検査する。
数値は有限であることを求め、整数欄は小数を受け付けない。

| 欄 | 意味・条件・省略時の値 |
| --- | --- |
| `height_source` | 必須の入力オブジェクト。以下の欄を持つ |
| `height_source.path` | 必須。完全な絶対パス、または**スペックの親ディレクトリ**を基準にした相対パス |
| `height_source.format` | 必須。`png16`・`png8`・`raw16`・`raw32f`・`exr` |
| `height_source.width` / `height_source.height` | RAW だけに必須の標本数。それぞれ 2..4294967295 の整数。他形式では指定を拒否 |
| `height_source.endian` | RAW だけに指定可能。`little`（既定）または `big` |
| `height_source.exr_channel` | EXR だけに指定可能。チャンネル名を完全一致で選ぶ。省略時は単一チャンネル、または `Y` を選択し、選べなければ拒否 |
| `height_source.flip_z` | 真偽値。既定 `false`。`true` なら z 行を反転する |
| `height_mapping`（整数入力） | `png16`・`raw16`・`png8` では必須。`min_m` と `max_m` の組、または `scale_m` と省略可能な `offset_m`（既定 0）を指定。両方式の混在と `scale` / `offset` は拒否 |
| `height_mapping`（浮動小数点入力） | `raw32f`・`exr` は `scale`（既定 1）・`offset`（既定 0）。オブジェクトごと省略可能。`min_m` / `max_m` / `scale_m` / `offset_m` は拒否 |
| `cell_size_m` | 必須。有限で正の標本間隔 [m] |
| `tile_cells` | タイルの一辺のセル数。既定 128。8..1024 の 2 の冪 |
| `fit` | `error`（既定）・`crop`・`resample`。後述の寸法調整 |
| `require_bit_depth` | 整数 8 または 16。16 は 8bit 入力を拒否する。8 または省略は制限なしで、16/32bit も受け付ける |
| `smooth` | ガウス平滑化の σ [m]。有限で 0 以上。既定 0（平滑化なし） |
| `seed` | 0..4294967295 の整数。既定 0。マスクの値雑音に使い、スペックのバイトとしても `source_hash` に影響する。高さ処理には使わない |
| 登録した層の節（`SpecKey`） | 省略可能。指定した節を使う層だけを生成する。節を持たない法線の層は常に生成する |
| `recipe` | 指定すると MSK0・GRS0・PDL0 を生成する。splat が 1 層以上なら SPL0、5 層以上なら SPL1 も生成する |
| `environment` | 指定すると流れ・日当たり・風当たり・土の深さを ENV0 に書く。空のオブジェクトでも生成する。省略すると ENV0 を生成しない |
| `protection` | 指定すると `PRT0` と領域の一覧を書く。`regions` が空の配列でも両方を書く。節を省略するとどちらも書かない |
| `holes` | 指定すると地表の穴の表と `HOL0` を書く。省略するとどちらも書かず、外周の有無に応じて v0.0 または v0.1 のまま焼く |

整数入力の `min_m/max_m` は `max_m >= min_m` を求め、
`heightM = min_m + v * (max_m - min_m) / D`（PNG8 は `D=255`、ほかは `65535`）で写像する。
`scale_m/offset_m` は生の整数値 `v` に `heightM = offset_m + scale_m * v` を適用する。
RAW32F・EXR は `heightM = offset + scale * v`。入力の単位を推測しない。
入力値と写像後の高さの NaN / Inf は拒否する。

PNG は 2×2 標本以上で、指定した 8/16bit と実ファイルのビット深度が一致する必要がある。
RGB/RGBA は全標本で R=G=B を求め、アルファは使わない。
RAW はヘッダなしの z 行優先・x 昇順で、長さは `width * height * 2`（RAW16）または
`width * height * 4`（RAW32F、IEEE-754）と一致させる。
EXR は選んだチャンネルの標本間隔が 1×1 で、half・float・uint を受け付ける。

`fit` は幅・高さをそれぞれ `tile_cells*N+1`（`N>=1`）へ合わせる。
`error` は不一致を拒否する。`crop` は (x,z)=(0,0) 側を残し、余った大きい座標側を切り捨てる
（1 タイルに満たなければ拒否）。`resample` は `N=max(1, round((sourceSamples-1)/tile_cells))`
で近い寸法を選び、入力両端を対応させた双線形補間を行う。標本間隔は `cell_size_m` のままなので、
寸法調整で地形の物理的な広さも変わる。

PNG8 は `terrain_height_bit_depth=8` を含む警告を出し、1 段の高さ（写像の scale の絶対値）を知らせる。
16bit への再量子化で元の 256 段が増えるわけではない。`smooth` は段差を均す手段となる。
σ を標本単位へ変換して半径 `ceil(3*σ/cell_size_m)` の分離ガウスを x、z の順にかけ、
範囲外の標本位置は端へ丸める。

実際のスペックは [GrasslandTerrain.json](../../Assets/TerrainSpecs/Grassland/GrasslandTerrain.json)。
寒冷地の森の中の、なだらかな谷・小さな尾根・崖を持つ開けた草原で、513×513 標本の PNG16 を
0..64 m に写像し、標本間隔 1 m・128 セル/タイル・`fit=error`・16bit 必須で取り込む。
土・苔・湿った泥・岩肌・草地の 5 層を湿り・傾斜・雑音で混ぜ、流れ・低標高・凹地の湿りと
傾斜による岩、湿りと傾斜による草密度を生成する。凹み度は既定の規則で焼き、雑音の振幅を 0.2 にして
水たまりの縁を少し不揃いにする。道の画像はまだないため `paint` は指定しない。

`outer_ring` は任意のオブジェクトで、指定すると外周の HGT0 を生成する。

| キー（`outer_ring` 内） | 意味・規則 |
| --- | --- |
| `height_source` | 必須。トップレベルと同じ `path`・`format`・RAW 寸法・`endian`・`exr_channel`・`flip_z`。相対パスはスペックの親ディレクトリ基準 |
| `height_mapping` | トップレベルと同じ。整数は `min_m/max_m` または `scale_m/offset_m` が必須。浮動小数点は `scale/offset`（既定 1/0） |
| `cell_size_m` | 既定 16 m。有限で 8..32 m、近景のセル寸法の整数倍（比の相対許容 1e-6） |
| `width_m` | 必須。近景矩形の各辺の外側へ広げる幅 [m]。有限で正、外周セル寸法の整数倍 |
| `blend_m` | 既定 256 m。有限で 0..`width_m`。近景の縁へ寄せる帯の幅。`width_m` が 256 m 未満なら明示する |

外周の原点 X/Z は近景の原点 X/Z からそれぞれ `width_m` を引いた値。
外周のセル数は X/Z ごとに `(近景の幅 + 2*width_m)/cell_size_m` とする。
近景の幅 X/Z が外周のセル寸法で割り切れない入力は拒否する。
外周の `TileCells` は、近景の幅 X/外周セル・近景の幅 Z/外周セル・`width_m`/外周セルの
すべてを割り切る 64 以下の最大の 2 の冪。2 未満になる入力は拒否する。
近景矩形を覆うタイルを穴とし、その外側の全タイルを生成する。
セル倍数の浮動小数点の照合は相対 1e-6 を許容し、近景のセル数は外周との整数比で正確に割り切る必要がある。

外周画像は穴を含む外周矩形全体を覆い、(0,0) と最後の画素が格子の両端に対応する。
指定形式で復号してメートルへ写像し、`flip_z` を適用する。画像寸法と外周の頂点数が異なる場合は
両端を保つ双線形補間で格子へ取り、同じなら恒等変換とする。外周には近景の `fit`・`smooth` を適用しない。
穴の内部・縁の入力高さは生成値へ使わない。

### マスク recipe のキーと既定値

`recipe` 内のオブジェクトは未知のキーを拒否する。数値はすべて有限でなければならない。
各キーは省略できるが、指定した splat 層の `name` とペイントの `path` は必須。
`recipe` 自体を省略するとマスクは生成せず、空の `recipe: {}` では既定値で MSK0・GRS0・PDL0 を生成する。

| キー | 省略時の値と条件 |
| --- | --- |
| `wetness` | `flow_weight=0.5`、`flow_ref_cells=2000`、`low_weight=0.25`、`low_full_m=0`、`low_zero_m=8`、`concave_weight=0.25`、`concave_full_per_m=0.05` |
| `dry_grass` | `base=0.3`、`noise.amplitude=0`、`noise.scale_m=16` |
| `rock` | `slope_start_deg=35`、`slope_full_deg=55` |
| `splat.layers` | 既定は空の配列。0..8 層。各層の `name` は `[a-z0-9_]` の 1..24 文字で重複不可。`weight=1`、`slope_deg`・`height_m`・`wetness` の帯と `noise` は省略可能 |
| `grass_density` | `base=1`、`slope_start_deg=25`、`slope_zero_deg=40`、`wet_start=0.8`、`wet_zero=1`、`road_suppress=1`、`rock_suppress=1` |
| `puddle` | `blur_sigma_m=4`、`blur_full_m=0.25`、`blur_weight=0.4`、`fill_full_m=0.15`、`fill_weight=0.4`、`flow_weight=0.2`、`flow_ref_cells=2000`、`slope_start_deg=2`、`slope_zero_deg=6`、`noise.amplitude=0`、`noise.scale_m=8` |
| `paint` | 既定は空の配列。各要素は必須の `path`、省略時 `road` の `target`、省略時 `override` の `mode` を持つ。詳細は後述 |

湿りの `flow_ref_cells`・`concave_full_per_m` は正、`low_zero_m > low_full_m`。
岩の `slope_full_deg > slope_start_deg`、草密度の `slope_zero_deg > slope_start_deg`・
`wet_zero > wet_start`。草密度の `road_suppress`・`rock_suppress` はそれぞれ 0..1。
各 splat 層の `weight`、帯の `soft`、雑音の `amplitude` は 0 以上で、`scale_m` は正。
雑音の振幅が 0 以外なら、標本間隔から求める格子間隔と座標も計算可能でなければならない。
凹み度の `blur_sigma_m` は 0 以上で、`ceil(3*blur_sigma_m/cell_size_m)` は 4096 以下。
`blur_full_m`・`fill_full_m`・`flow_ref_cells` は正、`blur_weight`・`fill_weight`・`flow_weight` は 0 以上、
`slope_start_deg <= slope_zero_deg` とする。
これら以外の係数には 0..1 などの追加の範囲制限を設けず、最終値を式に従って制限する。
計算中の値が非有限になった場合も cook を拒否する。

帯を省略すると条件なしで常に 1。帯オブジェクトを指定した場合の `min`・`max` の既定値は、
`slope_deg` が 0・90、`height_m` が -1e9・1e9、`wetness` が 0・1、`soft` はいずれも 0。
`max >= min` を求める。`noise` は dry_grass と各 splat 層で共通し、
省略したキーは `amplitude=0`・`scale_m=16`。振幅 0 なら雑音の影響はない。
高さの条件は高さの写像後の絶対値 [m] を使う。

### 環境 `environment` のキー・既定値・計算式

ルートに `"environment": {}` を指定すると、近景の全体格子で 4 つの値を求めて `ENV0` に書く。
`recipe` があれば、そこで求めた流入標本数を使う。`recipe` がなくても同じ方法で流入標本数を求める。
外周の地形が落とす影は日当たりに含めない。

すべてのキーは省略できる。表の既定値は [TerrainEnvironmentRule](../../Tools/AssetCook/TerrainMasks.h) の仮の値。
緯度と北の方位には、実行時に太陽の位置を決める [SunPathSettings](../../Library/Core/Public/Environment/SunPath.h) と同じ既定値を使う。
方位は 0 度が +X、90 度が +Z で、風向には風が吹いていく方位を指定する。
表の `.` はオブジェクトの階層を表す。各数値は有限とし、どの階層でも未知のキーや重複したキーは拒否する。

| キー | TerrainEnvironmentRule の欄 | 既定値・単位 | 範囲 | 意味 |
| --- | --- | --- | --- | --- |
| `latitude_deg` | `LatitudeDeg` | 55 度 | -90..90 | 緯度。北緯を正とする |
| `north_azimuth_offset_deg` | `NorthAzimuthOffsetDeg` | 0 度 | 有限 | 北の方位 |
| `wind_yaw_deg` | `WindYawDeg` | 0 度 | 有限 | 風が吹いていく方位 |
| `flow.ref_cells` | `FlowRefCells` | 2000 標本 | 正 | 流れの値が 1 になる流入標本数 |
| `sun.range` | `SunRange` | 1（無次元） | 正 | 平地に対する日射比が 1 からこの値だけ離れると、日当たりは 0 か 1 になる |
| `sun.shadow_soft_deg` | `SunShadowSoftDeg` | 3 度 | 0 以上 | 影の境界を両側にぼかす角度 |
| `wind.blur_sigma_m` | `WindBlurSigmaM` | 24 m | 0 以上 | 周囲の高さを求めるガウスぼかしの σ |
| `wind.relief_full_m` | `WindReliefFullM` | 4 m | 正 | 高低差の項が ±1 に達する高低差の絶対値 |
| `wind.relief_weight` | `WindReliefWeight` | 0.5（無次元） | 0 以上 | 高低差の重み |
| `wind.slope_full_deg` | `WindSlopeFullDeg` | 30 度 | 0 より大きく 90 以下 | 風に正対する斜面で向きの項が 1 に達する傾斜 |
| `wind.slope_weight` | `WindSlopeWeight` | 0.5（無次元） | 0 以上 | 斜面の向きの重み |
| `soil.blur_sigma_m` | `SoilBlurSigmaM` | 8 m | 0 以上 | 凹みを求めるガウスぼかしの σ |
| `soil.concave_full_m` | `SoilConcaveFullM` | 0.5 m | 正 | 凹みの項が ±1 に達する高低差の絶対値 |
| `soil.slope_start_deg` | `SoilSlopeStartDeg` | 5 度 | `slope_zero_deg` 未満 | 土が浅くなり始める傾斜 |
| `soil.slope_zero_deg` | `SoilSlopeZeroDeg` | 45 度 | `slope_start_deg` より大きい | 土の深さが 0 になる傾斜 |

次の式では `sat(v) = clamp(v,0,1)`、`ramp(v,a,b) = sat((v-a)/(b-a))` とし、角度は度で表す。
`F` は自分を含む流入標本数、`h` は量子化前の高さ [m]、`n` は上向きの単位法線、`slope` は斜面の傾斜。
`blur(h,σ)` は高さのガウスぼかしで、σ が 0 なら元の高さを使う。
風と土のどちらも半径 `ceil(3*σ/cell_size_m)` が 4096 標本を超えると計算を中止する。

```text
R = sat(ln(1+F) / ln(1+flow.ref_cells))
G = sat(0.5 + 0.5 * (light/flat - 1) / sun.range)

relief = clamp((h - blur(h,wind.blur_sigma_m)) / wind.relief_full_m, -1, 1)
facing = clamp(-(n.x*cos(wind_yaw_deg) + n.z*sin(wind_yaw_deg)) / sin(wind.slope_full_deg), -1, 1)
B = sat(0.5 + 0.5 * (wind.relief_weight*relief + wind.slope_weight*facing))

concave = clamp((blur(h,soil.blur_sigma_m) - h) / soil.concave_full_m, -1, 1)
A = (1 - ramp(slope,soil.slope_start_deg,soil.slope_zero_deg)) * sat(0.5 + 0.5*concave)
```

日射量 `light` は年の 80・172・266・355 日目について、昼を 8 等分した各区間の中央で
`区間の時間数 * 可視率 * max(0, dot(n, 太陽への単位ベクトル))` を求め、全区間分を足した値。
昼のない日は飛ばす。地形の仰角は 45 度刻みの 8 方位で最大値（下限 0 度）を求め、太陽の方位に合わせて線形補間する。
`d = 太陽高度 - 地形の仰角`、`s = sun.shadow_soft_deg` とすると、可視率は `ramp(d,-s,s)`。
`s=0` なら `d>0` のときだけ 1 で、ほかは 0。`flat` は法線を真上、地形の仰角を 0 度として同じ方法で求めた日射量。

各値は無次元で、`round(255*値)` を 8bit で記録する。全体が平地で設定が既定値なら、
日当たり・風当たり・土の深さは 0.5（8bit では 128）になる。
流れは流入標本数を対数で正規化した値で、平地でも標本ごとに変わり得る。

### 保護の領域 `protection` のキー・既定値・重なりの決まり

ルートに `protection` を指定するときは、時間の経過による変化を抑える領域を配列 `regions` に並べる。
`regions` は必須で、空の配列なら `PRT0` の全標本が 0 になり、一覧も空になる。
`freeze`（凍結）は植生も踏み跡も変えない。`no_trail` は踏み跡による道だけを作らせない。
どちらもプレイヤーや敵の移動・行動は制限しない。次の例はスペックのうち `protection` だけを示す。

```json
{
  "protection": {
    "regions": [
      { "shape": "circle", "stage": "freeze", "center": [12, 8], "radius_m": 4, "falloff_m": 1 },
      { "shape": "box", "stage": "freeze", "center": [24, 8],
        "half_extents_m": [5, 2], "yaw_degrees": 30 },
      { "shape": "polygon", "stage": "no_trail", "center": [12, 8],
        "points": [[-3, -2], [3, -2], [0, 5]] }
    ]
  }
}
```

位置はワールドの x・z で表し、近景の原点は (0,0)。`height_source.flip_z` は領域の座標に影響しない。
長さ・座標・角度は `float` に収まる有限の数とする。未知のキー、重複したキー、その形で使わないキーは拒否する。

| キー | 対象の形と指定の要否 | 既定値・単位 | 範囲・意味 |
| --- | --- | --- | --- |
| `shape` | すべて必須 | なし | `circle`（円）・`box`（箱）・`polygon`（多角形） |
| `stage` | すべて必須 | なし | 保護の段階。`freeze` または `no_trail` |
| `priority` | すべて任意 | 0 | 符号付き 32 ビット整数。大きいほど優先する |
| `falloff_m` | すべて任意 | 0 m | 0 以上。境界の外側で強さが 0 になるまでの幅 |
| `center` | 円・箱で必須、多角形で任意 | 多角形は `[0, 0]` m | 領域の中心のワールド座標 `[x, z]`。多角形では局所座標の原点 |
| `radius_m` | 円のみ（必須） | なし（m） | 正の半径 |
| `half_extents_m` | 箱のみ（必須） | なし（m） | 局所の x・z 軸に沿った辺の長さの半分を `[x, z]` で指定。両方とも正 |
| `points` | 多角形のみ（必須） | なし（m） | 中心と向きを基準にした局所座標 `[x, z]` の配列。頂点は 3 つ以上 |
| `yaw_degrees` | 箱・多角形のみ（任意） | 0 度 | 正の回転で局所の +Z がワールドの +X に向かう |

多角形の頂点はどちら回りでもよい。始点を末尾に重ねず、面積が 0 にならないようにする。
辺どうしは隣り合う辺の共通の端点でだけ接してよい。

領域の内側と境界では強さが 1 で、外側では `falloff_m` の幅で 0 まで下がる。幅が 0 なら外側はすべて 0。
その位置で強さが 0 より大きい領域のうち、優先度が最も高いものだけを選ぶ。
その中で `freeze` と `no_trail` の強さの最大値をそれぞれ取り、該当する領域がない段階は 0 とする。
両方の段階を効かせたい所は例の円と多角形のように同じ優先度で重ねる。
優先度の高い領域のぼかしがかかる所では、優先度の低い領域の方が強くても、高い方の弱い値を使う。

誤りは 0 から数えた領域の番号と欄で示す。例の多角形の頂点を 2 つにすると `protection.regions[2].points`、
円の半径を `float` に収まらない `1e40` にすると `protection.regions[0].radius_m` を示す。
多角形の辺が交わるときは両方の辺の始点も示す。`NaN`・`1e999` などを JSON として読み取れないときは
行と文字の位置を 1 から数えて示す。

近景の標本ごとに凍結の強さを `round(強さ*255)` で 8bit にして `PRT0` に書く。
`no_trail` の領域は一覧だけに書き、専用の層は作らない。
実行時も両方の段階の優先度を同じ決まりで比べるため、一覧には凍結の領域も含める。
一覧は `"format": "protection_regions.v0"` とスペックの `regions` を持つ UTF-8 の JSON である。

### 地表の穴 `holes` のキー・既定値・誤り

ルートに `holes` を指定するときは、必須の配列 `items` に穴を 1 つ以上書く。
地表の穴が要らなければ `holes` ごと省く。未知のキー、重複したキー、その形で使わないキーは拒否する。

```json
{
  "holes": {
    "items": [
      { "name": "north_entrance", "id": 1, "lid": "Terrain/Example/HoleLid_1.generated",
        "shape": "circle", "center": [12, 8], "radius_m": 4 },
      { "name": "shaft", "id": 2, "lid": "Terrain/Example/HoleLid_2.generated",
        "shape": "box", "center": [40, 20], "half_extents_m": [3, 2], "yaw_degrees": 30 },
      { "name": "crack", "id": 5, "lid": "Terrain/Example/HoleLid_5.generated",
        "shape": "polygon", "center": [60, 60], "points": [[-3, -2], [3, -2], [0, 5]] },
      { "name": "painted", "id": 9, "lid": "Terrain/Example/HoleLid_9.generated",
        "shape": "png", "path": "holes.png", "threshold": 128 }
    ]
  }
}
```

| キー | 対象の形と指定の要否 | 範囲・意味 |
| --- | --- | --- |
| `name` | すべて必須 | 穴の名前。1..255 バイトの印字可能 ASCII |
| `id` | すべて必須 | 作者が決める 1..4294967295 の整数。ほかの穴を追加しても並べ替えても変えない |
| `lid` | すべて必須 | 穴を塞ぐ蓋のメッシュの相対論理パス。先頭の `Assets/` を含め、記述した文字列全体を 1..255 バイトの印字可能 ASCII に限る。保存時に先頭の `Assets/` を除く。蓋のメッシュを焼くときと同じく、正規化後のパスに `:` は使えない |
| `shape` | すべて必須 | `circle`（円）・`box`（箱）・`polygon`（多角形）・`png`（画像） |
| `path` | `png` のみ（必須） | 8bit PNG のパス。相対パスはスペックの親ディレクトリを基準にする |
| `threshold` | `png` のみ（任意） | 1..255 の整数。既定 128 |

名前・番号・蓋の論理パスはそれぞれ穴どうしで重複できない。
円・箱・多角形に使う `center`・`radius_m`・`half_extents_m`・`yaw_degrees`・`points` の
指定の要否、既定値、単位、範囲、形の決まりは上の `protection.regions` と同じ。
位置はワールドの x・z で表し、`height_source.flip_z` の影響を受けない。
`cell = cell_size_m` として、升目 (x, z) の中心 `((x+0.5)*cell, (z+0.5)*cell)` が形の内側か境界にあれば穴になる。
升目の中心が境界から外側にずれていても、ずれが升目の一辺の 1/1000 未満なら境界上とみなす。
この判定と外接矩形の計算には、地形の記述にある数値と升目の中心座標を倍精度のまま使う。

PNG は 1 画素が 1 升目に対応する。幅と高さはそれぞれ `fit` 適用後の近景の標本数から 1 を引いた値に合わせる。
グレーの値または赤の値が `threshold` 以上なら穴になる。アルファは使わない。
`height_source.flip_z` が `true` なら行を反転する。

次の場合は処理を止め、`holes.items[<番号>]` で配列内の位置を示す。番号は 0 から数えた添字で、`id` とは別である。

- 形が近景の範囲から升目の一辺の 1/1000 を超えてはみ出す。外周の有無にかかわらず近景の範囲を使い、外周の帯には穴を開けられない。
- 穴に含まれる升目が 1 つもない。
- 同じ升目が複数の穴に入る。
- 1 タイルの升目がすべて穴になり、区画のメッシュに三角形が残らない。

### マスクの計算式

以下では `clamp(v,0,1)` を 0..1 への制限、`ramp(v,a,b)=clamp((v-a)/(b-a),0,1)` とする。
帯の `band(v)` は `min <= v <= max` または帯の省略時に 1。それ以外は境界までの距離を `d` とし、
`soft > 0` なら `max(0,1-d/soft)`、`soft=0` なら 0。

傾斜は量子化前の高さについて NRM0 と同じ中心差分（外周は片側差分）を使い、
`slope_deg = atan(sqrt(dhdx²+dhdz²))*180/π` とする。
雑音は標本間隔で `L=scale_m/cell_size_m` とした値雑音。
`gx=x/L`・`gz=z/L` の各整数部と小数部を取り、小数部を `f*f*(3-2*f)` で補間し、
4 隅のハッシュ値を双線形補間する。ハッシュは seed・salt・格子座標を splitmix64 で混ぜた上位 53 bit を
0..1 未満に写し、格子座標は uint32 で折り返す。salt は枯れ草が 1、凹み度が 2、splat の層番号 k が `16+k`。

湿りは、まず priority-flood で窪地を埋めて流れ集積 `A` を求める。
全外周標本を高さと投入順をキーとする最小優先度付きキューに入れ、取り出した標本の未訪問の 8 近傍を
`max(近傍の元の高さ, 取り出した標本の埋めた高さ)` で投入する。流れ先は取り出した標本で、外周には流れ先がない。
外周も近傍も z 昇順・同じ行では x 昇順で投入し、同じ高さは投入順で決める。
各標本の `A` を 1 で初期化し、取り出し順を逆にたどって流れ先へ加算する。
高さを `h`、標本間隔を `cell` とし、範囲外の隣接位置を端へ丸めると、湿りは次となる。

```text
flow    = clamp(ln(1+A) / ln(1+flow_ref_cells), 0, 1)
low     = 1 - ramp(h, low_full_m, low_zero_m)
lap     = (h(x+1)+h(x-1)+h(z+1)+h(z-1)-4*h) / cell²
concave = clamp(lap / concave_full_per_m, 0, 1)
wetness = clamp(flow_weight*flow + low_weight*low + concave_weight*concave, 0, 1)
dry    = clamp(base + amplitude*(2*noise(1)-1), 0, 1)
road   = 0
rock   = ramp(slope_deg, slope_start_deg, slope_full_deg)
```

`dry` の `base`・`amplitude` は `dry_grass` の値。岩に雑音は加えない。
この 4 値へペイントを適用してから、ペイント後の湿りを用いて splat 層 k を計算する。

```text
raw_k = weight_k * band_k(slope_deg) * band_k(h) * band_k(wetness)
        * max(0, 1 + amplitude_k*(2*noise(16+k)-1))
```

`raw_k` にその層のペイントを適用し、合計が 0 以下なら層 0 を 1、他を 0 とする。
それ以外は合計で割って正規化し、各重みの `floor(weight*255)` と小数部分を求める。
残りは小数部分の大きい順に 1 ずつ加え、同値なら層番号の小さい方を優先する（最大剰余法）。
こうして mip0 では splat 層のバイトの総和が標本ごとにちょうど 255 になる。

草密度はペイント後の湿り・道・岩を使い、最後に草密度ペイントを適用する。

```text
grass = clamp(base * (1-ramp(slope_deg,slope_start_deg,slope_zero_deg))
              * (1-ramp(wetness,wet_start,wet_zero))
              * (1-road_suppress*road) * (1-rock_suppress*rock), 0, 1)
```

凹み度は `recipe.puddle` の値を使う。高さ `h` を σ=`blur_sigma_m` の分離ガウスで x、z の順にぼかす。
半径は `ceil(3*blur_sigma_m/cell_size_m)`、格子外は点対称に折り返して一次の面を保つ。
ぼかした高さを `h_blur`、priority-flood で埋めた高さを `h_fill`、流れ集積を `A` とすると、次の式で求める。

```text
B      = clamp((h_blur - h) / blur_full_m, 0, 1)
D      = clamp((h_fill - h) / fill_full_m, 0, 1)
Q      = clamp(log1p(A) / log1p(flow_ref_cells), 0, 1)
gate   = 1 - ramp(slope_deg, slope_start_deg, slope_zero_deg)
puddle = clamp((blur_weight*B + fill_weight*D + flow_weight*Q) * gate * noise_factor, 0, 1)
```

`noise_factor` は `max(0, 1 + amplitude*(2*noise(2)-1))` で、`noise.amplitude=0` なら雑音を掛けない。
ペイント前の凹み度は傾斜が `slope_zero_deg` 以上の斜面で 0 になる。
ただし `slope_start_deg` と `slope_zero_deg` が等しい場合、`gate` はその傾斜以下で 1、超えると 0 になる。
計算は行の帯ごとにスレッドへ分けるが、結果はスレッド数に依らない。最後に target が `puddle` のペイントを適用する。

splat 以外は、ペイント適用後に `round(clamp(v,0,1)*255)` で 8bit へ量子化する。

### ペイント

`paint` の `target` は `wetness`・`dry_grass`・`road`・`rock`・`grass_density`・`puddle`、または
存在する層の `splat.<name>`。`path` はスペックの親ディレクトリ基準の相対パスか絶対パス。
`mode` は `override` または `multiply`。

画像は 8bit PNG に限り、16bit などは拒否する。1..4 チャンネルを受け付け、チャンネル 0 を値とする。
2 チャンネルならチャンネル 1、4 チャンネルならチャンネル 3 をアルファとし、それ以外のアルファは 255。
寸法は `fit` 後の全体高さ格子と一致する必要がある。`height_source.flip_z=true` ならペイントも z 行を反転するため、
画像は高さ入力と同じ向きに描く。

各画素の `p=値/255`、`a=アルファ/255`、適用前の値を `v` とすると、
`override` は `v*(1-a)+p*a`、`multiply` は `v*((1-a)+p*a)`。
同じ target には配列の順に重ねる。湿り・枯れ草・道・岩は各値の生成後、splat は正規化前の raw、
草密度・凹み度はそれぞれの生成後に適用する。

### 処理の順序と生成値

1. スペックを読み、登録順に使う層を作って各層の節を読み取る。
2. 近景の高さを取り込み、メートルへ写像する。`flip_z`、`fit`、`smooth` の順に適用する。
   `outer_ring` があれば外周の高さも取り込み、写像と `flip_z` までを適用する。
3. 近景の全体格子で `Shape` から `SpeciesDensity` まで順に各段を実行する（下の「層の足し方」参照）。
   `holes` があれば `Hole` の段で地表の穴に含まれる升目を決める。
   `Surface` ではまず量子化前の高さから法線を求める。中心差分（格子の外端だけ片側差分）で
   `dx=dh/dx, dz=dh/dz` を求め、`normalize(-dx,1,-dz)` を使う。
   次に `recipe` があればペイントを配列順に読み、同じ高さ格子で湿り・枯れ草・道・岩、splat の重み、
   草密度を求め、最後に凹み度を計算する。
   `environment` があれば、続く `Environment` の段で流れ・日当たり・風当たり・土の深さを求める。
   `protection` があれば、`Protection` の段で標本ごとに凍結の強さと道の形成を抑える強さを求める。
4. 外周があれば、各段を終えた近景の高さと外周の入力から外周格子を作る。
   ファイル全体の min/max を float に丸め、`round((heightM-min)/(max-min)*65535)` を
   0..65535 へ制限して近景の高さを `uint16` に量子化する。min と max が等しければ 0 とする。
5. `HGT0` の後に登録順で各層の出力を集める。近景のタイルごとに高さを切り出し、
   復元した高さから LOD 誤差・高さの min/max・AABB を求めてから、各層の出力を切り出す。
   各タイルは `(tile_cells+1)²` 標本を持つ。隣接タイルは全体格子の同じ標本を使うので、mip0 の共有辺はビット一致する。
6. 外周があれば外周の高さも同じ範囲で量子化してタイルを作る。
   各タイルを NVTRN へ書き、`Trn0` エントリのパッケージと manifest を書く。

外周格子の高さは次のように求める。
穴の外の頂点について、近景矩形までのユークリッド距離を `d`、矩形上の最近点を `p` とする。
`hEdge` は量子化前の近景高さを `p` で辺に沿って線形補間した値、`hInput` は外周画像の双線形補間値。
`t=clamp(d/blend_m,0,1)`、`w=t*t*(3-2*t)` として `h=hEdge+(hInput-hEdge)*w` を double の m で求める。
`blend_m=0` なら `w=1` とする。角の外側も同じユークリッド距離を使う。

ヘッダの高さ写像は、近景の全標本と、穴の外の外周格子の頂点高さを合わせた min/max。
その float の写像で近景と外周を量子化するため、外周があると近景の uint16 は変わり得る。
穴の縁（角を含む）は量子化済みの近景 uint16 をそのまま写す。
近景の格子番号は `(外周の格子番号 - 穴の最初のセル番号)*R`、`R=round(外周セル/近景セル)`。
これにより共有辺だけでなく、穴の角に点だけ接する外周タイルも同じ標本値を持つ。

外周タイルの高さ min/max・AABB・LOD 誤差は近景と同じ関数で、外周の量子化後の復元高さから求める。
外周の AABB の x/z は外周原点からのタイル座標に、近景原点から外周原点への差を加える。
LOD 数は近景と共通の 4。外周の stride は `min(1<<LOD, 外周TileCells)` とし、
タイル全体より粗い LOD には最粗格子の誤差を使う。外周が持つレイヤは HGT0 だけである。

`NRM0` は線形 RG8（`RG8UNorm`）の NVTEX 全体を埋め込んだレイヤ。
R に x、G に z を `round((n*0.5+0.5)*255)`（0..255 に制限）で符号化する。
読み手は R/G を `n=byte*2/255-1` で戻し、上向きの y を
`sqrt(max(0,1-x²-z²))` で復元する。ミップは領域平均で生成し、法線の再正規化はしない。

層の登録順は法線、`recipe`、`environment`、`protection`、`holes`。近景では HGT0・NRM0 に続けて、
指定した節から生成したレイヤを次の表の順に書く。どの節もなければ HGT0・NRM0 だけを書く。
表の各レイヤには線形の NVTEX 全体を埋め込む。

| FourCC | NVTEX format / PixelFormat | 意味の文字列 | チャンネル |
| --- | --- | --- | --- |
| `MSK0` | `nvtex.v0.rgba8.linear` / RGBA8UNorm | `terrain.mask.r=wetness.g=dry_grass.b=road.a=rock` | R=湿り、G=枯れ草、B=道、A=岩 |
| `SPL0` | `nvtex.v0.rgba8.linear` / RGBA8UNorm | `terrain.splat:` + 層 0..3 の名前をカンマで連結 | RGBA=層 0..3。1 層以上のとき生成 |
| `SPL1` | `nvtex.v0.rgba8.linear` / RGBA8UNorm | `terrain.splat:` + 層 4..7 の名前をカンマで連結 | RGBA=層 4..7。5 層以上のとき生成 |
| `GRS0` | `nvtex.v0.r8.linear` / R8UNorm | `terrain.grass.density` | R=草密度 |
| `PDL0` | `nvtex.v0.r8.linear` / R8UNorm | `terrain.puddle.potential` | R=凹み度（水たまりのできやすさ、0..1） |
| `ENV0` | `nvtex.v0.rgba8.linear` / RGBA8UNorm | `terrain.environment.r=flow.g=sun.b=wind.a=soil_depth` | R=流れ、G=日当たり、B=風当たり、A=土の深さ |
| `PRT0` | `nvtex.v0.r8.linear` / R8UNorm | `terrain.protection.freeze` | R=凍結の強さ（0..1） |
| `HOL0` | `nvtex.v0.r8.linear` / R8UNorm | `terrain.hole.cell` | R=地表の穴の印（地表 0、穴 255） |

地形の GBuffer シェーダーは `PDL0` から凹み度を読む。
実行時は `TerrainHeightField::HasPuddlePotential` で層の有無を確認でき、
`TerrainHeightField::SamplePuddlePotential` は最も近い頂点の値を返す。層のない古い NVTRN と範囲外では 0 として読む。

各タイルの NVTEX は全ミップを持つ。`HOL0` 以外は各チャンネルの領域平均を丸めて縮小する。
指定のない splat 層のチャンネルは 0。splat の総和 255 を保証するのは mip0 だけである。
レイヤは `FindLayer` で FourCC から検索できる。

LOD 数は 4、stride は順に 1/2/4/8。LOD0 の誤差は 0。
各粗いセルの境界を含む全 LOD0 標本について、粗いセルの四隅から両方の対角線による
三角形補間を計算し、量子化後に復元した LOD0 の高さとの差の絶対値の最大を記録する。
両対角を含めるため、描画側の対角線の向きに依存しない。単位は m、集計は double、格納は float。

AABB は原点からの相対座標で、タイル (tx,tz)、`T=tile_cells`、`c=cell_size_m` に対し、
min は `(tx*T*c, tileHeightMin, tz*T*c)`、
max は `((tx+1)*T*c, tileHeightMax, (tz+1)*T*c)`。
y の範囲は量子化後に復元した全タイル標本の min/max で、x/z はタイルのセル範囲。
この cook が生成する原点は (0,0,0)。

### 層の足し方

高さの `HGT0` は地形の cook が先頭に書く。それ以外の層を追加するときに変更するのは次の 3 か所だけである。

1. `Tools/AssetCook/TerrainLayers/` に `.cpp` を 1 つ作り、
   [TerrainLayer.h](../../Tools/AssetCook/TerrainLayers/TerrainLayer.h) の `ITerrainLayer` を実装する。
   同じファイルに生成関数と登録用の定数を定義する。
2. [TerrainLayerRegistry.cpp](../../Tools/AssetCook/TerrainLayers/TerrainLayerRegistry.cpp) の
   `AppendTerrainLayerRegistrations` で定数を宣言し、一覧の末尾にそのアドレスを追加する。
3. [Tools/AssetCook/CMakeLists.txt](../../Tools/AssetCook/CMakeLists.txt) の `AssetCookLib` のソース一覧に、
   新しい `.cpp` を `TerrainLayers/` から始まるパスで追加する。

#### 層の実装と登録

節を持たず常に動く層の例は [TerrainNormalLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainNormalLayer.cpp)、
1 つの節から複数のレイヤを出す例は [TerrainRecipeLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainRecipeLayer.cpp) にある。
`recipe` の最大 5 出力は同じ設定とペイント配列を使い、湿りなどの計算結果を共有する。
ペイントを配列順に一度だけ読み、`source_hash` に加える順序を保つため、出力ごとに実装を分けない。

| `ITerrainLayer` の関数 | すること |
| --- | --- |
| `ParseSpec` | ルート直下の節を検査し、計算に必要な値を保存する。JSON への参照は残さない。節を持たない層には無効な `section` が渡るので、節を読まずに初期化する |
| `Compute` | 登録した段で近景の全体格子を使って計算する。タイルに切り出す値は層に保存し、後の層で使う値は格子に公開する |
| `GetOutputs` | 計算後に空の配列を受け取り、出力ごとに `TerrainLayerOutput`（`FourCC`、`PixelFormat`、`Semantic` の順）を追加する。高さだけを変える層は何も追加しない |
| `CutTile` | 指定された出力の 1 タイル分を NVTEX にして `outBytes` に書く。`outputIndex` はこの層の `GetOutputs` で追加した順に 0 から数える |

[TerrainLayerRegistry.h](../../Tools/AssetCook/TerrainLayers/TerrainLayerRegistry.h) の `TerrainLayerRegistration` には
エラーに表示する登録名（`Name`）、節名（`SpecKey`）、計算の段（`Stage`）、生成関数（`Create`）を指定する。
複数の層で同じ節名を使える。`SpecKey` が `nullptr` なら常に動く。
新しい任意の層には節名を指定し、節のないスペックでは従来と同じ出力にする。

次は既存の `recipe` の登録例。層の `.cpp` で `TerrainLayerRegistry.h` を読み込み、
`NorvesLib::Tools::AssetCook` 名前空間で層のクラスを定義した後に次のように書く。
登録用の定数は無名名前空間の外で定義する。

```cpp
namespace
{
    Core::Container::TUniquePtr<ITerrainLayer> CreateTerrainRecipeLayer()
    {
        return Core::Container::MakeUnique<TerrainRecipeLayer>();
    }
}

extern const TerrainLayerRegistration TerrainRecipeLayerRegistration =
{
    "recipe", "recipe", TerrainLayerStage::Surface, CreateTerrainRecipeLayer
};
```

`AppendTerrainLayerRegistrations` では次のように定数を直接参照する。
ファイル内では `HGT0` に続いて登録順に層が並び、各層の中では `GetOutputs` の順に並ぶ。
計算の段にかかわらず、新しい層の `push_back` は既存の一覧の最後に置く。

```cpp
extern const TerrainLayerRegistration TerrainRecipeLayerRegistration;
out.push_back(&TerrainRecipeLayerRegistration);
```

出力は線形の R8・RG8・RGBA8・R16 の UNorm に限る。意味の文字列（`Semantic`）は印字可能な ASCII で 1..255 文字とする。
レイヤ数は `HGT0` と各層の全出力を合わせて 16 までとし、FourCC は重複させない。
同じバイナリと同じ入力なら、スレッド数を変えても同じバイト列を出力する。

#### 計算の段と値の受け渡し

`RunTerrainLayerStages` は [TerrainLayerGrid.h](../../Tools/AssetCook/TerrainLayers/TerrainLayerGrid.h) の
`TerrainLayerStage` を次の順に実行する。同じ段の中では登録順に計算する。

| 順番 | 段 | すること | 今ある層 | 予約している層 |
| ---: | --- | --- | --- | --- |
| 1 | `Shape` | 地形の高さを調整する | なし | なし |
| 2 | `WaterCarve` | 水域を掘り、水深と水面の高さを求める | なし | `WDP0`・`WSL0` |
| 3 | `Hole` | 地表の穴にする升目を決める | `HOL0` | なし |
| 4 | `Surface` | 確定した高さから法線と地表のマスクを求める | `NRM0`、`recipe` の `MSK0`・`SPL0`・`SPL1`・`GRS0`・`PDL0` | なし |
| 5 | `Environment` | 流れの集積・日当たり・風当たり・土の深さを求める | `ENV0` | なし |
| 6 | `Protection` | 保護の強さを段階ごとに求める | `PRT0` | なし |
| 7 | `Trail` | 踏み跡の強さと消えにくさを求める | なし | `TRL0` |
| 8 | `SpeciesDensity` | 種ごとの密度を求める | なし | なし |

`Compute` では `context.Grid`（`TerrainLayerGrid`）の `GetHeights` で高さを読む。
`ReplaceHeights` で高さを変えられるのは `Shape` と `WaterCarve` だけである。
この 2 段でも、窪地を埋めた高さ（`FilledHeightM`）か流れの集積（`FlowAccumulation`）を公開した後は高さを変えられない。

- `PublishField` に値の種類（`TerrainGridField`）と全標本分の有限な `double` の配列を渡す。
  標本 (x, z) の位置は `z * Width + x`。公開した配列は格子が持ち、同じ種類の値は上書きできない。
- `GetField` は公開済みの配列を読み取り専用で返す。未公開なら空なので、使う層で既定値を決める。
- 流れが必要なら高さの変更を終えてから `EnsureFlow` を呼ぶ。`FilledHeightM` と `FlowAccumulation` が
  両方そろっていればそのまま使い、足りなければ流れを計算して未公開の値だけを追加する。

`holes` は高さを変えず、地表の穴の印を `TerrainGridField::Hole` として後の段に公開する。
格子の値は穴が 1、地表が 0 である。

`recipe` はペイントを適用した後の `Wetness`・`DryGrass`・`Road`・`Rock` を量子化前の値で公開する。
別の層が 1 つでも先に公開すると、`recipe` があるスペックでは二重の公開になり cook が止まる。
`FilledHeightM` と `FlowAccumulation` については `recipe` も未公開の値だけを追加する。
`environment` は `EnsureFlow` で流れの集積を用意し、量子化前の `SunExposure`・`WindExposure`・`SoilDepth` を格子に公開する。

`protection` は量子化前の凍結の強さを `Protection`、道の形成を抑える強さを `NoTrail` として格子に公開する。
次の `Trail` の段で踏み跡を焼くときは、この 2 つの値（0..1）を読む。
`no_trail` の領域が 1 つもなければ `NoTrail` は公開せず、読む側は 0 とみなす。
領域の一覧は `TerrainLayerComputeContext::ProtectionRegionList` に渡す。

追加の入力ファイルは `Compute` に渡る `TerrainLayerComputeContext::Inputs` を使い、
`context.Inputs.Read(path, bytes, error)` で読む。読み取りに成功するとファイルの内容が `source_hash` に、
パスが入力一覧（`InputFiles`）に加わる。複数のファイルを読む順序も固定する。

#### タイルの切り出し

`CutTile` には [TerrainLayerTiles.h](../../Tools/AssetCook/TerrainLayers/TerrainLayerTiles.h) の `TerrainLayerTile` が渡る。
全体格子の配列は z 行ごとに x 昇順で並べ、隣接タイルとの共有辺を含めて切り出す。

| 値の持ち方 | 切り出し方 |
| --- | --- |
| 8bit（R8・RG8・RGBA8、`HOL0` を除く） | `CutTerrainLayerTile8` に全体の画素配列と画素形式を渡す |
| `HOL0`（R8） | 共有辺を含む升目の印を切り出し、どのミップも 0 と 255 だけで表す |
| 量子化済みの 16bit（R16） | `CutTerrainLayerTile16` に全体の `uint16_t` 標本配列を渡す |
| 地形と同じ高さの範囲で量子化する 16bit（`WSL0` など） | `CutTile` でそのタイルの標本だけを `HeightMinM`・`HeightMaxM` で量子化し、標本配列、一辺の標本数 `TileCells + 1`、`outBytes` を `Core::Asset::BuildCookedTerrainLayerR16` に渡す |

`TerrainLayerTile` の `HeightMinM`・`HeightMaxM` は外周も含めたファイル全体の下限と上限である。
タイル表にある同名の欄はそのタイルの高さの範囲を示すので、量子化には使わない。

#### 予約している層

次の 3 層は地形の cook では生成しない。
標本はほかの層と同じく、タイルごとに `(TileCells + 1)²` の格子に並べる。

| FourCC | 画素の形式 | 意味 | 計算の段 |
| --- | --- | --- | --- |
| `TRL0` | RG8・線形 | R=踏み跡の強さ、G=消えにくさ | `Trail` |
| `WDP0` | R16・線形 | ナビ用の水深。正規化値 1.0 が 8 m に相当し、8 m より深い所は 8 m とする。ナビの cook はすでにこの層を読む（`kNavWaterDepthLayerMaxMeters`） | `WaterCarve` |
| `WSL0` | R16・線形 | 水面の高さ。地形と同じ高さの範囲で量子化する。水のない標本は 0 とし、水の有無は `WDP0` で判定する | `WaterCarve` |

`WDP0` の意味の文字列は、ナビの cook が検査する
[`kNavWaterDepthLayerSemantic`](../../Library/Modules/AI/Public/AI/Navigation/NavTerrainSources.h)（`terrain.water.depth`）に合わせる。

### manifest と決定性

`kind=world`、`entry_type=Trn0`、`format=nvtrn.v0.height16`、`cooked_version=0`。
`cooked_hash` はパッケージに入る NVTRN の全バイトを対象にした payload の FNV-1a64 で、
NVTRN ヘッダの `PayloadHash`（自身の 8 バイトを除く）とは異なる。
`source_hash` はスペックと参照した全入力のバイトから求める FNV-1a64。
スペック、近景の高さファイル、外周があれば外周の高さファイル、各層が読んだ追加の入力の順に処理する。
追加の入力は読み取った順に加える。先に `Hole` の段で `holes.items` の PNG を読み、
続いて `Surface` の段で `recipe.paint` の画像を配列順に読む。
各ファイルのバイト長を uint64 リトルエンディアン 8 バイトで投入し、続けてそのファイルの全バイトを投入する。
`InputFiles` にも同じ順で入力パスを追加する。パスの文字列ではなくファイル内容が対象で、
JSON の空白や seed だけの変更もハッシュを変える。

`protection` があれば、地形と同じ `.nvpkg` の 2 つ目の項目に領域の一覧を入れ、manifest に次の行を加える。
[CookAssets.ps1](../../Scripts/CookAssets.ps1) もこの行を受け付ける。

| manifest の項目 | 一覧の値 |
| --- | --- |
| `kind` / `format` | `raw` / `raw.v0` |
| `logical_path` | `<地形の論理パス>.protection.json` |
| `entry_name` | `<地形の項目名>.protection.json` |
| `entry_type` | raw 共通の `"Raw "`（末尾に空白 1 文字） |
| `cooked_package` / `variant` / `source_hash` | 地形の行と同じ |

一覧と同じ論理パスの行があれば、焼いた一覧の行で置き換える。
`protection` を消して焼き直すと、前に地形と一緒に焼いた一覧の行だけを manifest から消す。
一緒に焼いたかどうかは既存の manifest で判断する。地形の行は形式が `nvtrn.v0.height16`、項目の種類が `Trn0` で、
一覧の行は形式・項目の種類・項目名が上の表のとおりであることが条件になる。
さらに、2 つの行で `cooked_package` と `source_hash` がそれぞれ一致する必要がある。
それ以外の一覧の行は残す。残した行が使うパッケージに地形を書こうとすると、上書きせずに処理を止める。

同じバイナリと同じ入力なら同じ NVTRN バイトを生成する。
浮動小数点処理の決定性の保証は同じバイナリ内に限り、コンパイラ・構成・実行環境の異なるバイナリ間の
バイト一致を前提にしない。

### 実装の所在

| 処理 | ファイル |
| --- | --- |
| 地形の cook の入口 | [SingleAssetCook.cpp](../../Tools/AssetCook/SingleAssetCook.cpp) の `CookWorldAsset` |
| スペックの読み取りと各段の呼び出し | [TerrainSpec.cpp](../../Tools/AssetCook/TerrainSpec.cpp) |
| 入力の読み取りとハッシュ計算の共通処理 | [TerrainSpecInput.cpp](../../Tools/AssetCook/TerrainLayers/TerrainSpecInput.cpp) |
| 高さの取り込み | [HeightfieldImport.cpp](../../Tools/AssetCook/HeightfieldImport.cpp) |
| 層の登録・生成、各段の実行、出力の収集 | [TerrainLayerRegistry.cpp](../../Tools/AssetCook/TerrainLayers/TerrainLayerRegistry.cpp) |
| 全体格子と値の受け渡し | [TerrainLayerGrid.cpp](../../Tools/AssetCook/TerrainLayers/TerrainLayerGrid.cpp) |
| `holes` の読み取り、地表の穴の表と `HOL0` の生成 | [TerrainHoleLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainHoleLayer.cpp) |
| 法線の計算 | [TerrainNormalLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainNormalLayer.cpp) |
| `recipe` の読み取り、ペイント画像の読み込み、マスクの出力順 | [TerrainRecipeLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainRecipeLayer.cpp) |
| `environment` の読み取り、格子への値の公開と `ENV0` の出力 | [TerrainEnvironmentLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainEnvironmentLayer.cpp) |
| `protection` の読み取り、格子への値の公開と `PRT0`・領域の一覧の出力 | [TerrainProtectionLayer.cpp](../../Tools/AssetCook/TerrainLayers/TerrainProtectionLayer.cpp) |
| 領域の検査、実行時の一覧の読み取りと凍結の格子の復元 | [ProtectionTerrainData.cpp](../../Library/Core/Private/Vegetation/ProtectionTerrainData.cpp) |
| 実行時の一覧と格子の登録 | [TerrainComponent.cpp](../../Library/Core/Private/Component/TerrainComponent.cpp) の `LoadProtectionRegions`・`AttachTerrainProtection` |
| マスクと環境の計算、ペイントの適用 | [TerrainMasks.cpp](../../Tools/AssetCook/TerrainMasks.cpp) |
| 登録した層のタイルの切り出し | [TerrainLayerTiles.cpp](../../Tools/AssetCook/TerrainLayers/TerrainLayerTiles.cpp) |
| 高さの量子化とタイルの組み立て | [TerrainCooker.cpp](../../Tools/AssetCook/TerrainCooker.cpp) |

### 2049×2049 合成入力の計測

測定日: 2026-11-04。Windows、CPU: 13th Gen Intel(R) Core(TM) i9-13900KF。
Visual Studio 2022（MSVC 14.44）、x64、**RelWithDebInfo** の AssetCook を使用した。
これはマスク実装前の測定で、当時は下記の `recipe={}` に生成処理がなかった。
現在は同じ指定でも MSK0・GRS0・PDL0 が生成されるため、再実行時のレイヤ・バイト数・ハッシュ・性能はこの結果と異なる。

```powershell
cmake --build build --config RelWithDebInfo --target AssetCook -- /m:1
```

入力は 2049×2049 のリトルエンディアン RAW16（8,396,802 バイト）。
整数座標 `x,z=0..2048`、`seed=89021` とし、次の滑らかな周期関数を最近接整数へ丸めた。
乱数生成器は使わず、seed の剰余で x の位相を定める。

```text
v(x,z) = floor(32768
             + 12000*sin(2*pi*(x + seed%257)/2048)*cos(2*pi*z/2048)
             + 6000*cos(4*pi*z/2048) + 0.5)
heightM = -128 + 256*v/65535
```

`cell_size_m=1`、`tile_cells=128`、`fit=error`、`flip_z=false`、
`require_bit_depth=16`、`smooth=0`、`recipe={}`。
2048×2048 セル、16×16 タイル、各タイル 129×129 標本、4 LOD の出力となる。
次のコマンドで一時ディレクトリを用意する。

```powershell
$benchDir = Join-Path ([System.IO.Path]::GetTempPath()) ('NvtrnBenchmark-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $benchDir | Out-Null
```

次の Python 3 台本を `$benchDir/generate.py` に保存する。
台本は出力先の一時ディレクトリを引数に受け取る。

```python
import json, math, pathlib, struct, sys
root = pathlib.Path(sys.argv[1])
side, seed = 2049, 89021
with (root / "height.raw").open("wb") as output:
    for z in range(side):
        values = [
            math.floor(32768 + 12000 * math.sin(2 * math.pi * (x + seed % 257) / 2048)
                       * math.cos(2 * math.pi * z / 2048)
                       + 6000 * math.cos(4 * math.pi * z / 2048) + 0.5)
            for x in range(side)
        ]
        output.write(struct.pack("<2049H", *values))
spec = {
    "version": 1,
    "height_source": {"path": "height.raw", "format": "raw16", "width": side,
                      "height": side, "endian": "little", "flip_z": False},
    "height_mapping": {"min_m": -128.0, "max_m": 128.0},
    "cell_size_m": 1.0, "tile_cells": 128, "fit": "error",
    "require_bit_depth": 16, "smooth": 0.0, "seed": seed, "recipe": {}
}
(root / "terrain.json").write_text(json.dumps(spec, indent=2) + "\n", encoding="utf-8")
print(f"RAW16 bytes={(root / 'height.raw').stat().st_size} samples={side}x{side} seed={seed}")
```

PowerShell での実行例。各回は新しい AssetCook プロセスで、
別のパッケージと manifest を書く。

```powershell
python (Join-Path $benchDir 'generate.py') $benchDir
1..3 | ForEach-Object {
    build/Tools/AssetCook/RelWithDebInfo/AssetCook.exe --kind world --format nvtrn.v0.height16 --entry-type Trn0 --input "$benchDir/terrain.json" --out "$benchDir/run$_.nvpkg" --manifest "$benchDir/run$_.manifest.json" --logical Terrain/Benchmark/Height.nvtrn --entry Terrain/Benchmark/Height.nvtrn
    (Get-Item -LiteralPath "$benchDir/run$_.nvpkg").Length
}
```

`AssetCook wrote world ...` の `elapsed_ms`・`peak_working_set_bytes`・`nvtrn_bytes` を採用し、
パッケージのバイト数は出力ファイル長から取得する。
`elapsed_ms` は `CookTerrainSpecFile` 呼び出し直前からパッケージ・manifest の書き込み完了までで、
最初の引数・パス処理とスペックの先読み、および書き込み後の読み戻し検証は含まない。
`peak_working_set_bytes` はその時点で取得した Windows の `PeakWorkingSetSize`
（プロセス開始からの作業セットのピーク）で、cook の確保量だけを示す値ではない。
入力生成・ビルド時間は計測に含めない。ファイルキャッシュを消去せず、3 回を順に実行した。

| 実行 | elapsed_ms [ms] | peak_working_set_bytes [バイト] | NVTRN [バイト] | パッケージ [バイト] |
| --- | ---: | ---: | ---: | ---: |
| 1 | 415 | 106,610,688 | 19,988,764 | 19,988,956 |
| 2 | 422 | 106,094,592 | 19,988,764 | 19,988,956 |
| 3 | 415 | 106,102,784 | 19,988,764 | 19,988,956 |
| 中央値 | 415 | 106,102,784 | 19,988,764 | 19,988,956 |
| 範囲（最小～最大） | 415～422 | 106,094,592～106,610,688 | 19,988,764～19,988,764 | 19,988,956～19,988,956 |

3 回とも終了コード 0、`cooked_hash=591a4f15478f4fa7` で一致した。
この値は上の入力・平滑化なし・同一機械での実測であり、平滑化や別の入力形式の費用を含まない。

## 読み書きの入口

### 書き出し

`WriteCookedTerrain(const CookedTerrainWriteDesc&, Container::VariableArray<uint8_t>& outBytes)`
を Tools で使う。`CookedTerrainWriteDesc` は全体の寸法・原点・高さの写像・LOD 数と、
レイヤの記述 `CookedTerrainLayerDesc`、タイルの記述 `CookedTerrainTileDesc` を持つ。
各タイルの LayerBytes はレイヤ表と同じ数・順の `Container::Span<const uint8_t>` で、データを所有しない。

地表の穴は `CookedTerrainWriteDesc::SurfaceHoles` に `CookedTerrainSurfaceHole` として渡す。
各穴に `Id`、`Name`、`LidLogicalPath` と、z・x の順に並べた `CookedTerrainSurfaceHoleSpan` の配列 `Spans` を指定する。
外接矩形は writer が `Spans` から求める。

writer は寸法・レイヤ・外周の記述を検査した後、`SurfaceHoles` が空でないときだけ `HOL0` があることを確かめる。
穴の配列のコピーを `Id` の昇順に並べ、各穴を検査して表の大きさを求める。
穴の件数、span の総数、文字の総バイト数のいずれかが `uint32` に収まらなければ `IntegerOverflow` を返す。

続いてタイルを検査する。埋め込みレイヤは `ParseCookedTexture(AssetBlob::CopyBytes(span), false)` で解析し、
形式と色空間の一致も検査する。タイルを座標順に並べて表とデータを書き、`PayloadHash` を埋める。
外周か地表の穴があれば、書いたバイト列を `ParseCookedTerrain` に渡して共有辺や升目の印まで照合する。
失敗時は `outBytes` を空にする。

戻り値 `CookedTerrainWriteStatus` は `Success`、`InvalidDimensions`、`InvalidLodCount`、
`InvalidLayerCount`、`InvalidLayer`、`DuplicateLayerFourCC`、`TileCountMismatch`、
`TileIndexOutOfRange`、`DuplicateTile`、`InvalidTileBounds`、`LayerBytesCountMismatch`、
`HeightSizeMismatch`、`EmbeddedTextureInvalid`、`IntegerOverflow`、`InvalidOuterRing`、
`OuterEdgeMismatch`、`InvalidSurfaceHoles`。
未使用 LOD 欄の非 0 も writer では InvalidTileBounds になる。
地表の穴の表と `HOL0` の片方しかないとき、記録や区間が不正なとき、表と `HOL0` が示す升目が違うときは
`InvalidSurfaceHoles` を返す。
外周表の位置と大きさ、共有辺の印は writer が決定する。

### 解析とレイヤの参照

`ParseCookedTerrain(AssetBlob sourceBlob)` は `CookedTerrainParseResult` を返す。
`Succeeded()` で成功を確認し、`Terrain` の `CookedTerrainData` を参照する。
SourceBlob が元のデータを保持し、Tiles はファイル内の順、
LayerRanges は `tileIndex * Layers.size() + layerIndex` の順で保持する。
TileIndexByCoord は `TileZ * TileCountX + TileX` から Tiles の番号を引く表。
`SurfaceHoles` は `Id` 昇順の `CookedTerrainSurfaceHole` の配列で、地表の穴がなければ空になる。

| 補助関数 | 用途 |
| --- | --- |
| `GetSamplesPerSide()` | `TileCells + 1` |
| `GetOuterSamplesPerSide()` | 外周の `TileCells + 1`。外周なしは 0 |
| `FindOuterTile(tileX, tileZ, outIndex)` | 外周座標からタイルを探す。穴や範囲外は null |
| `FindSurfaceHole(id)` | 地表の穴を番号で二分探索し、`const CookedTerrainSurfaceHole*` を返す。見つからなければ `nullptr` |
| `GetOuterHeightSample(tileIndex, sampleX, sampleZ)` | 外周の uint16 標本。範囲外は 0 |
| `FindTile(tileX, tileZ, outTileIndex)` | 座標からタイルを探し、任意でタイル番号も得る |
| `FindLayer(fourCC)` | レイヤ番号を探す。見つからなければ -1 |
| `GetLayerRange(tileIndex, layerIndex)` | 対応する DataOffset・DataSize・DataHash を参照する |
| `GetLayerBlob(tileIndex, layerIndex)` | SourceBlob.TryCreateSubBlob で部分 blob を得る。範囲外は AssetBlob::Invalid() |
| `ReadLayerR16(tileIndex, layerIndex, outSamples)` | 埋め込みの R16UNorm・Linear の mip0 を uint16 配列で得る |
| `GetHeightSample(tileIndex, sampleX, sampleZ)` | HGT0 の uint16 標本を得る。範囲外は 0 |
| `DecodeHeightM(value)` | ヘッダの min/max による写像だけを返す |

### 読み手ごとに使うレイヤ

`ParseCookedTerrain` が検査のために行優先に展開するのは `HOL0` だけである。
解析後、各読み手は `FindLayer(fourCC)` でレイヤ番号を引き、使うレイヤだけを展開する。
未知の FourCC のレイヤは展開せずに飛ばし、そのまま処理を続ける。
使うレイヤの画素形式・色空間・寸法が規定と違えば、理由を返して処理を断る。

表中の埋め込みレイヤはすべて単層・Linear のセル角格子で、形式名の UNorm は省略した。

| 読み手 | 使うレイヤと形式 |
| --- | --- |
| [近景の区画と蓋のメッシュの cook](../../Tools/AssetCook/MeshCooker.cpp) | 高さは `HGT0` から取得する。区画は地表の穴の表の span に含まれる升目を除き、蓋は指定した `id` の span に含まれる升目だけを使う |
| [散布の標本器](../../Tools/AssetCook/ScatterPlacement.cpp) | `HGT0` と、種の条件で参照する密度レイヤ・`MSK0`。埋め込みは非圧縮の R8・RG8・RGBA8 で、指定のチャンネルが必要 |
| [草の場の cook](../../Tools/AssetCook/GrassFieldCooker.cpp) | `GRS0`（R8）と `MSK0`（RGBA8）が必須 |
| [実行時の高さ場](../../Library/Core/Private/Rendering/Terrain/TerrainHeightField.cpp) | `HGT0` が必須。`SPL0`・`SPL1`・`ENV0`（RGBA8）と `PDL0`・`HOL0`（R8）は任意。`SPL1` は `SPL0` があるときだけ読む。`HOL0` は地表の穴の表と対で使う |
| [実行時の保護](../../Library/Core/Private/Vegetation/ProtectionTerrainData.cpp) | `PRT0`（R8）は任意。[TerrainComponent](../../Library/Core/Private/Component/TerrainComponent.cpp) が地形の論理パスに `.protection.json` を付けて一覧も探す |
| [ナビの cook](../../Library/Modules/AI/Private/AI/Navigation/NavTerrainSources.cpp) | `HGT0` が必須。`WDP0`（R16 または R8）は任意 |

実行時の高さ場は `HOL0` を読み、各タイルの印を地表の穴の表と照合する。
当たり判定は高さ場から升目ごとの番号を引き、その番号の地表の穴が開いていれば升目を飛ばす。

解析時の検査を除き、草の場とナビの cook は `HOL0` を読まない。
散布の cook は地表の穴を自動では除かない。密度レイヤに `HOL0` の `r` を指定したときだけ、印の値を密度の計算に使う。
実行時のナビは `SampleGround` を通して地表の穴の開閉を高さと傾きの問い合わせに反映する。

`HGT0` は `GetHeightSample` と `DecodeHeightM` で参照する。
埋め込み NVTEX の標本を直接読むときは `GetLayerBlob(tileIndex, layerIndex)` の結果を
`ParseCookedTexture(blob, true)` に渡し、`GetMipBytes(0)` で行優先のバイト列を得る。

実行時の保護の強さは `GEngine->GetVegetation().GetProtectionMap().Sample(x, z)` で引く。
地形ごとに、一覧から求めた凍結の強さと `PRT0` の格子を双線形補間した値の大きい方を使う。
格子がないときや範囲外では格子の値を 0 とする。道の形成を抑える強さは一覧から求める。
各地形の結果と実行時に置いた領域の結果を比べ、`Freeze`・`NoTrail` それぞれの最大値を返す。

### 実行時の環境の読み取り

[TerrainHeightField](../../Library/Core/Public/Rendering/Terrain/TerrainHeightField.h) の `HasEnvironment()` は
`ENV0` を読み込んだときに `true` を返す。`SampleEnvironment(x, z)` は最も近い頂点の RGBA をそれぞれ
255 で割り、`FlowAccumulation`・`SunExposure`・`WindExposure`・`SoilDepth` として返す。
層がないときや座標が範囲外のときは流れが 0、ほかの 3 値が 0.5 になる。
`GetEnvironment()` は高さ場が持つ行優先の配列を読み取り専用で返す。各頂点は RGBA 順の 4 バイトで、層がなければ配列は空になる。

### 実行時の地表の穴

地形を読み込んだときは地表の穴をすべて塞ぎ、当たり判定と地面の問い合わせでは通常の地面として扱う。
近景の区画のメッシュには地表の穴に当たる升目がないので、塞いでいる間はそこに蓋を描く。

地表の穴は [`TerrainComponent::SetHoleOpen(id, bOpen)`](../../Library/Core/Public/Component/TerrainComponent.h) で番号ごとに開閉する。
この呼び出しで当たり判定と地面の問い合わせに使う開閉状態を更新し、同時にその番号の蓋の表示を切り替える。
`IsHoleOpen(id)` で開いているかを調べられる。開閉状態はシーンに保存しない。
地形の部品を使わずに高さ場を登録した場合は [`TerrainSystem::SetHoleOpen(handle, id, bOpen)`](../../Library/Core/Public/Rendering/Terrain/TerrainSystem.h) を使う。

地表の穴が掛かる近景の区画が少なくとも 1 つ置かれている間だけ、蓋を置く。
地表の穴を開いても蓋のメッシュは保持し、表示だけを消す。
蓋を読み込めないときは警告 `TERRAIN_COMPONENT_LID_SKIPPED` を出し、その蓋を飛ばして地形の配置を続ける。

物理に開閉が反映されるのは、次に `PhysicsModule::BuildBroadphase` が形の写しを作るときである。
このとき `GetTileResidency` でタイルの常駐の印を、`TerrainSystem::GetHoleStates` で開閉の写しを取り、
両方をレイ・重なり・掃引・形どうしの接触判定に渡す。

高さ場の[当たり判定](../../Library/Core/Private/Rendering/Terrain/TerrainHeightFieldQuery.cpp)に渡す開閉の写し（`const TerrainHoleStates*`）が空のときや
`HOL0` がないときは、地表の穴をすべて塞いだときと同じ扱いになる。

| 関数 | 塞いだ穴 | 開いた穴 |
| --- | --- | --- |
| `SampleHeight` | 地表の高さを返す | 塞いだときと同じ高さを返す |
| `SampleGround` | 地面の標本を入れて `true` を返す | 最細段の `Height` と `bHole = true` だけを入れて `false` を返す。下の地形は探さない |
| `RaycastGround` | この地表も含め、登録した全地形で最も近い当たりを返す | 通り抜けた先も含め、最も近い当たりを返す |
| `Raycast` | 升目の三角形にレイを当てる | 升目を飛ばしてレイを進める |
| `Overlap*` | 球・カプセル・箱と地面の重なりを調べる | その升目を重なりの判定から除く |
| `Sweep*` | 球・カプセルを動かして地面との最初の当たりを調べる | その升目を掃引の判定から除く |
| `ComputeConvexHeightFieldContact` | 凸包と地面の接触を調べる | その升目を接触の判定から除く |
| `GetCellHoleId` | 最細段の升目に付いた地表の穴の番号を返す | 塞いだときと同じ番号を返す |

升目の辺や角では、格子内でその位置に触れる升目を最大 4 つ調べる。
残った地面の三角形が縁を含むので、すべての升目が開いた地表の穴に含まれるときだけ `IsOpenHoleAt` が `true` を返す。
地面が残る升目では地表の下を固体とみなす。
開いた地表の穴の辺や角に地面が残っていれば、`SampleGround` はその位置に接する地面の三角形の法線と傾きを返す。

物理の当たり判定では接する升目ごとにタイルの常駐と地表の穴の開閉を調べる。
常駐していて地表の穴が開いていない升目が 1 つでもあれば、そこに地面が残っている。
ただし、レイの始点で選んだセルが非常駐なら、始点を地中とはみなさない。

段 1〜3 の `SampleGround` では、標本を取るセルが開いた地表の穴を覆うとき、そのセルに残る地面の高さと法線を最細段（段 0）で求める。
段 1〜3 のレイがそのようなセルに達したら、その高さ場ではレイ全体を最細段で調べ直す。
途中で段を切り替えると、高さの違いで境に隙間ができるためである。

重なりと掃引の判定では球の中心やカプセルの軸上の最近点に開いた地表の穴が接し、そこに地面が残っていなければ、
縁の最近点の法線が横や下を向いていてもそのまま返す。
球やカプセルを上に押し戻して縁に乗せないためである。最近点どうしが一致して向きが決まらないときは三角形の面法線を使う。

真上から見て箱や凸包の最深点が三角形の辺や角にあるときは、地面に残る格子の辺に沿って高さの差を取り、滑らかな法線を求める。
開いた地表の穴の内側にしかない頂点の高さは使わない。
