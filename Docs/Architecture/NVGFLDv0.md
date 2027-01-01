# NVGFLD v0 草の場形式

## 目的と範囲

NVGFLD v0 は、草の場のチャンクごとの画素と種別名を格納する cook 済み形式。
定数・型・入口は [CookedGrassFieldFormat.h](../../Library/Core/Public/Asset/CookedGrassFieldFormat.h)、
読み込みは [CookedGrassFieldLoader.cpp](../../Library/Core/Private/Asset/CookedGrassFieldLoader.cpp)、
書き出しは [CookedGrassFieldWriter.cpp](../../Library/Core/Private/Asset/CookedGrassFieldWriter.cpp) にある。
名前空間は `NorvesLib::Core::Asset`、形式の定数は `CookedGrassFieldFormatV0` に置く。

アセットの種別は既存の `AssetKind::World`、パッケージの entry type は FourCC `Gfd0`、
manifest の format は `nvgfld.v0`。v0 は entry に収めた場の全体を読み込む。
大きな場は領域ごとの entry に分ける前提であり、entry の途中だけを読む形式ではない。

## 識別とファイルの並び

| 項目 | 値 |
| --- | --- |
| `Magic` | `{'N','V','G','F','L','D','v','0'}`（8 バイト） |
| `HeaderSize` / `Version` | 128 / 0 |
| `EndianMarker` | `0x01020304` |
| `ChunkRecordSize` / `SpeciesNameRecordSize` | 48 / 64 バイト |
| `MaxSpeciesNameLength` / `MaxSpeciesCount` | 63 バイト / 64 件 |
| `PayloadAlignment` | 16 バイト |

整数はリトルエンディアン、`float32` は IEEE-754 binary32。
C++ 構造体のメモリ配置をそのまま保存しない。位置は相対と記したもの以外はファイル先頭からのバイト位置。

```text
ヘッダ -> チャンク表 -> 種別名表 -> 0 埋めの隙間 -> ペイロード
```

表は隙間なく並び、種別名表の終端を 16 バイト境界に切り上げてペイロードを置く。
ペイロードの終端はファイルの終端と一致する。ハッシュはペイロードの全バイトに対する FNV-1a64
（offset basis `14695981039346656037`、prime `1099511628211`）。空の場合のハッシュは offset basis。

## ヘッダ（128 バイト）

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `char[8]` | `Magic` | `NVGFLDv0` |
| 8 | `uint32` | `HeaderSize` | 128 |
| 12 | `uint32` | `Version` | 0 |
| 16 | `uint32` | `EndianMarker` | `0x01020304` |
| 20 | `uint32` | `Reserved0` | 0 |
| 24 | `uint64` | `FileSize` | ファイル全体のバイト数 |
| 32 | `uint64` | `PayloadHash` | ペイロードの FNV-1a64 |
| 40 | `float32` | `ChunkSizeMeters` | チャンクの一辺 [m]。有限で正 |
| 44 | `uint32` | `LayerAResolution` | 一辺の画素数、1..1024 |
| 48 | `uint32` | `LayerBResolution` | 一辺の画素数、1..1024 |
| 52 | `uint32` | `ChunkCount` | チャンク件数。0 可 |
| 56 | `uint64` | `ChunkTableOffset` | 128 |
| 64 | `uint64` | `ChunkTableSize` | `ChunkCount * 48` |
| 72 | `uint32` | `SpeciesCount` | 種別数、1..64 |
| 76 | `uint32` | `Reserved1` | 0 |
| 80 | `uint64` | `SpeciesTableOffset` | チャンク表の直後 |
| 88 | `uint64` | `SpeciesTableSize` | `SpeciesCount * 64` |
| 96 | `uint64` | `PayloadOffset` | 種別名表の終端を 16 バイト境界へ切り上げた位置 |
| 104 | `uint64` | `PayloadSize` | ペイロードのバイト数 |
| 112 | `uint64` | `Reserved2` | 0 |
| 120 | `uint64` | `Reserved3` | 0 |

## チャンク表（1 件 48 バイト）

オフセットは各レコードの先頭からの相対位置。チャンク座標の組は重複不可。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `int32` | `ChunkX` | X 方向のチャンク座標 |
| 4 | `int32` | `ChunkZ` | Z 方向のチャンク座標 |
| 8 | `uint32` | `Flags` | v0 は 0 |
| 12 | `uint8` | `MaxDensity` | LayerA.R の最大値、1..255 |
| 13 | `uint8` | `MaxHeightFactor` | LayerA.G の最大値 |
| 14 | `uint16` | `Reserved` | 0 |
| 16 | `uint64` | `LayerAOffset` | ペイロード先頭からの位置、4 の倍数 |
| 24 | `uint64` | `LayerASize` | `LayerAResolution² * 4` |
| 32 | `uint64` | `LayerBOffset` | ペイロード先頭からの位置、4 の倍数 |
| 40 | `uint64` | `LayerBSize` | `LayerBResolution² * 4` |

## 種別名表（1 件 64 バイト）

| オフセット | 型 | 意味・規則 |
| ---: | --- | --- |
| 0 | `uint8` | UTF-8 名のバイト長、1..63 |
| 1 | `uint8[63]` | 名前のバイト列。長さより後のバイトは 0 |

名前の重複は不可で、バイト列と長さを比較する。表の添字が LayerA.A の種別 ID。
読み書きは名前のバイト長・詰め・重複を検査し、UTF-8 の符号列の妥当性は検査しない。

## ペイロード

各レイヤは RGBA8 画素の配列。行は +Z、行内は +X の順。

| レイヤ | チャンネル | 意味 |
| --- | --- | --- |
| LayerA | R / G | 密度 / 高さ係数 |
| LayerA | B / A | 湿りの偏り（128 が中立）/ 種別 ID（0..63、かつ `SpeciesCount` 未満） |
| LayerB | RGB / A | 色味（128 が 1.0）/ 基礎の枯れ度（0 = 生、255 = 枯れ。地形の源では MSK0 の G を写し、それ以外の源は 0） |

書き出しでは `(ChunkZ, ChunkX)` の昇順でチャンク表を作り、同じ順で各チャンクの LayerA、
その直後に LayerB を隙間なく置く。LayerA の R と G の最大値をレコードに書き、R がすべて 0 の
チャンクは拒否する。読み込みはチャンク表の順を保持し、各レイヤの範囲を検査する。
読み込み時に表の座標順やレイヤ間の隙間・重なり、LayerB.A の値は追加で制限しない。

## 地形の生育条件で種と密度を決める

`source.type` が `terrain` で、`source.species` に指定した種に `habitat` があるときだけ、生育条件を使う。
候補は種別表で `habitat` を持つすべての種。指定した種に節がなく、ほかの種にだけある場合は、
その節を使わないことを標準エラーに `警告:` で始まる 1 行で知らせる。
PNG 入力では画像が種と密度を決めるため、`habitat` を使わず、警告も出さない。
地形入力で `habitat` を使わないときは、地形に保存された草の密度（`GRS0`）をそのまま使う。出力は従来とバイト単位で一致する。

LayerA の各画素の中心で地形から条件の値を読み、適性が最も高い種を選ぶ。
雑音のシードは UTF-8 の種名から `ScatterSpeciesKey` で求める。
同点なら `source.species` の種を優先し、それでも決まらなければ表で先の種を選ぶ。
全候補の適性が 0 なら、密度は 0、種別 ID は `source.species` の種の ID とする。

`source.terrain` に地形の記述（JSON）を指定すると、道・岩・湿り・傾斜で基準密度を抑え、負の値を 0 にしてから密度のペイントを適用する。
基準密度 `recipe.grass_density.base` は 1 を超えてもよい。密度の抑えは種の選択には使わない。
草の場を焼くときは、上限で切ったり丸めたりする前の密度を受け取り、画素の中心で双一次補間する。
手で塗った所も含めて、選んだ種の適性を掛けてから 0〜1 に収め、255 倍して最も近い整数に 1 回だけ丸める。

`.nvtrn` を指定すると、保存済みの 8 ビットの密度（`GRS0`）を小数のまま補間し、適性を掛けて 1 回丸めた近似値になる。
抑えた後の密度が 1 を超えない地形では、JSON から焼いた場合との差は 0〜1 の尺度で 1/255 以内に収まる。
地形を焼くときに上限の 1 で切り捨てた分は戻らない。正確に焼くには JSON を指定する。

例えば平地で基準密度を 2、`road_suppress` を 0.25、適性を 0.5 とし、道だけで密度を抑える。
JSON から焼くと道の値が 0 の所は 255、1 の所は 191 になる。`.nvtrn` から焼くとどちらも 128 になる。

条件の名前・単位・値の出どころは [NVSCT v0 の「生育条件 `habitat`」](NVSCTv0.md#生育条件-habitat) を参照。
地形に値がない条件はその条件の適性を 1 とみなし、該当する条件を全候補分まとめて、
1 回の cook につき 1 行だけ標準エラーに `警告:` で知らせる。

## 読み込みの拒否と検査の順

先に当たった理由を `CookedGrassFieldParseStatus` で返す。区分内の検査も下の順に行う。

1. 無効な blob は `InvalidBlob`、128 バイト未満は `TruncatedHeader`。
2. マジック、版、バイト順、ヘッダ長の不一致は順に `BadMagic`、`UnsupportedVersion`、`EndianMismatch`、`HeaderSizeMismatch`。
3. ファイル長の不一致は `FileSizeMismatch`。
4. ヘッダ予約欄が 0 以外なら `ReservedFieldNonZero`。
5. チャンク寸法・解像度・種別数が範囲外なら `InvalidFieldDesc`。
6. 表の位置・大きさ、ペイロード先頭の配置、表の範囲が不正なら `SectionOutOfRange`。表の後の隙間が 0 以外なら `ReservedFieldNonZero`。
7. ペイロードの範囲がファイル外なら `TruncatedPayload`、後ろに余りがあれば `FileSizeMismatch`。
8. ペイロードのハッシュ不一致は `PayloadHashMismatch`。
9. 種別名の長さまたは詰めが不正なら `InvalidSpeciesName`、名前が重複すれば `DuplicateSpeciesName`。
10. フラグ・予約欄・最大密度・レイヤの大きさ・位置の整列が不正なら `InvalidChunkRecord`。レイヤの範囲外または範囲終端の桁あふれは `ChunkRangeOutOfRange`、座標の重複は `DuplicateChunk`。
11. LayerA.R/G の最大値がレコードと異なれば `ChunkStatsMismatch`、LayerA.A の種別 ID が範囲外なら `InvalidSpeciesId`。

成功時の `CookedGrassFieldData::Source` が元のバイト列の寿命を保持する。
`GetLayerA` / `GetLayerB` は非所有ビューを返し、無効な添字や範囲なら空ビューを返す。
