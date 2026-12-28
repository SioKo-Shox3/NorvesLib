# NVMAT v0 ファーの材質形式

材質の作成からゲーム内での調整までの手順は「[ファー材質の使い方](#ファー材質の使い方)」を参照。

## 目的と範囲

NVMAT v0 は cook 済みのファーの材質を 1 件格納する。材質全体の値と領域ごとの値に加え、
参照するテクスチャの論理パスと `cooked_hash` を記録する。画像データは含めない。

型と定数は [CookedFurMaterialFormat.h](../../Library/Core/Public/Asset/CookedFurMaterialFormat.h)、
読み込みは [CookedFurMaterialLoader.cpp](../../Library/Core/Private/Asset/CookedFurMaterialLoader.cpp)、
書き出しは [CookedFurMaterialWriter.cpp](../../Library/Core/Private/Asset/CookedFurMaterialWriter.cpp) にある。
以下のオフセットは `NorvesLib::Core::Asset::CookedFurMaterialFormatV0` の定数に対応する。

## 識別

| 項目 | 値 |
| --- | --- |
| `Magic` | `{'N','V','M','A','T','v','0',0}`（末尾の NUL を含む 8 バイト） |
| パッケージの entry type | FourCC `Mat0` |
| manifest の種別 | `kind: material` |
| manifest の形式 | `format: nvmat.v0.fur` |
| manifest のバージョン | `cooked_version: 0` |

## ファイルの並び

整数と浮動小数点数はリトルエンディアンで格納する。`f32` は IEEE 754 binary32、
`u8`、`u16`、`u32`、`u64` はそれぞれ 8、16、32、64 ビットの符号なし整数を表す。
各節は次の順に隙間なく並ぶ。位置と長さの単位はバイトで、先頭の位置を 0 とする。

| 節 | ファイル先頭からの位置 | 長さ |
| --- | --- | --- |
| ヘッダ | 0 | 96 |
| 値の記録 | 96 | 160 |
| 領域の表 | 256 | `48 * RegionCount` |
| テクスチャの表 | `256 + 48 * RegionCount` | 192（32 × 6） |
| 文字列の表 | `448 + 48 * RegionCount` | `StringTableSize`。表の末尾がファイルの末尾 |

## ヘッダ（96 バイト）

| オフセット | 型 | 項目 | 値・意味 |
| ---: | --- | --- | --- |
| 0 | `u8[8]` | `Magic` | `NVMATv0` と NUL |
| 8 | `u32` | `HeaderSize` | 96 |
| 12 | `u16` | `VersionMajor` | 0 |
| 14 | `u16` | `VersionMinor` | 0 |
| 16 | `u32` | `EndianMarker` | `0x01020304` |
| 20 | `u32` | `MaterialClass` | 1（ファー） |
| 24 | `u64` | `FileSize` | ファイル全体の長さ |
| 32 | `u64` | `PayloadHash` | オフセット 96 からファイル末尾までの FNV-1a64 |
| 40 | `u32` | `ParamsOffset` | 96 |
| 44 | `u32` | `ParamsSize` | 160 |
| 48 | `u32` | `RegionTableOffset` | 256 |
| 52 | `u32` | `RegionCount` | 0〜8 |
| 56 | `u32` | `RegionRecordSize` | 48 |
| 60 | `u32` | `TextureTableOffset` | 領域の表の直後 |
| 64 | `u32` | `TextureCount` | 6 |
| 68 | `u32` | `TextureRecordSize` | 32 |
| 72 | `u32` | `StringTableOffset` | テクスチャの表の直後 |
| 76 | `u32` | `StringTableSize` | 論理パスの長さの合計 |
| 80 | `u64` | `Reserved0` | 0 |
| 88 | `u64` | `Reserved1` | 0 |

## 値の記録（160 バイト）

ここからのオフセットは各記録の先頭から数える。材質全体と領域の値は
[FurTypes.h](../../Library/Core/Public/Rendering/FurTypes.h) の `IsValidFurMaterialData` で検査する。

| オフセット | 型 | 項目 | 意味 |
| ---: | --- | --- | --- |
| 0 | `u32` | `LayerCount` | 殻数の上限 |
| 4 | `f32` | `MaxLengthMeters` | 毛の最大長（m） |
| 8 | `f32` | `LengthScale` | 長さの倍率 |
| 12 | `f32` | `StrandDensity` | UV 1 あたりのセル数 |
| 16 | `f32` | `ClumpSize` | 毛束の幅 |
| 20 | `f32` | `ClumpStrength` | 毛を束ねる強さ |
| 24 | `f32` | `RootRadius` | 根元の半径の割合 |
| 28 | `f32` | `TipRadius` | 毛先の半径の割合 |
| 32 | `f32` | `ThicknessExponent` | 根元から毛先への細りの指数 |
| 36 | `f32[3]` | `UndercoatColor` | 下毛の線形 RGB（36、40、44） |
| 48 | `f32` | `UndercoatAlbedoMix` | 下毛色とアルベドの混合量 |
| 52 | `f32` | `AoRoot` | 根元の遮蔽による明るさ |
| 56 | `f32` | `AoExponent` | 遮蔽の指数 |
| 60 | `f32` | `Tilt` | 毛の傾き |
| 64 | `u32` | `LodLevelCount` | 使用する距離段の数（0〜4） |
| 68 | `LodLevel[4]` | `LodLevels` | 距離段の開始位置は 68、76、84、92 |
| 100 | `f32` | `WetDarken` | 濡れたときの暗化量 |
| 104 | `f32` | `WetDesaturate` | 彩度の低下量 |
| 108 | `f32` | `WetRoughness` | 粗さの減少量 |
| 112 | `f32` | `WetGloss` | 鏡面反射の強まり |
| 116 | `f32` | `WetLengthCollapse` | 長さが縮む割合 |
| 120 | `f32` | `WetThicken` | 半径の増加分 |
| 124 | `f32` | `WetClump` | 束の強さに足す量 |
| 128 | `f32` | `WetSag` | 重力による垂れ |
| 132 | `f32` | `WindResponse` | 風の応答の係数（0〜1） |
| 136 | `u8[24]` | `Reserved` | すべて 0 |

### 距離段（1 段 8 バイト）

| オフセット | 型 | 項目 | 意味 |
| ---: | --- | --- | --- |
| 0 | `f32` | `StartDistanceMeters` | この段を適用し始める距離（m） |
| 4 | `u32` | `LayerCount` | この段の殻数 |

先頭から `LodLevelCount` 段を使う。残りの段は全バイトを 0 とし、読み込み後は `FurLodLevel` の既定値とする。

## 領域の表（1 件 48 バイト）

先頭から `RegionCount` 件だけを格納する。読み込み後の配列で使わない領域には `FurRegion` の既定値を使う。

| オフセット | 型 | 項目 | 意味 |
| ---: | --- | --- | --- |
| 0 | `f32` | `RootDarkness` | 根元の暗さ |
| 4 | `f32` | `TipBrightness` | 毛先の明るさ |
| 8 | `f32` | `LengthScale` | 長さの倍率 |
| 12 | `f32` | `ThicknessScale` | 太さの倍率 |
| 16 | `f32` | `WetSusceptibility` | 濡れに対する応答の倍率 |
| 20 | `f32` | `PrimaryShift` | 一つ目の鏡面ローブのずれ（rad） |
| 24 | `f32` | `SecondaryShift` | 二つ目の鏡面ローブのずれ（rad） |
| 28 | `f32` | `PrimaryExponent` | 一つ目の鏡面ローブの指数 |
| 32 | `f32` | `SecondaryExponent` | 二つ目の鏡面ローブの指数 |
| 36 | `u8[12]` | `Reserved` | すべて 0 |

## テクスチャの表（1 件 32 バイト）

参照の有無にかかわらず 6 件を格納する。スロットは 0 から順に `Albedo`、`Normal`、`Length`、
`Flow`、`DensityClump`、`Region` とする。

| オフセット | 型 | 項目 | 値・意味 |
| ---: | --- | --- | --- |
| 0 | `u32` | `Slot` | 表の添字と同じ番号 |
| 4 | `u32` | `Reserved0` | 0 |
| 8 | `u32` | `PathOffset` | 文字列の表の先頭からの位置 |
| 12 | `u32` | `PathLength` | 論理パスの長さ |
| 16 | `u64` | `CookedHash` | 参照先のテクスチャの `cooked_hash` |
| 24 | `u64` | `Reserved1` | 0 |

参照がなければ `PathOffset`、`PathLength`、`CookedHash` はすべて 0 とする。
参照があれば `PathLength` は正、`CookedHash` は 0 以外とする。

参照先のマップを焼き直して内容が変わっても、論理パスは同じことがある。
マップの `cooked_hash` を記録しておくと、同じパスでも材質を焼き直したときに材質の `cooked_hash` が変わる。
記録した値と参照先の現在の値を比べれば、材質に古い参照が残っているかどうかが分かる。

## 文字列の表

| 表の先頭からの位置 | 長さ | 内容 |
| --- | --- | --- |
| `PathOffset` | `PathLength` | 終端の NUL を含まない論理パス |

参照のあるスロットを番号順にたどり、パスを位置 0 から隙間なく詰める。同じパスでもスロットごとに格納する。
参照が 1 件もなければ表の長さは 0。各パスは印字可能な ASCII（`0x20`〜`0x7e`）だけで構成し、
[AssetPath::Normalize](../../Library/Core/Public/Asset/AssetPath.h) が返す論理パスと完全に一致しなければならない。
先頭の `Assets/` は含めない。

## 読み込みを拒否する条件

`ParseCookedFurMaterial` は最初に検出した不正を `CookedFurMaterialParseStatus` で返す。
ヘッダと各節の配置を検査し、ペイロードのハッシュを照合してから各記録を読む。

| 状態 | 条件 |
| --- | --- |
| `InvalidBlob` | 入力の `AssetBlob` が無効 |
| `TruncatedHeader` | 入力が 96 バイト未満 |
| `BadMagic` | マジックが一致しない |
| `UnsupportedVersion` | `VersionMajor` または `VersionMinor` が 0 以外 |
| `EndianMismatch` | バイト順の識別値が一致しない |
| `HeaderSizeMismatch` | ヘッダ長が 96 以外 |
| `UnsupportedMaterialClass` | 材質の種類が 1 以外 |
| `FileSizeMismatch` | ファイル長が入力の長さと異なる |
| `ReservedFieldNonZero` | ヘッダまたは記録の予約欄に 0 以外のバイトがある |
| `SectionOutOfRange` | 節の位置、長さ、記録の大きさ、件数のいずれかが規定に合わない |
| `PayloadHashMismatch` | 計算したハッシュが `PayloadHash` と異なる |
| `InvalidMaterialValues` | 材質の値が範囲外、または未使用の距離段に 0 以外のバイトがある |
| `InvalidTextureRecord` | スロットの順序が違う、参照なしの記録が不正、または参照先のハッシュが 0 |
| `PathOutOfRange` | パスの範囲が文字列の表からはみ出す |
| `InvalidStringTable` | 印字可能な ASCII 以外を含む、正規化済みの論理パスでない、または表に隙間、重なり、末尾の余りがある |

## 書き出しを拒否する条件

`WriteCookedFurMaterial` は同じ入力から同じバイト列を生成する。失敗時は出力配列を空にし、
`CookedFurMaterialWriteStatus` で理由を返す。

| 状態 | 条件 |
| --- | --- |
| `InvalidMaterialValues` | 材質の値が範囲外 |
| `InvalidTexturePath` | パスが不正、またはパスが空でハッシュだけがある |
| `MissingTextureHash` | パスがあり、参照先のハッシュが 0 |
| `TooLarge` | 文字列の表の長さが `u32` に収まらない、またはファイル長が出力配列の上限を超える |

## バージョンの扱い

[NVMESH v0](NVMESHv0.md#version--invalidation-policy) と同じく、互換性のない変更では既存の cook 済みデータを無効にする。
NVMAT v0 で記録の並びや意味を変えるときは、`VersionMinor` を上げ、manifest の `format` も新しいバージョンに更新する。
読み込み側は未対応のバージョンを `UnsupportedVersion` で拒否する。

## ファー材質の使い方

### `.furmat.json` を書く

UTF-8 で保存する。先頭に BOM があってもよい。必須のキーは `version`（整数の `1`）、
`textures` と `fur`（どちらもオブジェクト）の 3 つ。すべて既定値で始めるなら
`{"version": 1, "textures": {}, "fur": {}}` だけでよい。

次の例では長さ、流れ、領域をマップで指定し、8 m から殻の枚数を 8 枚に減らす。
領域 ID が 0 の部分では毛先を明るくする。

```json
{
  "version": 1,
  "textures": {
    "length": "Assets/Materials/Fur/phantom_length.png",
    "flow": "Assets/Materials/Fur/phantom_flow.png",
    "region": "Assets/Materials/Fur/phantom_region.png"
  },
  "fur": {
    "layerCount": 16,
    "lodLevels": [
      { "startDistanceMeters": 0, "layerCount": 16 },
      { "startDistanceMeters": 8, "layerCount": 8 }
    ]
  },
  "regions": [
    { "tipBrightness": 0.2 }
  ]
}
```

焼くときも実行時も [FurMaterialJson.cpp](../../Library/Core/Private/Asset/FurMaterialJson.cpp) で読む。
どの階層でも未知のキー、同じオブジェクト内の重複キー、型の違い、範囲外の値があると読み込みに失敗する。
値の範囲は [FurTypes.h](../../Library/Core/Public/Rendering/FurTypes.h) の `IsValidFurMaterialData` で確認できる。

#### 材質全体の値と距離段

`fur` の各キーは省略できる。数値の意味は「[値の記録](#値の記録160-バイト)」の同名の項目に対応する。

| `fur` のキー | 省略時の値 |
| --- | --- |
| `layerCount` | `16`（整数） |
| `maxLengthMeters` | `0.02` |
| `lengthScale` | `1` |
| `strandDensity` | `1024` |
| `clumpSize` | `0.01` |
| `clumpStrength` | `0` |
| `rootRadius` | `0.5` |
| `tipRadius` | `0.1` |
| `thicknessExponent` | `1` |
| `undercoatColor` | `[0.05, 0.04, 0.03]`（線形 RGB の 3 要素） |
| `undercoatAlbedoMix`、`aoRoot` | 各 `0.5` |
| `aoExponent` | `1` |
| `tilt` | `0.3` |
| `windResponse` | `0`（風で動かない） |
| `lodLevels` | `[]`（既定の距離段を使い、殻数を `fur.layerCount` 以下に抑える） |
| `wetDarken`、`wetDesaturate`、`wetRoughness`、`wetGloss` | 各 `0` |
| `wetLengthCollapse`、`wetThicken`、`wetClump`、`wetSag` | 各 `0` |

`lodLevels` には最大 4 段を指定できる。各段の `startDistanceMeters` は開始距離（m）で、省略すると `0` になる。
距離は 0 以上とし、次の段では前の段より大きくする。各段の `layerCount` は必須で、
1 以上の整数を指定する。材質全体の上限と前の段の枚数を超えてはならない。

#### 領域ごとの値

`regions` は領域 ID を添字とする配列で、先頭が ID 0、最大 8 件。省略時は `[]` と同じで、
描画には既定の領域を 1 件使う。各要素はオブジェクトで、どのキーも省略できる。

| `regions` の各要素のキー | 省略時の値 |
| --- | --- |
| `rootDarkness`、`tipBrightness` | 各 `0` |
| `lengthScale`、`thicknessScale`、`wetSusceptibility` | 各 `1` |
| `primaryShift` | `-0.1` |
| `secondaryShift` | `0.1` |
| `primaryExponent` | `80` |
| `secondaryExponent` | `20` |

#### テクスチャのパスと形式

`textures` の各キーには資産ルートからの論理パスを文字列で書く。省略または `null` なら参照なし。
空文字列は使えない。読み込み時に先頭の `Assets/` を除いて正規化し、保存時に `Assets/` を付ける。
正規化後のパスには印字可能な ASCII だけを使う。`cooked_hash` は焼くときに決まるので JSON には書かない。

| `textures` のキー | 用途 | 焼くときの `format` |
| --- | --- | --- |
| `albedo` | 地色 | sRGB の NVTEX（例 `nvtex.v0.rgba8.srgb`） |
| `normal` | 法線 | `nvtex.v0.rgba8.linear` または `nvtex.v0.2.bc5.linear` |
| `length` | 長さ | `nvtex.v0.r8.linear` |
| `flow` | 流れ | `nvtex.v0.rg8.linear` |
| `densityClump` | 密度と束 | `nvtex.v0.rg8.linear` |
| `region` | 領域 ID | `nvtex.v0.r8.linear` |

手描きのマップも PNG をそのまま asset-set の `source_path` に指定し、上表の形式で登録すればよい。
長さと領域はグレー、流れと密度・束は RGB の R、G を使い、B は 0 にする。
各チャンネルの値と UV の向きは [毛のマップの規約](FurMaps.md) に従う。

### AssetCook で焼く

以下のコマンドはリポジトリのルートから PowerShell で実行する。
どちらの方法でも [FurMaterialCooker.cpp](../../Tools/AssetCook/FurMaterialCooker.cpp) が
指定の `format` と NVTEX のバージョン、画素形式、色空間を照合する。
形式が一致しない場合や、`albedo` 以外に sRGB を使った場合は材質を焼けない。

#### マップと材質をまとめて焼く

[FurMaterials.json](../../Assets/AssetSets/FurMaterials.json) にはマップ 4 枚と
[材質 1 件](../../Assets/Materials/Fur/phantom.furmat.json) が登録されている。
初回はまだ存在しないフォルダーを `--runtime-root` に指定する。更新時も同じコマンドを使う。

```powershell
& ./build/Tools/AssetCook/Debug/AssetCook.exe --asset-set Assets/AssetSets/FurMaterials.json --runtime-root build/FurRuntime
```

材質が参照できるのは、同じ asset-set の定義ファイルにある `kind: texture` の行だけ。
`logical_path` は材質の参照先に、`variant` は材質のものに合わせる。この例では `default_variant` が `default` になる。

元画像の内容とテクスチャを焼く処理のバージョン（`CookerRevisions::Texture`）も材質の更新判定に使う。
元画像を変更して同じコマンドを実行すると、参照する材質も焼き直される。
元画像だけを変更しても、焼いた NVTEX のバイト列が同じなら材質の `cooked_hash` は変わらない。

#### 材質だけを焼く

テクスチャを先に焼き、その目録を `--reference-manifest` に指定する。
この例では上のコマンドで作った目録を参照し、材質のパッケージと目録を別の場所に書き出す。

```powershell
& ./build/Tools/AssetCook/Debug/AssetCook.exe `
  --input Assets/Materials/Fur/phantom.furmat.json `
  --out build/phantom.nvpkg --manifest build/phantom.manifest.json `
  --logical Assets/Materials/Fur/phantom.furmat.json --kind material `
  --entry Assets/Materials/Fur/phantom.nvmat --entry-type Mat0 `
  --format nvmat.v0.fur --variant default `
  --reference-manifest build/FurRuntime/manifest.json
```

`--reference-manifest` は複数回指定できる。省略すると、`--manifest` の出力先に既存の目録があればそこから探す。
AssetCook は参照先の論理パスと材質の `variant` に一致する `kind: texture` の行を探し、
パッケージ内のデータと目録の `cooked_hash` を照合する。
参照先が見つからなければ焼き込みは失敗する。参照用の目録からテクスチャの行が出力先の目録にコピーされることはない。

`--out` に入力の JSON、出力先の目録（`--manifest`）、参照用の目録（`--reference-manifest`）、
またはこれらの目録にあるほかの資産のパッケージを指定すると、AssetCook は何も書き込まずに失敗する。
出力先の目録にある同じ材質（論理パスと `variant` が同じ）は、同じ `--out` に焼き直せる。

### 実行時にスキンへ割り当てる

[`NorvesLib::Core::Rendering::FurMaterialAsset`](../../Library/Core/Public/Rendering/FurMaterialAsset.h) はゲームスレッドで使う。
`Load` には `RenderResources`、資産システム（`TSharedPtr<const Asset::AssetSystem>`）、
材質の論理パスを渡す。`true` は読み込みを受け付けたことを表す。

次の例では `FurMaterialAsset fur;` をメンバーとして保持し、`SkinnedMeshComponent` の `skin` に割り当てる。
テクスチャは非同期で読み込む。すぐに完了する場合もあるので、`Load` の直後に状態を調べ、
`Loading` の間は次の更新でも同じ処理を行う。

```cpp
using namespace NorvesLib::Core::Rendering;

bool assigned = false;
if (fur.GetState() == FurMaterialAssetState::Empty)
{
    fur.Load(resources, assets, "Assets/Materials/Fur/phantom.furmat.json");
}
if (fur.GetState() == FurMaterialAssetState::Ready)
{
    const auto handle = fur.GetMaterial();
    assigned = skin.SetMaterial(slot, handle);
}
```

`Ready` になるまで `GetMaterial()` は無効なハンドルを返す。`Failed` の理由は `GetError()` で読める。
`SkinnedMeshComponent::SetMaterial(slot, handle)` は指定したスロットに割り当てられたときに `true` を返す。
使い終えたら、`RenderResources` を破棄する前に `fur.Reset()` で材質を解放する。
CPU に写せる領域マップのテクスチャは材質（`FurMaterialAsset`）ごとに持つ。CPU で扱えない形式の領域マップとほかのマップのテクスチャはキャッシュが持ち、複数の材質で共有する。使う側はどちらも個別に解放しない。

実行時は目録の `default` の材質を優先する。元の JSON（loose）を読めるのは開発ビルド（Debug、RelWithDebInfo）だけ。
目録に材質がなければ元の JSON を読む。登録済みのパッケージから材質を取得できないときは警告を出して元の JSON を読む。
取得後に NVMAT 自体の解析に失敗すると `Failed` になる。Release では焼いた材質が必要になる。

ログが有効なビルドでは、NVMAT に記録したテクスチャの `cooked_hash` が現在の目録と異なるか、
参照先の行がないときに警告を出す。読み込みは続くので、材質を焼き直して目録とそろえる。

JSON で指定したマップを 1 枚でも読み込めないと、材質の読み込みは `Failed` になる。
`albedo` 以外のマップで、目録の `format` か読み込んだテクスチャの形式が sRGB なら、材質の読み込みは同じく `Failed` になる。
この場合はマップを線形の形式で焼き直す必要がある。
どちらの場合も初回は材質を作らず、同じ `RenderResources` での再読み込みでは前の材質をそのまま残す。
目録にない元の PNG は `albedo` 以外の枠では線形として扱うので、そのまま使える。
JSON で省略したマップの枠は無効のままになる。

### 画面で調整して保存する

ImGui を有効にした開発ビルドで `Game.exe --scene=rendering3dtest --imgui` を実行すると「ファー材質の編集」が開く。
編集画面が開くのは `--imgui` を付けたときだけで、`--animation-debug` だけでは開かない。

1. 「論理パス」に `Assets/Materials/Fur/phantom.furmat.json` などを入れ、「読み込む」を押す。
   目録がなくても既定の資産フォルダーから元の JSON を読める。読み込んだ材質は「選択中の材質」で切り替えられる。
2. 「読み込み完了」と表示されたら「スキン」と「スロット」を選び、「割り当てる」を押す。
   「元に戻す」でそのスロットの割り当てを戻せる。
3. 「形と色」「濡れたときの変化」「領域ごとの値」「距離ごとの殻の枚数」を調整する。
   有効な変更はすぐに反映され、材質の更新番号（`Revision`）が増える。不正な値は反映されない。
4. 「濡れ度（試験用）」で 0〜1 の濡れ具合を試す。
   選んだインスタンスの `P0` に、`SetShadingParams(0, wetness)` で濡れ度を書き込む。
   「材質の値に戻す」で上書きを解除できる。濡れ度は JSON に保存されない。
5. 「保存」を押すと保存先または失敗の理由が表示される。
   Release では「保存」ボタンは表示されない。

シーンを離れて編集画面を閉じると、一時的な割り当てと濡れ度は元に戻る。

`SaveJson` で保存できるのは開発ビルドで材質が `Ready` のときだけ。
元ファイル用の資産ルート（`GetLooseAssetRoot()`）の下に、元の論理パスで `.furmat.json` を書き出す。
ルートの指定がなければ実行時の資産ルートを使う。目録に焼いた材質がある場合は、
焼き直すまでは再読み込み時に保存前の値が使われる。
