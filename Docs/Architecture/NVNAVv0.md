# NVNAV v0 ナビゲーション格子

NVNAV は、地形から焼いた動物のナビゲーション格子をタイル単位で格納する。すべての数値はリトルエンディアン。位置とサイズの単位はバイトで、ファイル内の位置は NVNAV の先頭から数える。

## ヘッダ（128 バイト）

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | u8[8] | Magic | `N V N A V v 0` の 7 文字と終端の 0 |
| 8 | u32 | HeaderSize | 128 |
| 12 | u16 | VersionMajor | 0 |
| 14 | u16 | VersionMinor | 0 |
| 16 | u32 | EndianMarker | `0x01020304` |
| 20 | u32 | Flags | 予約。0 |
| 24 | u64 | FileSize | ファイル全体の実バイト数 |
| 32 | u64 | PayloadHash | 位置 32..39 だけを飛ばし、残りのバイトをファイル順に数えた FNV-1a64 |
| 40 | u64 | SourceTerrainHash | 元の NVTRN の `cooked_hash`。NVTRN 全体の `ComputeAssetPackagePayloadHash` |
| 48 | f64 | OriginX | セル (0, 0) の角の世界座標 X [m]。有限 |
| 56 | f64 | OriginZ | 同じ角の世界座標 Z [m]。有限 |
| 64 | f32 | CellSize | セルの一辺 [m]。有限で正 |
| 68 | u32 | TileCells | タイルの一辺のセル数。1..1024 |
| 72 | i32 | TileMinX | タイル範囲の最小 X |
| 76 | i32 | TileMinZ | タイル範囲の最小 Z |
| 80 | u32 | TileCountX | X 方向の幅。1 以上 |
| 84 | u32 | TileCountZ | Z 方向の幅。1 以上 |
| 88 | u32 | TileRecordCount | 表の件数。1..`TileCountX * TileCountZ`。範囲内の欠けを許す |
| 92 | u32 | TileRecordSize | 32 |
| 96 | f32 | MaxWalkableSlopeDegrees | 歩行できる最大傾斜 [度]。有限で 0 以上 |
| 100 | f32 | CliffStepHeight | 崖とみなす段差 [m]。有限で 0 以上 |
| 104 | f32 | ShallowWaterDepth | 浅瀬の水深 [m]。有限で 0 以上 |
| 108 | f32 | DeepWaterDepth | 深水の水深 [m]。有限で 0 以上 |
| 112 | u64 | TileTableOffset | 128 |
| 120 | u64 | PayloadOffset | `align64(128 + TileRecordCount * 32)` |

`align64(x)` は x 以上の最小の 64 の倍数。FNV-1a64 は初期値 `0xcbf29ce484222325` に各バイトを順に XOR し、その都度 `0x100000001b3` を掛けて下位 64 ビットを保つ。ヘッダの `PayloadHash` 自身の 8 バイトは計算に含めない。

## タイル表（1 件 32 バイト）

各タイルは両軸とも `[TileMin, TileMin + TileCount)` に入る。書き手は入力タイルの外接範囲を取り、Z の昇順、同じ Z では X の昇順に並べる。座標は重複しない。

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | i32 | TileX | タイル座標 X |
| 4 | i32 | TileZ | タイル座標 Z |
| 8 | u64 | DataOffset | 本体の絶対位置。先頭は `PayloadOffset`、以後は `align64(直前の DataOffset + DataSize)` |
| 16 | u64 | DataSize | `TileCells * TileCells * 10` |
| 24 | u32 | RegionBase | このタイルより前の `RegionCount` の総和。先頭は 0 |
| 28 | u16 | RegionCount | タイル内の連結成分数 |
| 30 | u16 | Reserved | 予約。0 |

表の末尾から最初の本体までと、隣り合う本体の間の詰め物はすべて 0。ファイルは最後の本体の終端で終わる。同じタイルと焼き設定からは、入力順にかかわらず同じバイト列を生成する。

## セルのチャンネル

`N = TileCells²` とし、各チャンネルに N セルを連続して格納する。セルの添字は `localZ * TileCells + localX`。行は +Z、行内は +X に進む。

| 本体先頭からの位置 | 型 | チャンネル | 内容 |
|---:|---|---|---|
| 0 | f32[N] | Height | セル中心の地面の高さ [m]。通れない外側は NaN を許す |
| 4N | u8[N] | Flags | `ENavCellFlags` のビット。`0x1F` 以外のビットは不正 |
| 5N | u8[N] | SlopeQ | 量子化した傾斜 |
| 6N | u8[N] | ClearanceQ | 量子化したクリアランス |
| 7N | u8[N] | GrassQ | 量子化した草の値 |
| 8N | u16[N] | Region | 通れないセル（`(Flags & 0x1D) != 0`）は 0。通れるセルは 1..`RegionCount` のタイル内の 4 連結成分番号 |

大域番号は `Region == 0 ? 0 : RegionBase + Region`。実行時の `NavGrid` と Python の読み手は、タイル境界を挟んで辺を共有する両方のセルが通れるときだけ、その成分を併合する。

## 読み手の検査順

次の順で検査し、最初に該当する状態を返す。

1. 無効・空の入力を `InvalidBlob`、128 バイト未満を `HeaderTooSmall` とする。続いて識別子、版、エンディアン、ヘッダ長、実ファイル長、ヘッダの予約ビットを確認する。対応する状態は順に `BadMagic`、`UnsupportedVersion`、`EndianMismatch`、`HeaderSizeMismatch`、`FileSizeMismatch`、`ReservedFieldNonZero`。
2. ファイル全体のハッシュを照合する。不一致は `PayloadHashMismatch`。
3. 格子の原点・セル寸法・タイル寸法・タイル数・件数を検査する（`InvalidGrid`）。続いて焼き設定（`InvalidBakeSettings`）、表の 1 件の長さ（`RecordSizeMismatch`）、表と本体の開始位置および表の収まり（`TableLayoutMismatch`）、配列の大きさが表現可能か（`IntegerOverflow`）を調べる。
4. 表の順にタイルを検査する。予約欄と直前の詰め物（`ReservedFieldNonZero`）、座標範囲（`TileIndexOutOfRange`）、昇順と重複（`TileOrderMismatch`）、本体の位置・長さ・終端（`TileRangeMismatch`）、成分数の累積（`RegionBaseMismatch`、大域番号の桁あふれは `IntegerOverflow`）、未知のフラグ（`InvalidCellData`）の順に確認する。続いてセルごとに成分番号の上限（`RegionOutOfRange`）、旗と成分番号の整合（`RegionFlagsMismatch`）の順に確認する。書き手も同じ規則で旗と成分番号の食い違いに `RegionFlagsMismatch` を返す。

成功時の状態は `Success`。読み手は入力の `AssetBlob` を保持する。座標から表の添字を引く配列では、欠けたタイルを `0xFFFFFFFF` で表す。

## パッケージでの運び方

`AssetKind::World` のエントリに NVNAV 全体を格納する。entry type は `Nav0`（`MakeAssetPackageFourCC('N','a','v','0')`）、manifest の `format` は `nvnav.v0` とする。

## cook の入力

すべての参照パスは、それを記述する JSON ファイルのディレクトリを基準に解決する。次は `meadow.nav.json` の例。地形の `cooked_hash` には地形を焼いた manifest の値（16 桁の 16 進数）を転記する。

```json
{
  "version": 0,
  "terrain": { "path": "terrain.json", "cooked_hash": "0123456789abcdef" },
  "profile": {
    "cell_size_m": 0.5, "tile_cells": 64,
    "max_walkable_slope_deg": 40.0, "cliff_step_height_m": 1.0,
    "shallow_water_depth_m": 0.05, "deep_water_depth_m": 0.6,
    "grass_reference_height_m": 0.6
  },
  "grass": { "path": "meadow.nvgfld", "species_table": "species.json" },
  "statics": { "path": "placement/statics.json" },
  "bounds_xz": [0, 0, 64, 64]
}
```

`version`、`terrain`、`profile` は必須。`profile` は例の全項目を指定する。セル幅は有限の正数、タイルの一辺は 1..1024 セル。草の基準高が 0 以下の場合は草による追加コストが 0 になる。地形は NVTRN または地形 spec を指定でき、水深は地形の `WDP0` 層から読む。`grass` には NVGFLD または草の配置 JSON を指定できる。種別表に見つからない種には既定値を使い、該当する種名を標準エラーへ出す。種別表を省略すると全種に既定値を使う。

`grass`、`statics`、`bounds_xz` は省略できる。範囲の指定があれば、地形との共通部分に面積を持つタイルを丸ごと焼く。省略時は地形全域を覆う。格子は地形の原点を保ち、タイルは Z、X の順に並ぶ。ナビを焼く座標は単精度なので、その精度で地形原点を保持できない場合はエラーを返す。

`placement/statics.json` の例を示す。位置・回転・拡縮はワールド変換で、回転は四元数 `[x,y,z,w]`。回転の既定値は `[0,0,0,1]`、拡縮は `[1,1,1]`。散布は NVSCT または散布 spec の衝突形状を使う。

```json
{
  "version": 0,
  "colliders": [
    { "owner": "entity", "shape": "box", "position": [5, 0, 3], "half_extents": [1, 2, 1] },
    { "owner": "detached", "shape": "sphere", "position": [8, 1, 4], "radius": 1 },
    { "owner": "entity", "shape": "capsule", "position": [2, 1, 9], "radius": 0.5, "half_height": 1.5 }
  ],
  "scatter": [{ "path": "rocks.nvsct" }]
}
```

```shell
AssetCook --input meadow.nav.json --out meadow.nvpkg --manifest manifest.json --logical world/meadow/nav --kind world --entry meadow.nvnav --entry-type Nav0 --format nvnav.v0
```

成功時は標準出力に次の 1 行を出す。`regions` はタイル内の連結成分数の合計、`bytes` は NVNAV 本体の長さ。`payload_hash` は NVNAV ヘッダのハッシュで、manifest の `cooked_hash` は NVNAV 全体を対象にする。`bake_ms` はタイルを焼いた所要時間で、資産には記録しない。

```text
NAV_COOKED tiles=<n> cells=<n> blocked_cells=<n> regions=<n> footprints=<n> water=layer|none grass=yes|no bytes=<n> payload_hash=<16桁> source_terrain_hash=<16桁> bake_ms=<整数>
```
