# NVNAV v0 ナビゲーション格子

NVNAV は地形から焼いたナビゲーション格子をタイル単位で格納する。すべての数値はリトルエンディアン。位置とサイズの単位はバイトで、ファイル内の位置は NVNAV の先頭から数える。

## 版の選び方

書き手は傾斜の絶対上限 `AbsoluteMaxSlopeDegrees` として 0 度以上 90 度以下の有限値を受け付ける。範囲外の値や非有限値には `InvalidBakeSettings` を返す。

- 絶対上限が通常の上限 `MaxWalkableSlopeDegrees` を超えるときだけ 0.1 で書く。通常の上限より急で絶対上限以下の斜面は進む向きによって通れる。
- 絶対上限が 0（既定値）または通常の上限以下なら、どの向きにも通常の上限を使い、0.0 で書く。0.0 のバイト列は変わらず、既存のファイルをそのまま読める。読み込んだときの `AbsoluteMaxSlopeDegrees` は 0。

## ヘッダ（0.0 は 128 バイト、0.1 は 192 バイト）

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | u8[8] | Magic | `N V N A V v 0` の 7 文字と終端の 0 |
| 8 | u32 | HeaderSize | 0.0 は 128、0.1 は 192 |
| 12 | u16 | VersionMajor | 0 |
| 14 | u16 | VersionMinor | 0.0 は 0、0.1 は 1 |
| 16 | u32 | EndianMarker | `0x01020304` |
| 20 | u32 | Flags | 予約。0 |
| 24 | u64 | FileSize | ファイル全体の実バイト数 |
| 32 | u64 | PayloadHash | 位置 32..39 だけを飛ばし、残りのバイトをファイル順に数えた FNV-1a64 |
| 40 | u64 | SourceTerrainHash | 元の NVTRN の `cooked_hash`。NVTRN 全体の `ComputeAssetPackagePayloadHash` |
| 48 | f64 | OriginX | セル (0, 0) の角の世界座標 X [m]。有限 |
| 56 | f64 | OriginZ | 同じ角の世界座標 Z [m]。有限 |
| 64 | f32 | CellSize | セルの一辺 [m]。有限で正 |
| 68 | u32 | TileCells | タイルの一辺のセル数。1..1024 |
| 72 | i32 | TileMinX | 全層のタイルの最小 X |
| 76 | i32 | TileMinZ | 全層のタイルの最小 Z |
| 80 | u32 | TileCountX | 全層を囲む範囲の X 方向の幅。1 以上 |
| 84 | u32 | TileCountZ | 全層を囲む範囲の Z 方向の幅。1 以上 |
| 88 | u32 | TileRecordCount | 全層の合計件数。1 以上で、`TileCountX * TileCountZ * 65536` 以下 |
| 92 | u32 | TileRecordSize | 32 |
| 96 | f32 | MaxWalkableSlopeDegrees | 通常の傾斜の上限 [度]。有限で 0 以上 |
| 100 | f32 | CliffStepHeight | 崖とみなす段差 [m]。有限で 0 以上 |
| 104 | f32 | ShallowWaterDepth | 浅瀬の水深 [m]。有限で 0 以上 |
| 108 | f32 | DeepWaterDepth | 深水の水深 [m]。有限で 0 以上 |
| 112 | u64 | TileTableOffset | `HeaderSize` と同じ。0.0 は 128、0.1 は 192 |
| 120 | u64 | PayloadOffset | `align64(HeaderSize + TileRecordCount * 32)` |
| 128 | f32 | AbsoluteMaxSlopeDegrees | 0.1 のみ。傾斜の絶対上限 [度]。有限で `MaxWalkableSlopeDegrees` より大きく 90 以下 |
| 132..191 | u8[60] | 予約 | 0.1 のみ。すべて 0 |

`align64(x)` は x 以上の最小の 64 の倍数。FNV-1a64 は初期値 `0xcbf29ce484222325` に各バイトを順に XOR し、その都度 `0x100000001b3` を掛けて下位 64 ビットを保つ。ヘッダの `PayloadHash` 自身の 8 バイトは計算に含めない。

## タイル表（1 件 32 バイト）

タイルは層の番号、Z、X の順に昇順で並べる。Z と X は符号付き整数として比べる。同じ XZ に異なる層のタイルを置ける。同じ層で XZ が重複すると、書き手は `DuplicateTile` を返す。

書き手は全層のタイルから X と Z の最小値と最大値を求める。各軸の `TileMin` は最小値、`TileCount` は最大値から最小値を引いて 1 を足した値とする。各タイルは両軸とも `[TileMin, TileMin + TileCount)` に入る。どの層でも範囲内にタイルのない座標があってよい。

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | i32 | TileX | タイル座標 X |
| 4 | i32 | TileZ | タイル座標 Z |
| 8 | u64 | DataOffset | 本体の絶対位置。先頭は `PayloadOffset`、以後は `align64(直前の DataOffset + DataSize)` |
| 16 | u64 | DataSize | 0.0 は `TileCells * TileCells * 10`、0.1 は `TileCells * TileCells * 11` |
| 24 | u32 | RegionBase | このタイルより前の `RegionCount` の総和。先頭は 0 |
| 28 | u16 | RegionCount | タイル内の連結成分数 |
| 30 | u16 | Layer | 層の番号。0 は地表 |

`RegionBase` は層が変わっても表の順に累積する。層 0 が先頭に並ぶため、層 1 以上のタイルを加えても層 0 の `RegionBase` は変わらない。

表の末尾から最初の本体までと、隣り合う本体の間の詰め物はすべて 0。ファイルは最後の本体の終端で終わる。同じタイルと焼き設定からは、入力順にかかわらず同じバイト列を生成する。

0.0 で層 0 だけを格納すると、位置 30 の 2 バイトはどちらも 0 になり、ファイル全体がこの欄を予約していたときと同じバイト列になる。層に対応していない読み手は層 1 以上のタイルを予約欄の検査で拒否する（`ReservedFieldNonZero`）。ただし、表の件数が `TileCountX * TileCountZ` を超えると、先に件数の検査で `InvalidGrid` を返す。`Scripts/Level/nvnav_reader.py` は層 0 だけの 0.0 を読み、0.1 は版の検査で拒否する（`UnsupportedVersion`）。

## セルのチャンネル

`N = TileCells²` とし、各チャンネルに N セルを連続して格納する。セルの添字は `localZ * TileCells + localX`。行は +Z、行内は +X に進む。

| 本体先頭からの位置 | 型 | チャンネル | 内容 |
|---:|---|---|---|
| 0 | f32[N] | Height | セル中心の地面の高さ [m]。通れない外側は NaN を許す |
| 4N | u8[N] | Flags | `ENavCellFlags` のビット。許すビットは 0.0 で `0x1F`、0.1 で `0x3F` |
| 5N | u8[N] | SlopeQ | 量子化した傾斜 |
| 6N | u8[N] | ClearanceQ | 量子化したクリアランス |
| 7N | u8[N] | GrassQ | 量子化した草の値 |
| 8N | u16[N] | Region | 通れないセル（`(Flags & 0x1D) != 0`）は 0。通れるセルは 1..`RegionCount` のタイル内の 4 連結成分番号 |
| 10N | u8[N] | DirectionalClearanceQ | 0.1 のみ。進む向きによって通れる斜面を壁とみなさずに測った幅の余裕を量子化した値 |

急斜面の印は `0x10`（`SteepSlope`）。そのうち進む向きによって通れるセルには `0x20`（`DirectionalSlope`）も立てる。`0x10` が立ち、`0x20` がない斜面はどの向きでも通れない。両版とも `Region` は通り手ごとの傾斜の上限を考慮しないため、`0x10` が立つセルの `Region` は常に 0。

0.1 の書き出しで `DirectionalClearanceQ` が空なら `ClearanceQ` を写す。空でなければ N 個の値が必要で、長さが違えば `ChannelSizeMismatch` を返す。0.0 の書き出しで `0x20` が立つセルや空でない `DirectionalClearanceQ` があれば `InvalidCellData` を返す。

`CookedNavData::bHasDirectionalSlope` は 0.1 で真になる。タイルの本体だけを別の `CookedNavData` に渡すときは、この値も写す。0.0 では `GetChannelBytes` に `DirectionalClearanceQ` を指定すると空の範囲を返し、`ReadDirectionalClearanceQ` は `ReadClearanceQ` と同じ値を返す。

大域番号は `Region == 0 ? 0 : RegionBase + Region`。実行時の `NavGrid` と Python の読み手は、タイル境界を挟んで辺を共有する両方のセルが通れるときだけ、その成分を併合する。

## 読み手の検査順

次の順で検査し、最初に該当する状態を返す。

1. 無効・空の入力を `InvalidBlob`、128 バイト未満を `HeaderTooSmall` とする。識別子が違えば `BadMagic`、版が 0.0 と 0.1 のどちらでもなければ `UnsupportedVersion` を返す。0.1 で 192 バイト未満なら追加の欄を読む前に `HeaderTooSmall` を返す。続いてエンディアン（`EndianMismatch`）、ヘッダ長（`HeaderSizeMismatch`）、実ファイル長（`FileSizeMismatch`）を確認する。ヘッダの `Flags` または 0.1 の位置 132..191 に 0 以外の値があれば `ReservedFieldNonZero` を返す。
2. パッケージで検証済みの入力を除き、ファイル全体のハッシュを照合する。不一致は `PayloadHashMismatch`。
3. 格子の原点・セル寸法・タイル寸法と件数を調べる（`InvalidGrid`）。`gridSize = TileCountX * TileCountZ` とする。`gridSize` または件数が 0 の場合と、件数が `gridSize * 65536` を超える場合は拒否する。件数が `gridSize` を超えるときだけ、表がファイルに収まり、層 1 以上のタイルが少なくとも 1 件あることもここで確認する。
4. 焼き設定を調べる（`InvalidBakeSettings`）。0.1 では絶対上限が有限で、通常の上限より大きく 90 度以下であることも確認する。続いて表の 1 件の長さ（`RecordSizeMismatch`）、表と本体の開始位置および表の収まり（`TableLayoutMismatch`）、配列の大きさが表現可能か（`IntegerOverflow`）を調べる。
5. 表の順に各タイルを調べる。まず本体の直前の詰め物がすべて 0 か（`ReservedFieldNonZero`）、XZ が範囲に入るか（`TileIndexOutOfRange`）、層 → Z → X の昇順で重複がないか（`TileOrderMismatch`）を確認する。この範囲と順序の検査により、各層の件数は `gridSize` 以下になる。
6. 同じタイルで本体の位置・長さ・終端（`TileRangeMismatch`）、成分数の累積（`RegionBaseMismatch`、大域番号の桁あふれは `IntegerOverflow`）、セルのフラグの順に確認する。版が許さないビットがある場合と、`0x10` なしで `0x20` が立つ場合は読み手も書き手も `InvalidCellData` を返す。続いてセルごとに成分番号の上限（`RegionOutOfRange`）、フラグと成分番号の整合（`RegionFlagsMismatch`）の順に確認し、次のタイルに進む。書き手も同じ規則でフラグと成分番号の食い違いに `RegionFlagsMismatch` を返す。

成功時の状態は `Success`。読み手は入力の `AssetBlob` を保持する。`FindTile` は層を省略すると地表を探す。層 0 は長さ `gridSize` の配列 `TileIndexByCoord` を引き、層 1 以上はタイル表を二分探索する。配列では地表のタイルがない座標を `0xFFFFFFFF` で表す。どの層でも、見つかったときだけ `outIndex` にタイル表全体での添字を返す。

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
  "statics": [
    { "path": "placement/rocks.colliders.json", "cell_bounds_xz": [0, 0, 64, 64],
      "scatter_sources": { "meadow": "scatter/meadow.nvsct" } },
    { "path": "placement/statics.json" }
  ],
  "bounds_xz": [0, 0, 64, 64]
}
```

`version`、`terrain`、`profile` は必須。`profile` は例の全項目を指定する。セル幅は有限の正数、タイルの一辺は 1..1024 セル。草の基準高が 0 以下の場合は草による追加コストが 0 になる。地形は NVTRN または地形 spec を指定でき、水深は地形の `WDP0` 層から読む。`grass` には NVGFLD または草の配置 JSON を指定できる。種別表に見つからない種には既定値を使い、該当する種名を標準エラーへ出す。種別表を省略すると全種に既定値を使う。

`profile` には例の必須項目に加えて、傾斜の絶対上限 `absolute_max_slope_deg` を度で指定できる。指定できるのは `max_walkable_slope_deg` 以上、90 以下の有限の数値。省略した場合と `max_walkable_slope_deg` と同じ値を指定した場合は、どの向きにも通常の上限が適用され、同じ NVNAV 0.0 ができる。通常の上限より大きい値を指定すると NVNAV 0.1 になる。通常の上限を超えて絶対上限以下の斜面には、進む向きによって通れることを示す `DirectionalSlope` の印が付く。

段差の上限 `cliff_step_height_m` は傾斜の上限とは別に効く。上下左右のいずれかのセルとの高低差がこの上限を超えると、`DirectionalSlope` の印があっても崖になり、どの向きにも通れない。格子の軸に沿って一様に傾く斜面では、隣のセルとの高低差は `cell_size_m × tan(傾斜)` になる。進む向きによって急斜面を通れるようにするには、この値が `cliff_step_height_m` を超えないようにする。例えばセル幅が 1 m で段差の上限が 1 m なら、45 度より急な斜面は崖になる。

`grass`、`statics`、`bounds_xz` は省略できる。範囲の指定があれば、地形との共通部分に面積を持つタイルを丸ごと焼く。省略時は地形全域を覆う。現在の cook は層 0 だけを Z、X の順に書く。格子は地形の原点を保つ。ナビを焼く座標は単精度なので、その精度で地形原点を保持できない場合はエラーを返す。

水深が正のセルだけを浅瀬・深水のしきい値と比較する。`WDP0` がない地形は水深 0 として扱うため、両方のしきい値が 0 でも乾いたセルに水のフラグは付かない。傾斜には、セル中心の高さの中心差分から求めた傾斜と、その地点の地表面の傾斜のうち大きい方を使う。

`statics` には、単独の参照（例 `{"path": "placement/statics.json"}`）か、上の例のように参照の配列を指定する。各参照の足跡は指定順に加わる。地形に重ねる足跡は、物理が登録するワールドの衝突形状（`BuildColliderWorldShape`）を XZ 平面に投影して覆う矩形である。

**G12 の配置ファイル**は物理に渡す detached の配置をそのまま使える。G12 の配置への参照には `cell_bounds_xz` が必須で、省略すると cook はエラーを返す。その配置を中身に持つセルの manifest の `bounds.min` と `bounds.max` から、水平の範囲を `[minX, minZ, maxX, maxZ]` の順に指定する。ナビの一覧への参照には指定できない。

`placement/rocks.colliders.json` の例では箱を置き、散布 `meadow` の種 `rock` には球を使う。散布の上書きでは、物理の `StaticColliderPayloadHandler` と同じく範囲に触れないチャンクを除き、X と Z の両方が半開区間 `[min, max)` に入る個体にだけ球またはカプセルを付ける。`colliders` に直接書いた形状はセルの範囲で絞らない。`scatter_sources` は参照ごとの対応表で、配置が使う散布名を NVSCT または散布 spec JSON の相対パスに結び付ける。この例の `scatter/meadow.nvsct` はナビ spec のディレクトリから読む。配置に散布がなければ対応表を省略できる。

```json
{
  "format": "norves.static-colliders.v1",
  "colliders": [
    { "shape": "box", "position": [5, 0, 3], "halfExtents": [1, 2, 1], "surface": "Rock" }
  ],
  "scatter": [
    { "name": "meadow", "species": "rock", "shape": "sphere", "radius": 1, "centerHeight": 0.5 }
  ]
}
```

**ナビの静的な物の一覧**は `version: 0` で指定する。`placement/statics.json` の例を以下に示す。Entity 付きのコライダーの形・寸法・局所姿勢はゲームコードが設定する。`ColliderComponent` のプロパティは `SurfaceName` だけで、形・寸法・局所姿勢はシーンに保存されない。cook はこの一覧の値を使い、Entity 付きも detached も物理と同じ `Physics::BuildColliderWorldShape` でワールドの衝突形状に変換してから足跡を作る。ゲームコードで形・寸法・局所姿勢を変えたら、この一覧も更新する。

作者は所有者の Entity の世界変換を `position`・`rotation`・`scale` に、ColliderComponent の局所姿勢を `local_position`・`local_rotation` に書く。局所位置と局所回転は省略でき、既定は原点と単位回転、局所拡大は常に 1。detached の位置・回転・拡大は `StaticColliderDesc::WorldTransform` に対応し、局所姿勢のキーは指定できない。回転は四元数 `[x,y,z,w]` で、世界回転の既定は `[0,0,0,1]`、拡大の既定は `[1,1,1]`。一覧内の `scatter[].path` はこの一覧からの相対パスで、NVSCT または散布 spec に記録された衝突形状を使う。

```json
{
  "version": 0,
  "colliders": [
    { "owner": "entity", "shape": "capsule", "position": [2, 1, 9], "scale": [1, 2, 1],
      "local_position": [0, 0.5, 0], "local_rotation": [0, 0, 0.7071068, 0.7071068],
      "radius": 0.5, "half_height": 1.5 },
    { "owner": "detached", "shape": "sphere", "position": [8, 1, 4], "radius": 1 }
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

`absolute_max_slope_deg` が `max_walkable_slope_deg` より大きいときだけ、`NAV_COOKED` の行末に ` directional_cells=<n>` が付く。値は `DirectionalSlope` の印が付いたセルの数で、該当するセルがなければ 0 になる。`blocked_cells` は傾斜の上限を個別に持たない通り手が通れないセルの数で、`DirectionalSlope` のセルも含む。
