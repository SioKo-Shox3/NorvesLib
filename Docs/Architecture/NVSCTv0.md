# NVSCT v0 散布形式

## 目的と範囲

NVSCT v0 は、地形上に個別に配置する物の種・チャンク・インスタンスを格納する cook 済み形式。
定数・型・入口は [CookedScatterFormat.h](../../Library/Core/Public/Asset/CookedScatterFormat.h)、
読み込みと量子化は [CookedScatterLoader.cpp](../../Library/Core/Private/Asset/CookedScatterLoader.cpp)、
書き出しは [CookedScatterWriter.cpp](../../Library/Core/Private/Asset/CookedScatterWriter.cpp) にある。
名前空間は `NorvesLib::Core::Asset`、形式の定数は `CookedScatterFormatV0`。
アセットの種別は `AssetKind::World`、パッケージの entry type は FourCC `Sct0`、manifest の format は `nvsct.v0.inst16`。

## 識別とファイルの並び

| 項目 | 値 |
| --- | --- |
| `Magic` | `{'N','V','S','C','T','v','0',0}`（8 バイト） |
| `HeaderSize` / `Version` | 192 / 0 |
| `EndianMarker` | `0x01020304` |
| `SpeciesRecordSize` / `ChunkRecordSize` | 96 / 48 バイト |
| `RangeRecordSize` / `InstanceRecordSize` | 16 / 16 バイト |
| `CollisionRecordSize` / `VariationSeedRecordSize` | 48 / 4 バイト |
| `EditedInstanceRecordSize` | 32 バイト |
| `MaxCollisionShapesPerSpecies` | 16 |
| `MaxSpeciesCount` / `MaxLodCount` | 64 / 4 |
| `InstanceAlignment` | 16 バイト |

整数はリトルエンディアン、浮動小数は IEEE-754 binary32 / binary64。レコードの各欄を明示的に書き出し、
C++ 構造体のメモリ配置をファイルへの変換に使わない。特記しない位置はファイル先頭からのバイト位置。

```text
ヘッダ -> 種表 -> チャンク表 -> 範囲表 -> 衝突の形の表 -> 文字列表 -> 0 埋め
       -> インスタンス配列 -> 個体差の種の配列 -> 手で修正した個体の ID 表
```

表はこの順に隙間なく並び、文字列表の終端を 16 バイト境界に切り上げてインスタンス配列を置く。
0 埋めの各バイトは予約欄。衝突の形の表、個体差の種の配列、手で修正した個体の ID 表は省略でき、省略時の長さは 0。
最後の配列または表の終端がファイルの終端となる。
`PayloadHash` は名前にかかわらず、ファイル全体のうちオフセット 32..39 の 8 バイトを**除いた**バイト列の FNV-1a64
（offset basis `14695981039346656037`、prime `1099511628211`）。ハッシュ欄をゼロにして含める方式ではない。

## ヘッダ（192 バイト）

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint8[8]` | `Magic` | `NVSCTv0\0` |
| 8 | `uint32` | `HeaderSize` | 192 |
| 12 | `uint32` | `Version` | 0 |
| 16 | `uint32` | `EndianMarker` | `0x01020304` |
| 20 | `uint32` | `Reserved0` | 0 |
| 24 | `uint64` | `FileSize` | ファイル全体のバイト数 |
| 32 | `uint64` | `PayloadHash` | 上記のファイル全体の FNV-1a64 |
| 40 | `uint64` | `Seed` | 散布の種 |
| 48 | `uint64` | `TerrainCookedHash` | 元となる地形の cooked_hash |
| 56 | `float32` | `ChunkSizeMeters` | チャンクの一辺 [m]。有限で正 |
| 60 | `uint32` | `GridCountX` | X 方向の格子数。1 以上 |
| 64 | `uint32` | `GridCountZ` | Z 方向の格子数。1 以上 |
| 68 | `uint32` | `SpeciesCount` | 種の数。1..64 |
| 72 | `uint32` | `ChunkCount` | チャンクの数。0 可 |
| 76 | `uint32` | `EditedInstanceCount` | 手で修正した個体の数。`InstanceSize / 16` 以下。0 なら ID 表なし |
| 80 | `float64` | `OriginX` | チャンク (0,0) の最小の角の X [m] |
| 88 | `float64` | `OriginZ` | チャンク (0,0) の最小の角の Z [m] |
| 96 / 104 | `uint64` × 2 | `SpeciesTableOffset` / `SpeciesTableSize` | 192 / `SpeciesCount * 96` |
| 112 / 120 | `uint64` × 2 | `ChunkTableOffset` / `ChunkTableSize` | 種表の直後 / `ChunkCount * 48` |
| 128 / 136 | `uint64` × 2 | `RangeTableOffset` / `RangeTableSize` | チャンク表の直後 / `ChunkCount * SpeciesCount * 16` |
| 144 / 152 | `uint64` × 2 | `StringTableOffset` / `StringTableSize` | 範囲表の終端 + `CollisionTableSize` / 文字列のバイト数。最大 `UINT32_MAX` |
| 160 / 168 | `uint64` × 2 | `InstanceOffset` / `InstanceSize` | 文字列表の終端を 16 の倍数に切り上げた位置 / 配列のバイト数。大きさは 16 の倍数 |
| 176 | `uint64` | `CollisionTableSize` | 範囲表の直後にある衝突の形の表の節のバイト数。0、または `SpeciesCount * 8 + 48 * 形の数`（形は 1 つ以上） |
| 184 | `uint64` | `VariationSeedSize` | インスタンス配列の直後にある個体差の種の配列のバイト数。0 または `(InstanceSize / 16) * 4` |

原点と格子の外端 `OriginX + GridCountX * ChunkSizeMeters`、`OriginZ + GridCountZ * ChunkSizeMeters` は有限。

## 種表（1 件 96 バイト）

参照は `uint32` の文字列表先頭からの相対バイト位置と `uint32` のバイト長の組。
名前と使用中の LOD パスは空にできない。文字列は終端を含まない UTF-8 バイト列として格納し、
読み手は符号列の妥当性や名前・パスの重複を検査しない。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 / 4 | `uint32` × 2 | `Name` | 名前の位置 / 長さ |
| 8 | `uint32` | `RenderPath` | 0 = `Mega`、1 = `Foliage` |
| 12 | `uint32` | `LodCount` | 1..4 |
| 16 / 20 | `uint32` × 2 | `LodPaths[0]` | LOD0 メッシュの論理パスの位置 / 長さ |
| 24 / 28 | `uint32` × 2 | `LodPaths[1]` | LOD1 の位置 / 長さ |
| 32 / 36 | `uint32` × 2 | `LodPaths[2]` | LOD2 の位置 / 長さ |
| 40 / 44 | `uint32` × 2 | `LodPaths[3]` | LOD3 の位置 / 長さ |
| 48 | `float32` | `MeshRadiusMeters` | メッシュの境界半径 [m]。有限で非負 |
| 52 | `float32` | `MinSpacingMeters` | 最小間隔 r [m]。有限で正 |
| 56 / 60 | `float32` × 2 | `ScaleMin` / `ScaleMax` | 拡大率の範囲。有限で `0 < min <= max` |
| 64 | `float32` | `SlopeFollow` | 傾き追従率。有限で 0..1 |
| 68 | `float32` | `BrightnessVariation` | 明度の揺らぎ。有限で非負 |
| 72 | `float32` | `WindStiffness` | 風の硬さ。有限で非負 |
| 76 | `uint32` | `WindPhaseSeed` | 風の位相の種 |
| 80 | `uint32` | `Flags` | bit 0 = 衝突の印、bit 1 = TLAS の選択に入れない、bit 2 = 影を落とさない。bit 3..31 は 0 |
| 84 | `uint32` | `SkyOccluderBits` | bit 0..1 は形（0 = なし、1 = 楕円体、2 = 箱）、bit 2 は canopy、bit 8..15 は底の比、bit 16..23 は κ。その他のビットは 0 |
| 88 | `float32` | `SkyOccluderRadiusMeters` | 遮蔽物の半径 [m]。形がある場合は有限の `(0, 256]` |
| 92 | `float32` | `SkyOccluderHeightMeters` | 遮蔽物の高さ [m]。形がある場合は有限の `(0, 256]` |

`LodCount` 以上の未使用のパス参照は位置・長さとも 0。書き手は文字列を各種の名前、LOD0 から
有効な LOD の順に隙間なく追加し、重複文字列も個別に書く。読み手は文字列参照の範囲を検査し、順序や共有は制限しない。

底の比と κ はそれぞれ `round(value * 255)` で量子化し、読み手は `q / 255` に戻す。
底の比の量子化値は 0..242、κ は 0..255。形が 0 のとき 84..95 の 12 バイトはすべて 0 で、
遮蔽物なしとして読む。旧形式の予約欄が 0 のファイルも遮蔽物なしとして読める。
衝突の形の範囲は種の記録ではなく、衝突の形の表の節の頭に置く（後述）。
衝突の印と形の数は独立で、規則による cook は形がなくても bit 0 を立てられる。
bit 1・bit 2 の既定は 0 で、TLAS の選択に入り、影を落とす。

## チャンク表（1 件 48 バイト）

座標は `0 <= ChunkX < GridCountX`、`0 <= ChunkZ < GridCountZ`。座標の組は重複不可。
順番は入力順で、格子をすべて埋める必要はない。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 / 4 | `uint32` × 2 | `ChunkX` / `ChunkZ` | 格子上の番号 |
| 8 / 12 | `float32` × 2 | `MinY` / `MaxY` | 全種で共通のワールド Y 範囲 [m]。有限で `min <= max` |
| 16 | `float32[3]` | `AabbMin` | インスタンス位置のワールド座標での最小値 [m] |
| 28 | `float32[3]` | `AabbMax` | インスタンス位置のワールド座標での最大値 [m] |
| 40 | `uint64` | `Reserved` | 0 |

AABB はメッシュ半径を足さない。各値は有限で、各軸の最小値は最大値以下。
読み書きでは数値の範囲を検査し、AABB と位置の実測値との一致は検査しない。

## 種ごとの範囲表（1 件 16 バイト）

平らな配列の添字は `chunkIndex * SpeciesCount + speciesIndex`。インスタンス配列のレコード番号を使う。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint64` | `Offset` | インスタンス配列先頭からのレコード番号 |
| 8 | `uint64` | `Count` | レコード数。0 可 |

`Offset <= InstanceSize / 16`、`Count <= InstanceSize / 16 - Offset`。読み手は範囲同士の重なりや
配列に参照されないレコードの存在を制限しない。書き手は与えられた範囲・配列の順序を保持する。

## 衝突の形の表（種ごとの範囲 1 件 8 バイト + 形 1 件 48 バイト）

節は、種ごとの範囲を種表と同じ順に `SpeciesCount` 件並べ、その直後に形のレコードを並べる。
形が 1 つも無いファイルは節ごと省き、`CollisionTableSize` を 0 にする（このとき全種の範囲は 0 として読む）。
新しい欄を使わない規則の散布は、この節も個体差の種の配列も持たない。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `CollisionFirst` | 形のレコードでの先頭番号 |
| 4 | `uint32` | `CollisionCount` | 形の数。0..16 |

`CollisionFirst + CollisionCount` は形の総数以下とし、`CollisionCount == 0` なら `CollisionFirst == 0`。

形のレコードは種のローカル座標で表し、個体のヨーと拡大に従って回転・拡大する。
`A`・`B`・`Radius` の値はすべて有限。種ごとの参照は重なってもよく、参照されない形も置ける。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint32` | `Type` | 0 = `Capsule`、1 = `Sphere`、2 = `Box` |
| 4 | `uint32` | `Reserved0` | 0 |
| 8 | `float32[3]` | `A` | カプセルの線分の一端、球または箱の中心 |
| 20 | `float32[3]` | `B` | カプセルの線分の他端、球では全成分 0、箱では各軸の半分の寸法 |
| 32 | `float32` | `Radius` | カプセル・球では正の半径、箱では 0 |
| 36 | `uint32` | `Reserved1` | 0 |
| 40 | `uint64` | `Reserved2` | 0 |

箱の `B` は全成分が正。箱の軸は種のローカル軸に沿う。

## インスタンス配列（1 件 16 バイト）

| オフセット | 型 | 項目 | 意味 |
| ---: | --- | --- | --- |
| 0 / 2 / 4 | `uint16` × 3 | `PosX` / `PosZ` / `PosY` | X・Z はチャンク内、Y はチャンク共通の Y 範囲の量子化値 |
| 6 | `uint16` | `Yaw` | ワールド Y 軸回りの角度 |
| 8 | `uint8` | `Scale` | 種の拡大率の対数量子化値 |
| 9 | `uint8` | `Rank` | 間引きの順序に使う値 |
| 10 / 11 | `uint8` × 2 | `NormalOct` | 地面法線の八面体符号化 |
| 12 / 13 / 14 | `uint8` × 3 | `Tint` | RGB の色の倍率の半分を 0..255 に量子化 |
| 15 | `uint8` | `Dry` | 枯れ度の 0..1 を 0..255 に量子化 |

量子化は範囲を 0..1 に写し、最も近い整数へ四捨五入する。チャンクの最小の角は
`x0 = OriginX + ChunkX * ChunkSizeMeters`、`z0 = OriginZ + ChunkZ * ChunkSizeMeters`。
復号は `x = x0 + PosX * ChunkSizeMeters / 65535`、`z = z0 + PosZ * ChunkSizeMeters / 65535`、
`y = MinY + PosY * (MaxY - MinY) / 65535`。`MinY == MaxY` のとき書き手は `PosY = 0` とし、復号値は `MinY`。
位置の丸め幅は X/Z が `ChunkSizeMeters / 65535`、Y が `(MaxY - MinY) / 65535`。

ヨーは `round(wrap(yaw, 0, 2π) * 65536 / (2π)) mod 65536`、復号は `Yaw * 2π / 65536`。
拡大率は `round(255 * (ln(scale) - ln(min)) / (ln(max) - ln(min)))`、復号は
`exp(ln(min) + (ln(max) - ln(min)) * Scale / 255)`。`min == max` のとき書き手は 0、復号値はその一定値。

法線は非ゼロの `(x,y,z)` を `abs(x)+abs(y)+abs(z)` で割り、`z < 0` なら
`(x,y) = ((1-abs(y))*signNotZero(x), (1-abs(x))*signNotZero(y))` に折り返す。
各成分を `round((v * 0.5 + 0.5) * 255)` に写す。復号時は `x = qx*2/255-1`、`y = qy*2/255-1`、
`z = 1-abs(x)-abs(y)` を求め、`z < 0` なら同じ折り返しを X/Y に適用してから正規化する。
`signNotZero(0) = +1`。`Tint` の各値 `q` は色の倍率の半分を表し、倍率は `2q / 255`。
規則による cook の `128` はほぼ 1 倍に相当する。描画先へ渡すときは倍率を 1 で切るため、1 より明るくはできない。
`ScatterSystem` は mega の描画入力の色味へ、各成分 `min(1, 2q/255)` を RGBA8 にして渡す（3 成分とも 1 以上なら白）。
`EncodeScatterInstance` と `DecodeScatterInstance` の `ScatterInstanceValue::Tint` は倍率の半分を表し、
復号値は `q / 255`。枯れ度の復号も `q / 255`。

`EncodeScatterInstance` は範囲外や非有限の位置・拡大率・色・枯れ度、ゼロまたは非有限の法線を拒否する。
各軸について符号化後に復号した位置と入力との差が `ChunkSizeMeters / 65535` を超える場合も失敗する。
特に Y 範囲がチャンク寸法に比べて非常に広い場合は、16 ビットで必要な精度を表せない位置がある。
極端に大きい原点でも浮動小数点の精度により同様に失敗する場合がある。ヨーは任意の有限値を受けて巡回させる。
エンコードとデコードにはヘッダのチャンク寸法・原点、対象チャンク・種を渡し、座標は `double` で返す。

## 個体差の種の配列（1 件 4 バイト）

配列があるときはインスタンスと同数の `uint32` リトルエンディアン値を、インスタンス配列と同じ番号順に格納する。
値 0 は既定の種を使う意味。配列がないとき `VariationSeedSize` は 0。

## 手で修正した個体の ID 表（1 件 32 バイト）

自動配置した個体を手で移動・変更した場合や、手で個体を追加した場合に限り、その個体を ID 表に記録する。
散布を焼いた後、開発ビルドのツールで同じ個体を選び直すために使う。描画には使わない。

表の先頭は `InstanceOffset + InstanceSize + VariationSeedSize`、長さは `EditedInstanceCount * 32` バイト。
個体差の種の配列がなければインスタンス配列の直後に置く。表の前後に詰め物は入れず、各欄をバイト単位で読む。

| オフセット | 型 | 項目 | 意味・規則 |
| ---: | --- | --- | --- |
| 0 | `uint64` | `InstanceIndex` | インスタンス配列の先頭を 0 とする通し番号。`InstanceSize / 16` 未満で、重複を許さず昇順に並べる |
| 8 | `int64` | `CellX` | 自動配置時のセルの X 座標。追加した個体では 0 |
| 16 | `int64` | `CellZ` | 自動配置時のセルの Z 座標。追加した個体では 0 |
| 24 / 28 | `uint32` × 2 | `Name` | 文字列表の先頭からの相対バイト位置 / 名前のバイト長。長さが 0 なら位置も 0 |

自動配置した個体は移動後も元のセルを記録し、名前は空にする。手で追加した個体には空でない名前を付ける。
書き手は種名と LOD パスをすべて書いた後、追加した個体の名前を ID 表の順に同じ文字列表へ追記する。
名前は種名と同じく終端を含まない UTF-8 バイト列とする。

変更・追加した個体がなければ `EditedInstanceCount` は 0 で、ID 表も追加名も書かない。
削除だけの場合も ID 表はないが、削除した個体はインスタンス配列から消える。
ヘッダの位置 76 を予約欄として扱う古い読み手は、ID 表があるファイルを `ReservedNonZero` で拒否する。

## 読み込みの拒否と検査の順

先に当たった理由を `CookedScatterParseStatus` で返す。

1. 無効な blob は `InvalidBlob`、192 バイト未満は `TruncatedHeader`。
2. マジック・版・バイト順・ヘッダ長の不一致は `BadMagic`・`UnsupportedVersion`・`BadEndian`・`BadHeaderSize`。
3. 実際のファイル長と宣言が違えば `FileSizeMismatch`、ハッシュ不一致は `HashMismatch`。
4. ヘッダの `Reserved0` が 0 以外なら `ReservedNonZero`。チャンク寸法・格子・原点が不正なら `InvalidDimensions`。
5. 種数が範囲外なら `SpeciesOutOfRange`、チャンク数が格子を超えれば `ChunkOutOfRange`。
6. 個体差の種の配列までの各表・配列の位置、長さ、順序、整列が不正なら `TableOutOfRange`。
   `EditedInstanceCount` が 0 で末尾に余分なバイトがあれば、同じく `TableOutOfRange`。
   件数が個体数を超えるか、件数が正で残りのバイト数が `EditedInstanceCount * 32` と違えば `EditedInstanceOutOfRange`。
   ここまでを配列の確保前に検査する。次に文字列表の後の 0 埋めを調べ、0 以外があれば `ReservedNonZero`。
7. 各種について、描画経路・LOD 数、名前と LOD の文字列参照、未定義フラグと予約欄、遮蔽物、数値、衝突の形の参照の順に検査する。
   描画経路・LOD 数・数値が不正なら `SpeciesOutOfRange`、文字列参照が空または範囲外なら `StringOutOfRange`。
   未使用 LOD 参照・予約欄・未定義フラグ・遮蔽物の未使用ビットが 0 以外、または形が 0 で 84..95 がすべて 0 でなければ `ReservedNonZero`。
   遮蔽物の形が範囲外、半径・高さが不正、底の比の量子化値が 242 を超える場合は `InvalidSkyOccluder`。
   衝突の形の参照が不正なら `CollisionOutOfRange`。
8. チャンク座標が範囲外または重複なら `ChunkOutOfRange`、Y 範囲または AABB が不正なら `InvalidChunkBounds`、予約欄が 0 以外なら `ReservedNonZero`。
9. 範囲表の offset・count がインスタンス配列の外なら `InstanceRangeOutOfRange`。
10. 各衝突の形について、予約欄が 0 以外なら `ReservedNonZero`、種類または数値が不正なら `CollisionOutOfRange`。
11. ID 表の通し番号が範囲外、重複または逆順なら `EditedInstanceOutOfRange`。
    名前の参照が文字列表の外にある場合、長さが 0 で位置が 0 でない場合、名前があってセルの座標が片方でも 0 でない場合も同じ状態を返す。

成功時は `CookedScatterData::Source` が元のバイト列の寿命を保持する。
`GetInstances(chunkIndex, speciesIndex)` はその範囲の非所有バイトビューを返し、無効な添字・範囲では空を返す。
`GetVariationSeeds(chunkIndex, speciesIndex)` は同じ範囲の個体差の種の非所有バイトビューを返し、
配列がない場合や無効な添字・範囲では空を返す。`GetCollisionShapes(speciesIndex)` は種が参照する形の非所有ビューを返し、
範囲外では空を返す。形のビューの寿命は `CookedScatterData` の配列に従う。
`ReadScatterInstance` と `ReadScatterVariationSeed` はそれぞれ 16 バイトと 4 バイトを読み取る。
blob の開始位置自体の整列を前提にしない。
`FindEditedInstance(instanceIndex)` は `CookedScatterData::EditedInstances` を通し番号で二分探索し、
該当する要素へのポインタを返す。表がない場合や番号が見つからない場合は `nullptr` を返す。

書き手は同じ制約を検査し、衝突の形やその参照の不正は `InvalidCollision`、個体差の種の本数の不正は
`InvalidVariationSeeds` とする。ID 表の通し番号や名前とセルの組み合わせが不正なら `InvalidEditedInstances`、
件数や名前の追記後の文字列表の長さが `uint32` に収まらなければ `TooLarge` を返す。失敗時は出力を空にする。

## 配置の規則


`ScatterPlacement.cpp` の配置は種ごとに独立しており、異なる種同士の間隔は制約しない。
最小間隔を `r` とする。`min_spacing_m` が 0 のときだけ
`r = 2 * mesh_radius_m * scale_range[1]` を使い、一辺 `a = r / √2` の全体セルを地形原点から切る。
`r` は有限で正である必要がある。地形タイルの一辺 `TileCells * CellSizeM` は
`chunk_size_m` の整数倍で、散布原点は地形の原点に一致する。

### セルのハッシュと乱数

演算は uint64 の剰余演算。種の鍵は名前の UTF-8 バイト列の FNV-1a64
（初期値 `0xcbf29ce484222325`、素数 `0x100000001b3`）で、種表の添字は使わない。
splitmix 系の混合 `Mix(v)` は順に
`v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9`、
`v = (v ^ (v >> 27)) * 0x94d049bb133111eb`、`v ^ (v >> 31)`。
セルの初期状態は次の順で畳む。

```text
state = Mix(seed + 0x9e3779b97f4a7c15)
state = Mix(state ^ SpeciesKey(name))
state = Mix(state ^ uint64(CellX))
state = Mix(state ^ uint64(CellZ))
```

`Next` は状態に `0x9e3779b97f4a7c15` を足して `Mix(state)` を返す。
呼ぶ順は X ジッタ、Z ジッタ、優先度、受理、ヨー、拡大、Rank、明度。
単位乱数は `(Next >> 11) * 2^-53` で `[0,1)`。
候補位置は `Origin + (Cell + jitter) * a`。

### 密度、除外と局所最大

地形外、標高の帯外、傾斜の帯外、道の値が閾値以上、湿りの帯外の候補を除外する。
帯の両端は含む。層の標本は地形のセル角を双一次補間した 0..1 の値。
除外は密度に 0 を掛けるのと同じなので、適性を求める前に判定する。

残った候補の密度は `ρ = (base_density_per_m2 * 適性) * densityFactor`。
`densityFactor` は定数か指定した層のチャンネルの値である。
`habitat` があれば、候補のワールド座標 X/Z で `EvaluateHabitatAt` を呼んで適性を求める。
雑音の seed は `Mix(Mix(seed + 0x9e3779b97f4a7c15) ^ SpeciesKey(name))`。
種名ごとに異なる模様になり、セルの乱数を引く順序も回数も変わらない。
`habitat` を省略した種は適性が 1 で、従来の出力とバイト単位で一致する。

`ρ <= 0` は受理しない。`A = πr²` として Matérn II の逆変換を用い、
`ρA < 1` なら `λ = -log1p(-ρA) / A`、受理確率 `p = min(1, λa²)`。
`ρA >= 1` なら逆変換が有限でないため `p = 1` とし、種の飽和フラグを立てる。
ジッタ格子での補正は近似であり、低占有率ほど指定密度に近づく。
受理乱数が `p` 未満の候補を近傍競合に進める。

各候補について同じ種のセル差 `[-2,2] × [-2,2]` の 5×5 を同じ関数で評価し、
XZ 距離が `r` 未満で自分より上位の受理候補があれば落とす。
優先度、CellX、CellZ の順で値が大きい方を上位にする全順序なので、優先度の衝突でも決まる。
競合相手が別の相手に落とされる場合も、自分を落とす判定は変わらない。
近傍はチャンクを越えて評価し、チャンク番号や焼く順は乱数に使わない。

X・Z ともに `chunk_size_m`（`double`）で区切り、候補の位置が下端以上、上端未満になる区間を求める。
その区間と地形が重なる部分を走査したときに、候補の元のセルが含まれる場合だけ配置する。
書き出すチャンクはヘッダの `ChunkSizeMeters`（`float32`）の境目で決め、境目ちょうどの位置は正の側に入れる。
高さ・法線・枯れ度と間引きの距離は元の位置で求め、書き出す範囲を超えた座標だけをチャンクの上端に寄せる。
`ScatterBaker.cpp` は全チャンクなら Z、X の順に焼き、
指定チャンクだけなら重複を除いて同じ順に並べる。
各チャンク・各種の中は Rank、SortKey、CellX、CellZ の昇順。Rank は SortKey の上位 8 ビット。
SortKey は自動配置ではセルの専用乱数、手で追加した個体では種名と追加名から求めた 64 ビット値を使う。
4 項目が同じなら修正記録の ID 順とし、記録のない個体を最後に置く。

### 地形の三角形と属性

高さと法線は LOD0 の三角形から取る。`UsesMainDiagonal` と同じく全体セルの
`(column + row)` が偶数なら主対角線を使い、セル内 `u >= v` で三角形を選ぶ。
奇数なら逆対角線を使い、`u + v <= 1` で選ぶ。
各頂点は `OriginY + DecodeHeightM(sample)` を float に丸めてから三角形の平面を補間し、
上向きの面法線を正規化する。高さの双一次補間は使わない。

ヨーは `[0,2π)`、拡大は `exp(lerp(ln(min), ln(max), u))`。
Tint は各成分共通で `round(clamp(128 * (1 + brightness_variation * (2u-1)), 0, 255))`。
`dry_from_mask` が真なら MSK0.g を 0..255 に丸め、偽なら Dry は 0。
地形法線は NormalOct に保存し、`slope_follow` は種表に保存する。
風の硬さ・位相の種、衝突の印も種表の属性として保存する。

## 散布 spec JSON

AssetCook の入口は `--kind world --format nvsct.v0.inst16 --entry-type Sct0`。
修正の対象が見つからないときに失敗させるには、値を付けずに `--strict` を 1 回指定する。
JSON は UTF-8（先頭 BOM 可）。全オブジェクトで未知の鍵・重複した鍵を拒否し、種名の重複も拒否する。
文字列は空でない有効な Unicode で、NUL を含められない。

```json
{
  "version": 0,
  "terrain": { "path": "terrain.json", "cooked_hash": "0123456789abcdef" },
  "chunk_size_m": 32,
  "seed": 12345,
  "species": [{
    "name": "rock_small", "render_path": "mega",
    "lods": ["Meshes/Rock_LOD0.nvmesh"],
    "mesh_radius_m": 0.6, "min_spacing_m": 0,
    "density": { "source": "constant", "value": 1.0 },
    "base_density_per_m2": 0.01,
    "habitat": {
      "sunlight": [0.3, 0.45, 0.7, 0.9],
      "soilDepth": [0, 0, 0.3, 0.6],
      "slopeDegrees": [0, 10, 25, 35],
      "noiseAmplitude": 0.15, "noiseScaleMeters": 8
    },
    "height_band_m": [0, 200], "slope_band_deg": [0, 35],
    "exclude": { "road_threshold": 0.5, "wetness": [0.0, 0.8] },
    "scale_range": [0.7, 1.4], "slope_follow": 0.8,
    "brightness_variation": 0.1, "dry_from_mask": false, "collision": false,
    "wind": { "stiffness": 1.0, "phase_seed": 7 },
    "sky_occluder": { "shape": "ellipsoid", "class": "solid", "radius_m": 1.0, "height_m": 1.3 }
  }]
}
```

| 鍵 | 必須・既定値 | 値と意味 |
| --- | --- | --- |
| `version` | 必須 | 0 |
| `terrain` | 必須 | 地形への参照オブジェクト |
| `terrain.path` | 必須 | spec の親を基準とするパス。`.nvtrn` は直接読み、それ以外は地形 spec として同じプロセスで cook |
| `terrain.cooked_hash` | 必須 | 地形 manifest の cooked_hash。大文字・小文字を問わない16桁の16進文字列 |
| `chunk_size_m` | 必須 | 正の有限値。地形タイル寸法の約数 |
| `seed` | 必須 | 0..18446744073709551615 の10進整数。数値 token と10進文字列の双方を正確に読む |
| `species` | 必須 | 1..64件の種オブジェクト |
| `species[].name` | 必須 | 種名。乱数の種の鍵にも使う |
| `render_path` | 必須 | `mega` または `foliage` |
| `lods` | 必須 | 1..4件のメッシュ論理パス。LOD0 からの順。地形のファイルパスのようには解決しない |
| `mesh_radius_m` | 必須 | 有限で非負のメッシュ半径 |
| `min_spacing_m` | 0 | 有限で非負。0 のときだけ最大の拡大を含む直径から求める |
| `density` | 必須 | 下記の2種の形式 |
| `density.source` | 必須 | `constant` または `layer` |
| `density.value` | constant で必須 | 有限の 0..1。constant の鍵は source と value だけ |
| `density.layer` | layer で必須 | 4文字の層 FourCC（例: GRS0） |
| `density.channel` | layer で必須 | r/g/b/a。layer の鍵は source・layer・channel だけ。層とチャンネルの存在を焼く前に検査 |
| `base_density_per_m2` | 必須 | 有限で非負の基準密度 [本/m²] |
| `habitat` | 適性 1 | 生育条件と雑音を指定するオブジェクト。空の `{}` も適性 1 |
| `height_band_m` | 無効 | `[min,max]`、有限で min <= max。既定の内部値は [0,0] |
| `slope_band_deg` | 無効 | `[min,max]`、0..90。既定の内部値は [0,90] |
| `exclude` | 各除外は無効 | 道・湿りの設定オブジェクト。空のオブジェクトも可 |
| `exclude.road_threshold` | 道の除外は無効 | 0..1。指定時のみ MSK0.b >= 閾値を除外。既定の内部値は 0.5 |
| `exclude.wetness` | 湿りの帯は無効 | 0..1 の `[min,max]`。指定時のみ MSK0.r の帯外を除外。既定の内部値は [0,1] |
| `scale_range` | 必須 | `[min,max]`、有限で正、min <= max。float の正規化最小値以上 |
| `slope_follow` | 必須 | 有限の 0..1。0=鉛直、1=地面法線への追従 |
| `brightness_variation` | 必須 | 有限の 0..1 |
| `dry_from_mask` | false | 真なら MSK0.g から枯れ度を読む |
| `collision` | false | 衝突用に予約された印 |
| `wind` | 下位項目の既定 | 風の属性オブジェクト。空のオブジェクトも可 |
| `wind.stiffness` | 1.0 | 有限で非負 |
| `wind.phase_seed` | 0 | uint32 範囲の10進整数または10進文字列 |
| `sky_occluder` | 遮蔽物なし | 遮蔽物の属性オブジェクト |
| `sky_occluder.shape` | 必須 | `ellipsoid` または `box` |
| `sky_occluder.class` | 必須 | `solid` または `canopy` |
| `sky_occluder.radius_m` / `height_m` | 必須 | 有限の `(0, 256]` [m]。float32 で 0 に丸まる正の値は最小の正の値として保存 |
| `sky_occluder.base_ratio` | 0 | 有限の `0..0.95` |
| `sky_occluder.kappa` | solid では 1、canopy では必須 | 有限の `0..1` |

density の layer 形式は `{"source":"layer","layer":"GRS0","channel":"r"}`。
寸法・半径・間隔・拡大・基準密度・標高・風の硬さは有限の float の最大値以下とする。
除外や枯れ度に必要な MSK0、または `density` で指定した層がなければ失敗する。

### 生育条件 `habitat`

種ごとに必要な条件だけを書く。各条件には有限の数を 4 個、昇順で指定する。同じ値を並べてもよい。
`[a, b, c, d]` のうち、b から c までは両端を含めて適性 1、a 未満と d 超は 0 になる。
a から b までは 0 から 1 に、c から d までは 1 から 0 に直線的に変化する。
a と b、または c と d が等しい側では、その点を含めて適性 1 になる。

| 欄 | 条件と単位 | 値の出どころ |
| --- | --- | --- |
| `wetness` | 湿り（0〜1） | MSK0 の R |
| `flow` | 流れ（0〜1） | ENV0 の R |
| `sunlight` | 日当たり（0〜1） | ENV0 の G |
| `windExposure` | 風当たり（0〜1） | ENV0 の B |
| `soilDepth` | 土の深さ（0〜1） | ENV0 の A |
| `slopeDegrees` | 傾斜（度） | HGT0 の三角形の面法線。`slope_band_deg` と同じ式 |
| `heightMeters` | ワールド座標の高さ（m） | HGT0 から `SampleHeight` と同じ方法で求めた Y |
| `waterDistanceMeters` | 水からの距離（m） | 焼いた地形にはまだ値がない |

条件ごとの適性の最小値を使う。条件がなければ 1 とする。
地形に値がない条件は適性を 1 とみなす。該当する欄と欠けている層を全種まとめて、
1 回の cook につき 1 行だけ、`警告:` で始まる文を標準エラーに出す。
層があっても形式が不正で読み取れない場合はエラーになる。

`noiseAmplitude` は雑音の振幅（0〜1、既定 0）、`noiseScaleMeters` は雑音の格子間隔（正の値、既定 8 m）。
適性を s とすると、最終的な適性は `clamp(s + min(noiseAmplitude, s) * 雑音, 0, 1)`。
雑音は −1〜1 の範囲で滑らかに変化し、適性 0 の場所には影響しない。

### 地形ハッシュの照合と source_hash

`ScatterSpec.cpp` は `ComputeAssetPackagePayloadHash(NVTRN全体のバイト列)` を呼ぶ。
これは `AssetCookOutput.cpp` の `BuildSingleSkeletalEntryPackage` が地形 manifest の
cooked_hash に返す関数・範囲と同じであり、NVTRN 内部の PayloadHash とは異なる。
記録と違えば散布を焼く前に失敗し、診断に記録と実際の16桁を両方出す。
成功時は照合した値を NVSCT ヘッダの TerrainCookedHash に格納する。

散布の source_hash は FNV-1a64 の初期値から、次の順で畳む。
各入力の前には長さを little endian の uint64 で混ぜ、続けて全バイトを混ぜる。

1. 散布 spec の元のバイト列（空白・BOM も含む）。
2. 地形の cooked_hash を little endian の8バイトにした列（長さは8）。
3. `.nvtrn` 参照ならその全バイト。地形 spec なら CookTerrainSpecFile の InputFiles 全件を参照順
   （先頭は地形 spec）に読み、その全バイト。
4. 手の修正が 1 件以上あれば、対象なしの記録も含めて `SerializeScatterEdits` で書き直した JSON の全バイト
   （BOM なしの UTF-8、末尾の LF を含む）。種名・乱数の種・最小間隔でまとめ、各組の中を ID 順に並べるため、
   元の空白や記録の並び順は影響しない。ファイルがない場合も記録が 0 件の場合も手順 3 で終わり、長さも加えない。

成功した CLI は標準出力に `SCATTER_COOKED chunks=... species=... instances=... bytes=... payload_hash=...`、
続けて種ごとに `SCATTER_SPECIES name=... instances=...` を出す。
payload_hash は NVSCT 内部ハッシュ。散布 manifest の cooked_hash は NVSCT 全体のパッケージ用ハッシュである。
飽和した種は標準エラーへ `警告:` で始まる診断を1行ずつ出す。

### grassland の散布 spec

`Assets/Scatter/grassland.scatter.json` は 128 m の地形タイルを一辺 32 m のチャンクに分け、
固定 seed `89021090` と地形の cooked_hash `3455d60b54f23a5c` を使う。密度・間隔・帯は企画未定の仮値。
岩は `MSK0.a`（岩）の密度と急斜面、倒木は緩斜面、低木と草以外の草本の株は湿りの帯を使い、
いずれも道を除外する。植物は `MSK0.g` を枯れ度に使う。草の密な配置は草の場が受け持つ。
現在の地形 spec は道の塗りを指定していないため `MSK0.b` は全域 0 で、道の除外は配置に影響しない。
岩の層がある範囲も小さく、岩はほかの種よりかなり少なく焼かれる。

岩の LOD0 は荒野の崖錐でも使う既存の論理パス
`Assets/Models/PolyHaven/boulder_01/boulder_01_4k.gltf`（元メッシュは 66,122 三角形）。
荒野の低木と株は実行時の手続きでメッシュを作るため、参照可能なメッシュ論理パスはない。
次はまだ cook されない仮のパスで、対応する資産を用意する必要がある。

- 倒木: `Assets/Models/Grassland/FallenLog/FallenLog.gltf`
- 低木: `Assets/Models/Grassland/Shrub/Shrub.gltf`
- 草本の株: `Assets/Models/Grassland/ForbClump/ForbClump.gltf`

## 手の修正の記録（edits.json）

自動配置した個体の削除・変更と、手で追加した個体を記録する。散布を焼き直すたびに同じ修正を当てる。
`<散布の名前>.scatter.json` と同じフォルダに `<散布の名前>.edits.json` を置く。
末尾が `.json` だけならその部分を `.edits.json` に替え、`.json` で終わらなければ `.edits.json` を付け足す。
`Scripts/CookAssets.ps1` はこのファイルの追加・変更・削除も焼き直しの判定に使う。

配置の一覧（`kind` が `"placement"`）には修正ファイルを使えない。個体は一覧で直接直す。
`<名前>.placement.json` の隣に `<名前>.edits.json` があると、記録が 0 件でも cook は失敗する。

### JSON の形式

次は種名が `type_a`、乱数の種が 12345、最小間隔が 2 m の例。セル (4, 3) の個体を消し、
セル (7, 5) の個体を移動して地面から 0.1 m 上げ、別の個体を 1 つ足す。

```json
{
  "version": 0,
  "species": [{
    "name": "type_a",
    "seed": "12345",
    "min_spacing_m": 2,
    "records": [
      { "op": "remove", "cell": [4, 3] },
      { "op": "modify", "cell": [7, 5], "position": [12, 8], "height_offset_m": 0.1 },
      { "op": "add", "name": "add_1", "position": [16, 8], "yaw_deg": 45, "scale": 1.2 }
    ]
  }]
}
```

UTF-8（先頭 BOM 可）で書く。どのオブジェクトでも未知の鍵・重複した鍵を拒否する。
次の表の鍵はすべて必須。

| 鍵 | 値と意味 |
| --- | --- |
| `version` | 整数 0 |
| `species` | 種の設定ごとに記録をまとめた配列。空でもよい |
| `species[].name` | 散布 spec の種名。空文字列・NUL は不可 |
| `species[].seed` | 散布 spec の乱数の種。0..18446744073709551615 の10進文字列、または 0..2^53 の整数 |
| `species[].min_spacing_m` | 実際の最小間隔 [m]。float32 に丸めても正の有限値 |
| `species[].records` | 下表の記録の配列。空でもよい |

修正の読み込みでは JSON の数値を `double` に変換する。2^53 を超える整数には正確に表せないものがあるため、
保存時は `seed` を常に10進文字列で書く。`version`・数値の `seed`・`cell` の整数には小数点も指数も付けない。

| `records[]` の鍵 | `remove` | `modify` | `add` | 値と意味 |
| --- | --- | --- | --- | --- |
| `op` | 必須 | 必須 | 必須 | `"remove"`（削除）、`"modify"`（変更）、`"add"`（追加） |
| `cell` | 必須 | 必須 | 不可 | 元の散布セル `[CellX, CellZ]`。各成分は絶対値が 2^53 以下の整数 |
| `name` | 不可 | 不可 | 必須 | 追加する個体の名前。UTF-8 で 1..128 バイト。制御文字（U+0000..001F、U+007F..009F）は不可 |
| `position` | 不可 | 任意 | 必須 | ワールド座標 `[x, z]` [m]。ともに有限 |
| `height_offset_m` | 不可 | 任意 | 任意 | 地面からの高さの差 [m]。有限。既定は 0 |
| `yaw_deg` | 不可 | 任意 | 必須 | Y 軸回りの角度 [度]。有限。360 度で巡回 |
| `scale` | 不可 | 任意 | 必須 | 拡大率。float32 に丸めても正の有限値 |

`modify` では任意の 4 欄から少なくとも 1 つを指定する。位置・向き・拡大率は変更後の値を書く。
省いた欄には自動配置の値を使う。同じ個体の修正は 1 件にまとめる。同じ ID が 2 件あれば、操作が違っても cook は失敗する。

### 個体の ID と修正の当て方

自動配置の ID は種名、`seed`、最小間隔（`double`）、元のセルの X・Z 座標の組で決まる。
採用後の並び順や地形は ID に含めない。追加した個体の ID は `name` で、種が違ってもファイル全体で重複できない。

最小間隔は配置に使う `double` の値のまま比べる。NVSCT の種表では同じ float32 に丸まる `1.5` と `1.50000001` も区別する。
`seed` か最小間隔が変わると、追加を含め、その種の古い設定で書いた記録はすべて「対象なし」になる。

散布のスペックで `min_spacing_m` を省くか 0 にすると、最小間隔は `2 * mesh_radius_m * scale_range[1]` で決まる。
半径や最大拡大率を変えると間隔も変わり得る。手で記録を書くときは配置の道具で保存した `min_spacing_m` をそのまま写す。
間隔が違うときは「対象なし」の一覧に出る現在の値を写してもよい。

自動配置で間引いた後に修正を当てる。地形や密度の変更などで元のセルが採用されなくなっても、近くの個体には付け替えない。
個体を消しても、競合で間引いた隣の個体は復活しない。移動先や追加先で間引きはやり直さず、記録の並び順も結果に影響しない。

削除・変更の対象は自動配置と同じ `ChunkSizeMeters` の境目で探す。
地形の最大座標ちょうどにある個体も、自動配置に残っていれば削除・変更できる。自動配置で除いたセルは「対象なし」になる。

高さは配置先の地形の高さに `height_offset_m` を足した値になる。移動・追加では法線と枯れ度も配置先で取り直す。
移動先・追加先の X・Z はそれぞれ地形の原点以上、最大座標未満とする。範囲外に置こうとすると cook は失敗する。
移動先・追加先も同じ境目でチャンクを選び、境目ちょうどの位置は正の側に入れる。
高さ・法線・枯れ度は記録の位置で求め、書き出す範囲を超えた座標だけを上端に寄せる。

`modify` は元の Rank・明るさを保つ。`add` では種名と追加した個体の名前から Rank と明るさの乱数を決める。

`scale` が種の範囲を外れると、焼き出す種表の `ScaleMin`・`ScaleMax` を広げて収める。
最小間隔は変えない。拡大率の量子化の幅が変わるため、同じ種のほかの個体もその幅の中で大きさが変わり得る。

配置の道具で個体を選び直すときは、インスタンスの通し番号で「手で修正した個体の ID 表」を引く。
変更した個体は元のセル、追加した個体は名前が分かる。未修正の個体は表にないので、
[ScatterCell.h](../../Library/Core/Public/Scatter/ScatterCell.h) の `FindScatterCell` でセルごとの乱数を再現する。
丸め誤差を見込んだ X・Z 位置と Rank が一致するセルが 1 つのときだけ、そのセルを使う。

### 対象なしの一覧と終了コード

散布の cook は記録ごとに次の条件を上から調べ、最初に当てはまる理由を 1 つ出す。

| 条件 | 理由 |
| --- | --- |
| 種名がない | 現在の散布設定にこの種がありません。 |
| `seed` が違う | 乱数の種が変わりました。 |
| 最小間隔が違う | 最小間隔が変わりました。現在の min_spacing_m は `<現在の値>` です。 |
| `remove`・`modify` のセルが不採用 | このセルに個体が置かれていません。 |

記録が 1 件以上あれば、散布を焼いた後、出力ファイルを書き込む前に標準出力へ
`SCATTER_EDITS applied=... missing=...`（適用件数・対象なしの件数）を 1 行出す。`--strict` でも同じ。
対象なしの一覧は標準エラーへ ID 順に出す。自動配置の分を種名、乱数の種、最小間隔、セル X、Z の順で並べ、その後に追加分を名前順で並べる。
上の例の削除と追加なら、表示される ID は `type_a/seed=12345/spacing=2/cell=(4,3)` と `add:add_1（type_a）`。

- 通常は 1 件ずつ `警告: <ID> は対象なし。 <理由>` と出し、該当する記録を飛ばす。ほかにエラーがなければ出力を書き、終了コードは 0。
- `--strict` を付けて対象なしが 1 件でもあれば、全件を `エラー: <ID> は対象なし。 <理由>` と出す。パッケージも manifest も書かず、終了コードは 1。
- 読み込めないファイル、形式の誤り、地形外への移動・追加は `--strict` の有無にかかわらず終了コード 1。

ナビの cook も散布 spec を読むときは同じ修正を当てる。`.nvsct` を指定したときは焼き済みの配置をそのまま使う。
一覧と `SCATTER_EDITS` を出すのは散布の cook だけである。

### 配置の道具での操作

記録を開くには同じフォルダに散布のスペックが必要。道具は `<名前>.edits.json` に対して
`<名前>.scatter.json`、`<名前>.json`、`<名前>` の順に探し、最初に見つかったファイルから種ごとの最小間隔を求める。
焼いた種がスペックにない場合や、最小間隔を float32 に丸めても種表と合わない場合は、焼き直してから開く。
開けなかった場合は、編集中の内容と未保存の変更が残る。

1. ImGui が有効な開発ビルド（Debug または RelWithDebInfo）を `--imgui` 付きで起動し、窓「配置の編集」で「散布の個体の修正」を開く。
2. 「散布」で対象を選び、「記録のファイル」が spec の隣を指すことを確かめて「記録を開く」を押す。
   既定は `Assets/Scatter/<散布の名前>.edits.json`。修正ファイルがなければ空の一覧から始める。
3. 「画面の中心の個体を選ぶ」を押すと、画面中央の地面の点を中心に「探す半径」で決まる球の中を探す。
   高さの差も含めて半径内にある個体のうち、中心からの水平距離が最も短いものを選ぶ。
   「画面の中心へ動かす」で移動し、向き・大きさ・高さの差は各欄のボタンで記録する。削除は「消す」を押す。
   追加するときは「足す」で種・名前・向き・大きさを指定し、「画面の中心に足す」を押す。名前を空にすると自動で付く。
4. 「保存」を押して散布を焼き直す。焼き直すまで画面上の配置は変わらない。
   ファイルを開いた後や前回の保存後に、ほかでファイルが作成・変更・削除されていれば上書きしない。

道具の「対象なし」は種名・乱数の種・最小間隔の不一致を示す。セルの不採用は散布の cook の一覧で確認する。
不要な記録や対象なしになった記録は「記録の一覧」で ID を選び、「修正を取り消す」を押して保存する。
JSON を直接直す場合は該当する 1 件を `records` から消す。どちらの場合も散布を焼き直す。

## 配置の一覧 JSON

同じ AssetCook の入口で、最上位の `kind` が `"placement"` なら配置の一覧を読む。
`kind` が無ければ散布 spec を読む。UTF-8（先頭 BOM 可）で、すべてのオブジェクトの未知・重複した鍵を拒否する。
文字列は空でない有効な Unicode とし、NUL を含められない。

```json
{
  "version": 0,
  "kind": "placement",
  "terrain": { "path": "../TerrainSpecs/Grassland/GrasslandTerrain.json", "cooked_hash": "3455d60b54f23a5c" },
  "chunk_size_m": 32,
  "seed": 47001,
  "height_mode": "terrain",
  "species": [{
    "name": "conifer", "render_path": "mega",
    "lods": ["Assets/Models/PolyHaven/dead_quiver_trunk/dead_quiver_trunk_4k.gltf"],
    "mesh_radius_m": 3.0, "scale_range": [1.2, 2.0],
    "slope_follow": 0.0, "brightness_variation": 0.0,
    "cast_shadow": true, "ray_tracing": true,
    "collision": [{ "shape": "capsule", "a": [0, 0, 0], "b": [0, 6, 0], "radius": 0.35 }],
    "wind": { "stiffness": 1.0, "phase_seed": 0 }
  }],
  "instances": [
    { "species": "conifer", "position": [12.5, -0.2, -80.25], "yaw_deg": 35.0, "scale": 1.4, "tint": [0.95, 0.95, 0.95], "seed": 1234 }
  ]
}
```

最上位で使える鍵は `version`・`kind`・`terrain`・`chunk_size_m`・`seed`・`height_mode`・`species`・`instances`。
`version` は必須で 0、`kind` は必須で `"placement"`。
`terrain`（`path`・`cooked_hash` のみ）・`chunk_size_m`・`seed` は必須で、散布 spec と同じ意味・検査を使う。
地形の cooked_hash の照合、元の JSON バイト列・照合したハッシュ・地形入力からの source_hash の計算、
`SCATTER_COOKED`・`SCATTER_SPECIES` の書式も同じである。
`height_mode` は既定が `"absolute"`。`position.y` をワールド Y とし、法線は `(0,1,0)`。
`"terrain"` では Y は地形面からの高さで、規則配置と同じ LOD0 の三角形の高さを加え、その面法線を NormalOct に記録する。

### 種の表

`species` は必須で1〜64件。各種で使える鍵と既定値は次のとおり。

| 鍵 | 必須・既定値 | 値と意味 |
| --- | --- | --- |
| `name` | 必須 | 重複しない種名 |
| `render_path` | 必須 | `mega` または `foliage` |
| `lods` | 必須 | LOD0 から順に1〜4件のメッシュ論理パス |
| `mesh_radius_m` | 必須 | 有限で正のメッシュ半径 |
| `scale_range` | 必須 | 散布 spec と同じ有限で正の `[min,max]`。min <= max、float の正規化最小値以上 |
| `slope_follow` | 0 | 有限の0〜1。種表に保存 |
| `brightness_variation` | 0 | 有限の0〜1。種表に保存し、配置一覧の色味には乱数を加えない |
| `cast_shadow` | true | false なら `ScatterSpeciesFlagNoCastShadow` |
| `ray_tracing` | true | false なら `ScatterSpeciesFlagNoRayTracing` |
| `collision` | `[]` | 0〜16件の衝突の形。空でなければ `ScatterSpeciesFlagCollision` |
| `wind` | 下位項目の既定 | 散布 spec と同じ。`stiffness` は既定1、有限で非負。`phase_seed` は既定0、uint32 の10進整数または10進文字列 |
| `sky_occluder` | 任意。省略時は遮蔽物なし | 鍵と範囲は散布 spec JSON の `sky_occluder` と同じ |

種表の `MinSpacingMeters` は `2 * mesh_radius_m * scale_range[1]`。有限で正の float で表せる値が必要で、間隔による配置の除外には使わない。
寸法・属性は有限の float で表せる範囲とする。

衝突の形は次の3形式で、形ごとの鍵は示したものだけを許す。座標は種のローカル座標。

```json
{ "shape": "capsule", "a": [0, 0, 0], "b": [0, 6, 0], "radius": 0.35 }
{ "shape": "sphere", "center": [0, 1, 0], "radius": 1 }
{ "shape": "box", "center": [0, 1, 0], "half_extents": [1, 1, 1] }
```

値はすべて有限、半径と半分の寸法は正。カプセルの `a`・`b` は A・B、球と箱の `center` は A に写す。
球の B は0、箱の `half_extents` は B、箱の Radius は0。形の配列を種の順に連結し、種の `CollisionFirst`・`CollisionCount` で参照する。

### 個体とチャンク

`instances` は必須で1〜4,000,000件。各個体で使える鍵は次のとおり。

| 鍵 | 必須・既定値 | 値と意味 |
| --- | --- | --- |
| `species` | 必須 | 種表にある名前 |
| `position` | 必須 | 有限の `[x,y,z]`。Y の意味は height_mode に従う |
| `yaw_deg` | 0 | 有限の角度。度で巡回してからラジアンに変換 |
| `scale` | 1 | 有限で、参照する種の scale_range 内 |
| `tint` | `[1,1,1]` | 色の倍率。各成分が有限の0〜2。EncodeScatterInstance へ tint / 2 を渡し、`q = round(tint * 127.5)` |
| `seed` | 未指定 | 1〜4294967295の整数 token。0・小数・指数・文字列は拒否 |

地形原点を格子原点とし、格子数は規則配置と同じ
`ceil(CellCount * CellSizeM / chunk_size_m)`。X・Z のどちらかで `floor((position - Origin) / chunk_size_m)` が格子外なら拒否する。
X・Z ごとに、`chunk_size_m` を `float32` で正確に表せて、上の式で求めたチャンクに座標をそのまま書き出せるときは、その番号を使う。
それ以外は `ChunkSizeMeters` の境目でチャンクを決め、書き出す範囲を超えた座標は上端に寄せる。
ただし、割り算の丸めで格子外の判定を通った格子の外の座標は寄せず、求めたチャンクに書き出せる範囲になければ cook が失敗する。
`height_mode` が `terrain` のときは寄せる前の位置で高さと法線を求める。
個体が入るチャンクだけを Z、X の順で書く。MinY・MaxY と AABB は全種の個体位置を囲む値とし、float の丸めでも範囲を縮めない。

各チャンク・各種の中は Rank 昇順、同じ Rank は入力順。入力の番号は0から始め、Rank は
`Mix(Mix(seed + 0x9e3779b97f4a7c15) ^ SpeciesKey(name) ^ 入力の番号)` の上位8ビット。
Mix と種名の鍵は規則配置と共通。Dry は0。量子化と個体の検査には `EncodeScatterInstance` を使う。
どれかの個体に seed があれば、出力する個体と同じ順に全個体ぶんの VariationSeeds を書き、未指定の個体は0とする。
どの個体にも seed が無ければ配列を書かない。

### エラーの種別

診断は `配置の一覧 <name>: <日本語の説明>（個体の番号や種の名前）` の形で、文脈がある場合は末尾に添える。
個体の番号は0から始まる。

| name | 意味 |
| --- | --- |
| `json` | 構文、未知・重複した鍵、型の違い |
| `invalid_species` | 種表の値・件数の不正、種名の重複 |
| `unknown_species` | 個体の種名が種表に無い |
| `non_finite` | 個体の位置・ヨー・拡大・色味を有限値で表せない。`1e400` も含む |
| `scale_out_of_range` / `tint_out_of_range` | 個体の拡大または色味が範囲外 |
| `invalid_seed` | seed が整数・範囲の条件を満たさない |
| `invalid_collision` | 衝突の形・寸法・件数の不正 |
| `invalid_chunk_size` | チャンク寸法が非有限・非正・地形タイル寸法の約数でない、または格子を表せない |
| `out_of_grid` | 個体が格子外、または地形位置を標本化できない |
| `terrain_mismatch` | 地形 cooked_hash が記録と実際で異なる |
| `quantization` | NVSCT の個体の量子化または表の書き出しに失敗 |
| `too_many_instances` | 個体数が1〜4,000,000件の範囲外 |
