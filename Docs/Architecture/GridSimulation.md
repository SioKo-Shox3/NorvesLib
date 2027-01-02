# GridSimulation で 2 次元と 3 次元の格子を更新する

`GridSimulation` は世界の XZ 平面を 2 次元の格子に、空間を 3 次元の格子に区切り、GPU で各升目の値を一定の時間刻みで更新する。
同じ範囲と時計を共有する計算のまとまりを「領域」、升目ごとに値を持つデータを「格子」、計算シェーダーで行う処理を「段」と呼ぶ。
`GridSimulation` が画像を用意し、計算する範囲（窓）を移動して、登録した順に段を実行する。
利用側が各段の計算と結果の描き方を決める。世界フィールドを更新する `WorldFieldPass` は独立して動く。

格子を画像に保存するときは、次の順に軸を対応させる。2 次元の格子では最初の 2 軸だけを使う。

| 画像の軸 | 世界の軸 | 升目の数 |
|---|---|---|
| x | X | 幅（`Width`） |
| y | Z | 高さ（`Height`） |
| z | Y（上向き） | 奥行き（`Depth`） |

## 登録から描画まで

1. 描画スレッド（`RenderThread`）で、格子を更新するパスの `GridSimulationPass::GetSimulation()` を呼ぶ。返された `GridSimulation` に `RegisterDomain` で領域を登録する。
2. ゲームスレッド（`GameThread`）で、描画コマンドの生成前に `RenderWorld::SetGridSimulationInputs` を呼ぶ。ここで渡した設定と入力はそのフレームだけに適用する。描画スレッドからも同じ領域に入力を渡した場合は、[描画側の指定](#登録後の操作)を優先する。
3. `RenderThread` で、描画の順序と画像の読み書きを管理する `RenderGraph` が各パスの `Declare` を呼ぶ。`GridSimulationPass` はそのフレームに公開する画像を決め、`Execute` で窓の処理と各段を記録する。
4. 後続の描画パスは `GetGridState` で画像の有効性と座標を調べ、`RenderGraph` に読み取りを宣言してから画像を使う。

## 領域を登録する

描画側で `GridSimulationTypes.h` の次の 3 つの型に値を入れる。`Identity` は領域・格子・段を名前で識別する型である。
`RegisterDomain` は指定をコピーし、成功すると `true` を返す。登録は 1 つの `GridSimulation` に最大 16 領域。
同じ名前で登録し直すと以前の領域を置き換え、次の更新で初期化する。登録に失敗すると `false` を返し、以前の登録は残る。

### 領域 `GridSimulationDomainDesc`

| 欄 | 既定値 | 指定する内容 |
|---|---|---|
| `Name` | なし | 有効な領域名。ゲーム側の指定にも同じ名前を使う |
| `Width`、`Height` | 各 256 | 基準の格子の幅（X）と高さ（Z）。各 8〜4096 升 |
| `Depth` | 1 | 基準の格子の奥行き（Y）。3 次元の格子がない領域では 1 のままにする |
| `CellSizeMeters` | 0.25 | 基準の升目の一辺（m）。有限の正の値 |
| `bWorldWindow` | `true` | 中心に合わせて窓を移す。`false` なら原点を (0, 0, 0) に固定 |
| `bRequireInputEachUpdate` | `false` | `true` なら更新のたびに `SetDomainInput` で入力を渡す。渡さなければ登録が外れる |
| `MaxInputs` | 64 | 1 フレームに段へ渡す入力の上限。0〜256 件 |
| `MaxDispatchesPerFrame` | 1024（仮） | この領域が 1 フレームに記録する `dispatch`（計算シェーダーの起動）の上限。窓の処理を含む回数を `uint32_t` で指定する |
| `DefaultSettings` | `GridSimulationSettings` の既定値 | 入力で設定を上書きしないときに使う設定 |
| `Grids` | 空 | 格子を 1〜16 個登録する |
| `Stages` | 空 | 1 刻みで実行する順に段を 0〜32 個並べる |

### 格子 `GridSimulationGridDesc`

| 欄 | 既定値 | 指定する内容 |
|---|---|---|
| `Name` | なし | 領域内で重複しない有効な格子名 |
| `Dimension` | `GridSimulationDimension::Grid2D` | 2 次元なら `Grid2D`、3 次元なら `Grid3D` |
| `Format` | `RGBA16F` | 画像の形式。`GridSimulationFormat` の `R16F`、`RG16F`、`RGBA16F`、`R32F`、`RGBA32F` から選ぶ |
| `DownsampleShift` | 0 | 0〜3。幅と高さ（3 次元では奥行きも）を 2 の `DownsampleShift` 乗で割り、升目の一辺を同じ倍率で大きくする |
| `bKeepPrevious` | `false` | `true` なら直前の書き込み結果も読めるように画像を 2 枚持つ |
| `InitialValue` | 全成分 0 | 初期化で全升目に書く値。有限の `float` 4 個 |
| `BoundaryValue` | 全成分 0 | 窓を移したとき、新たに範囲に入る升目に書く値。有限の `float` 4 個 |

段の `Reads` に指定する格子には、装置が線形補間に対応する形式を選ぶ。
Vulkan ではどの装置でも `R16F`、`RG16F`、`RGBA16F` を線形補間で読める。`R32F` と `RGBA32F` は装置によっては線形補間で読めない。

1 つの領域に 2 次元と 3 次元の格子を混ぜられる。すべての格子が XZ 平面の同じ範囲を覆い、3 次元の格子は Y 方向の範囲も共有する。
格子が使う各軸で、基準の升目数は縮小率の分母で割り切れ、縮小後も 8 升以上必要になる。
3 次元の格子では縮小後の幅・高さ・奥行きをそれぞれ 8〜256 升にする。256 は Vulkan がどの装置でも対応する 3 次元画像の一辺の大きさである。
たとえば基準が 256 × 256 升で 1 升の一辺が 0.25 m なら、`DownsampleShift = 2` の格子は 64 × 64 升で 1 升の一辺が 1 m になる。

### 段 `GridSimulationStageDesc`

| 欄 | 既定値 | 指定する内容 |
|---|---|---|
| `Name` | なし | 領域内で重複しない有効な段の名前 |
| `ShaderPath` | 空 | `Assets/Shaders` から計算シェーダー（`.comp`）への相対パス。空は不可 |
| `Reads` | 空 | 読む画像を `GridSimulationStageRead` で 0〜8 件、シェーダーで読む順に並べる |
| `Writes` | 空 | 書く格子の名前を 1〜4 個、シェーダーで書く順に並べる。次元と解像度をすべてそろえる |
| `Iterations` | 1 | 次の段に移る前にこの段を続けて実行する回数。1 刻みにつき 1〜256 回 |
| `Constants` | 空 | 段の定数を `std140` の並びにしたバイト列。0〜256 バイトで 16 の倍数 |

`GridSimulationStageRead` の `Grid` に格子名を、`Buffer` に `GridSimulationBufferSelect` の `Current`（今、既定）か `Previous`（前）を指定する。
`Reads` には次元や解像度の異なる格子を混ぜてよい。読む格子の次元や解像度を `Writes` に合わせる必要もない。
各段は実行のたびに、`Writes` に挙げた格子のすべての升目に書き込む。値を変えない升目にも元の値を書く。

`RegisterDomain` が呼ぶ `ValidateGridSimulationDomain` は名前・形式・数値・件数が表の条件を満たすかを調べる。次のいずれかに該当する場合も検査に失敗する。失敗時は `false` を返し、最初の理由を `outError` に入れる。

- `Dimension` が `Grid2D` と `Grid3D` のどちらでもない。または 3 次元の格子がないのに `Depth` が 1 でない。
- 3 次元の格子で `Depth` が縮小率の分母で割り切れないか、縮小後の幅・高さ・奥行きのいずれかが 8〜256 升の範囲を外れる。
- 同じ段で書く格子の `Dimension` または `DownsampleShift` がそろっていない。
- その領域にない格子を読み書きするか、`Buffer` に `Current` と `Previous` 以外の値を指定する。
- 同じ段の `Reads` に同じ `Grid` と `Buffer` の組を二度入れるか、`Writes` に同じ格子名を二度入れる。
- 画像が 1 枚の格子の `Previous` を読む。または同じ段で書く格子の `Previous` を読む。
- 窓の移動と初期化に必要な `dispatch` の回数を比べ、大きいほうが `MaxDispatchesPerFrame` を超える。移動は `bWorldWindow` が有効なら格子 1 個につき 4 回、無効なら 0 回。初期化は格子ごとの画像の枚数（1 枚か 2 枚）を合計する。
- 段が 1 つ以上あり、窓の移動に必要な回数に 1 刻み分（全段の `Iterations` の合計）を足すと `MaxDispatchesPerFrame` を超える。

上限が足りない場合、`outError` には指定した上限と必要な回数が入る。
たとえば `bWorldWindow` が有効で格子が 1 個、段が 4 個（各 256 回）なら、移動に 4 回、1 刻みに 1024 回かかる。既定の 1024 回では登録できないので、上限を 1028 回以上にする。

さらに `RegisterDomain` は次の場合にも登録を断る。

- 登録すると 16 領域を超える。
- 格子名に `.Previous` が付く場合など、組み立てた画像の公開名が同じ領域内や別の領域と重なる。
- その領域だけで画像の合計が現在のメモリの上限を超える。

### 3 次元の格子を登録する例

次の例では 128 × 128 × 128 升の格子を 1 個作り、その格子の「今」を読んで同じ格子に書く段を 1 つ登録する。
後述の 3 次元のシェーダーを `.comp` ファイルに保存し、`Assets/Shaders` からそのファイルへの相対パスを `shaderPath` に渡す。

```cpp
#include "Rendering/GridSimulation.h"

bool RegisterGrid3D(NorvesLib::Core::Rendering::GridSimulation& simulation, const char* shaderPath)
{
    using namespace NorvesLib::Core::Rendering;
    GridSimulationDomainDesc desc;
    desc.Name = "Domain";
    desc.Width = desc.Height = desc.Depth = 128;

    GridSimulationGridDesc grid;
    grid.Name = "Values";
    grid.Dimension = GridSimulationDimension::Grid3D;
    desc.Grids.push_back(grid);

    GridSimulationStageDesc stage;
    stage.Name = "Update";
    stage.ShaderPath = shaderPath;
    stage.Reads.push_back({grid.Name, GridSimulationBufferSelect::Current});
    stage.Writes.push_back(grid.Name);
    desc.Stages.push_back(stage);
    return simulation.RegisterDomain(desc);
}
```

### 「今」と「前」の入れ替え

`bWorldWindow` が有効な領域では全格子が画像を 2 枚持つ。窓が固定でも、`bKeepPrevious` が有効な格子と、同じ段で読み書きする格子は 2 枚持つ。それ以外は 1 枚である。

2 枚あるときは `Current` を読みながらもう一方に書ける。**段が書くたびに、書いた画像が「今」、それまでの「今」が「前」になる。**
同じ段を 3 回繰り返すと、最後の「今」は 3 回目、「前」は 2 回目の結果になる。
窓の移動は書き込みに数えない。「今」と「前」の両方を新しい原点に合わせて移し、役割は入れ替えない。

刻みをまたいで補間するには、途中の結果を別の格子に置き、出力用の格子に `bKeepPrevious` を付けて 1 刻みに 1 回だけ書く。
窓だけが動いたフレームでも、移動前後の窓が重なる範囲では「前」に前の刻みの値が残る。

### 登録後の操作

以下の操作は描画スレッドで行う。入力や設定は `GridSimulationPass` が `Setup` または `Declare` でそのフレームの準備を始める前に渡す。
別のパスから格子を使うときは、`GridSimulationPass::GetSharedSimulation()` の戻り値を弱い参照（`Container::TWeakPtr<GridSimulation>`）で持つ。
使うたびに `lock()` を呼び、参照が空なら格子はすでに破棄されているので処理をやめる。

`GridSimulation::CanUpdate(context)` は、主カメラのビューで時刻が有限の値をとり、`CommandList` があり、`FrameResources` が記録中のときに `true` を返す。
主カメラの指定がなければ、現在のカメラを使う。

`SetDomainInput(context, input)` は登録済みの領域に設定と入力を渡す。`CanUpdate` が `false` のときや未登録のときは変更せず `false` を返す。
この入力はゲームスレッドからの入力より優先し、次に渡すか、登録を外すか、同じ名前で登録し直すまで有効である。
`bReset` を `true` にすると、初期化を 1 回だけ行う。`Execute` で初期化を記録するまでは、計算を止めても `false` を渡し直しても要求が残る。
`bRequireInputEachUpdate` が `true` なら、更新するフレームごとに入力を渡す。初回や停止中も省略できない。そのフレームに渡さなければ、格子は画像を割り当てる前に登録を外す。

`SetStageConstants` に領域名、段の名前、登録時と同じ長さのバイト列を渡すと、次に準備するフレームから段の定数が変わる。
名前が未登録の場合、長さが異なる場合、または長さが正でデータのポインタが `nullptr` の場合は `false` を返す。
`SetStageIterations` に領域名、段の名前、繰り返し回数を渡すと、画像や時計を初期化せずに回数を変えられる。名前が未登録の場合や回数が登録条件を満たさない場合は `false` を返す。

`GetDomainCount()` は登録数を返す。`HasDomains()` は登録が 1 件でもあれば、`HasDomain(name)` は指定の名前が登録済みなら `true` を返す。
`GetDomainRegistrationId(name)` は同じ名前でも登録し直すたびに異なる番号を返す。未登録なら 0 を返す。
領域を外すには `UnregisterDomain` に領域名を渡す。未登録なら `false` が返る。

## メモリの上限

上限は 1 つの `GridSimulation` が持つ全領域の画像の合計にかかる。既定の 512 MiB は仮の値である。
変更するには、描画スレッドで `GetMemorySettings()` の戻り値を `GridSimulationMemorySettings` にコピーする。`LimitBytes` に上限をバイト単位で指定し、この設定を `SetMemorySettings` に渡す。次の更新から新しい上限を使う。0 なら画像を 1 枚も持たない。

登録前に `ValidateGridSimulationDomain` を通った領域の設定を `GetGridSimulationMemoryBytes(desc)` に渡すと、必要なバイト数が分かる。
画像ごとに縮小後の幅 × 高さ × 奥行き × 1 升のバイト数を求めて合計する。2 次元の奥行きは 1 とする。
窓の移動に使う作業用の画像も含める。同じ領域で次元・形式・縮小率がそろった格子は作業用の画像を共有するので、1 枚分だけ数える。装置ごとの余白は含めない。
たとえば上の登録例では `RGBA16F` の 1 升が 8 バイトで、「今」「前」「作業用」の 3 枚を使うので、128 × 128 × 128 × 8 × 3 = 50,331,648 バイト（48 MiB）になる。

その領域だけで上限を超えると、`RegisterDomain` は `false` を返す。ログが有効なら、必要な量と上限を MiB で示す警告を出す。同名の領域があれば以前の登録が残る。
複数の領域を合わせて上限を超える場合は登録できるが、更新時に画像を持てない領域が出る。

### 画像を残す順番

主カメラのビューでフレームの資源を借りられるときに、各領域の準備や画像の公開に先立って `PlanGridSimulationMemory` が全領域の割り当てを決める。
停止しておらず、そのフレームの `bEnabled` が `true` の領域を更新対象とする。
`SetDomainInput` の入力があれば、その入力で `bEnabled` を決める。なければゲームスレッドの入力を使う。入力がない場合や `bOverrideSettings` が `false` の場合は登録時の設定を使う。
次の順に割り当てを決め、残す画像と作る画像だけを合計に加える。

| 順番 | 領域 | 収まる場合 | 収まらない場合 |
|---|---|---|---|
| 1 | 更新対象で画像を持つ | 残す（`Keep`） | その領域と、それより古い領域の画像をすべて外す（`Evict`） |
| 2 | 更新対象で画像を持たない | 作る（`Create`） | 作成を断り（`Refuse`）、次の領域を調べる |
| 3 | 更新対象外で画像を持つ | 1 で画像を外していなければ残す（`Keep`） | その領域と、それより古い領域の画像をすべて外す（`Evict`） |

1 と 3 ではそれぞれ最後の更新（`LastUse`）が新しい順に画像を残す。同じなら後から登録した領域を新しいとみなす。
どちらも上限に収まるまで古い順に外すので、古い領域の画像を残して新しい領域の画像だけを外すことはない。1 で画像を 1 つでも外したら、3 の画像はすべて外す。

2 では登録順に調べる。作成を断った分は容量を使わず、そのためにほかの画像を外すこともない。更新対象の画像を残すか作ると、その領域の最終更新の順番を記録する。

たとえば上限が 12 KiB で、更新対象外の A（4 KiB）と B（8 KiB）が画像を持ち、新たに C（8 KiB）の画像を作るとする。
古い A だけを外しても B と C の合計は 16 KiB になる。そこで A と B の両方を外し、C の画像だけを作る。

上限を下げて更新対象の画像を外した場合、その領域は次の更新から 2 に移る。画像を持たないほかの更新対象と一緒に登録順に調べる。
作成を断った領域も含め、残りの容量に収まったフレームに画像を作り、初期化から始める。

画像を外すときは作業用も手放し、窓・時計・画像番号・原点を初期値に戻す。計算用のパイプラインは残す。
画像を外した領域も作成を断った領域も、そのフレームは準備せず、画像を公開しない。格子の登録は残るので `GetGridState` は `true` を返すが、`bValid` は `false` で、`Current` と `Previous` は空になる。
ログが有効なら、領域ごとにその状態に入ったフレームだけ警告を出す。画像を持ち直した後にまた外れれば再び警告が出る。

描画側で `GetMemoryState()` を呼ぶと、現在の割り当てを調べられる。

| `GridSimulationMemoryState` の欄 | 意味 |
|---|---|
| `LimitBytes` | 上限（バイト） |
| `UsedBytes` | 画像を持つ領域の合計バイト数 |
| `ResidentDomains` | 画像を持つ領域の数 |
| `RefusedDomains` | 更新対象のうち上限に収まらず画像を持てない領域の数 |

外した画像のメモリは GPU が使い終わってからエンジンが解放する。入れ替えた直後は実際の使用量が一時的に上限を超えることがある。

## 段のシェーダーを書く

計算シェーダーから `GridSimulation/GridSimulationStage.glsl` を取り込む。これで一緒に実行する升目の数（`local_size`）、共通の定数 `uGrid`、入力配列 `GridInputs` が定義される。
3 次元の格子に書く段では、取り込む前に `GRID_SIMULATION_3D` を定義する。書く格子が 2 次元なら、3 次元の格子を読んでも定義しない。
シェーダーにデータや画像を渡す位置を `binding` と呼ぶ。すべて `set 0` に置き、段の定数と格子は利用側で宣言する。

| binding | 内容 |
|---|---|
| 0 | `GridSimulationStageHeader`。共通の定数を `std140` の `uniform` として読む |
| 1 | 段の `Constants`。利用側で決めた `std140` の `uniform`。空でも 16 バイト分の 0 が届く |
| 2 | 入力を並べた読み取り専用のストレージバッファ（`std430`）。0 件でも 1 件分の 0 を用意する |
| 3 から | `Reads` の順に 2 次元なら `sampler2D`、3 次元なら `sampler3D` を置く。サンプラーは線形補間で、範囲の外では端の値を使う |
| 3 ＋ 読む画像の数から | `Writes` の順に形式を指定した `writeonly image2D` または `writeonly image3D` を置く。読み取りが 0 件なら 3 から始める |

段のサンプラーは線形補間に固定されているため、`texelFetch` だけで読む格子にも線形補間に対応した形式が必要になる。

`std140` と `std430` はバッファ内で各値を置く位置の規則である。C++ 側のバイト列もシェーダーとそろえる。
[GPU の割り当て表の第 18 節](GpuLayoutRegistry.md#18-gridsimulation-の定数と束縛)に各欄の位置と画像形式の対応を示す。

### 共通の定数 `GridSimulationStageHeader`（144 バイト）

| 欄 | GLSL の型 | 意味 |
|---|---|---|
| `Shift` | `ivec2` | このフレームの窓の移動量。書く格子の升目で数えた新旧の原点の差（X、Z）。段が読む「今」と「前」の画像はどちらも移動済み |
| `Resolution` | `uvec2` | 書く格子の幅と高さ |
| `OriginXZ` | `vec2` | X と Z が最小になる窓の角の世界座標（m） |
| `CellSizeMeters` | `float` | 書く格子の升目の一辺（m） |
| `StepSeconds` | `float` | 1 刻みの長さ（秒） |
| `StepIndex` | `uint` | このフレーム内の刻み番号。0 から始まる |
| `IterationIndex` | `uint` | この刻みでのこの段の繰り返し番号。0 から始まる |
| `InputCount` | `uint` | 読んでよい入力の件数 |
| `bReset` | `uint` | 初期化を示す欄。初期化時には段を実行しないため、段が受け取る値は常に 0 |
| `TimeSeconds` | `float` | この刻みの終了時点での計算時刻（秒）。初期化時に 0 に戻る |
| `Alpha` | `float` | 余りの時間が 1 刻みに占める割合。0 以上 1 未満 |
| `StepCount` | `uint` | このフレームで実行する刻みの総数 |
| `Padding` | `uint` | 0 |
| `Params` | `vec4[4]` | 領域の設定にある `float` 16 個を先頭から 4 個ずつまとめた値 |
| `ShiftY` | `int` | 窓の Y 方向の移動量（新しい原点 − 古い原点）。基準の升目で数えた移動量を、書く格子の縮小率の分母で割った値。2 次元に書くときは 0 |
| `ResolutionY` | `uint` | 書く格子の奥行き。2 次元なら 1 |
| `OriginY` | `float` | 窓の原点の世界 Y 座標（m）。領域に 3 次元の格子がなければ 0 |
| `Padding1` | `uint` | 0 |

### 2 次元で 1 枚を読んで 1 枚に書く例

`RGBA16F` の格子を 1 個登録し、同じ格子の `Current` を `Reads` に、その格子名を `Writes` に指定する。
段の `Constants` は空にする。`binding 1` には 16 バイト分の 0 が届くので、例では `vec4` を 1 個宣言している。

```glsl
#version 460
#extension GL_GOOGLE_include_directive : require
#include "GridSimulation/GridSimulationStage.glsl"

layout(std140, set = 0, binding = GRID_SIMULATION_BINDING_CONSTANTS) uniform Constants
{
    vec4 Data;
};
layout(set = 0, binding = 3) uniform sampler2D inputTexture;
layout(set = 0, binding = 4, rgba16f) uniform writeonly image2D uCurrentGrid;

void main()
{
    ivec2 cell = ivec2(gl_GlobalInvocationID.xy);
    if (!GridCellInBounds(cell))
    {
        return;
    }
    vec4 value = texelFetch(inputTexture, cell, 0);
    imageStore(uCurrentGrid, cell, value);
}
```

計算シェーダーをまとめて 1 回起動する操作を `dispatch` と呼ぶ。2 次元では 1 グループは 8 × 8 × 1。起動するグループ数は幅と高さをそれぞれ 8 で割って切り上げ、奥行きを 1 とする。
端のグループに格子の外の升目が含まれるため、`GridCellInBounds` で範囲を確かめてから読み書きする。
`GridCellCenterWorldXZ` は升目の中心の世界座標を返し、`GridWorldXZToUv` は世界座標を窓内の正規化座標に変換する。

### 3 次元で 1 枚を読んで 1 枚に書く例

先の C++ の例に対応する段では、`sampler3D` で「今」を読み、`image3D` に書く。
1 グループは 4 × 4 × 4。幅・高さ・奥行きをそれぞれ 4 で割って切り上げた数のグループを起動する。

```glsl
#version 460
#extension GL_GOOGLE_include_directive : require
#define GRID_SIMULATION_3D
#include "GridSimulation/GridSimulationStage.glsl"

layout(std140, set = 0, binding = GRID_SIMULATION_BINDING_CONSTANTS) uniform Constants
{
    vec4 Data;
};
layout(set = 0, binding = 3) uniform sampler3D inputTexture;
layout(set = 0, binding = 4, rgba16f) uniform writeonly image3D uCurrentGrid;

void main()
{
    ivec3 cell = ivec3(gl_GlobalInvocationID);
    if (GridCellInBounds(cell))
    {
        imageStore(uCurrentGrid, cell, texelFetch(inputTexture, cell, 0));
    }
}
```

| 関数 | 書く格子を基準にした処理 |
|---|---|
| `GridCellInBounds(ivec3)` | 升目が幅・高さ・奥行きのすべてで範囲内なら `true` を返す |
| `GridCellCenterWorld(ivec3)` | 画像の升目（x、y、z）から中心の世界座標（X、Y、Z）を求める |
| `GridWorldToUvw(vec3)` | 世界座標（X、Y、Z）から画像の正規化座標（X、Z、Y の順）を求める |

作った `.comp` を `Assets/Shaders/shaders.manifest.json` の `shaders` に加える。`file` は `ShaderPath` と同じ相対パス、`stage` は `compute`、`entry` は `main` とする。
`GridSimulationStage.glsl` は取り込み用の共通定義で、単独では起動しない。現在は `exclude` に載っている。

## 固定の刻みと描画の補間

前回更新したフレームからの経過秒数に `TimeScale` を掛け、前の余りを足す。これを `FixedStepSeconds` で割り、小数点以下を切り捨てると刻み数が求まる。1 刻みごとに各段を登録順に実行する。
1 フレームの上限を超える刻みは捨てる。次に持ち越すのは 1 刻み未満の余りで、計算時刻は実行した刻みの分だけ進む。

1 フレームの `dispatch` の上限は領域の登録時に `MaxDispatchesPerFrame` で指定する。窓の処理を含めて既定は 1024 回である。
領域の登録内容を `desc` とすると、`GridSimulationTypes.h` の次の関数で処理ごとに必要な回数が分かる。

| 関数 | `dispatch` の回数 |
|---|---|
| `GetGridSimulationDispatchesPerStep(desc)` | 1 刻みに使う回数。全段の `Iterations` の合計 |
| `GetGridSimulationMoveDispatches(desc)` | 窓の移動に使う回数の上限。`bWorldWindow` が有効なら格子の数 × 4、無効なら 0 |
| `GetGridSimulationResetDispatches(desc)` | 初期化に使う回数。格子ごとの画像の枚数（1 枚か 2 枚）の合計 |

`GetGridSimulationStepLimit(desc, maxStepsPerFrame)` は `maxStepsPerFrame` と 16 の小さいほうを刻み数の上限とする。
段があれば、`desc` の `MaxDispatchesPerFrame` から窓の移動に使う回数を引き、残りを 1 刻みに必要な回数で割って小数点以下を切り捨てる。この値と先に求めた上限の小さいほうが、実際の刻み数の上限になる。
窓の動きで刻み数が変わらないように、窓が動かないフレームでも移動の分を確保する。初期化のフレームには段を実行しないので、初期化の分は引かない。
段がなければ `dispatch` の回数による制限はない。登録時の検査を通った領域では `MaxStepsPerFrame` が 1 以上なら刻み数の上限も必ず 1 以上になる。

`Alpha` は余りを `FixedStepSeconds` で割った値である。初期化も移動もないフレームで刻み数か段の数が 0 なら、`dispatch` を記録せずにその場で時計を確定する。画像は変わらない。
段がない領域でも刻み数に応じて計算時刻が進み、余りと `Alpha` を次のフレームに引き継ぐ。

描画では「前」と「今」の同じ升目を同じ正規化座標で読み、前の値に `1 − Alpha`、今の値に `Alpha` を掛けて足す。たとえば `Alpha` が 0.25 なら前を 75%、今を 25% 使う。
前の画像が無効なときは今の値だけを使う。

## 窓の移動と初期化

`bWorldWindow` が有効なら、主カメラの XZ 座標を窓の中心に使う。3 次元の格子がある領域では主カメラの Y 座標に合わせて窓が上下にも動く。
フレームの入力で中心を指定した場合はその座標を優先し、Y には `CenterYMeters` を使う。`bWorldWindow` が無効なら原点は (0, 0, 0) に固定する。

各軸で中心の座標を基準の升目の一辺で割って切り下げる。そこから、その軸の升目数（X は幅、Z は高さ、Y は奥行き）の半分を引く。半分にしたときの端数は切り捨てる。
さらに X と Z は全格子の中で最も粗い格子、Y は 3 次元の格子の中で最も粗い格子の升目の境界まで小さい側にそろえる。そこが窓の原点になる。
たとえば `DownsampleShift` の最大値が全体で 2、3 次元だけなら 1 のとき、X と Z は基準の 4 升単位、Y は 2 升単位で動く。負の座標でも小さい側にそろえる。

窓のシェーダーは各段より先に動く。窓が Y 方向にだけ動いたときは、2 次元の格子には移動の処理を記録しない。画像の中身はそのままで、公開する原点の Y は新しい値になる。
移動する格子では `Current` と `Previous` の画像それぞれに次の処理を行う。画像 1 枚につき 2 回、格子 1 個につき 4 回の `dispatch` になる。
領域内で次元・形式・縮小率が同じ格子は、作業用の画像を 1 枚共有する。

1. 新しい原点から古い原点を引き、その格子の升目で数えた分だけずらして写す。作業用の画像の升目 `p` に対し、元の画像で読む位置は 2 次元なら `p + Shift`、3 次元なら `p + ivec3(Shift, ShiftY)` になる。範囲内ならその升目の値を、範囲外なら `BoundaryValue` を書く。
2. 移動量を全軸で 0 にして、作業用の画像から元の画像へそのまま写し戻す。

段が読む `Current` と `Previous` はどちらも新しい原点にそろっている。
`uGrid.Shift` と `uGrid.ShiftY` はこのフレームに窓が動いた量を示すだけで、読み取る座標を補正する必要はない。同じ段では刻みや繰り返しが進んでも値は変わらない。

初回の更新、窓が飛んだとき、入力の `bReset` が有効なとき、または `TotalTime` が最後に記録した時刻より戻ったときは初期化する。
窓が飛んだかどうかは基準の升目で数えた移動量の絶対値で決める。X が幅以上、Z が高さ以上、または 3 次元の格子がある領域で Y が奥行き以上なら、領域全体を初期化する。
`WindowJumpCells` が正なら、窓が動くいずれかの軸でその値に達しても初期化する。

初期化のフレームは `Shift`、`ShiftY`、計算時刻、余りを 0 に戻す。`GridSimulationWindowConstants::bReset` だけが 1 になり、窓のシェーダーが古い画像を読まずに各格子の全画像を `InitialValue` で埋める。作業用の画像は使わない。
**初期化のフレームには段を 1 回も実行しない。**

## GameThread から設定と入力を渡す

領域ごとに `GridSimulationFrameInput` を用意し、そのフレームの一覧を `Container::Span<const GridSimulationFrameInput>` として `RenderWorld::SetGridSimulationInputs` に渡す。
同じフレームに複数回呼ぶと一覧全体が最後の呼び出しの内容に置き換わる。毎フレーム、描画コマンドを生成する前にまとめて渡す。

ゲーム側で入力を受け取る `RenderingCoordinator` は一覧をそのフレームの描画データ `FramePacket::GridSimulationInputs` に値でコピーし、内部で保持していた一覧を空にする。
描画側は `ViewRenderContext::SnapshotGridSimulationInputs` を通じてこのコピーを読む。
`SetDomainInput` を使わず、ゲーム側でも指定を省いた領域は `DefaultSettings` で動く。入力は 0 件で、中心の指定も初期化の要求もない。

| `GridSimulationFrameInput` の欄 | 指定する内容 |
|---|---|
| `Domain` | 登録した領域名。無効な名前を除き、初出順で最大 16 領域。同じ領域には最後の指定を使う |
| `bOverrideSettings`、`Settings` | `true` ならそのフレームは `Settings` 全体を使う。既定は `false` |
| `bHasCenter`、`CenterXMeters`、`CenterYMeters`、`CenterZMeters` | `true` なら窓の中心を世界座標（m）で指定する。既定は `false`。Y は 3 次元の格子がある領域だけで使うが、3 成分のどれかが有限でなければ中心の指定を外す |
| `bReset` | `true` で初期化を要求する。既定は `false` |
| `Inputs` | 計算に渡す `GridSimulationInput` の配列 |

### 設定 `GridSimulationSettings`

| 欄 | 既定値 | 動作 |
|---|---|---|
| `bEnabled` | `true` | `false` の間は窓も段も更新しない |
| `FixedStepSeconds` | 1/60 秒 | 1 刻みの長さ。0.001〜1 秒に収める |
| `MaxStepsPerFrame` | 2 | 1 フレームの刻み数の上限。最大 16。0 なら初期化と窓の移動だけを行う |
| `TimeScale` | 1 | 経過時間の倍率。0〜8 に収める |
| `WindowJumpCells` | 0 | 初期化する移動量を基準の升目で指定する。0 なら幅・高さと、3 次元の格子がある場合は奥行きで判定する |
| `Params` | 全成分 0 | 全段に渡す `float` 16 個。各成分の意味は利用側で決める |

`FixedStepSeconds` と `TimeScale` が有限でない場合はそれぞれ既定値に戻す。`Params` の有限でない成分は 0 になる。

### 入力 1 件の形

`GridSimulationInput` の `Data` は `float[16]` で 64 バイト。シェーダーでは `GridInputs` の各要素にある `vec4 Data[4]` を読む。
各成分の意味は段ごとに決める。有限でない成分を 1 つでも含む入力は除き、残った入力の先頭から最大 256 件をゲーム側から渡す。
描画側はさらに領域の `MaxInputs` までに絞る。添字は 0 以上 `uGrid.InputCount` 未満とする。

同じフレームのすべての段・刻み・繰り返しが同じ入力を読む。1 回だけ適用する場合は、適用する段で `StepIndex` と `IterationIndex` を確認する。
段が動かなかったフレームの入力を次のフレームに自動で持ち越す仕組みはない。

## ほかの描画パスから結果を読む

`SceneView::SetupDeferredPipeline` は `WorldFieldPass` の後、ジオメトリを描く `GBufferPass` の前に `GridSimulationPass` を追加する。
利用側のパスを組み込むときは次の順でつなぐ。

1. `SceneView` が `GridSimulationPass` を作る箇所で、`AddPass` に所有権を渡す前に `get()` でポインタを取る。そのポインタを後続のパスに渡す。パスの一覧を作り直したら新しいポインタを渡す。
2. 後続のパスには描画パスの `IViewPass` とグラフに読み書きを宣言する `IRenderGraphPass` を実装する。後続パスの `Initialize` で、受け取ったポインタから `GetSimulation()` を呼び、領域を登録する。これで各パスの `Declare` より前に登録が済む。
3. 後続パスの `Declare` で `GetGridState` に領域名、格子名、出力先の `GridSimulationGridState` を渡す。**戻り値が `true` なら格子が登録されている。画像を読めるかどうかは `bValid` と `bPreviousValid` で判断する。**
4. 読む画像ごとに `RenderGraphBuilder::TryReadTexture` に公開名と `RGTextureHandle` の出力先を渡す。成功したらそのフレームの `Execute` で `RenderGraphResources::GetTexture` にハンドルを渡す。公開がなければその画像は使わない。

後続のパスが公開画像を自分のサンプラーで線形補間して読む場合は、そのパスで `IDevice::IsFormatSupported(形式, FormatUsage::SampledLinear)` を呼んで対応を調べる。

| 読む画像 | 有効性 | 名前を持つ欄 | RenderGraph の公開名 | 原点（m） |
|---|---|---|---|---|
| `Current` | `bValid` | `CurrentName` | `GridSimulation.<領域>.<格子>` | `CurrentOriginXZ`、`CurrentOriginY` |
| `Previous` | `bPreviousValid` | `PreviousName` | `GridSimulation.<領域>.<格子>.Previous` | `PreviousOriginXZ`、`PreviousOriginY` |

画像が 1 枚なら 2 つの公開名が同じ画像を指す。`GetGridState` が返す `Dimension` は格子の次元で、`Width`、`Height`、`Depth`、`CellSizeMeters` は縮小後の値である。2 次元の格子では `Depth` は 1 になる。`StepSeconds` と `Alpha` は領域の時計の値である。
「今」と「前」の原点は常に同じで、各軸の座標が最小になる窓の角を指す。3 次元の格子がない領域では `CurrentOriginY` と `PreviousOriginY` はどちらも 0 になる。

世界座標からこの原点を引き、次の式で両方の画像に使う正規化座標を求める。2 次元の画像は `sampler2D` で (u, v)、3 次元の画像は `sampler3D` で (u, v, w) を読む。

| 成分 | 求め方 |
|---|---|
| u | `(X − CurrentOriginXZ[0]) / (Width × CellSizeMeters)` |
| v | `(Z − CurrentOriginXZ[1]) / (Height × CellSizeMeters)` |
| w | `(Y − CurrentOriginY) / (Depth × CellSizeMeters)` |

画像のポインタはフレームをまたいで持ち続けない。ほかのパスが参照を持っていると、`GridSimulation` が画像を外してもメモリが空かない。

## 資源の寿命と更新を止める条件

`GridSimulation` は領域を初めて更新するフレームに画像と計算用パイプラインを作る。上限に合わせて画像を外しても、パイプラインは領域を外すか登録し直すまで保持する。パスの `Shutdown` でも全領域を手放す。
画像・シェーダー・パイプラインを作る前に、`GridSimulation` は段の `Reads` に指定した格子の形式ごとに `IDevice::IsFormatSupported(形式, FormatUsage::SampledLinear)` で線形補間に対応しているかを調べる。
どの段も読まない格子については線形補間の対応を調べない。画像を作る前に、作業用を含むすべての画像について `IDevice::IsTextureSupported` で装置の対応を調べる。
窓の移動に使う作業用の画像は `bWorldWindow` が有効な領域だけが持つ。この画像はほかのパスに公開しない。
定数・入力の置き場と、シェーダーに渡す資源をまとめた記述子セットは、毎フレーム `ViewRenderContext::FrameResources` から借りる。
[フレームの持ち主](FrameResources.md)が再利用の時期を管理するため、利用側はフレーム番号を扱わない。
ほかの計算パスと同じく、計算は描画のコマンドリストに記録する。非同期の計算キューは使わない。

| 条件 | そのフレームと再開時の動作 |
|---|---|
| 登録がない | 格子の資源を作らず、計算も画像の公開もしない |
| 主カメラと異なるカメラのビュー | 更新を省き、このパスが持つ有効な画像だけを公開する。主カメラの指定がなければ描画中のカメラで更新できる |
| 領域の `bEnabled` が `false` | 画像が残っていれば公開を続ける。止めていた間の時間は数えず、`true` に戻すと計算を再開する。画像が外れていれば、作り直せるフレームに初期化する |
| フレーム用の資源を借りられない | 記録済みの状態を保ち、次の更新で再び準備する |
| 段が読む格子のうち 1 つでも線形補間で読めない、指定の画像を 1 枚でも作れない、シェーダーを読み込めない、または資源の作成に失敗した | その領域だけを停止する。ログが有効なら停止の警告を 1 回出す。領域を登録し直すと装置の対応を再び調べ、作成を試みる |

品質に応じて負荷を下げるときは、利用側が `Settings` で `MaxStepsPerFrame` を減らすか `bEnabled` を `false` にし、`bOverrideSettings` を有効にして毎フレーム渡す。
影やレイトレーシング（RT）など、ほかの描画経路の選択には関わらない。

### 時刻の扱いに関する注意

最後に記録した時刻と `TotalTime` が同じなら、経過時間は 0 で、時計は進まず刻みも増えない。
同じ時刻でも、窓が動いたか、窓が飛んだか、`bReset` が有効かを毎回調べ、必要なら移動か初期化を記録する。
計算を記録する必要がないフレームでも、経過時間を測る時計は進む。
`TimeScale` が 0 の間や `bEnabled` が `false` の間に過ぎた時間は、設定を戻した後に数え直さない。
`MaxStepsPerFrame` が 0 の間は 1 刻み未満の余りだけを持ち越す。上限を戻しても、捨てた刻みは数え直さない。

### 仮の既定値と変更箇所

| 項目 | 仮の値 | 変更箇所 |
|---|---|---|
| 刻みと 1 フレームの刻み数の上限 | 1/60 秒、2 回 | 登録時の `DefaultSettings` またはフレームの `Settings` で `FixedStepSeconds` と `MaxStepsPerFrame` を指定する |
| 1 領域の 1 フレームの実行予算 | 1024 回 | 登録時に `GridSimulationDomainDesc::MaxDispatchesPerFrame` を指定する |
| 1 つの `GridSimulation` が持つ画像の合計の上限 | 512 MiB | `GridSimulationMemorySettings::LimitBytes` にバイト数を指定し、`SetMemorySettings` に渡す |
| 基準の升目の一辺 | 0.25 m | 登録時に `GridSimulationDomainDesc::CellSizeMeters` を指定する |

## 対応範囲

2 次元と 3 次元の格子を扱える。現時点ではこの仕組みを使う計算がまだなく、GPU 上での動作は未確認である。
