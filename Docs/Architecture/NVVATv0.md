# NVVAT v0 形が変わるメッシュの列

`nvvat.v0` は、フレームごとに頂点数や三角形のつながりが変わるメッシュを時刻順に記録する。
各フレームに頂点と三角形をすべて収めるため、ヘッダとフレーム表を読めば、途中のどのフレームからでも再生できる。

名前空間は `NorvesLib::Core::Asset`。形式の定数は `CookedMeshSequenceFormatV0` にある。

| 用途 | 定義と実装 |
|---|---|
| ファイルの配置、型、量子化と復元、検査関数の宣言 | [CookedMeshSequenceFormat.h](../../Library/Core/Public/Asset/CookedMeshSequenceFormat.h) |
| ヘッダ、表、本体の検査と読み込み | [CookedMeshSequenceLoader.cpp](../../Library/Core/Private/Asset/CookedMeshSequenceLoader.cpp) |
| メッシュの列からバイト列を作る | [CookedMeshSequenceWriter.h](../../Library/Core/Public/Asset/CookedMeshSequenceWriter.h) ・ [実装](../../Library/Core/Private/Asset/CookedMeshSequenceWriter.cpp) |
| パッケージから指定したフレームを読む | [CookedMeshSequenceReader.h](../../Library/Core/Public/Asset/CookedMeshSequenceReader.h) ・ [実装](../../Library/Core/Private/Asset/CookedMeshSequenceReader.cpp) |

## ファイルの並び

数値はすべてリトルエンディアン。`uint` は符号なし整数、`int` は符号付き整数で、末尾の数字はビット数を表す。
`float32` は IEEE 754 の単精度浮動小数点数。位置と長さの単位はバイトで、位置と番号は 0 から数える。
ファイル内の位置はパッケージから展開した NVVAT の先頭を基準にする。

```text
ヘッダ → フレーム表 → フレーム 0 の本体 → 0 埋め → フレーム 1 の本体 → 0 埋め → …
```

`align16(x)` は x 以上で最小の 16 の倍数（`FrameAlignment = 16`）。
フレーム表はヘッダの直後に置き、本体は表の順に並べる。位置は次の式で一意に決まる。

```text
PayloadOffset = align16(128 + 80 * FrameCount)
Offset[0]     = PayloadOffset
Offset[i + 1] = align16(Offset[i] + Size[i])
FileSize      = align16(Offset[FrameCount - 1] + Size[FrameCount - 1])
PayloadSize   = FileSize - PayloadOffset
```

ヘッダと表の各行はどちらも 16 の倍数なので、表と最初の本体の間に隙間はない。
各本体の直後から切り上げた位置の手前までを、ファイル末尾も含めてすべて 0 で埋める。

### ヘッダ（128 バイト）

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | `uint8[8]` | `Magic` | `NVVATv0` の 7 文字と終端の 0 |
| 8 | `uint32` | `HeaderSize` | 128 |
| 12 | `uint32` | `Version` | 0 |
| 16 | `uint32` | `EndianMarker` | `0x01020304` |
| 20 | `uint32` | `Flags` | ビット 0 が 1 なら速度あり。残りは 0 |
| 24 | `uint64` | `FileSize` | 末尾の隙間を含むファイル全体の長さ |
| 32 | `uint64` | `IndexHash` | ヘッダとフレーム表の FNV-1a64 |
| 40 | `uint64` | `FrameTableOffset` | 128 |
| 48 | `uint64` | `PayloadOffset` | 最初の本体の位置 |
| 56 | `uint64` | `PayloadSize` | 最初の本体からファイル末尾までの長さ |
| 64 | `uint32` | `FrameCount` | 空のフレームを含むフレーム数 |
| 68 | `uint32` | `FrameRecordSize` | 80 |
| 72 | `uint32` | `FpsNumerator` | 1 秒あたりのフレーム数の分子 |
| 76 | `uint32` | `FpsDenominator` | 同じ分数の分母 |
| 80 | `uint32` | `Material` | 列全体の材質 |
| 84 | `uint32` | `MaxVertexCount` | 全フレーム中の最大頂点数 |
| 88 | `uint32` | `MaxTriangleCount` | 全フレーム中の最大三角形数 |
| 92 | `uint32` | `Reserved0` | 0 |
| 96 | `float32[3]` | `BoundsMin` | 空でない全フレームの位置の最小値（軸ごと） |
| 108 | `float32[3]` | `BoundsMax` | 空でない全フレームの位置の最大値（軸ごと） |
| 120 | `uint64` | `Reserved1` | 0 |

### フレーム表（1 件 80 バイト）

フレーム i の行は `128 + 80 * i` から始まる。下表の位置はその行の先頭から数える。
位置と速度の範囲は、量子化する前の頂点から軸ごとに求める。3 成分の並びは X、Y、Z の順。

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | `uint64` | `Offset` | ファイル先頭から本体までの位置 |
| 8 | `uint64` | `Size` | 本体の長さ。直後の隙間を除く |
| 16 | `uint64` | `Hash` | この本体の FNV-1a64 |
| 24 | `uint32` | `VertexCount` | 頂点数 |
| 28 | `uint32` | `TriangleCount` | 三角形数 |
| 32 | `float32[3]` | `BoundsMin` | 位置の最小値 [m] |
| 44 | `float32[3]` | `BoundsMax` | 位置の最大値 [m] |
| 56 | `float32[3]` | `VelocityMin` | 速度の最小値 [m/s] |
| 68 | `float32[3]` | `VelocityMax` | 速度の最大値 [m/s] |

空のフレームは `VertexCount`、`TriangleCount`、`Size` と位置・速度の範囲の全成分を 0 にする。
表には 1 件を記録し、本体には何も書かない。次のフレームがあれば `Offset` は同じになる。
空のフレームも 1 フレーム分の時間を占め、その間は何も描かない。全フレームが空の列は作れない。

### 1 フレームの本体

| 本体先頭からの位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | 16 バイト × `VertexCount` | `Vertices` | 頂点を番号順に並べる |
| `16 * VertexCount` | `uint32[3]` × `TriangleCount` | `Indices` | 3 個ずつで 1 三角形。各番号はこのフレームの `VertexCount` 未満 |

頂点列と頂点番号列の間に隙間はない。頂点は 1 個 16 バイト（`VertexStride`）、三角形は 1 枚 12 バイト（`TriangleStride`）。
本体の長さは `Size = 16 * VertexCount + 12 * TriangleCount`。
頂点 25,000 個、三角形 50,000 枚なら `400,000 + 600,000 = 1,000,000` バイト（約 1 MB）になる。
ファイル全体の長さはヘッダ 128 バイトに各フレームの `80 + align16(Size)` バイトを加えた値になる。

### 頂点（1 個 16 バイト）

位置は各頂点の先頭から数える。速度の有無によらず長さと配置は同じ。

| 位置 | 型 | 名前 | 内容 |
|---:|---|---|---|
| 0 | `uint16[3]` | `Position` | 位置の量子化値 |
| 6 | `uint16[3]` | `Velocity` | 速度の量子化値。速度なしなら全成分 0 |
| 12 | `int16[2]` | `Normal` | 八面体を使って 2 成分に変換した法線。各成分は −32767〜32767 |

### ハッシュの計算範囲

どちらも [AssetPackageFormat.h](../../Library/Core/Public/Asset/AssetPackageFormat.h) の FNV-1a64 を使う。
初期値は `14695981039346656037`。先頭から 1 バイトずつ排他的論理和を取り、その都度 `1099511628211` を掛けて下位 64 ビットを残す。

- `Hash` は各フレームの `[Offset, Offset + Size)` を対象にする。空のときは初期値（`AssetPackageFormatV1::ZeroSizePayloadHash`）になる。
- `IndexHash` は各行の `Hash` を書いた後で、`[0, PayloadOffset)` を対象に計算する。`IndexHash` 自身の位置 32〜39 も 0 を 8 個入力して計算する。`ComputeCookedMeshSequenceIndexHash` にはこの範囲だけを渡す。

本体直後の隙間はどちらのハッシュにも含まれない。

## 座標と三角形の表裏

位置、速度、法線は物体座標系で表し、上は +Y とする。位置の単位はメートル、速度の単位はメートル毎秒。速度の各成分の符号が移動の向きを表す。
三角形は時計回りが表（`RHI::FrontFace::Clockwise`）。頂点番号の順に位置を p0、p1、p2 とすると、外向きは `cross(p2 - p0, p1 - p0)` になる。
glTF と [Math/IsoSurface.h](../../Library/Core/Public/Math/IsoSurface.h) の出力は逆向きなので、各三角形の 2 番目と 3 番目の番号を入れ替えてから `AddFrame` に渡す。

## 量子化とシェーダーでの復元

### 位置と速度

各フレームの各軸を別々に変換する。位置では `BoundsMin` と `BoundsMax`、速度では `VelocityMin` と `VelocityMax` をそれぞれ lo、hi とする。
幅が 0 なら量子化値 q は必ず 0 で、復元値は lo。幅が正なら次の式を使う。`round` は最も近い整数に丸め、ちょうど中間なら 0 から遠い方を選ぶ。

```text
width = hi - lo
q     = round(clamp((value - lo) / width, 0, 1) * 65535)
value = (q == 65535) ? hi : clamp(lo + width * q / 65535.0, lo, hi)
```

シェーダーにはフレーム表の範囲を渡し、上の復元式を使う。上端を直接返すと、両端の桁が大きく違っても上端の値を保てる。
ヘッダの `QuantizeCookedMeshSequenceValue` と `DequantizeCookedMeshSequenceValue` は途中の計算に `double` を使い、復元時は `float` に丸めてから範囲内に収める。
この関数で範囲内の値を往復したとき、1 軸の誤差は幅 / 131070 に `float` の丸め誤差を加えた値以内。
幅 10 m なら量子化による誤差は最大約 0.08 mm になる。

### 法線

`EncodeCookedMeshSequenceNormal` は有限で長さが 0 より大きい法線を八面体の表面に写し、z < 0 の部分を正方形の四隅へ折り返す。
折り返しの両成分は変換前の同じ x、y から求める。0 の符号は正として扱う。

```text
s(a)       = (a < 0) ? -1 : 1
fold(x, y) = ((1 - abs(y)) * s(x), (1 - abs(x)) * s(y))

(x, y) = (nx, ny) / (abs(nx) + abs(ny) + abs(nz))
if nz < 0 then (x, y) = fold(x, y)
Normal = (round(x * 32767), round(y * 32767))
```

`DecodeCookedMeshSequenceNormal` とシェーダーでは次の式で復元する。折り返す前に求めた z をそのまま使い、最後に長さを 1 にする。

```text
(x, y) = Normal / 32767.0
z = 1 - abs(x) - abs(y)
if z < 0 then (x, y) = fold(x, y)
n = normalize((x, y, z))
```

ヘッダの関数で法線を符号化して復元したとき、2,065,706 個の入力で測った元の向きとの角度差は最大約 0.0037 度だった。すべての向きについての上限は保証しない。

## 再生時刻と描画範囲

フレームレートは正の既約分数 `FpsNumerator / FpsDenominator` で記録する。
`CookedMeshSequenceInfo::GetFrameSeconds()` は 1 フレームの秒数 Δ、`GetDurationSeconds()` は最後のフレームの表示時間も含む長さを返す。

```text
Δ = FpsDenominator / FpsNumerator
t[i] = i * Δ
duration = FrameCount * Δ
```

割り算は実数で行う。再生時刻 t が `0 <= t < duration` のとき、`i = floor(t / Δ)` のフレームを使う。
頂点数が違うフレームどうしは頂点を対応付けて補間できない。数が同じでも番号の対応は保証されない。
次のフレームの時刻に達したら、頂点と三角形を一緒に切り替える。

`Flags` のビット 0（`FlagHasVelocity = 1`）が立っていれば `bHasVelocity` は真になる。
速度があるときはフレーム開始からの経過秒数 `dt = t - t[i]` を使い、復元した頂点ごとに `Position + Velocity * dt` で描画位置を求める。
速度なしの列では全フレームの速度の範囲と各頂点の速度をすべて 0 にして、次のフレームまで位置を保つ。

フレーム表の位置の範囲はフレーム開始時のもの。移動中の頂点を描画対象から外さないよう、空でない各フレームについて、1 フレーム分の移動を含む範囲を軸ごとに求める。

```text
drawMin = BoundsMin + min(0, VelocityMin) * Δ
drawMax = BoundsMax + max(0, VelocityMax) * Δ
```

列全体で描画の要否を判定する場合は、空でない全フレームの `drawMin` の最小値と `drawMax` の最大値を軸ごとに使う。ヘッダに記録する範囲には移動分を加えない。

### 材質

| 値 | `CookedMeshSequenceMaterial` | 描き方 |
|---:|---|---|
| 0 | `Opaque` | 不透明 |
| 1 | `Translucent` | 半透明 |
| 2 | `Refraction` | 水面と同じ屈折 |

## 上限

件数の上限は壊れた表を読んで過大なメモリを確保するのを防ぐための仮の値。
位置と速度は各軸の両端が有限で、最小値が最大値以下でなければならない。

| 定数 | 対象 | 上限 |
|---|---|---:|
| `MaxFrameCount` | フレーム数（1 以上） | 65,536 |
| `MaxFrameVertexCount` | 1 フレームの頂点数（空でなければ 3 以上） | 16,777,216 |
| `MaxFrameTriangleCount` | 1 フレームの三角形数（空でなければ 1 以上） | 16,777,216 |
| `MaxAbsolutePosition` | 位置の各成分の絶対値 | 1,000,000 m |
| `MaxAbsoluteVelocity` | 速度の各成分の絶対値 | 1,000,000 m/s |

## 読み込みの検査順

最初に該当した理由を `CookedMeshSequenceParseStatus` で返す。ファイル全体を渡す `ParseCookedMeshSequence` の順序は次のとおり。

1. 入力の有無とヘッダの長さを調べる。続いて識別子、版、バイト順、ヘッダ長の欄、表の 1 件の長さ、予約欄、フラグ、フレーム数、フレームレート、材質、表と本体の配置を調べる。
2. ファイルの実際の長さ、表が入力に収まるか、`IndexHash`、全体の位置の範囲を順に調べる。
3. 表を先頭から 1 件ずつ読み、頂点数と三角形数、位置の範囲、速度の範囲、本体の位置と長さを調べる。最後の本体の終端を切り上げて `FileSize` と照合し、空でないフレームが 1 件以上あるかを確認する。次に件数の最大値、全体の位置の範囲をヘッダと照合する。
4. 各フレームを番号順に調べる。まず本体の直後の隙間を調べ、次に同じフレームの本体を検査する。`AssetBlob::IsPackageVerified()` が真なら本体のハッシュの照合だけを省く。

成功時は `Data.Source` が元のバイト列を保持する。`Data.GetFrameBytes(i)` で本体を借りられる。範囲外と空のフレームではどちらも空を返す。

### 一部だけを読む関数

- `TryGetCookedMeshSequenceIndexSize` は先頭 128 バイトで手順 1 までを行い、成功したときだけ `outSize` に `PayloadOffset` を返す。
- `ParseCookedMeshSequenceIndex` は `[0, PayloadOffset)` で手順 1〜3 を行う。実際の長さとの照合は省くので、呼び出し側で `Info.FileSize` を照合する。
- `ValidateCookedMeshSequenceFrame` と `DecodeCookedMeshSequenceFrame` は 1 件の本体を検査する。まずフレーム番号、バイト数、ハッシュ（`bVerifyHash` が真のとき）、件数、位置の範囲、速度の範囲を調べる。次に頂点ごとに X、Y、Z の順で位置と速度の量子化値を調べ、その頂点の法線を調べる。最後に三角形の頂点番号を先頭から調べる。後者は復元も行い、失敗時は出力の両配列を空にする。

### 読み込みの結果

「番号」は表またはファイル全体を検査した結果の `Frame` 欄を指す。なしの場合は `CookedMeshSequenceNoFrame`（`UINT32_MAX`）。
1 件だけ検査する関数は状態だけを返すので、呼び出し側で指定した番号を使う。

| `CookedMeshSequenceParseStatus` | 条件 | 番号 |
|---|---|---|
| `Success` | 指定した範囲の検査に成功 | なし |
| `InvalidBlob` | 入力の先頭が null または空 | なし |
| `TruncatedHeader` | 入力が 128 バイト未満 | なし |
| `BadMagic` | 識別子の 8 バイトが一致しない | なし |
| `UnsupportedVersion` | 版が 0 以外 | なし |
| `EndianMismatch` | バイト順の識別値が違う | なし |
| `HeaderSizeMismatch` | ヘッダ長の欄が 128 以外 | なし |
| `RecordSizeMismatch` | 表の 1 件の長さが 80 以外 | なし |
| `ReservedFieldNonZero` | 予約欄のどちらかが 0 以外 | なし |
| `UnknownFlags` | ビット 0 以外が立っている | なし |
| `FrameCountOutOfRange` | フレーム数が 0 または上限超過 | なし |
| `InvalidFrameRate` | 分子か分母が 0、または約分できる | なし |
| `UnknownMaterial` | 材質の値が 0〜2 以外 | なし |
| `SectionOutOfRange` | 表や本体の開始位置が規定と違う、`PayloadOffset > FileSize`、`PayloadSize` が計算と違う、または入力に表全体が収まらない | なし |
| `FileSizeMismatch` | `FileSize` が実際の長さと違う | なし |
| `IndexHashMismatch` | ヘッダと表のハッシュが一致しない | なし |
| `InvalidFrameCounts` | 頂点数か三角形数が上限超過、片方だけ 0、または頂点数が 1 か 2 | あり |
| `InvalidBounds` | 位置の範囲が非有限、上限超過、最小と最大が逆、または空のフレームで 0 以外 | 全体はなし、各行はあり |
| `InvalidVelocityRange` | 速度の範囲が非有限、上限超過、最小と最大が逆、または空のフレームか速度なしの列で 0 以外 | あり |
| `FrameRangeMismatch` | 本体の位置か長さが規定と違う、ファイルに収まらない、または最後の切り上げ後の終端が `FileSize` と違う | あり。終端の不一致は最終番号 |
| `EmptySequence` | 全フレームが空 | なし |
| `SummaryMismatch` | 頂点数・三角形数の最大値か全体の位置の範囲が表から求めた値と違う | なし |
| `PaddingNonZero` | 本体直後の隙間に 0 以外のバイトがある | あり。隙間の直前の番号 |
| `FrameIndexOutOfRange` | 指定番号が表の件数以上 | なし。単体のみ |
| `FrameSizeMismatch` | `Size` が渡した長さか件数から求めた長さと違う、または空でない本体の先頭が null | 単体ではなし。全体で本体検査が返せばあり |
| `FrameHashMismatch` | 本体のハッシュが一致しない | あり |
| `InvalidQuantizedValue` | 幅 0 の軸に 0 以外の量子化値がある。速度なしの列の速度も含む | あり |
| `InvalidNormal` | 法線の符号化値に −32768 がある | あり |
| `IndexOutOfRange` | 三角形の頂点番号が `VertexCount` 以上 | あり |

## 書き出しの検査順と結果

`CookedMeshSequenceWriter` は作成時にフレームレート、材質の順で調べ、正しい設定なら分数を約分する。
設定の誤りは `AddFrame` と `Finish` の両方で最初に返す。

`AddFrame` はフレーム数を確認し、両方の入力が空なら空のフレームを追加する。
それ以外は頂点数、頂点番号の個数を確認し、頂点ごとに各軸の位置、速度、速度の有無の順で調べる。
全頂点の範囲が決まったら、各頂点の法線を符号化して位置と速度を量子化し、最後に三角形の頂点番号を調べる。
入力を借りるのは呼び出し中だけで、失敗しても追加済みのフレームは変わらない。

`Finish` は出力を空にしてから、設定、空でないフレームの有無、出力可能な長さの順に調べる。
成功すると `outBytes` にファイル全体のバイト列が入る。同じ列を繰り返し書き出せる。書き出した後もフレームを追加できる。

| `CookedMeshSequenceWriteStatus` | 条件 |
|---|---|
| `Success` | 追加または書き出しに成功 |
| `InvalidFrameRate` | 分子か分母が 0 |
| `UnknownMaterial` | 材質が定義した 3 種類のどれにも当たらない |
| `TooManyFrames` | 追加するとフレーム数の上限を超える、または `Finish` で `FileSize > outBytes.max_size()` |
| `InvalidVertexCount` | 両方の入力が空の場合を除き、頂点数が 3 未満か上限超過、または頂点列の先頭が null |
| `InvalidIndexCount` | 頂点番号列が空、個数が 3 の倍数でない、三角形数が上限超過、または番号列の先頭が null |
| `InvalidPosition` | 位置の成分が有限でないか絶対値が上限を超える |
| `InvalidVelocity` | 速度の成分が有限でないか絶対値が上限を超える |
| `UnexpectedVelocity` | 速度なしの設定で 0 以外の速度を渡した |
| `InvalidNormal` | 法線が有限でないか長さが 0 |
| `IndexOutOfRange` | 頂点番号が頂点数以上 |
| `EmptySequence` | `Finish` 時に 1 件もないか全件が空 |

`AddFrame` の結果の `Element` は位置・速度・法線の誤りなら頂点番号、`IndexOutOfRange` なら `indices` 内の位置を 0 から数えた値。
それ以外は `CookedMeshSequenceNoElement`（`UINT32_MAX`）。`Finish` は状態だけを返す。

## 資産種別とパッケージ

NVVAT 全体をパッケージの 1 エントリに収める。資産の一覧（マニフェスト）では `kind = world`、`format = nvvat.v0`、`entry_type = Vat0`、`cooked_version = 0` とする。
`Vat0` はパッケージでエントリの種類を表す 4 文字の識別子（FourCC）。論理パスの拡張子は `.nvvat` を勧める。
一覧には同じ `logical_path`、`kind`、`variant` の組を 1 件しか登録できない。`variant` の既定値は `default`。

### World を使う理由

[AssetManifest.h](../../Library/Core/Public/Asset/AssetManifest.h) の種別と [AssetManifest.cpp](../../Library/Core/Private/Asset/AssetManifest.cpp) が受け付ける名前は次のとおり。

| 値 | `AssetKind` | `kind` |
|---:|---|---|
| 0 | `Unknown` | 未知の種別。登録不可 |
| 1 | `Texture` | `texture` |
| 2 | `Model` | `model` |
| 3 | `Raw` | `raw` |
| 4 | `Audio` | `audio` |
| 5 | `Skeleton` | `skeleton` |
| 6 | `Animation` | `animation` |
| 7 | `World` | `world` |
| 8 | `Material` | `material` |
| 9 | `Collision` | `collision` |
| 10 | `Video` | `video` |
| 11 | 空き | 別の種別用に確保 |
| 12 | 空き | 別の種別用に確保 |
| 13 | `Environment` | `environment` |

`AssetKind::World` は複数の形式で共用している。開く側は必ず `format`、`entry_type`、`cooked_version` を照合する。

| 内容 | `format` | `entry_type` |
|---|---|---|
| [地形](../../Library/Core/Public/Asset/CookedTerrainFormat.h) | `nvtrn.v0.height16` | `Trn0` |
| [草の場](../../Library/Core/Public/Asset/CookedGrassFieldFormat.h) | `nvgfld.v0` | `Gfd0` |
| [散布](../../Library/Core/Public/Asset/CookedScatterFormat.h) | `nvsct.v0.inst16` | `Sct0` |
| [ナビゲーション格子](../../Library/Core/Public/Asset/CookedNavFormat.h) | `nvnav.v0` | `Nav0` |
| メッシュの列 | `nvvat.v0` | `Vat0` |

[`TAssetRef<AssetKind::World>`](../../Library/Core/Public/Asset/AssetRef.h) の参照はすでに[シーンに保存できる](../../Library/Core/Private/Scene/SceneSerializer.cpp)。
専用の番号を割り振ると、`TAssetRef` が扱う種別、シーン保存時の種別一覧、[Bridge](../../Game/Bridge/NorvesLibBridgeAdapter.cpp) が `GetAssetKindName` で取得する種別名にも追加が必要になる。
メッシュの列は参照や保存に固有の処理を要しないので、`World` を使う。

AssetCook の使い方は[連番の glTF から形が変わるメッシュの列を焼く](AssetCookWorkflow.md#連番の-gltf-から形が変わるメッシュの列を焼く)を参照。
液体の記述から直接焼く場合は[液体の動きを計算して nvvat に焼く](FluidLiquidBake.md)を参照。

### パッケージからの読み込み

[`AssetSystem::TryResolveCookedRange`](../../Library/Core/Private/Asset/AssetSystem.cpp) でエントリの範囲を求め、`ReadRange` で必要な部分を読む。
zstd 圧縮のエントリでも、[指定範囲に重なるチャンクだけを展開できる](../../Library/Core/Private/Asset/PackageSource.cpp)。
これとは別に、[パッケージの検証](../../Library/Core/Private/Asset/AssetPackageStore.cpp)では `AssetVerifyMode` に応じて保存時のエントリ全体を読むことがある。
`Full` は開くたび、`IndexOnly` は検証結果が残っていないときに全体のハッシュを計算する。`None` はエントリの中身からハッシュを計算しない。

`CookedMeshSequenceReader::Open` は前の資産を閉じ、次の順で開く。失敗すると閉じたままになり、結果の `Reason` に理由が入る。

1. `FindCookedVariant` で `World` の参照を探す。論理パスか `variant` が不正なら `InvalidPath`、元ファイルでの代用を示す `ShouldUseLooseFallback()` が真なら `NotCooked`、それ以外で参照を取得できなければ `InvalidManifest` を返す。元ファイルからは読まない。
2. `format`、`entry_type`、`cooked_version` の順で照合する。不一致は `FormatMismatch`、続くパッケージの範囲取得の失敗は `PackageFailed`。
3. エントリが 128 バイト未満なら `TruncatedHeader`、開始位置と長さの和が `uint64` に収まらなければ `SectionOutOfRange` とする。ヘッダを読み、`TryGetCookedMeshSequenceIndexSize` で表の終端を求める。128 未満、エントリの長さを超える、または `SIZE_MAX` を超える場合は `SectionOutOfRange` とする。
4. 先頭から表の終端までを改めて読み、`ParseCookedMeshSequenceIndex` で検査する。最後に `FileSize` と展開後のエントリの長さを照合する。不一致は `FileSizeMismatch`。

読み取りに失敗した場合や、読み取った長さか取得したバイト列の長さが要求と違う場合は `ReadFailed` になる。
形式の誤りは `ParseFailed` とし、詳細は `ParseStatus`、表の検査で判明したフレーム番号は `Frame` に入る。成功時は `Success` を返す。
開くときの状態は `CookedMeshSequenceOpenStatus`、フレームを読むときの状態は `CookedMeshSequenceFrameReadStatus` で表す。

`ReadFrame` は出力を空にし、閉じていれば `NotOpen`、番号が範囲外なら `FrameIndexOutOfRange` を返す。
空のフレームなら読み取りをせず `Success` を返す。本体がファイルに収まらないか `Size` が `SIZE_MAX` を超えると `ParseFailed`（`SectionOutOfRange`）になる。
それ以外は本体の `Size` バイトだけを読み、`DecodeCookedMeshSequenceFrame` で復元する。読み取りの失敗は `ReadFailed`、復元の失敗は `ParseFailed` と `ParseStatus` で返す。
本体の構造は毎回調べるが、`bVerifyHash = false` で呼ぶためフレームのハッシュは再計算しない。直後の隙間も検査しない。

## 使い方

### メッシュの列を書き出す

次の例では時計回りにそろえた各フレームを、毎秒 30 フレーム、速度あり、不透明で書き出す。

```cpp
#include "Asset/CookedMeshSequenceWriter.h"

namespace NorvesLib::Core::Asset
{
    CookedMeshSequenceWriteStatus WriteSequence(
        Container::Span<const CookedMeshSequenceDecodedFrame> frames,
        Container::VariableArray<uint8_t>& outBytes)
    {
        CookedMeshSequenceWriteDesc desc;
        desc.bHasVelocity = true;
        CookedMeshSequenceWriter writer(desc);
        for (const auto& frame : frames)
        {
            const auto result = writer.AddFrame(frame.Vertices, frame.Indices);
            if (!result.Succeeded())
            {
                outBytes.clear();
                return result.Status;
            }
        }
        return writer.Finish(outBytes);
    }
}
```

同じ書き手への `AddFrame` は順番に呼び、追加中は `GetFrameCount` や `Finish` も呼ばない。
`GetFrameCount` は空のフレームも数える。

### 資産を開いてフレームを読む

```cpp
#include "Asset/CookedMeshSequenceReader.h"

namespace NorvesLib::Core::Asset
{
    bool OpenAndRead(const AssetSystem& assets, uint32_t index,
                     CookedMeshSequenceReader& reader, CookedMeshSequenceDecodedFrame& frame)
    {
        const auto opened = reader.Open(assets, "world/sequence.nvvat");
        if (!opened.Succeeded())
        {
            return false;
        }
        return reader.ReadFrame(index, frame).Succeeded();
    }
}
```

この例で `Open` に失敗すると `frame` は変更されない。開いた後は同じ `reader` で `ReadFrame` を繰り返し呼べる。`assets` は破棄してよい。
`ReadFrame` に成功すると `frame.Vertices` に復元した位置・速度・法線、`frame.Indices` に頂点番号が入る。
空のフレームと読み込み失敗ではどちらも両配列が空になるので、戻り値で区別する。

同じ読み手でも、出力先を分ければ複数のスレッドから同時に `ReadFrame` を呼べる。
`Open` と `Close` は互いに重ねず、読み取り中にも呼ばない。
`IsOpen()` で開いているかを調べられる。`GetInfo()` は閉じている間は空の情報を返し、返した参照の内容は次の `Open` または `Close` で変わる。
