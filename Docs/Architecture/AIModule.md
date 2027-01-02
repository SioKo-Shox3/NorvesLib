# AI モジュールと地上動物の移動

地上の移動経路は、地形に沿う均一な XZ 格子をタイル単位で保持し、整数コストの重み付き A* で求める。各層のセルごとに地面の高さを一つだけ持つ 2.5D の表現である。障害物までの余裕を格子に記録し、照会する動物の半径と地形別コストを変えることで、同じタイルを複数の動物が使える。ベイク・距離変換・探索に外部のナビゲーションライブラリは使わない。

## 構成と所有権

`Library/Modules/AI/CMakeLists.txt` は C++23 の静的ライブラリ `NorvesModule_AI` を定義し、`Core` と `NorvesModule_Physics` に `PRIVATE` リンクする。CharacterBody への依存は AI → Physics の一方向である。`Public/AI` にナビの型・照会・地形ポートと操舵の Component、`Private/AI` に格子の構築、探索、操舵、四足運動への接続、描画の実装を置く。ソースは `file(GLOB_RECURSE ... CONFIGURE_DEPENDS)` で `Public/*.h`、`Private/*.h`、`Private/*.cpp` から集める。

モジュールとサービスの設計上の入口は `RegisterAIModule`、`FindAIModule`、`IAIModule::GetNavigation()` である。登録後はレジストリからモジュールを引き、そこから `INavigationService` を借りる。モジュールは `NavigationService` とその `NavGrid`、動的オーバーレイを所有する。寿命の遷移、タイルの出し入れ、経路の要求・参照・解放はすべて GameThread で行う。[IModule.h](../../Library/Core/Public/Module/IModule.h)

| 寿命の段 | AI モジュールの契約 |
|---|---|
| `Install` | Engine の参照を借りる。Engine の所有権は呼び出し側にある。 |
| `Initialize` | 組み込みプロファイルで開始し、論理パス `AI/NavProfiles.json` を読む。ファイルが無い場合や検証に失敗した場合は組み込み値を使う。 |
| 実行中 | `PathHandle` は 32 ビットの `(Index, Generation)` で経路枠を指す値型。世代 0 は無効。`IsValid()` が調べるのは世代が非ゼロかだけで、現在の枠との一致はサービスが照合する。 |
| `Shutdown` | 全要求・経路枠・タイルを破棄する。借用したサービス、点列、層番号の列、タイル参照の利用を終了する。 |

操舵側で独立に経路を保持する型は Core の [Math/PolylinePath.h](../../Library/Core/Public/Math/PolylinePath.h) にある。`Math::PolylinePath` は点列をコピーし、3 次元の累積弧長を持つ。前回の弧長と許す移動幅を `FindClosest` に渡せば、折れ線が交差する場所でも最寄り点の探索区間を絞れる。`GetLookAhead` は先読み点、`GetRemainingLength` はその弧長位置からの残り距離を返す。

## 固定ステップと移動の受け渡し

| 1 歩の順序 | その歩で行うこと |
|---|---|
| 1. World の `FixedBegin` | Transform と補間履歴を準備し、`Physics.FixedPre` が Kinematic の歩の開始位置を控える。 |
| 2. `FixedModulePre.PreFixedTick` | 全モジュールの前段を実行する。AI は `NavObstacleSystem::Step` で動く障害物の押印を更新し、`SteeringSystem::BeginStep` で要求の変更と経路の再要求を受け付け、`NavigationService::RunBudget` で探索を進め、`SteeringSystem::Compute` でその歩の操舵速度を確定する。 |
| 3. World の `FixedTick` | `Physics.CharacterFixed` が固定駆動の CharacterBody に要求を出す。要求内の `BeforeSimulation` でモーターがその歩の操舵速度を変位に写し、続く `Physics.FixedStep` が物理を進める。 |
| 4. モジュールの `FixedTick` | 物理はすでに一歩進んでいる。AI はここで位置を書き換えない。 |
| 5. World の `FixedEnd` | Transform を確定し、補間履歴を記録する。 |

Kinematic の速度は物理の一歩の中で `(現在位置 − 歩の開始位置) / dt` と求める。モジュールの `FixedTick` だけで移動すると、その変位は計算に入らず、次の歩では移動後の位置から記録が始まる。他に変位がなければ速度は 0 になる。全モジュールの前段が終わってから World の固定更新に入るため、固定駆動では AI と Physics の登録順によらず同じ歩の操舵が間に合う。可変駆動の CharacterBody は固定ステップより前の Movement または PoseFinalize で要求するため、直近に完了した固定歩の操舵速度を使う。[ApplicationProcessor.cpp](../../Library/Core/Private/Engine/ApplicationProcessor.cpp)・[PhysicsModule.cpp](../../Library/Modules/Physics/Private/Physics/PhysicsModule.cpp)

## 格子、通行条件、連結成分

`NavGridDesc` の既定は `(OriginX, OriginZ) = (0, 0)`、`CellSize = 1` m、`TileCells = 64`。セル幅は有限の正数、一辺は 1～1024 セル。各軸で `floor((位置 − 原点) / CellSize)` がセル座標になる。負の座標も負の無限大側に切り下げる。`NavTile` は同じ属性を一つの配列にまとめる構造（SoA）で、全配列が同じ添字 `localZ * TileCells + localX` を使う。`NavTile::Grid` はベイク時の格子設定（XZ 原点・セル幅・タイル一辺のセル数）を保持する。[NavTile.h](../../Library/Modules/AI/Public/AI/Navigation/NavTile.h)

| 配列 | セルに保持する値 |
|---|---|
| `Height` | セル中心の地面のワールド Y 座標（m）。経路点の高さに使う。 |
| `Flags` | `StaticBlocked`（静的な遮蔽）、`WaterDeep`（深水）、`Cliff`（段差）はどの向きでも通れない。急斜面には `SteepSlope` を付け、進む向きによっては通れるものには `DirectionalSlope` も付ける。`WaterShallow`（浅瀬）は進入コストを増やす。 |
| `SlopeQ` | 傾斜 0～90° を 0～255 に四捨五入した値。急斜面の判定には量子化前の角度を使う。 |
| `ClearanceQ` | 障害物までの余裕。`CellSize / 8` を単位に切り捨て、0～255 に収める。 |
| `GrassQ` | 草密度 0～255。0 は割増なし、255 はプロファイルで指定した草の割増全量。 |
| `Region` | タイル内の 4 連結成分を表す 16 ビット番号。遮蔽セルは 0、各成分は 1～`RegionCount`。 |
| `DirectionalClearanceQ` | 向きによって通れる急斜面を遮蔽物から外して求めた余裕。空なら `ClearanceQ` を使う。隣のタイルの急斜面で余裕だけが変わることもある。 |
| `DirectionalRegion` | 同じ条件で求めた 4 連結成分の番号（1～`DirectionalRegionCount`、遮蔽セルは 0）。空なら `Region` を使う。 |

有限の正の半径 `r` の通行しきい値は `ceil(8 * r / CellSize)` で求める。これが 255 を超えると、しきい値は 256（`kNavClearanceThresholdUnreachable`）になる。どのセルもこの値を満たせないため、A* 探索・通行判定・最寄り点検索・視線判定・コスト照会のすべてで通行不能となる。`NavTraversal::IsCellPassable` はセルの印と余裕を調べる。登りか下りに上限のあるプロファイルでは、`DirectionalSlope` の付いたセルを通行候補に含め、余裕と連結成分に `DirectionalClearanceQ` と `DirectionalRegion` を使う。ほかの遮蔽物があるセルや、余裕がしきい値に満たないセルは通れない。上限がなければすべての急斜面を除き、`ClearanceQ` と `Region` を使う。例えば既定のセル幅で半径 0.5 m なら、必要な `ClearanceQ` は 4。未読み込みのセルは通れない。[NavTypes.h](../../Library/Modules/AI/Public/AI/Navigation/NavTypes.h)

局所の連結成分は遮蔽フラグだけで決まり、半径や一歩の傾きは考慮しない。タイルの読み込み・置換・解放時には、同じ層で境界の辺を共有する非ゼロの成分同士を併合し、格子全体で番号を振り直す。`GetConnectivityRegion` の 0 は未読み込みまたは遮蔽を表す。異なるタイルの局所番号を直接比較してはいけない。また、全体番号が同じでも、半径や一歩の傾きの制限で途中を通れないことがある。

### 座標のキーと順番

セル座標 `NavCellCoord` とタイル座標 `NavTileCoord` は、符号付き 32 ビットの X と Z、符号なし 16 ビットの層番号 `Layer` を持つ。`{X, Z}` だけで作ると地表（層 0）になる。位置をセルに変換する `WorldToCell` も、層を省くと地表を選ぶ。

`NavCoordKey` の `ZX` は上位 32 ビットに Z、下位 32 ビットに X を収める。両軸で 64 ビットを使い切るため、層番号は別の欄 `Layer` に持つ。[NavTypes.h](../../Library/Modules/AI/Public/AI/Navigation/NavTypes.h)

| 順番 | 比べ方 | 使う場所 |
|---|---|---|
| キーの大小（`NavCoordKey`） | 層 → Z → X の順に符号なしのビット列として比べる。各軸で負の値は 0 以上の値より後になる。 | A* で f と h が同じ候補、部分経路の終点で距離と累積コストが同じ候補。タイルごとの探索ページの表もこのキーで引く。 |
| 座標の並び（`NavCoordLess`） | 層 → Z → X の順に比べる。Z と X は符号付きなので、負の値が 0 以上の値より先になる。 | タイル一覧、格子全体の連結成分に番号を振る順、押印するセル、最寄り点が同距離のときの選択。NVNAV のタイル表もこの順に並ぶ。 |

どちらも層を最初に比べるので、層 0 のタイルは先頭にまとまる。層 1 以上のタイルを加えても層 0 同士の順番は変わらない。経路探索と連結成分の計算では同じ層の隣接セルだけを結ぶため、層をまたぐ経路は求まらない。`AssetCook` が焼くのは地表のタイルだけである。[NavGrid.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavGrid.cpp)・[NavCooker.cpp](../../Tools/AssetCook/NavCooker.cpp)

## 静的タイルのベイク

`NavGridBaker::Bake(input, outTile)` は指定タイルを一枚生成し、成功時だけ出力を置き換える。`INavTerrainSource` の `SampleHeight`、`SampleWaterDepth`、`SampleGrassDensity` はワールド XZ で地面高・水深・草密度を返す。地形を省略すると `FlatNavTerrainSource` の平地（地面 Y = 0 m、水深 0 m、草密度 0）を使う。[NavGridBaker.h](../../Library/Modules/AI/Public/AI/Navigation/NavGridBaker.h)・[INavTerrainSource.h](../../Library/Modules/AI/Public/AI/Ports/INavTerrainSource.h)

1. タイルの四辺に最低 33 セルの余白を取る。これは量子化の上限 31.875 セル（255 / 8）に半セルを足し、整数に切り上げた幅である。`ClearanceApronCells` の既定値は 33 で、設定によって各辺 256 セルまで広げられる。余白を含む各セル中心で地形を採る。高さが非有限なら `StaticBlocked` を立てる。
2. X と Z の高さの中心差分から傾斜角を求める。片側しか使えない場合は片側差分を使う。地表の面の傾斜が得られれば、大きい方の角度を採る。`MaxWalkableSlopeDegrees`（既定 40°）を超えると急斜面になる。そのうち `AbsoluteMaxSlopeDegrees` 以下のセルには `DirectionalSlope` も付ける。この上限を超えた急斜面はどの向きにも通れない。`AbsoluteMaxSlopeDegrees` を省く（既定 0°）か `MaxWalkableSlopeDegrees` 以下にすると、すべての急斜面が通行不能になる。`AssetCook` では `max_walkable_slope_deg` で急斜面の境を決め、`absolute_max_slope_deg` で全方向を通行不能とする上限を指定する。後者は省略でき、指定する場合は前者以上、90° 以下とする。縦横の隣との高低差が `CliffStepHeight`（既定 1 m）を超えれば崖とする。水深は `DeepWaterDepth`（既定 0.6 m）以上なら深水、それ未満で `ShallowWaterDepth`（既定 0.05 m）以上なら浅瀬となる。
3. 静的障害物の XZ 足跡を押印する。`NavObstacleFootprint` は中心・二軸の半幅・Y 軸まわりの回転角で表す箱である。セルの正方形と回転した箱の重なりを分離軸（格子の 2 軸と箱の 2 軸）で調べ、境界で接するだけのセルも含めて `StaticBlocked` を立てる。セル中心の間を通る細い壁もこれで塞がる。
4. 余白を含む遮蔽セルを種として、行・列の順に厳密なユークリッド二乗距離変換を行う。中心間距離をセル単位で求め、半セルを引いて `ClearanceQ` に量子化する。計算範囲に種が一つもなければ 255 を格納する。この余白により、タイル内の `ClearanceQ` が表せる上限まで、余白の外の遮蔽セルを見落として値を過大にすることはない。
5. 余白を除いたタイルに属性を格納し、最後に 4 連結の `Region` を付ける。傾斜の量子化は地形分類時、クリアランスの量子化はタイルへの格納時に済む。[NavGridBaker.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavGridBaker.cpp)

## タイルの出し入れ(nav-tile)

- `AIModule::Install` は `kNavTilePayloadKind`（`nav-tile`）のハンドラをストリーミングシステムに登録する。`Uninstall` で登録と資産システムへの参照を解除する。
  ハンドラは地形システムの `AssetSystem` を使う。`Install`、`Initialize`、初期化済みの各 `PreFixedTick` で参照を受け取り、地形側の差し替えに追従する。
- 草原のマニフェストでは全 16 セルの `nav-tile` が同じ論理パス `Assets/Terrain/Grassland/Grassland.nvnav` を指す。
  `StartGrasslandStreaming` は地形・散布・静的コライダーとともに `nav-tile` を既知の種類としてマニフェストを読む。[Grassland.cells.json](../../Assets/World/Grassland.cells.json)
- ワーカーの `Prepare` は、論理パスの控えがないときに `AssetSystem::ResolveAsset(path, AssetKind::World)` で NVNAV 全体を読み、`ParseCookedNav` で検証する。地形から資産システムを受け取っていない場合は、ハンドラの個別ファイル用の資産システムを使う。
  最初のセルのタイルは読み込んだ全体から復元する。範囲読みできる場合は、論理パスごとに見出し・タイル表・読み出し先（個別ファイルの絶対パス、またはパッケージの読み出し要求と基点）を控え、全体のバイト列を手放す。
  `m_IndexBuildMutex` は控えの確認から初回の構築・公開までを直列化する。以後は錠を解いてから、セルに入るタイルだけを `ReadRange` で基点とタイル表の位置・長さに従って読み、`ReadNavTileFromCookedNav` で復元する。範囲読みの場所を特定できないエントリは控えを作らず、セルごとに全体を読み直す。
  `SetAssetSystem` で資産システムの参照が変わったときと、`SetAssetRoot` で個別ファイル用の資産システムを作り直したときに、すべての控えを捨てる。[NavTilePayloadHandler.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavTilePayloadHandler.cpp)
  各軸のタイル中心は `Origin + (TileCoord + 0.5) * TileCells * CellSize`。中心の X と Z がともにセル境界の半開区間 `[Min, Max)` に入るストリーミングセルが受け持つ。同じ XZ のタイルは層が違っても同じセルに入る。
  NVNAV のタイル表と `NavTile` の間では X・Z と層番号を一緒に写す。全体を読む場合も範囲を指定して読む場合も、層番号を含む座標で登録・解放する。[NavCookedTiles.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavCookedTiles.cpp)
- 草原の NVNAV が未ベイクで個別ファイルが見つからない場合（`LooseReadFailed` かつ `FileNotFound`）、論理パスごとに一度だけ警告し、タイル 0 枚で準備を終える。控えは作らず、次のセルでも同じ論理パスの解決から試す。セルの他のペイロードは読み込める。
  それ以外の資産解決エラー、NVNAV の検証失敗、対象タイルの復元失敗は `Failed` になる。
- GameThread の `CommitStep` は 1 歩に 1 タイルを `LoadTile` で登録し、座標・登録後の世代・バイト数を控える。0 枚ならその歩で完了する。
  `SetDormant` はタイルを格子に残すため、休眠中のセルも経路が横切れる。
- `UnloadStep` は 1 歩に登録記録を末尾から 1 件取り出し、格子の同じ座標が記録時の世代であればタイルを外す。後から置換されたタイルは残る。
  タイルを外すと、そこを通る確定済み経路は世代の不一致で `IsPathStale` が真になる。待機中の予算探索は格子の版が変わると探し直し、非同期要求は配送時に版を照合する。
- `GetResidentBytes` の CPU 常駐量は、準備済みまたは登録待ちの分と、登録済みで世代が今も一致する分の合計である。
  各タイルでは `Height`（float）、`Flags`・`SlopeQ`・`ClearanceQ`・`GrassQ`（各 1 バイト）、`Region`（16 ビット）のほか、値のある `DirectionalClearanceQ`（1 バイト）と `DirectionalRegion`（16 ビット）の要素のバイト数を足す。GPU 分は 0。[NavTilePayloadHandler.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavTilePayloadHandler.cpp)

## 整数コストの経路探索

`NavPathfinder::Begin` は格子の版を控え、始点と目標をそれぞれ指定の層で調べる。この判定には動く障害物を含めない。始点を通れない場合、または両端とも通れるのに格子全体の連結成分が違う場合は、展開数 0 で状態が `Failed` になる。始点と目標が同じ層の同じ通行可能なセルなら 1 点で成功する。目標が遮蔽されている場合や未読み込みの場合は探索を続ける。

探索は 8 近傍を使う。斜めに進むには、両脇の縦横セルも印・半径・動く障害物の条件を満たす必要がある。両脇に向かう傾きは調べない。真っすぐには登れない斜面も、斜めなら登れることがある。

**一歩の判定。** [`EvaluateNavStep`](../../Library/Modules/AI/Private/AI/Navigation/NavTraversal.cpp) は探索、直線の見通し、平滑化のコスト比較で共通に使う。進む先の高さから出発点の高さを引いた値を `rise`、水平距離を `distance` とする。縦横の距離はセル幅、斜めはその √2 倍。登り（`rise > 0`）と下りで、それぞれの上限角と割増率 `rate`（`ClimbExtraPer128` または `DescentExtraPer128`）を選ぶ。上限がある向きでは `grade > tan(上限角) + 0.001` なら通れない。0.001 は高さの丸め誤差を見込んだ許容差である。

```text
grade = abs(rise) / distance
base  = diagonal ? 181 : 128
water = WaterShallow ? ShallowWaterExtraPer128 : 0
grass = floor(GrassQ * GrassExtraPer128 / 255)
extra = water + grass + floor(grade * rate) + dynamic + switchback
step  = base + floor(base * extra / 128)
```

浅瀬と草、動く障害物の割増（`dynamic`）は進入先の値を使う。登りか下りに上限があり、前の一歩から向きが 90° 以上変わると、探索では `switchback` に `SwitchbackExtraPer128` を使う。それ以外は最初の一歩も含めて 0 とする。セルごとに親を一つだけ残すため、折り返しが最少になるとは限らない。`extra` と `step` はそれぞれ 32 ビット符号なし整数の最大値で頭打ちになる。上限も登り・下りの割増もなければ、高さを読まずに計算する。

**8 方向の限界。** 格子の軸に沿って一様に高くなる斜面では、真っすぐ登るときの傾斜角の正接が上限角の正接の √2 倍を超えると、斜めにも登れない。丸めの許容差を除くと、上限が 40° なら `atan(√2 × tan(40°))` で約 49.9° までとなる。ベイク時の絶対上限や段差の条件も満たす必要がある。

目標までの各軸のセル差の絶対値を `dx, dz`、小さい方を `d` とすると、オクタイル距離は `181*d + 128*(max(dx,dz)-d)`。重み ε は 1～4 に収め、`round(256 * ε)` で Q8 整数にする。既定の 1.2 は 307、非有限値も 307 になる。ヒープの比較順は `(f, h, セルのキー)` の昇順で、`h = (octile * epsilonQ8) >> 8`、`f = 始点からの累積コスト + h`。f と h がともに等しければ、上の表の `NavCoordKey` が小さい方を先に展開する。[NavBinaryHeap.h](../../Library/Modules/AI/Private/AI/Navigation/NavBinaryHeap.h)

`Step(n)` は最大 n 個を展開し、予算切れならヒープ・親・累積コストを保持して次回に続ける。探索全体の `MaxExpansions`（0 は無制限）に達した場合、または候補を使い切った場合は `Partial` となる。終点には展開済み節点のうち重みなしのオクタイル距離が最小のものを採り、同距離なら累積コスト、さらに同じなら `NavCoordKey` の小さい方を採る。始点だけの部分経路もあり得る。格子と入力が同一なら二度の探索は同じセル列を返し、展開を複数の `Step` に分けても一括実行とビット単位で一致する。[NavPathfinder.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavPathfinder.cpp)

## サービスの公開契約

| `INavigationService` の操作 | 呼び出し側が得る結果 |
|---|---|
| `LoadTile` / `UnloadTile` / `GetGrid` | 格子が空なら最初に読み込むタイルの格子設定を採用する。タイルがある間は、原点・セル幅・一辺のセル数のいずれかが異なる読み込みや置換を `Mismatch` で拒む。座標で解放し、格子は読み取り専用で借りる。置換・解放したタイルへの参照は失効する。[NavGrid.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavGrid.cpp) |
| `RequestPath` | 始点・終点・プロファイル・ε を渡し、要求を識別する `PathHandle` を受け取る。`NavPathRequestOptions` の `StartLayer` と `GoalLayer` で両端の層を指定する。既定はどちらも地表。始点の通行判定と補正では動く障害物を無視する。始点が通れなければ、同じ層の 2 m 以内で通れる最寄りのセル中心に寄せる。候補がなければ有効な枠の状態が `Failed` になる。 |
| `GetPathStatus` | `Pending`、`Succeeded`、`Partial`、`Failed`、`Cancelled` を区別する。無効または解放済みの枠は `Invalid`。 |
| `GetPath` / `GetPathLayers` | `Succeeded`・`Partial` では平滑化後の点列と各点の層番号を借りる。両方の要素数は等しく、同じ添字が同じ点を指す。全点が始点の層にある。それ以外の状態では両方とも空。 |
| `BuildPathPolyline` | 点列だけを折れ線にコピーする。点がなければ `false` を返す。 |
| `CancelPath` / `ReleasePath` | 前者は `Pending` を中止して `Cancelled` にする。後者は状態を問わず枠を返す。解放後はハンドルのコピーも借りた点列も層番号の列も使えない。 |
| `IsPathStale` | 探索で得たセル列のタイルと、確定した線分の通行や高さを調べた全タイルが対象になる。線に触れない隣のタイルも含む。層を含む座標ごとに世代と動的な版（`DynamicVersion`）を照合し、どちらかが変わると真を返す。タイルを外すと世代は 0 になる。未読み込みのタイルも世代 0 で記録するため、後から読み込んだときに変化を検出できる。探索中に対象タイルの動的な版が変わった経路は完成時点ですでに古い。[NavigationService.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavigationService.cpp) |
| `FindNearestWalkable` / `IsWalkable` | どちらも地表を調べる。前者は指定の探索半径内で XZ 距離が最小の通行可能セル中心を地面高で返す（同距離なら Z、X の昇順）。後者は指定位置のセルを通れるか返す。どちらも探索と同じ印と半径の条件を使い、動く障害物も調べる。進む向きは問わない。 |
| `NavRaycast` / `SampleCost` | どちらも地表を調べる。`NavRaycast` はセルの通行と傾きの判定で始点に最も近い当たりのセル・位置・進行割合を返す。XZ の変位がゼロなら傾きは調べない。始点が格子線上なら両側のセルを調べる（格子点では 4 セル）。`SampleCost` は指定セルに直進で入るコストを返し、通行不能なら `kNavCostImpassable` を返す。進む向きを指定しないため、傾きと折り返しの割増は含めない。[NavGridQueries.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavGridQueries.cpp) |
| `FindProfile` / `SetExpansionBudget` / `GetExpansionBudget` | 名前でプロファイルを引く。予算は固定ステップ 1 歩で展開できる節点の合計として設定・取得する。 |

**探索中の版管理。** `PreFixedTick` では最も古い要求から 1 本ずつ進める。1 本が終われば残った展開数を次の要求に渡し、予算を使い切れば次の歩に持ち越す。既定の **1500 展開は未計測の仮値**。処理中に格子の版が変わった場合、サービスは両端の層を保ち、新しい格子でセル座標を求めてから `Begin` し直す。`NavPathfinder::Step` 自体は版の不一致で追加展開せず `Failed` になる。完成後の `IsPathStale` は経路に記録したタイルごとに世代と動的な版を照合する。

**直線の見通し。** `NavGridQueries::Raycast` は線分が触れる全セルを同じ層でたどり、角や格子線では両側の通行を調べる。登り・下りの上限も割増もなければ高さは読まない。どれか一つでもあれば次の二つの条件を両方とも満たす必要がある。

1. 探索の一歩で進めること。 始点から終点まで順に通るセルの高さを補間せずに使う。格子線の反対側や終点の先に触れるだけのセルは歩数に含めない。角を通るときは斜めの一歩とする。縦と横に一歩ずつ続くときも、動く障害物を含めて両脇が通れれば斜めにまとめる。線が触れない側も調べ、片方でも塞がっていれば一歩目だけを縦横の一歩として確定し、二歩目は次の一歩とまとめられるか調べる。斜めの一歩が傾きで通れないときは二歩に分けて判定し直さない。このため、探索で通れない一歩を直線が通すことはない。
2. 線の向きに測った傾きが上限内であること。 X と Z のうち移動量の大きい方を主軸とする。始点の列から終点の列まで、各列の中心で直線を区切る。両端では必要に応じて線を最大半セル分延ばす。同じ列の中なら区間はない。各区間の高低差と線に沿った水平距離を `EvaluateNavStep` に渡す。

区切りの高さは同じ列で線を挟む 2 セルの中心から線形補間する。地形の印や幅の余裕で通れないセル、未読み込みのセル、高さが有限でないセルは除き、残った重みの合計で割る。動く障害物は補間に影響しない。最初または最後の列で使える高さがなければ、それぞれ始点または終点のセルの高さを使う。

通れない一歩の当たりは出発セルを出る位置で、`HitCell` は出発セルとする。列の間の傾きで通れない区間ではその始まりを当たりとし、始点より手前なら進行割合を 0 とする。セルの当たりより先の区間は調べない。セルの走査と区間の判定はそれぞれ 1,048,576 件を上限とし、超えたら最初の未確認位置で当たりとする。

**平滑化。** `SmoothNavPath` は隣り合うセルの中心を結ぶときも、折れ点を飛ばすときも、同じ条件で見通しを確かめ直す。直線が通れない場合や、動く障害物の割増が増える場合は折れ点を残す。

登り・下りの上限か割増がある場合は、直線と元のセル列の同じ区間を、探索と同じ一歩のコストで比べる。進入先の浅瀬・草・動く障害物の割増を足してから `EvaluateNavStep` に渡し、登り・下りの割増も含める。両方の合計から除くのは折り返しの割増だけである。直線の方が高ければ折れ点を残すため、でこぼこの地面や草・浅瀬がまだらな地面では折れ点が増えることがある。傾きの条件がなければ一歩ごとの合計は比べない。

**直線のコスト。** `outStepCost` は線が通ったときの一歩ごとの合計を返す。各セルの高さは補間せずに使う。主軸の列の中心で補間した高さは通れるかどうかの判定にだけ使う。傾きの条件がない場合と、両端が同じセルにある場合は 0 を返す。

縦横に続く二歩の組は前から順に作る。まとめられなければ一歩目だけを確定し、二歩目は次の一歩と組にできるか調べる。確定した歩は組み直さない。

傾きの条件がある場合、セルの中心は `float` に丸める前の座標に戻してから線をたどる。原点が遠くても、隣り合うセルの中心を結ぶ斜めの線は角をちょうど通り、コストは探索の一歩と同じになる。中心でない位置は渡された座標のまま使う。

縦横の二歩を斜めにまとめるときは、線が途中のセルを横切る長さを調べる。中心でない端点の座標が `float` に丸められ、線が角から僅かに外れる分を見込む。長さがセル幅の 0.01 倍以下なら、角をちょうど通る場合と同じく斜めの一歩だけを数える。このしきい値はコストの計算にだけ使い、通行判定やタイルの記録には使わない。

セル幅の 0.01 倍を超えるときは、途中のセルの浅瀬や段差を見落とさないように、次の二つのうち高い方を足す。

- 斜めの一歩のコスト。地形と動く障害物の割増には進入先の値だけを使う。
- 途中のセルを通る二歩を斜めの長さに換算した値。`(一歩目のコスト + 二歩目のコスト) × kNavCostDiagonal ÷ (2 × kNavCostOrthogonal)` を 64 ビット整数で計算し、端数を切り捨てる。

換算に使う二歩は傾きの上限を外して計算する。通れるかどうかは斜めの一歩で判定する。

例えば、傾きに上限を設けて平らで割増のない地面でセル (0,0) から (5,2) までの経路を探す。探索のコストは斜め 2 歩と縦横 3 歩で 746（2 × 181 + 3 × 128）になる。両セルの中心を結ぶ直線が格子の境界を横切るたびに縦横の一歩を足すと、7 歩で 896 となり、平らな地面でも直線が採られない。縦横の二歩を斜めの一歩にまとめると、直線も 746 になり、探索と同じ尺度で比べられる。

傾きの上限か登り・下りの割増がある場合、平滑化した各区間のコストは元のセル列の同じ区間の合計を超えず、端点を要求位置に移しても移動前の合計を超えない。したがって、仕上げた経路の合計は折り返しの割増を除いた探索のコストを超えない。この比較は格子と動く障害物の状態が探索時と同じことを前提とし、直線のコストは各セルを横切る実際の長さで測らず、探索の一歩に換算して近似する。

`FinishNavPath` は成功・部分到達のどちらにも同じ平滑化を適用する。経路が 2 点以上なら始点を要求位置に移せるか調べ、成功時だけ終点も同様に調べる。新しい線分が通れなければセル中心を残す。通れる場合は移動前後の線分で動く障害物の割増を比べ、傾きの条件があれば一歩ごとの合計も比べる。どちらかが増えるときはセル中心を経由し、要求位置と中心の間を通れる場合だけ要求位置を経路に加える。同じセル内の移動のコストは比べない。どちらも増えなければ中心を要求位置に差し替える。

確定した各線分を再びたどり、傾きで当たってもタイルの記録を続ける。角の両脇や格子線の両側に加え、斜めの一歩のために調べた反対側のセルや高さの補間で参照した隣のセルのタイルも記録する。1 セルの経路では中心を 1 点だけ返し、その点で照会する。[NavPathSmoothing.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavPathSmoothing.cpp)

見通しには方向と距離による限界がある。格子の軸に沿って真上に登れない斜面では、斜め（45°）と真上の間の向きに進むと真上への一歩が残る。その場合は線の向きの傾きが上限以下でも通れない。経路の途中から次の点へ線を引き直したときも、残りのセルの並びによって同じことが起こる。1 セル内の細かな動きによる傾きの変化は調べない。

### 経路が終点に届かなかった理由

`GetPathReason(handle)` は `Partial` または `Failed` の理由を返す。要求時の始点補正と、探索後の `FinishNavPath` では判定の順序が異なる。[NavTypes.h](../../Library/Modules/AI/Public/AI/Navigation/NavTypes.h)・[NavigationService.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavigationService.cpp)

| `ENavPathReason` | 決まり方 |
|---|---|
| `None` | `Succeeded`、`Pending`、`Cancelled`、または無効・解放済みのハンドル。 |
| `StartTileNotLoaded` | 要求時に静的に通れる始点が 2 m 以内にもなく、元の始点タイルが未読込。探索が `Failed` で終点タイルがある場合も、探索始点のタイルがなければこの理由になる。 |
| `StartBlocked` | 同じ始点判定でタイルはあるが、半径に対して静的に通れない。要求時は 2 m 以内の補正先も見つからなかった場合。 |
| `GoalTileNotLoaded` | 探索が `Partial` または `Failed` で、終点タイルが未読込。探索結果から未到達の理由を選ぶときは終点タイルの有無を最初に調べる。 |
| `GoalUnreachable` | 終点タイルはあるが部分到達に終わった場合、または探索が失敗し、上記の始点の理由にも該当しない場合。 |
| `NoPath` | 成功・部分到達のセル列を平滑化できず経路を確定できない場合。予算探索は失敗時に押印の通し番号が変わっていれば先に探し直す。非同期ジョブの失敗や未確定の結果にもこの理由を使う。 |

始点と終点の層が違い、両端が静的に通れる場合は連結成分が異なるため `Failed`（`GoalUnreachable`）になる。始点が通れて終点が静的に通れない場合は、始点の層で探索を続ける。部分経路を確定できれば状態は `Partial` で、理由は終点の層に該当タイルがあれば `GoalUnreachable`、なければ `GoalTileNotLoaded` になる。

### RequestPath の実行方式

- `NavPathRequestOptions::Execution` の既定は `ENavPathExecution::Budgeted`。オプションを省いた呼び出しも、固定歩ごとの展開予算を到着順に使う。`Async` は World のワーカーに投入する。`Owner` に Component を指定するとその Component が持ち主になり、`Owner == nullptr` はサービス所有となる。[NavTypes.h](../../Library/Modules/AI/Public/AI/Navigation/NavTypes.h)
- 非同期要求は全層の格子と動的オーバーレイの読み取り専用の写しを使う。格子の版・押印の通し番号・オーバーレイの世代がすべて同じ要求は写しを共有する。ジョブは両端の位置と探索条件 `NavPathQuery` を値で保持する。探索条件には層番号を含む両端のセル座標が入る。
  `LoadTile`・`UnloadTile`・`SetGridDesc` が成功して格子の版が変わると、サービスは共有の写しを手放す。格子から外したタイルの本体は、実行中または配送待ちのジョブがその写しを持つ間だけ残る。[NavigationService.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavigationService.cpp)
- ワーカーは専用の `NavPathfinder` で `Begin` し、`Step(4096)` を完了まで繰り返す。予算実行と同じ整数コスト・同順位の選択順で探索し、同じ `FinishNavPath` で平滑化・端点調整・理由の確定を行う。同じ格子・押印・入力が探索中も保たれれば、展開の区切りによらずセル列、経路点、各点の層番号はビット単位で一致する。[NavAsyncPathJob.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavAsyncPathJob.cpp)
- 完了通知は World の `Tick.DeliverFrameAsync` で GameThread に届く。サービスはハンドルの世代、`Pending`、実行方式、投入ごとの通し番号を照合する。格子の版が違えば、同じハンドル・持ち主のキー・優先度で最新の写しに出し直す。再投入時も予算実行に移ったときも、要求の枠に残した両端の層番号でセル座標を求め直す。Component 所有の要求は回数に上限を設けず、非同期のまま出し直す。サービス所有の要求は初回とは別に最大 4 回出し直し、それでも版が違えば予算実行に移る。押印だけの変化では出し直さず、通過タイルの動的な版のずれは `IsPathStale` で分かる。
- Component が破棄されると、World は持ち主のキーで配送を取り消す。破棄通知が `Cancelled` または `Stale` なら枠は `Cancelled` になる。`CancelPath` は待機中のジョブの通し番号を更新して World に取消を要求するため、遅れて届いた結果が枠を上書きすることはない。
- 要求時に World が未設定なら、Component 所有の非同期要求は `Cancelled` のハンドルを返し、サービス所有の要求は予算実行に入る。受付拒否（`Rejected`）と World の終了通知（`Shutdown`）でも、Component 所有なら `Cancelled` になり、サービス所有なら `Pending` のまま予算実行に移る。`SetAsyncWorld` で World が変わると、旧 World の待機中の非同期要求を取り消し、同じ扱いを適用する。
- モジュールは `Initialize` で `SetAsyncWorld` に Engine の World を渡し、`Shutdown` では `Reset` 後に World の参照を外す。`Reset` は待機中のジョブを取り消し、古い配送の受け口を切り離す。共有していた写しを手放し、要求列・枠・格子・押印を消去して使用中だったハンドルを世代で失効させる。[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)・[NavigationService.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavigationService.cpp)

## 動く障害物

`NavObstacleComponent` は `Initialize` で AI モジュールに登録され、最初の固定歩で所有 Entity の足跡を動的オーバーレイに押す。寸法はメートルで指定し、Entity の拡大率は掛けない。[NavObstacleComponent.h](../../Library/Modules/AI/Public/AI/Navigation/NavObstacleComponent.h)

| PROPERTY | 足跡への反映 |
|---|---|
| `Shape` | XZ 面の円（`Circle`）、カプセル（`Capsule`）、向き付きの箱（`Obb`）を選ぶ。 |
| `Radius`・`HalfLength` | 円とカプセルの半径、カプセルの中心線の半分の長さを指定する。 |
| `HalfExtents` | 箱の局所 X 軸・Z 軸に沿った半幅を指定する。 |
| `MinHeight`・`MaxHeight` | 所有 Entity の Y 座標を基準に足跡の下端と上端を指定する。 |
| `Mode`・`CostMultiplier` | `Block` はセルを塞ぐ。`Cost` はセルを通行可能なまま、倍率に応じて進入コストを加算する。 |

**押印と解除。** `NavDynamicFootprint::Layer` が押印する層を決める。`NavObstacleComponent` から作る足跡は既定の地表に押す。オーバーレイは層ごとにセルを区別し、セルごとに塞いでいる足跡の数とコストの加算量を持つ。`Apply` は押したセルと寄与を記録し、`Revoke` はその記録分だけ引く。足跡が重なっても他の障害物の分は残る。カウンタの上限を超える押印は全体を取り消す。格子の取り替えや `NavigationService::Reset` で全消去すると世代が進み、以前の世代の押印記録は解除時に捨てる。次の固定歩で登録中の障害物を再評価し、移動条件を満たしていなければ前回の押印の位置・向きで塗り直す。[NavDynamicOverlay.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavDynamicOverlay.cpp)

**押し直し。** `NavObstacleSystem::Step` は固定歩の `dt` を積算し、`Entity::GetTransformVersion()` で変換の変化を検出する。通常の移動では、前の押印から `MinRestampIntervalSeconds`（0.25 s）以上経ち、かつ `MinRestampDistanceCells`（0.5 セル）以上動いたときに押し直す。移動量には、上下を含む前の押印位置からの移動距離と、向きの変化を外接半径で弧長に換算した値の大きい方を使う。移動量だけ先に満たした場合は、間隔が満ちた歩で再判定する。前回の観測からの速さも上下を含む移動距離で求める。速さが `MaxStampSpeed`（3 m/s）を超える間は押印を外し、しきい値以下に戻った歩で再開する。タイルの読み込み・置換・解放で格子の版が変わったとき、オーバーレイの全消去で世代が変わったとき、または設定が変わったときは、登録中の全障害物を再評価する。公開の参照アクセサで押印のプロパティを直接書き換えた場合も、次の固定歩で前回評価した値との差を検出し、その障害物を再評価する。再評価でも、押印を今の位置・向きに移すには間隔と移動量の両方を満たす必要がある。条件がそろうまでは前回の押印の位置・向きで足跡を作り直し、押印の時刻・位置・向きは更新しない。同じ世代でセル集合・モード・コストの加算量が一致すれば押印を保ち、動的な版も進めない。初回、速すぎて押印を外した後、塗るセルが無かった後など、押印が無い障害物だけは移動条件を待たずに今の位置で塗る。足跡を `AgentPadding`（0.5 m）だけ広げ、セルの地面から `HeightBand`（2 m）までの帯が障害物の高さの範囲と重なるセルに押す。これらの設定は `IAIModule::SetNavObstacleSettings` と `GetNavObstacleSettings` で設定・取得する。[NavObstacleSystem.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavObstacleSystem.cpp)・[NavObstacleSettings.h](../../Library/Modules/AI/Public/AI/Navigation/NavObstacleSettings.h)

**経路への反映。** A* は始点セルを除いて動的な塞ぎを調べ、進入コストにセルの加算量を含める。平滑化と通行・レイ・最寄り点・コストの照会も塞ぎを参照する。

平滑化と端点の差し替えでは、線分が触れるセルの動く障害物の割増を一度ずつ足す。角だけで触れるセルも含める。平滑化では元のセル列の同じ区間と、端点の差し替えでは移動前の線分と比べる。いずれも区間の始点セルは除く。割増が増える場合は折れ点や端点のセル中心を残す。傾きの条件がある場合は、この比較とは別に、動く障害物の割増を含む一歩ごとの合計が増えないことも確かめる。

カウンタが変わると全体の通し番号が進み、その値が変更タイルの `DynamicVersion` になる。探索または平滑化に失敗したとき、この通し番号が探索開始時と異なれば、要求を `Pending` に保ち、現在の版で探し直す。`IsPathStale` が通過タイルの世代または動的な版の変化を検出すると、操舵は経路を再要求する。[NavPathSmoothing.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavPathSmoothing.cpp)・[NavigationService.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavigationService.cpp)

`--ai-nav-smoke` では、箱が始点と目標を結ぶ直線を横切る。代役は箱の `Block` の押印を避ける経路をたどる。走行中に押印を一度でも観測して目標に着くと `AI_SMOKE mode=nav result=pass` を出す。`obstacle_cells` はその時点の押印セル数、`obstacle_cells_max` は走行中の最大数である。[AINavSmokeRoutine.cpp](../../Game/GameModes/AISmoke/AINavSmokeRoutine.cpp)

**既知の限界**

- 動的な版の通し番号は `uint32_t` である。探索中に周回すると、探索開始時の番号との大小比較で変更を見落としうる。
- 余白は全エージェント共通で、既定の 0.5 m は Medium の半径に相当する。半径 1.0 m の Large は押印の縁を擦りうる。
- 可変の Tick で箱を動かし、同じフレームに固定歩が複数あると、最初の歩で速さを歩数倍に見積もりうる。その歩だけ押印が外れ、次の歩で戻ることがある。
- 版の単位はタイルである。同じタイル内で押し直すと、そのタイルを参照したすべての経路が古くなる。隣のセルの高さだけを参照した経路も対象になるため、引き直しが増える。
- 間隔 0.25 s、移動量 0.5 セル、速さ 3 m/s、余白 0.5 m、高さの帯 2 m はいずれも未計測の仮値である。

## エージェントのプロファイル

ルートは `version`（整数リテラルの 1）と `profiles`（1 件以上）の 2 項目。各要素には下の例の 4 項目が必須である。`name` は空文字・ヌル文字・重複を許さず、大文字と小文字を区別する。`radius` は float に変換しても正である 8 m 以下の有限数。浅瀬と草の割増はそれぞれ 0～1024 の整数リテラルである。全件が検証を通ったときだけ定義を入れ替える。再読み込みが失敗すれば従来の定義を保持する。

```json
{
  "version": 1,
  "profiles": [
    { "name": "Small",  "radius": 0.25, "shallowWaterExtraPer128": 64,  "grassExtraPer128": 16 },
    { "name": "Medium", "radius": 0.5,  "shallowWaterExtraPer128": 96,  "grassExtraPer128": 8 },
    { "name": "Large",  "radius": 1.0,  "shallowWaterExtraPer128": 128, "grassExtraPer128": 0 }
  ]
}
```

この 3 件が配布ファイルと組み込みに共通する仮の値である。半径は通行照会、探索、平滑化に渡すため、動物の大きさを変えても静的タイルを焼き直す必要はない。[NavProfiles.json](../../Assets/AI/NavProfiles.json)・[NavAgentProfiles.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavAgentProfiles.cpp)

次の 5 項目は省略できる。割増はいずれも基本コスト 128 あたりの追加量である。

| JSON の項目 | 範囲 | 既定値 | 意味 |
|---|---|---|---|
| `maxClimbDegrees` | 0 以上 90 未満の有限数 | 上限なし | 登りの一歩の上限角（度） |
| `maxDescentDegrees` | 0 以上 90 未満の有限数 | 上限なし | 下りの一歩の上限角（度） |
| `climbExtraPer128` | 0～1024 の整数リテラル | 0 | 水平 1 m で 1 m 登るときの割増 |
| `descentExtraPer128` | 0～1024 の整数リテラル | 0 | 水平 1 m で 1 m 下るときの割増 |
| `switchbackExtraPer128` | 0～1024 の整数リテラル | 128 | 探索で 90° 以上向きを変えるときの割増 |

上限を片方だけ指定すると、もう一方の向きには上限がない。どちらかに上限があれば、向きによって通れる急斜面も探索と照会の候補になる。割増だけを指定した場合も登り・下りの費用は加わるが、急斜面はすべて通行不能のままで、折り返しの割増は付かない。

## 操舵の純関数

操舵はワールド座標系の希望速度（m/s）を返す。地上では XZ 面に射影し、速さを検証済みの `MaxSpeed` 以下に収める。長さ 0、NaN、Inf を含む入力も数値出力は有限である。乱数、距離帯の状態、経路の進捗、軌跡は引数で受け渡し、同じ入力と状態からは同じ結果を得る。[SteeringBehaviors.h](../../Library/Modules/AI/Private/AI/Steering/SteeringBehaviors.h)・[SteeringBehaviors.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringBehaviors.cpp)

| 関数 | 希望速度と状態の契約 |
|---|---|
| `Seek` / `Flee` | 目標へ最大速で向かう、または脅威から最大速で離れる。`Seek` は距離が 0.0001 m 未満なら停止する。`Flee` は位置が重なると現在の進行方向、静止中なら +Z を選ぶ。 |
| `Arrive` / `Pursue` | 到着速度は停止半径内で 0、外では `min(MaxSpeed, sqrt(2 * MaxAcceleration * BrakingFactor * (distance - StopRadius)))`。既定の制動係数は 0.8。`Pursue` は目標の等速移動を既定で最大 1.5 s 先まで予測し、その位置へ同じ曲線で近づく。 |
| `KeepDistance` | 水平距離の判定には要求の上下端をそのまま使う（既定 6～10 m、幅 0 も可）。上端を超えれば接近、下端を割れば後退し、帯の中央を目指す。停止半径は `min(0.1 m, (0.5 − ヒステリシスの割合) × 帯幅)` とし、帯の内側で止まれるようにする。越えた端から帯幅の一定割合（既定 25%）だけ内側に戻ると保持に移り、相手の速度に合わせる。 |
| `InitializeWander` / `Wander` | 個体の固定シードで乱数列を初期化し、正の有限な `dt` でだけ前方の円上の角度を揺らす。種 0 は `0x9e3779b9` に置き換える。既定速度は最大速の半分。 |
| `PathFollow` / `IsPathFollowFinished` | 初回は経路全体、その後は前回の弧長の近くで最近点を探し、進捗 `S` は前回値と最近点の弧長の大きい方にする。先読みの弦が途中の頂点から離れすぎる角では先読みを縮め、必要なら次の頂点を狙う。途中では現在と先の接線の内積で減速し、速度倍率の下限は既定 0.3。終点には `Arrive` で近づく。空経路、または残りの弧長と終点までの水平距離がともに停止半径内なら完了。 |
| `RecordTrail` / `FollowTrail` | 先頭個体の有限な位置を初回は即時、その後は 0.25 s ごとに 64 点のリングへ記録する。1 回の呼び出しで追加するのは最大 1 点。最新点から 3 次元の弧長を逆にたどり、指定距離に達した最初の記録点（足りなければ最古点）へ `Arrive` する。 |
| `Separation` / `Alignment` / `Cohesion` | 分離は水平半径内の相手が近いほど強く離れ、水平距離が 0.0001 m 未満の相手とは、ID の組で決まる軸に沿って互いに逆向きに離れる。位置と ID の件数が異なる場合や、どちらかの ID が零または両者が同じ場合は、近傍の添字で向きを決める。操舵系は各個体の所有 Entity の ObjectId を渡す。整列は近傍の平均速度に合わせ、結合は近傍の重心に `Arrive` する。有効な近傍が空なら零速度。 |
| `CombineWeighted` | 各速度の重み付き和を操舵面と速さの上限に収める。負または非有限の重みの寄与は 0。 |

**速度と旋回の上限。** `IsFiniteVector`、`SanitizeVector`、`ToPlane`、`PlanarLength`、`SafeNormalize`、`ClampLength` がベクトルの検査・射影・長さを扱う。`SanitizeLimits` は負または非有限な上限を項目の既定値に戻す。`ApplySteeringLimits` は射影して最大速に収めた現在速度を起点に、1 歩の速度ベクトルの変化量を `MaxAcceleration * dt` 以下にする。現在と希望の水平速がともに 0.001 m/s を超えるとき、水平の向きの変化も `EvaluateTurnRate(limits, speed) * dt` 以下にする。旋回率は現在の速さと最大速の比を使い、4 個のキーを線形補間する。時間刻みが非有限または 0 以下なら起点の速度を保つ。

**地上のコンテキスト操舵。** `ContextDirection` の 16 方向は +Z から +X 側へ 22.5° 刻み。`AddInterest` は希望速度との向きの一致度と速度比から興味を求める。`AddDangerFromClearance` は先読み距離に対して不足する空きの割合を、`AddDangerFromNeighbors` は近傍の近さと向きを危険に反映する。`ResolveContext` は最小危険値から `DangerTolerance`（既定 0.05）以内の方向のうち興味が最大のものを選ぶ。候補の最大興味が `MinInterest`（既定 0.0001）以下なら最も開いた方向を選ぶ。同点は小さい添字を優先する。

既定の `bKeepExactWhenClear` では、興味で選べて最小危険値が許容値以下、かつ希望方位の両隣が候補なら、希望方位を量子化せず上限内の速さを保つ。それ以外は選んだ方向で速さに `1 - Danger` を掛ける。全方向の危険が 1、または上限適用後の希望水平速が 0.0001 m/s 以下なら停止する。

## エージェントの登録と要求

`SteeringAgentComponent` の公開設定は次の通り。[SteeringAgentComponent.h](../../Library/Modules/AI/Public/AI/Steering/SteeringAgentComponent.h)

| PROPERTY | 既定値 | 用途 |
|---|---|---|
| `Dimension` | `Ground` | 操舵面（`Ground` / `Flight`） |
| `MaxSpeed` | 6 m/s | 操舵速度の上限 |
| `MaxAcceleration` | 8 m/s² | 操舵速度の変化率の上限 |
| `TurnRateBySpeed` | (6, 4, 3, 2) rad/s | 速度比 0、1/3、2/3、1 での旋回率 |
| `NavProfileName` | `Medium` | 地上の経路・通行照会と分離半径に使うプロファイル |
| `MotorProfilePath` | `AI/Locomotion/Wolf.json` | 四足運動の論理資産パス |
| `WanderSeed` | 1 | 徘徊要求の開始時に使う種 |
| `ArchetypePath` | 空文字列 | 飛行設定・群れの重み・止まり木候補を持つ JSON の論理資産パス |

操舵系の登録簿は、個体の照合用に `SteeringAgentComponent` の非所有参照だけを保持する。登録時の重複判定と解除時の検索には、この参照を使う。`ComponentId` は公開プロパティで書き換えられるため、登録簿には保存しない。`Initialize` は個体を `AIModule` に登録し、運動プロファイルを取得する。`Ground` の個体では同じ Entity の CharacterBody への接続を試みる。`EndPlay`・`Finalize`・デストラクタはいずれもモーターの接続を外し、登録が残っていれば解除して経路枠を返す。[SteeringAgentComponent.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringAgentComponent.cpp)

各固定歩の開始時に、各 Component の所有 Entity を調べ、Engine の World に属する個体だけを操舵する。World に入る前に `AddComponent` した個体も、入った後の最初の固定歩から操舵の対象になる。所有 Entity の `ObjectId` と `EntityHandle` は固定歩ごとの近傍収集で所有者から読む。同じ Entity に `SteeringAgentComponent` が複数ある場合、操舵、近傍の格子への追加、運動、Animator への公開、デバッグ描画は先頭のものだけを対象とする。運動の層は所有者の先頭、相手の速度を読む `ReadTarget` は相手の先頭の操舵 Component を使う。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

初期要求は `Idle`。GameThread から要求を一つ渡すと、受理時に要求を置き換えて非ゼロの `Revision` を更新する。不正な位置・距離・無効なハンドルを渡した場合は `false` を返し、前の要求を保つ。

| 要求 API | 引数と動作 |
|---|---|
| `RequestIdle()` / `RequestWander()` | 主行動の希望速度を零にする、または個体のシードから徘徊を始める。 |
| `RequestArrive(target, stopRadius)` / `RequestMoveTo(goal, stopRadius)` | ワールド位置へ直接到着する（既定 0.1 m）、または地上のナビ経路に沿って移動する（既定 0.3 m）。飛行時はいずれも目標の高さを巡航の高度帯に収めて直接近づく。 |
| `RequestPursue(target)` / `RequestFlee(threat)` | Entity ハンドルで相手を指定し、予測位置を追う、または現在位置から離れる。 |
| `RequestKeepDistance(target, minDistance, maxDistance)` | 相手との水平距離を指定帯に保つ。距離は有限かつ非負で、下端は上端以下とする。 |
| `RequestFollowTrail(leader, followDistance)` | 相手の軌跡を指定距離だけ後ろから追う（既定 2 m）。 |
| `RequestPerch(perchPosition)` / `RequestPerchOn(perchEntity)` | 飛行専用。停止時の球の中心をワールド位置で指定するか、止まり木の Entity をハンドルで指定する。 |
| `RequestPerchNearest()` / `RequestTakeOff()` | 飛行専用。アーキタイプの候補から最寄りの止まり木への着陸を求めるか、停止中の個体に離陸を求める。 |

`GetRequest()` は現在の要求、`GetSteeringVelocity()` は直近の固定歩で確定した操舵速度を返す。`GetFlightMode()` と `GetFlightBankAngle()` は飛行モードとバンク角（rad）を返す。地上の `MoveTo` は成功・部分到達の折れ線を取り込み、経路が古ければ次の歩で再要求する。完走後、`Partial` は折れ線の終点へ `Arrive` する。`Succeeded` は終点と目的地の水平距離が 0.001 m 以下か、終点から目的地への `NavRaycast` が通れば目的地へ、それ以外は終点へ `Arrive` する。経路待ち・失敗・相手を解決できない場合は主行動の希望速度が零になる。地上ではどの要求にも群れの重みと速度変化の上限を適用する。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

## 近傍の格子と操舵の更新

`SteeringSystem::Compute` は正の有限な固定刻みごとに、`Gather` で `SteeringSystem::CanSteer` を満たす個体の位置と速度を集める。地上の個体には所有 Entity の原点と前回の操舵速度を使う。飛行個体には歩の開始時の掃引球の中心と、直前の飛行の歩で記録した中心の速度を使う。飛行状態をまだ初期化していない個体の速度には、前回の操舵速度を使う。`StepInput::FlightDepth` は飛行個体の所有 Entity から親をたどった段数で、地上の個体は常に 0。深さの昇順、同じ深さでは登録順に並べるため、飛ぶ親子は親が先になり、地上と最上位の飛行個体は互いの登録順を保つ。近傍の添字と `GetNeighborEntities()` の順もこれに一致する。所有 Entity は階層内で有効かつ Tick が有効で、操舵 Component は有効かつ Tick が有効で破棄予定でないことが条件となる。解決した個体がこの条件を外れたら、近傍の格子から除き、操舵速度と記録した中心の速度を零に戻す。位置・速度は X、Y、Z ごとの配列（SoA）に保持し、位置の X、Z から `Spatial::UniformGridHash` を作り直す。セル幅の既定は 8 m。全個体を同じ入力から解き終えてから各 Component に結果を書き戻すため、先に解いた個体の新しい速度が後の個体に混ざらない。

`QueryRadius(x, z, radius, out, excludeIndex)` は高さを無視し、倍精度で `dx² + dz² <= radius²` を満たす点の元の配列添字を昇順で返す。円周上の点も入り、自分の添字は指定して除ける。非有限の中心・半径や負の半径では結果は空。物理の AABB の木が衝突形状を扱うのに対し、この格子はエージェントだけを扱う。操舵の近傍は `AIModule::GetNeighborHash()` で照会でき、`AIModule::GetNeighborEntities()` の同じ添字から所有 Entity のハンドルを得られる。知覚は刺激源の位置から別の格子を構築する。`SteeringSystem` では、近傍の添字 `i` に対応する `GetNeighborEntities()[i]` と `GetNeighborObjectIds()[i]` は、その固定歩に所有 Entity から読んだ `EntityHandle` と `ObjectId` である。ECS の行がまだ無い個体も位置は格子に入り、ハンドルは無効になる。[UniformGridHash.h](../../Library/Modules/AI/Private/AI/Spatial/UniformGridHash.h)・[UniformGridHash.cpp](../../Library/Modules/AI/Private/AI/Spatial/UniformGridHash.cpp)

`Gather` は `Pursue`・`KeepDistance`・`Flee`・`FollowTrail` の相手をハンドルで解決し、位置と速度を読む。相手に `SteeringAgentComponent` があれば、`CanSteer` を満たすときは前回の操舵速度、満たさないときは零を読む。この判定で、相手を収集する順番にかかわらず同じ速度が得られる。飛行個体を相手にした場合も位置は所有 Entity の原点、前回の操舵速度は原点の変位 / dt であるため、掃引球の中心が原点からずれた相手を追跡するときはその原点を追う。相手に操舵 Component が無ければ、破棄予定でない `CharacterBodyComponent` の速度を使う。`Flee` と `FollowTrail` の計算が使うのは相手の位置だけである。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

`Solve` は地上では要求の希望速度（重み 1）と、`FlockSettings` で重み付けした分離・整列・結合の速度を `CombineWeighted` で合成し、速さを上限に収める。飛行では群れの速度だけを `CombineWeighted` で合成し、要求の希望速度と分けて `StepFlight` に渡す。分離・整列・結合の既定の重みは順に 1、0、0。整列と結合はそれぞれ重みが正のときだけ計算する。飛行個体は近傍を所有 Entity の `ObjectId` の昇順で加算する。地上では合成した速度をコンテキスト操舵の興味に渡し、16 方向のナビ照会（先読み 2～6 m）と半径 1.5 m の近傍で危険を評価し、最後に速度・旋回の上限を適用する。足元が未読み込みまたは通行不能ならナビ由来の危険は加えず、近傍の危険だけを使う。行動の選択は現在の要求の種類で決まり、行動木などの上位の決定は GR24 の範囲である。飛行時の近傍の選び方と、その希望速度から位置・姿勢を求める手順は「[飛行と群れ](#飛行と群れ)」を参照。

## 四足動物の運動と Animator への公開

`AnimalMotor` は同じ Entity の `CharacterBodyComponent::BeforeSimulation` を購読する。プレハブやシーンの読み込みでは `Initialize` が所有 Entity の `ObjectId` の採番に先行するため、ID が 0 の間は接続を保留する。所有 Entity のハンドルを取得できない場合や、体の ECS 行の作成が予約中の場合も、購読を保留する。操舵系は各固定歩の開始時に `CanSteer` を満たす地上個体の接続を確認し、所有者の `ObjectId`、操舵 Component の `ComponentId`、体の ECS 行（番号と世代）のいずれかが変われば結び直す。別の体が同じ `ComponentId` を引き継いでも、行ができた最初の固定歩で新しい体を購読する。

モーターは接続ごとに一意の番号を静的な通し番号から割り当てる。コールバックは購読時の `ObjectId` で所有 Entity を引き、操舵 Component の `ComponentId`、体の ECS 行、破棄状態、`CanSteer` に加え、接続時の番号が現在のモーターの番号と一致することを確認する。配信用にコピーされた古い呼び出しは、体が替われば行の違いで、操舵 Component が交代して再接続すれば接続番号の違いで退ける。[AnimalMotor.cpp](../../Library/Modules/AI/Private/AI/Motor/AnimalMotor.cpp)

解除時は所有 Entity の各 `CharacterBodyComponent` から、`Bind` 時の識別子で自分の購読を外す。`RemoveComponent` で所有者が先に外れた場合は、接続時に保存したハンドルを Engine の World で解決する。解決できなければ体にはアクセスしない。World の破棄中は Component の終了処理より先に Entity の行から参照が消えるため、古いハンドルは解決されず、体自身が終了処理で購読を消す。`AIModule::Shutdown` でも、登録中の各モーターの購読を外してから登録簿を空にする。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

1. `MakeIntent` は操舵の水平速が 0.001 m/s 未満なら移動入力を零にする。それ以上では速歩の上限（`Gaits[1].SpeedMax`）を超えたときだけ `bSprint` を立てる。操舵の単位方向に `min(speed / speedMax, 1)` を掛けて `LocomotionIntent::Move` に渡す。分母は通常なら速歩、スプリントなら襲歩（`Gaits[3].SpeedMax`）の上限。モデルは同じ上限を入力強度に掛けるので、平地でその場旋回をしていなければ、平滑化前の目標速は襲歩の上限まで操舵の水平速に一致する。
2. `QuadrupedLocomotionModel::Step` に Body の接地・地面法線・速度・足場速度・重力と、持ち主の向きを渡す。モデルが足場に対する観測速度、上下のしきい値、最短滞在時間から歩様を選ぶ。斜面、旋回、加減速、衝突の結果により実際の速さは目標と異なり得る。[QuadrupedLocomotionModel.cpp](../../Library/Core/Private/Locomotion/QuadrupedLocomotionModel.cpp)
3. Body の準備ができていてモデルが成功したら、`SetDesiredVelocity(Zero)` で速度入力の二重適用を防ぎ、`MoveDelta(output.PlanarDisplacement, output.DeltaYaw)` で同じ要求に水平変位と回転を渡す。両方を Body が受理したときだけ状態と出力を保存する。衝突と移動は CharacterBody が担うため、四足運動では AI 側で Kinematic の位置を更新しない。歩様表と出力も Core のモデルで共有し、AI 用の `GaitTable` や独自の `LocomotionOutput` を重ねない。
4. `PostLateTick.ModuleLateTick` は持ち主、次に直下の子の Animator を探す。`SetDriveSignals` にモデルの `Speed`・`TurnRate`・`bGrounded` と Body の `Velocity`・`GroundNormal` を渡し、名前付きパラメータ `GaitId`、`GaitWeight0`～`GaitWeight3`、`PitchAngle`、`BankAngle` を設定する。歩様の混合と姿勢をアニメ側で使えるため、再生速度だけを渡すアダプタは設けない。このフレームの Animation 群はすでに終了している。

`LocomotionProfileCache` は論理パスごとに初回だけ資産を読み、Core の `QuadrupedLocomotionParams` を共有する。空パスは既定値、読み込み・解析失敗時は既定値をそのパスに保持する。`MotorProfilePath` のプロパティ適用時はそのパスで引き直し、モジュールの終了時にキャッシュを消す。ただし、脳（`AnimalBrainComponent`）がある個体で `motion.locomotion` を指定すると、アーキタイプを読み直すたびに、同じパスでも新しい値をモーターに直接渡す。配布するオオカミのプロファイルは `locomotion.v1` で、4 歩様の速度上限 1.8、4.5、9、15 m/s を含む値は仮の調整値である。[LocomotionProfileCache.cpp](../../Library/Modules/AI/Private/AI/Motor/LocomotionProfileCache.cpp)・[Wolf.json](../../Assets/AI/Locomotion/Wolf.json)

## 飛行と群れ

飛行個体は所有 Entity の `SteeringAgentComponent` を `Dimension = Flight` にし、飛行設定を使う場合は `ArchetypePath` に論理パス（例 `AI/Archetypes/Crow.json`）を指定する。物理に参加させる個体には、組み立てる側が Kinematic の `RigidBodyComponent` と球のコライダーを付ける。`AdvanceFlight` は有効な剛体のハンドルが前回 Kinematic と確認したものと異なるときに種別を調べ、必要なら Kinematic に変更する。確認または変更に成功したハンドルを記録する。コライダーを自動で追加する処理はない。飛行中は四足の `AnimalMotor` を接続せず、地上から切り替えた際は既存の接続を外す。`CharacterBodyComponent` もある個体には、ログが有効な構成で位置更新が競合し得ることを 1 回警告する。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

**固定歩での位置と速度。** 歩の開始位置を物理と操舵の両方が使う。

1. World の `FixedBegin` で `Physics.FixedPre` が、物理で有効な Kinematic の剛体の開始位置を控える。
2. `AIModule::PreFixedTick` の `BeginStep` は要求が変わっても飛行個体の `FlightState` を引き継ぐ。モード、速度、方位、バンク、徘徊高度とその乱数状態は新しい要求でも続く。
3. `Compute` は `Gather` で各個体の開始時のワールド姿勢（`StartTransform`）を控え、飛行個体の掃引球を決める。全個体の `Solve` を終えてから飛行個体を `AdvanceFlight` で処理する。`RigidBodyComponent` があり、そのハンドルが有効なら、剛体やコライダーの有効状態・破棄待ち・形状にかかわらず、`HasStepStartPosition()` が偽の歩は待つ。待つ歩は所有 Entity に `StartTransform` を書き戻し、操舵速度と中心の速度を 0 にして現在の飛行モードとバンクを公開する。コライダーが無い、無効、形状が未設定、高さ場のいずれかである場合や、剛体が無効な場合は、物理が剛体を有効にできず、開始位置の控えがない歩が続く。ログが有効な構成では、初めて 3 歩連続で待ったときに個体ごとに 1 回だけ警告する。剛体の Component がない個体とハンドルが無効な未登録の個体は、毎歩 `StepFlight` に進む。

   `StepFlight` は掃引球の中心を動かし、高さと障害物を考慮して終点を決める。`AdvanceFlight` は位置を 0、回転を歩の後の回転、スケールを開始時の値とした変換を `GetColliderWorldSphere` に渡し、所有者の原点から球の中心へのずれを得る。物理の球を使わない個体のずれは 0 とする。中心の終点からずれを引いた原点、新しい回転、開始時のスケールを所有 Entity に書く。これにより回転は球の中心まわりになり、球は掃引した経路だけを動く。

   `SetSteeringVelocity` に渡す速度は `(終点の原点 − 開始時の原点) / dt` である。球の中心が原点からずれた個体では、中心が静止した歩でも向きやバンクの変化で原点が動けば、その変位が操舵速度に入る。最初の歩で配置時の回転が飛行の姿勢に変わる場合も同じである。操舵系は自分と群れの近傍に使う中心の速度を `(中心の終点 − 開始時の中心) / dt` として別に記録する。原点だけの変位はこの速度に含まれない。掃引の照会に失敗した歩と、物理の球から新しい回転でのずれを得られなかった歩は、飛行状態を歩の前に戻し、所有 Entity に回転を含む `StartTransform` を書き戻して操舵速度と中心の速度を 0 にする。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)・[RigidBodyComponent.h](../../Library/Modules/Physics/Public/Physics/RigidBodyComponent.h)
4. `Physics.FixedStep` は `ReconcileActiveStates` が無効な剛体の控えを破棄する前に、`UpdateKinematicVelocities` で使用中のすべての Kinematic の剛体の速度を更新する。その歩の開始位置の控えがあれば `(現在のワールド位置 − 開始位置) / dt`、なければ 0 とする。飛行中に球のコライダーを無効にした歩も、剛体の速度は操舵速度と一致し、以後の待機中はどちらも 0 になる。物理で有効な Kinematic の剛体は、`IntegrateDynamics` が積分時点のワールド位置で速度を求め直すため、その剛体より先に積分された Dynamic の親の移動も速度に含む。[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)・[PhysicsModule.cpp](../../Library/Modules/Physics/Private/Physics/PhysicsModule.cpp)

**高度帯とバンク。** 巡航時の高度帯は `INavTerrainSource::SampleHeight(x, z)` に `MinAltitude`、`MaxAltitude` を足した範囲である。既定の `EngineNavTerrainSource` は Engine の `TerrainSystem::SampleGround` を使い、高さが得られなければ 0 m を返す。GameThread から `IAIModule::SetFlightTerrainSource(source)` で差し替えられる。呼び出し側が地形を外すまで保持し、`nullptr` で既定へ戻す。巡航は水平速度で先読みした地点の下限も使って上昇を促し、終点の XZ で高さを制限する。離着陸・停止中は最低高度を 0 m に緩め、地面から掃引球の中心まで、掃引と同じ半径分の高さを確保する。掃引半径が `MaxAltitude` を超える場合も半径はそのままとし、`ConstrainHeight` は中心の高さを帯の上限に収める。バンクの目標は水平速と旋回率から `atan(水平速 × 旋回率 / 9.81)` で求める。右旋回を正とし、角度は `±MaxBankAngle`、1 歩の変化量は `BankRate × dt` までとする。[IAIModule.h](../../Library/Modules/AI/Public/AI/IAIModule.h)・[EngineNavTerrainSource.cpp](../../Library/Modules/AI/Private/AI/Flight/EngineNavTerrainSource.cpp)・[FlightController.cpp](../../Library/Modules/AI/Private/AI/Flight/FlightController.cpp)

**前方の掃引。** `Gather` は登録済みで破棄待ちでない剛体の `RigidBodyComponent::GetColliderWorldSphere` に `StartTransform` を渡し、物理の球のワールド中心と半径を使う。コライダーの有効状態は問わない。球を取得できない場合は所有者の原点を中心とし、飛行設定の `BodyRadius` に開始時のスケール成分の絶対値の最大を掛ける。スケールに非有限の成分があれば等倍の半径を使う。`Solve` での自分の位置、群れの近傍と高さの帯の判定、`FlightState::Position` には、この掃引球の中心を使う。飛行状態の初期化後は、自分と近傍の速度にも掃引球の中心の速度を使う。

`AdvanceFlight` は掃引球の半径を `BodyRadius` として `StepFlight` に渡す。先読み、実際の移動、高度補正、止まり木への位置合わせは、いずれも歩の開始時の中心からこの球を掃引する。物理の球があれば、始点で触れた面から離れていくかどうかも、その球の接触法線で決まる。地面からの中心の最低の高さと、止まり木の手前で着陸を許す距離にも同じ半径を使う。自分の Entity、トリガー、静的でない物体、HeightField を除き、当たりを距離の近い順に調べる。`AvoidObstacles` が掃引を省くのは予定変位が厳密に 0 のときだけである。最初は予定変位に `速さ × AvoidLookAheadTime` を足して先読みし、当たる面の内向き速度を除いて法線側に避ける。次に実際の移動方向を `AvoidSkin` 分だけ長く掃引し、当たればその隙間を残す位置まで変位を縮める。開始時に食い込んでいる場合や隙間が取れない場合は、法線に沿って離れる成分だけを採る。回避後の高度補正では `SweepPath` が始点から補正先まで `AvoidSkin` の余裕を含めて掃引し、塞がれていれば回避の終点を保つ。止まり木への位置合わせでは `SweepToPerch` が歩の始点から止まり木までの全距離を掃引する。[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)・[RigidBodyComponent.h](../../Library/Modules/Physics/Public/Physics/RigidBodyComponent.h)

物理照会の取得上限は初回 8 件（`kInitialSweepHits`）。`Success` の結果から、始点で接触していて（`bStartPenetrating` が真、または距離が `GeometrySweepSettings::DistanceTolerance` の 1e-4 m 以下）、かつ法線と進行方向の内積が正の当たりを飛ばす。残った最初の当たりの距離・法線・開始時の食い込みを写して `Hit` を返す。すべて飛ばした場合、取得件数が上限未満なら `NoHit` を返す。上限まで埋まっていれば、その先の障害物を見落とさないよう上限を倍にして同じ照会を繰り返す。上限は `UINT32_MAX` で打ち止めとし、その件数がすべて離れていく接触で埋まった場合は `Failed` を返す。

物理照会が `NoHit` を返せば掃引の結果も `NoHit` とする。`Success` なら上記の規則で当たりを調べる。`m_SceneQuery` がない場合と、照会結果が `NoHit`・`Success` 以外の場合（`Unavailable`、`NotReady`、`IterationLimit` など）は `Failed` を返す。いずれかの掃引が `Failed` なら、`StepFlight` は飛行状態を歩の開始時に戻し、始点と速度 0 を返す。この歩は `bProbeFailed` が立ち、`bObstacleHit` は偽となる。[SceneQueryFlightProbe.cpp](../../Library/Modules/AI/Private/AI/Flight/SceneQueryFlightProbe.cpp)・[FlightController.cpp](../../Library/Modules/AI/Private/AI/Flight/FlightController.cpp)

AI は固定歩ごとに飛行用の probe を Engine の `SceneQuery` に結ぶ。物理の照会先が未接続なら `SceneQuery::ExecuteQuery` は `Unavailable` を返すため、飛行個体は進路を確認できず、掃引する歩は始点に留まる。障害物の照会を省いて飛ばすには、`StepFlight` の `probe` に `nullptr` を渡す。[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)・[SceneQuery.cpp](../../Library/Core/Private/Scene/SceneQuery.cpp)・[FlightController.cpp](../../Library/Modules/AI/Private/AI/Flight/FlightController.cpp)

**離陸と止まり木。** 止まり木の位置は止まったときの掃引球の中心を表す。飛行個体の `RequestArrive` と `RequestMoveTo` の目標も、掃引球の中心が目指す位置である。`RequestPerch` は指定したワールド位置を使う。`RequestPerchOn` は毎歩、指定 Entity の `FlightPerchComponent::LocalOffset` をワールド座標に変換する。印が無ければその Entity のワールド位置を使う。`RequestPerchNearest` は要求を取り込んだ時点の掃引球の中心（物理の球を取得できなければ所有者の原点）からアーキタイプの候補までの 3 次元距離を比べ、同距離なら配列の先頭側を選ぶ。候補が空か、指定 Entity を解決できないときは `Hold` を使う。[FlightPerchComponent.h](../../Library/Modules/AI/Public/AI/Flight/FlightPerchComponent.h)・[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

| モード | 移り方 |
|---|---|
| `Perched` | 初期の地上高が `MinAltitude / 2` 未満なら停止、それ以外は巡航から始める。離陸要求、群れの速度を含まない飛行希望速度が 0.001 m/s を超えた場合、または止まり木要求で始点と止まり木の双方の高さを補正した後の距離が `PerchArriveRadius` を超えた場合に `TakingOff` に入る。静止を続ける歩でも高さの補正が必要なら `AvoidSkin` の余裕を含めて補正先まで掃引し、届く場合だけ移動する。 |
| `TakingOff` | `TakeoffClimbSpeed` と `MaxClimbRate` の小さい方を上昇の希望速度にする。巡航帯の下限に達すれば `Cruising` に入る。近い止まり木へは着陸開始の水平半径内で、進入高度に達するか、到着半径内の真上で止まり木以上の高さに達すれば直接 `Landing` に移れる。 |
| `Cruising` | 止まり木を指定すると、その上方 `LandingApproachHeight` の進入点を巡航帯に収めて目指す。止まり木までの水平距離が `LandingStartRadius` 以下なら `Landing` に入る。 |
| `Landing` | 水平距離が `PerchArriveRadius` に収まるまでは進入高度を保つよう補正し、下降速度を `LandingDescentSpeed` 以下にする。終点から止まり木までの 3 次元距離が `PerchArriveRadius` 以下になると、歩の始点から止まり木までの全距離を掃引する。当たりがなければ球の中心を止まり木に置いて `Perched` に移る。始点で食い込まず、止まり木までの残りが許容距離 `min(1 mm, BodyRadius, PerchArriveRadius)`（`BodyRadius` はこの歩の掃引半径）以内で当たれば、球の中心を始点から当たりの距離だけ進め、その接触位置で `Perched` に移る。許容距離より手前で当たるか、始点で食い込んでいれば、`Landing` のまま回避の終点を保つ。止まり木の位置で掃引球が静的な面にこの許容距離を超えて食い込むと着陸を完了できず、回避の隙間を保って待つ。水平な面に止まらせるには、止まり木を面から掃引半径だけ上に置く。着陸要求を取り消した場合や、新しい止まり木が着陸開始の水平半径外にある場合は、現在の高度に応じて巡航か離陸に戻る。 |

**群れの範囲。** 既定では分離だけが効く（分離 1、整列 0、結合 0）。地上と空は同じ XZ 格子から自分を除き、同じ `Dimension` の個体だけを選ぶ。`FlockSettings::Radius` は水平半径で、既定の 0 なら地上は `max(1 m, 2 × profile.Radius)`、空は 3 m。空ではさらに高さの差の絶対値が `HeightBand`（既定 2 m）以下の相手に絞る。飛行時は `FlightCommand::FlockVelocity` に群れの合成速度を渡す。止まり木へ向かう間は群れの速度を加えない。それ以外の巡航では、要求に応じた希望速度（徘徊・高度維持では上下速度も）を決めた後に群れの速度を 3 次元で加え、`MaxSpeed` に収めてから地形に応じた高度補正を行う。離陸中は水平成分だけを加えて速さを制限し、上昇の希望速度は離陸設定から決める。分離の強さは空でも水平距離で決まる。整列には近傍の速度の平均を使い、飛行状態を初期化した個体は掃引球の中心の速度、地上の個体と飛行状態が未初期化の個体は前回の操舵速度を使う。[FlockSettings.h](../../Library/Modules/AI/Private/AI/Steering/FlockSettings.h)・[SteeringBehaviors.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringBehaviors.cpp)

**アーキタイプの JSON。** ルートはオブジェクトで、必須の `schema` は文字列 `ai.steering-archetype.v1`。`flight`、`flock`、`perches`、`perception` は省略できる。`flight` があれば省略した欄に `FlightParams` の既定値を使う。節ごと省略すれば、速度・加速度・旋回率には Component の設定を使う。`bodyRadius` は球のコライダーを取得できない個体の等倍での半径で、所有者のスケールを掛けて使い、物理に登録した剛体の所有者に球のコライダーがあればその球の中心と半径で掃引する。`perches` の各位置は止まったときの掃引球の中心を表す。

| 節 | 受け付けるキーと値 |
|---|---|
| `flight` の高度・速度・姿勢 | `minAltitude`、`maxAltitude`、`cruiseAltitude`、`maxSpeed`、`minAirSpeed`、`maxAcceleration`、`turnRateBySpeed`（数値 4 個）、`maxClimbRate`、`maxDescentRate`、`maxBankAngle`、`bankRate` |
| `flight` の回避・離着陸・徘徊 | `bodyRadius`、`avoidLookAheadTime`、`avoidSkin`、`altitudeLookAhead`、`takeoffClimbSpeed`、`landingApproachHeight`、`landingStartRadius`、`landingDescentSpeed`、`perchArriveRadius`、`wanderAltitudeRate` |
| `flock` | 分離・整列・結合の重み `separation`、`alignment`、`cohesion` と、近傍の `radius`、`heightBand` |
| `perches` | ワールド座標 `[x, y, z]` の配列。各要素は数値 3 個で、負の座標も使える。 |
| `perception` | `eyeHeight`（任意）は所有 Entity の原点から目までの高さ（m）。0 以上の有限値を指定する。 |

読み込み側は UTF-8 JSON の構文、入れ子の深さ（最大 16）、キーの重複・未知のキー、各値の型と配列長を検査する。数値は float の範囲に収まる有限値で、座標以外は非負とする。省略欄を既定値で補った上で `minAltitude < maxAltitude`、`minAltitude ≤ cruiseAltitude ≤ maxAltitude`、`0 < maxBankAngle < π/2`、正の `maxSpeed`・`bodyRadius`・`perchArriveRadius` を求める。違反が一つでもあれば設定全体を退ける。配布するカラスの高度帯 4～40 m、巡航高度 12 m、群れの重み 1.5・0.6・0.4 を含む値は仮の調整値である。[SteeringArchetype.cpp](../../Library/Modules/AI/Private/AI/Archetype/SteeringArchetype.cpp)・[Crow.json](../../Assets/AI/Archetypes/Crow.json)

飛行は地形高と局所の障害物照会で進める。3 次元の経路探索、層をまたぐ経路探索、翼のアニメーションは対象外である。飛行する親子を同じ固定歩で子、親の順に動かす場合も対象外である。子の操舵速度を確定した後で親の移動が子のワールド変位に加わり、子の操舵速度と物理が求める速度が一致しない。

## 知覚のモデル

草と風は GameThread でポートを通して読む。どちらの Engine 実装も参照先を借りる。

| ポート | 既定の値 | Engine 実装 |
|---|---|---|
| `IGrassFieldSource::QueryGrassPath` | 草なし。`GrassPathSample` の透過率 `Transmittance` は 1、草の先端の最大高さ `MaxTopHeight` は −∞ | `EngineGrassFieldSource` は `Vegetation` の枯れ度マップと `grass.opacityScale` を `GrassField::QueryOcclusion(a, b, stepMeters, pDryness, opacityScale, &maxTop)` に渡し、透過率と先端の最大高さを得る。 |
| `IWindSource::SampleWind` | 無風。風速は零ベクトル | `EngineWindSource` は `EnvironmentSystem` が解決した `WindParameters`（`Resolve().Wind`）を使い、ワールド位置と描画と共通の風の時計を `EvaluateWind` に渡して風速（m/s）を得る。 |

**視覚（`VisionModel`）。** 目から対象の各点までの可視度を求め、その最大値を採る。

```text
visibility = grassTransmittance * terrainClear * angleWeight * distanceWeight
```

`terrainClear` は地形が視線を遮ると 0、通れば 1。視野の縁と最大距離に近づくと、それぞれの重みが滑らかに 0 まで下がる。`FieldOfViewEdgeDegrees <= 0` または `FadeStartMeters >= MaxDistanceMeters` なら調整値が不正なため、可視度は 0 になる。
`GrassField::QueryOcclusion` は密度・草丈・GR42 の種別表の `Opacity` から、視線に沿って光学的厚さ `τ` を積分する。倍率付きの多重定義は `τ` に `grass.opacityScale` を掛けてから指数関数を一度だけ適用し、透過率 `exp(-τ * grass.opacityScale)` を返す。2 引数版と 4 引数版の透過率は `exp(-τ)` である。
草のある各積分点で、地面の高さに枯れ度を反映した草丈を足し、その最大値を `MaxTopHeight` とする。`VisionModel` は目の高さが `MaxTopHeight` 以上なら `grassTransmittance` を 1 とし、それより低ければ照会で得た透過率を使う。

枯れ度は `QueryOcclusion` の積分の中で一度だけ反映する。描画と共通の `GrassEffectiveDryness` でマップと植生層の基礎枯れ度の大きい方を採り、種別の `DensityScale` と `HeightScale` に向けて密度・草丈の倍率を補間する。
遠景の帯で草丈を潰す処理は描画に限る。踏み倒し（GR44）は GPU の場だけに記録され、CPU から読めないため、知覚の透過率には含まれない。

**聴覚（`HearingModel`）。** 音響経路の利得と、開けた場所での可聴半径から得た閾値との差を線形の聴覚量に換算する。

```text
excessDb = GainDb - ThresholdDb
amount = 10^(excessDb / 10) * WindFactor * MaskingFactor
intensity = 1 - exp(-amount)
```

`WindFactor` は音源から聞き手へ向かう水平風の成分で増減し、設定の上下限に収める。雨音によるマスキングは、音響評価器の騒音床と受音レベルから求める。音クラスがマスキング免除（`bExemptFromMasking`）なら `MaskingFactor = 1` とし、騒音床は結果の `NoiseFloorDb` に記録する。
`HearingModel` は `amount >= 1` のとき `bAudible` を真とし、聴覚量が大きいほど音源方向の誤差の上限を小さくする。知覚者とプレイヤー向けのヒントは、`intensity` に聞き手の聴覚感度を掛けた強さが正なら、`bAudible` にかかわらず音を刺激として採る。`stimulus.minHearingStrength` を正の値に設定したときだけ、その下限に満たない音を除く。

**嗅覚（`SmellModel`）。** 源の強さを `S`、水平距離を `d` とする。平滑化した水平風速の `smoothstep` を重みに、無風の濃さ `S * exp(-d / Lcalm)` と次の風の分布を補間する。風下方向の符号付き距離を `a`、風の軸からの横距離を `c` とする。匂いの濃さは雨の影響を受けない。

- 風下（`a >= 0`）では、煙の濃さ `S * exp(-a / L_down) * exp(-c² / (2σ²))` を使う。幅 `σ = base + spread * a` は風下ほど広がる。
- 風上（`a < 0`）では、濃さは `S * UpwindFactor * exp(-d / L_up)` となる。

**気づき（`AwarenessIntegrator`）。** 刺激の強さ `I` を 0～1 に収め、気づき `a` を時間刻み `dt`（秒）で更新する。個体の感度はこの積分の増加項だけに掛ける。

```text
a = clamp(a + (Gain * I * Sensitivity - Decay * (1 - I)) * dt, 0, 1)
```

`Suspicious` と `Alert` は昇格の保留を別々に持つ。各段階の閾値に達するまでの時間を、閾値と積分前の気づきの差を増加率で割って求める。その時点から、シードと反応回数で決まる遅れを数える。更新開始時にすでに閾値以上なら、更新の先頭から数える。`Suspicious` への昇格を待つ間も、`Alert` の閾値に達すればその遅れが進む。閾値からヒステリシス幅を引いた値を下回ると、その段階からの降格または保留解除が即座に起こる。
閾値に達してから更新の終わりまでの時間も遅れに算入するため、更新間隔の分だけ余計に待つことはない。たとえば初期値 `a = 0`、`I = 1`、感度 10、`Gain = 1.5` なら、`Alert` の閾値 0.8 に約 0.053 秒で達する。遅れ 0.3 秒、ジッター 0、`dt = 0.2` 秒なら、開始から 0.4 秒の更新で `Alert` に昇格する。
位置を伴う刺激が途絶えて `MemorySeconds` が経つと、最終既知位置を忘れる。

調整値は `Assets/AI/PerceptionTuning.json` にあり、同梱値も組み込みの既定値も仮の値である。`LoadPerceptionTuningFromAssetFile` は指定の項目を既定値に重ね、検証に成功したときだけ `PerceptionTuning` を更新する。`vision.fieldOfViewEdgeDegrees` は有限の正の値だけを受け付ける。
`AIModule::Initialize` は論理パス `AI/PerceptionTuning.json` を読み、`PerceptionService` に調整値を渡す。読み込みや検証に失敗した場合は組み込み値で初期化する。[PerceptionTuning.json](../../Assets/AI/PerceptionTuning.json)

## 知覚の処理

`AIModule` が `PerceptionService` を所有し、ゲームは GameThread で `IAIModule::GetPerception()` から `IPerceptionService` を借りる。依存は行動から知覚へ向かう（GR22 → GR24）。知覚は感覚ごとの刺激と対象への気づきを記録し、それを読んだ側が行動を選ぶ。`AIModule::Shutdown` は登録・記憶・騒音を消去し、借用中のポートとヒントの出力先への参照を外す。[IPerceptionService.h](../../Library/Modules/AI/Public/AI/Perception/IPerceptionService.h)・[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)

### 知覚者と刺激源の Component

どちらも `Initialize` で AI モジュールに登録する。サービスは登録時に Component への非所有参照だけを保持し、固定歩ごとに Engine の World に属する Entity の各型の先頭 Component を読む。`EndPlay`・`Finalize`・デストラクタで登録を外す。

知覚者を所有する Entity の `ObjectId` が 0 以外に決まった最初の固定歩で、`GatherListeners` がその番号に対応する記憶を作り、更新の順番を決める `PerceptionScheduler` に知覚者を登録する。登録中のどの知覚者にも対応しなくなった記憶は、その固定歩のうちに消し、該当する番号を `PerceptionScheduler` からも外す。番号 0 はプレイヤー向けのヒントの更新に使う。

| Component | 欄と既定値 |
|---|---|
| `PerceiverComponent` | アーキタイプの論理パス `ArchetypePath` は空文字列。目の高さ `EyeHeight` は `perception.eyeHeight` で指定でき、既定は 0.7 m。`FieldOfViewDegrees` は視野の全角 120°。`VisionSensitivity`・`HearingSensitivity`・`SmellSensitivity` は各 1、希望更新周波数 `UpdateHz` は 8 Hz。 |
| `StimulusEmitterComponent` | 原点から測った 3 可視点の高さは、立位の `StandingPointHeights` が (0.3, 0.6, 0.9) m、伏せの `PronePointHeights` が (0.1, 0.2, 0.3) m。既定は立位で、`SetProne` で切り替える。匂いの強さ `ScentStrength` と動きの騒音係数 `MovementNoiseCoefficient` は各 1。 |

`GatherListeners` は知覚者の記憶を作る固定歩と、`PerceiverComponent` の `ArchetypePath` が変わった固定歩にだけ、指定のアーキタイプを調べる。`perception.eyeHeight` があれば、その値を `EyeHeight` に書き込む。パスが空のとき、アーキタイプを読み込めないとき、目の高さを省略したときは現在の値を保つ。パスを変えない限り、後から書き換えた値をそのまま使う。目の位置は所有 Entity のワールド座標の Y 成分に `EyeHeight` を足して求める。骨の位置は使わない。

### 体に属するコライダー

固定歩ごとに知覚者と刺激源の体を調べる。所有 Entity とその子孫からコライダーの有効なハンドルを重複なく集め、最初のコライダーをその体の代表とする。破棄待ちの Entity とその子孫は除く。子孫に別の `PerceiverComponent` か `StimulusEmitterComponent` があれば、その Entity 以下を別の体として扱う。

外部から騒音を渡すときは、刺激源の体に属するどのコライダーを `NoiseEvent::SourceCollider` に指定しても、視覚・嗅覚と同じ持ち主を特定できる。聞き手と発生源の `ObjectId` が同じで 0 以外なら、その音を候補から除く。聞き手の体に属するコライダーから出た音も除く。

### 固定ステップと予算

1. `AIModule::PreFixedTick` は動的障害物の更新、操舵の `BeginStep`、経路探索の `RunBudget`、操舵の `Compute` の順に進み、最後に `PerceptionService::Step(dt)` を呼ぶ。サービスは刺激源の位置・姿勢・匂い・接地面と、聞き手の目の位置・向き・感度を集める。刺激源の現在の XZ 座標から格子（`UniformGridHash`）を作り、視覚と嗅覚の候補を探す。格子の探索半径には、視覚の最大距離と嗅覚の探索半径のうち大きい方を使う。
2. 動きの騒音は、前の固定歩からの移動距離を `dt` で割った速さから求める。接地面の主・副の `NoiseLevelDb` を混合し、接地情報が無ければ 0 dB とする。速さが下限以上なら、開けた場所での可聴半径は `min(maxLoudnessMeters, metersPerSpeed × 速さ × MovementNoiseCoefficient × 10^(NoiseLevelDb / 20))`。半径が正ならその源の騒音と寿命を更新する。外部の騒音は `INoiseSink::Submit` が有限の位置、正の有限な半径と寿命（`NoiseEvent::Lifetime`、秒）を受け取る。動きの騒音も外部の騒音も、その歩の知覚とヒントの処理後に残り寿命から `dt` を引き、期限切れを取り除く。足音の再生と騒音の列は音声側の担当で、列から知覚へ騒音を渡す窓口が `INoiseSink` である。
3. `PerceptionScheduler` は知覚者の希望周波数を既定で 5～10 Hz に収め、所有 Entity の `ObjectId` で最初の期限をずらす。プレイヤーのヒントも番号 0 の参加者として `MaxUpdateHz` で同じ列に入る。同じ歩で期限を迎えた参加者は番号順に列の末尾へ加わる。各更新の開始時に対象と感覚の組を確定し、対象、感覚、同種の騒音の発生順で並べる。
4. 配り役は 1 回の番で、固定歩の残り予算に収まる組を最大 `PairsPerTurn` 組（既定 8、仮）まで配る。未完の参加者は続きの位置を保って末尾へ戻り、同じ歩で再び番を得ることもある。次の組が残り予算に収まらなければ、その歩を終える。1 組だけで歩の全予算を超える場合は、まだ何も配っていない歩で単独に取り、その参加者について初回に警告する。
5. レイ予算には物理と地形の両方を数える。聴覚 1 組の見積もりは、音響評価器の区間数を n（最大 24）として、静的形状に 1 本、地形に往復 2n 本、草に n 標本。視覚は最大距離未満の可視点ごとに地形と固体へ各 1 本を見込む。草の標本数は草場の積分と同じく、各点までの単精度の距離を刻みで割って切り上げる。有限で正の距離では 1～2^20 標本とし、刻みが 0 以下なら 0.5 m を使うので、草を照会した点の見積もりは実際の標本数と一致する。視野・視野の端の幅・減衰の開始距離・最大距離・刻み・地形の余裕のいずれかが非有限、端の幅が 0 以下、または減衰の開始距離が最大距離以上なら、草は 0 標本と見込む。1 組の予算上限には、最大距離未満の点で生じる単精度の丸めを覆うため、距離の上界に 2^-20 の相対的な余裕を持たせる。嗅覚はどちらも 0。調整値の読み込みは、最大費用の 1 組を 1 歩で扱えない設定を拒否する。コードから直接渡された予算が足りない場合は、サービスが必要な値まで引き上げて警告する。
6. 視覚は草・地形・視野・距離から点ごとの可視度を求め、正の点をすべて固体の照会に回す。聴覚は音響経路と風から強さと方向の不確かさを求める。`stimulus.minHearingStrength` の既定値は 0 で、聴覚の採用下限は無効。`EvaluateHearingStimulus` は下限に正の値を設定したときだけ、感度を掛けた後の強さが下限に満たなければ 0 にする。

   採用下限が有効な場合、`ComputeHearingSearchRadius` は強さが下限に届く水平距離の上界を求める。計算では遮蔽もマスキングもないものとし、風の係数には最大値を使う。可聴半径を `R`、基準距離を `m`、水平距離を `d`、距離による振幅利得を `g` とする。`g(max(R, m))` が利得の下限 `1e-6` を上回るとき、聴覚量の上界は `(max(g(d), 1e-6) / g(max(R, m)))² × windFactorMax`。採用下限と感度から必要な聴覚量を逆算し、この上界から距離を求める。強さ・聴覚量・利得・距離の単精度の丸めで候補を落とさないように余裕を取る。音の大きさと感度が正の有限値なら、探索半径は 0 にならない。採用下限が無効のときや、丸めの余裕を引いた下限より感度が低いときは、全件走査を示す値を返し、音を刺激として採るかどうかは個別に評価する。

   知覚者とプレイヤー向けのヒントのどちらでも、動きの騒音を探すときは格子を使わず、すべての刺激源について寿命の残った騒音を調べる。刺激源が移動しても、音の発生位置は変わらない。動きの騒音と外部の騒音は、音ごとの可聴半径 `R` と種類ごとの基準距離 `m` から探索半径を求める。全件走査の場合を除き、発生位置から耳までの水平距離が探索半径以内の音に候補を絞る。知覚者は目の位置を耳の位置として使う。既定では聴覚の採用下限が 0（無効）なので、探索半径は全件走査を示す 2000 m となり、それより遠い音も候補に含める。例えば下限を 0.05 に設定した場合、感度 1、`windFactorMax = 1.6`、`m = 1` m、`R = 80` m なら、探索半径は約 447 m（`R` の約 5.6 倍）。

   嗅覚は平滑化した風と源の強さから濃さを求め、感度を反映した強さが `stimulus.minSmellStrength`（既定 0.05、仮）未満なら捨てる。嗅覚の探索半径は源の強さの最大値と聞き手の感度を使い、無風・風上・風下・横風の各項の上界が採用下限に届く距離から求める。採用の判定で濃さと強さが単精度に丸められて下限に届く分の余裕も含める。源の強さと感度が正の有限値なら、探索半径は 0 にならない。匂いが弱く、距離 0 でも採用下限に届かずに上界が 0 になることがある。この場合は全件走査を示す値を返し、匂いを刺激として採るかどうかは個別に評価する。源の強さと感度がともに 1 なら、既定の探索半径は約 212 m。

   嗅覚と聴覚の探索半径は倍精度で求める。水平距離の上界を有限に絞れない場合や、上界が 2000 m 以上になる場合は、全件走査を示す `kMaxStimulusSearchRadiusMeters` を返す。嗅覚では丸めの余裕を引いた濃さの下限が正にならないときや、上界が 0 になるときもこの値を返す。嗅覚モデルの調整値が無効な場合や、検知濃度か採用下限が正の有限値でない場合も同じ扱いとする。聴覚では採用下限が無効のとき、風の係数の最大値が正の有限値でないとき、`g(max(R, m))` が利得の下限（−120 dB）以下のとき、または利得が下限でも刺激を採りうるときにもこの値を返す。個別の騒音にこの値が返れば、水平距離で候補を絞らない。嗅覚の探索半径がこの値以上の場合、視覚の最大距離が有限でない場合、または格子の探索半径が `float` の最大値を超える場合は、知覚者もプレイヤー向けのヒントも格子を使わず、水平位置が有限な登録済みの刺激源を全件走査する。各感覚の強さは 0～1 とし、視線を一括で解決してから、全組を処理し終えた知覚者の記憶を確定する。[PerceptionService.cpp](../../Library/Modules/AI/Private/AI/Perception/PerceptionService.cpp)・[PerceptionScheduler.cpp](../../Library/Modules/AI/Private/AI/Perception/PerceptionScheduler.cpp)・[StimulusEvaluation.cpp](../../Library/Modules/AI/Private/AI/Perception/StimulusEvaluation.cpp)

### 固体の遮蔽

`LineOfSightQuery` は目から可視点の少し手前までのレイを `SceneQuery::ExecuteBatch` にまとめて渡し、前の物理ステップのスナップショットを読む。トリガーと高さ場は除く。`IgnoreColliders` の除外枠には自分の体のコライダーを先に入れ、残りに対象の体のコライダーを入れる。合わせて最大 4 個を除外できる。

自分と対象のコライダーがすべて除外枠に収まるときは `RaycastClosest` を 1 本、収まらないときは `RaycastAll` を 1 本使う。`RaycastAll` では、除外枠からあふれたコライダーがすべて手前にあっても、その先の固体を 1 つ検出できるように、`MaxHits` をあふれた数 + 1（上限 `UINT32_MAX`）にする。どちらの場合も、自分と対象以外の固体に 1 つでも当たれば視線は遮られ、当たらなければ視線は通る。

固体の照会に使うレイは可視点 1 つにつき常に 1 本で、固定歩のレイ予算の見積もり（可視点 1 つにつき地形 1 本、固体 1 本）と一致する。

視線が遮られたときの透過率は 0、通ったときは 1。物理が未準備・利用不能、または照会に失敗した視線は `AssumedVisible` として透過率 1 を使う。照会の失敗理由が変わったときと、判定が再開したときにログを出す。可視度が正の各点について「可視度 × 透過率 × 視覚感度」を求め、その最大を対象の強さとする。最大が正なら、その点を最後に見た位置として記憶する。同じ強さでは可視点の添字が小さい方を選ぶ。[LineOfSightQuery.cpp](../../Library/Modules/AI/Private/AI/Perception/LineOfSightQuery.cpp)

### 知覚の記憶

`PerceptionMemory` はサービスが知覚者ごとに保持し、Entity への書き戻しは行わない。`FindMemory(perceiverObjectId)` で借りた記憶は次の固定ステップまで有効で、未登録または初回更新の完了前は `nullptr`。[PerceptionTypes.h](../../Library/Modules/AI/Public/AI/Perception/PerceptionTypes.h)

知覚の更新を始めるときに、知覚者の目の位置と対象の位置を一緒に記録する。最後に完了した更新で使った目の位置が `ObserverPosition`、両者の位置を記録してからの秒数が `SinceObservationSeconds` である。`SinceUpdateSeconds` はその更新が完了してからの秒数を表す。[PerceptionService.cpp](../../Library/Modules/AI/Private/AI/Perception/PerceptionService.cpp)

対象の順は `ObjectId`、コライダーの `Index`、`Generation` の昇順とする。刺激源の Entity に結び付かない騒音は `ObjectId = 0` と発生源コライダーで識別する。

| 配列 | 並びと内容 |
|---|---|
| `Stimuli`（`PerceivedStimulus`） | 対象順、同じ対象では `Vision`・`Hearing`・`Smell` の順。同じ対象・感覚の最も強い刺激を残し、強さ・最終既知位置・最後に感じてからの秒数・方向の不確かさを持つ。同じ強さの騒音は先に発生したものを採る。 |
| `Targets`（`PerceivedTarget`） | 対象順。各対象の最も強い感覚を気づきの積分に使い、気づきの値と段階、最終既知位置、その刺激からの経過秒数を持つ。 |

### プレイヤー向けのヒント

ゲームが `PlayerHintSink` を所有し、`SetPlayerHintSink` でサービスに貸す。毎フレーム `SetListener` で聞き手の耳の位置・識別子・聴覚と嗅覚の感度を、`SetCameraBasis` でカメラの前方と右方向を渡す。破棄前に `SetPlayerHintSink(nullptr)` で外す。刺激の評価には知覚者と同じ `EvaluateHearingStimulus`・`EvaluateSmellStimulus` を使い、聞き手自身の音と匂いを除く。

聞き手の体にはその固定歩に刺激源か知覚者として集めたコライダーを使う。該当する体がなければ、持ち主の Entity を探し、その Entity と子孫から同じ規則で集める。`ObjectId` が 0 以外なら `World::FindEntityByObjectId` で検索し、コライダーだけを指定した場合はワールドの木をたどる。破棄待ちの Entity とその子孫は検索から除く。持ち主が見つからなければ、渡された有効なコライダーだけを聞き手の体として扱う。[PerceptionService.cpp](../../Library/Modules/AI/Private/AI/Perception/PerceptionService.cpp)

番号 0 の番で聞き手・風・刺激を控え、知覚者と共通の予算で配られた組を評価する。全組が完了した時点で公開する。開始時に聞き手が無効なら追跡と風の平滑を消し、貸し先があれば空の結果を渡す。聞き手を登録・解除したとき、または `ObjectId` か `Collider` が異なる聞き手に交代したときは、世代を進めて公開中のヒントを消し、耳の位置・感度だけの更新では世代を保つ。サービスは各 `Step` で配り役を進める前に、貸し先の差し替えと聞き手の世代の変化を照合する。変化があれば今の貸し先が公開中のヒントを消す。貸し先を替えたときや元に戻したときは、以前の貸し先と世代番号が同じでも消す。また、旧更新の候補・追跡状態・風の平滑化状態を消し、番号 0 の古い仕事を待ち行列から外す。番号 0 はその歩の期限判定で末尾に並び、番が来ればその歩から新しい聞き手の更新を始められる。

音と匂いは種類と対象（`ObjectId` とコライダー）で突き合わせ、それぞれ最も強い候補を取る。強さは指数平滑化し、水平方向は前回の方位角から今回の方位角までの最短の差を強さと同じ時定数で補間する。ちょうど反対なら X 軸から Z 軸へ回る向きを選ぶ。強い順に最大 3 件を選び、下限未満と、強さを上限で飽和させて等間隔に切り捨てた結果が 0 のものを除く。方位はカメラの前を 0、右回りを正として最も近い区画に丸める。カメラが回れば次の刺激評価を待たず方位を更新する。公開する `SourceId` は持ち主の `ObjectId` を使う。Entity の無い源では最上位ビットを立て、続く 31 ビットにコライダーの `Index`、下位 32 ビットに `Generation` を格納する。公開範囲は `GetSamples()` で読む `HintSample`（種類・方位・強さ・源の番号）までで、画面表示は含まない。[PlayerHintTracker.cpp](../../Library/Modules/AI/Private/AI/Perception/PlayerHintTracker.cpp)・[PlayerHintSink.cpp](../../Library/Modules/AI/Private/AI/Perception/PlayerHintSink.cpp)

### 知覚処理の調整値

以下は `AI/PerceptionTuning.json` の同梱値と組み込みの既定値で、いずれも未計測の仮の値である。

| 節 | 項目と既定値 |
|---|---|
| `service` | 固定歩のレイ予算 `raysPerStep = 64` 本、草の標本予算 `grassSamplesPerStep = 4096`。更新周波数は `minUpdateHz = 5` Hz～`maxUpdateHz = 10` Hz。 |
| `noise` | 係数 1・表面 0 dB・速さ 1 m/s での可聴半径は `metersPerSpeed = 4` m。発生の下限 `minSpeed = 0.2` m/s、動きの騒音の寿命 `movementLifetimeSeconds = 0.25` 秒、半径の上限 `maxLoudnessMeters = 80` m。 |
| `stimulus` | 嗅覚感度 1 で強さ 1 に達する濃さ `smellDetectionConcentration = 0.1`、嗅覚の強さの採用下限 `minSmellStrength = 0.05`、聴覚の強さの採用下限 `minHearingStrength = 0`（0 で無効、仮）、固体レイを可視点の手前で止める距離 `solidRayClearanceMeters = 0.02` m。 |
| `hint` | 方位を `bearingSectors = 16` 分割し、強さは上限 `strengthMax = 1` を `strengthLevels = 8` 等分した刻みに切り捨てる。平滑化の時定数 `smoothingSeconds = 0.3` 秒、丸める前の強さの下限 `minStrength = 0.05`。 |

### 開発ビルドの一覧と描画

Debug と RelWithDebInfo では、どのシーンでも F9 を押すと `IAIModule::LogVisibleWithoutCollision()` が現在のワールドを調べ、`VISIBLE_WITHOUT_COLLISION count=<件数>` をログに出す。階層内で無効な Entity や破棄待ちの Entity は、その子孫も含めて調べない。描画用のデータを作れないメッシュも対象外とする。

対象は有効な描画境界球の半径が下限（既定 0.5 m）以上の可視メッシュ。`MeshComponent` は `BuildMeshProxy` が作った描画データの境界を使う。`MegaGeometryComponent` は専用の `BuildMegaGeometryProxy` で描画データを作り、その境界を使う。`SkinnedMeshComponent` は現在の姿勢から求めた境界を使う。

各 Entity について、自分と子孫、および親をたどった祖先の Entity が直接持つ `ColliderComponent`（祖先のほかの子は含めない）の有効なハンドルを集める。描画境界球との重なりをトリガーと高さ場を除いて照会し、集めたハンドルのどれかに当たればそのメッシュは一覧から外す。親にコライダー、子にメッシュを置く配置でも、子の描画境界球が親の固体形状に重なれば一覧から外れる。Entity の無いコライダーや他の物体だけに当たったメッシュ、所有する有効なハンドルが無いメッシュは候補に残る。照会できない場合と、所有形状を見つける前に当たりの上限（256 件）に達した場合は未確認として載せる。件数は Entity ごとに数え、先頭 64 件までの詳細をログに出す。Entity を持たない草や岩のインスタンス描画は一覧の対象外である。[VisibleWithoutCollisionAudit.cpp](../../Library/Modules/AI/Private/AI/Perception/VisibleWithoutCollisionAudit.cpp)

`IAIModule::SetPerceptionDebugDrawEnabled(true)` で知覚の描画を有効にする。既定は無効。`--ai-perception-smoke` では入場時に知覚の描画を有効にし、退場時に無効に戻す。`PreFixedTick` で視線を 0.25 秒保持し、`LateTick` で始点がカメラから XZ 半径 60 m 以内のものを描く。赤は固体による遮蔽、黄は物理が判定できず見える扱い、緑は視線が通り強さが正、灰は通っても強さが 0 の視線。音源が同じ半径内にあれば可聴半径を水色の円で、目が半径内にあれば視野の両端を白線、平滑化した風向を青線で示す。[PerceptionDebugDraw.cpp](../../Library/Modules/AI/Private/AI/Perception/PerceptionDebugDraw.cpp)

### 知覚のスモーク場面

`--ai-perception-smoke` では入場時に `SetPerceptionDebugDrawEnabled(true)` を呼び、退場時に `SetPerceptionDebugDrawEnabled(false)` を呼ぶ。場面には高さ 1.2 m の合成の草場と、+X 方向に 3 m/s の一定の風を使う。判定は知覚者の記憶にある対象の段階で行う。視覚の場面では 8 m 先の対象が伏せている 4 秒間は `Unaware` を保ち、立ってから 6 秒以内に `Suspicious` 以上に達することを求める。嗅覚の場面では同じ匂いの源から 20 m 離れた風下の個体が準備完了から 8 秒以内に `Suspicious` 以上に達し、風上 20 m の個体は観測終了まで `Unaware` を保つことを求める。結果行は `AI_SMOKE mode=perception result=pass` に観測値、または `AI_SMOKE mode=perception result=fail` に失敗理由が続く。[AIPerceptionSmokeRoutine.cpp](../../Game/GameModes/AISmoke/AIPerceptionSmokeRoutine.cpp)

## 動物の行動と好感

### 個体の登録と固定ステップ

動物の Entity に [AnimalBrainComponent](../../Library/Modules/AI/Public/AI/Behavior/AnimalBrainComponent.h)（脳）を付け、`ArchetypeName` に体や行動の設定名を指定する。対象を割り当てる枠をスロットと呼ぶ。`SetTarget` で `Leader` などの名前を付けて最大 4 枠まで使える。脳は個体の状態（`AnimalBrainState`）を持ち、判断を AI モジュールに任せる。

脳は初期化時に AI モジュールへの登録を試みる。World 内で脳のデータを置く行（ECS の行）がまだ無い場合や、World の外で所有者が未初期化の場合は、行が付くまで登録を待つ。所有者とその子孫（部分木）を World から外すと、脳の行が外れた時点で登録も外れる。部分木を World に戻して脳に行が付くと、再び登録する。

`RemoveComponent` で脳を取り外した場合も、所有者の Entity を削除した場合も、脳が所有者から外れた時点で登録が外れる。World の外でも同じで、`ObjectHeap` が管理する脳も回収を待たない。[AnimalBrainComponent.cpp](../../Library/Modules/AI/Private/AI/Behavior/AnimalBrainComponent.cpp)

[AIModule](../../Library/Modules/AI/Private/AI/AIModule.h) が次の 3 つを所有する。公開する部品と型は [Public/AI/Behavior/](../../Library/Modules/AI/Public/AI/Behavior/)、読み込みと更新の実装は [Private/AI/Behavior/](../../Library/Modules/AI/Private/AI/Behavior/) に置く。登録と更新は GameThread で行う。

| 型 | 役割 |
|---|---|
| [BehaviorFactoryRegistry](../../Library/Modules/AI/Public/AI/Behavior/BehaviorFactoryRegistry.h) | 行動名と生成関数を対応付ける。各個体の状態機械はこの表を使い、行動を実行する状態ごとに `IBehavior` を 1 つ生成する。 |
| [AnimalArchetypeCache](../../Library/Modules/AI/Private/AI/Behavior/AnimalArchetype.cpp) | 設定（アーキタイプ）を名前で、行動の定義をファイルの論理パスで共有する。 |
| [BrainSystem](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp) | 登録された個体の状態を借り、同じ Entity の操舵と知覚の部品に設定を反映する。個体ごとに行動を決め、操舵の要求と表情を更新する。 |

行動の `Enter`、`Update`、`Exit` から自分や他の個体の脳を外してよい。`BrainSystem` はその呼び出しが戻るまで、判断に使う状態を保つ。脳が外れた後にその個体の行動が返した出力は、操舵にも、視線を含む表情の更新にも使わない。

登録を外すとき、`BrainSystem` は所有者が有効なうちに後片付けを済ませる。脳が出した操舵の要求が残っていれば、その要求を終了して待機に切り替える。最高速度を基準値に戻し、群れの設定の上書きと視線の指定を解除する。

行動の終了処理（`Exit`）は後片付けを済ませてから呼ぶ。`Exit` では所有者の Entity を削除してよい。取り外しの通知から戻った後もエンジンが所有者を使うため、通知中は `Exit` の呼び出しを保留する。`Exit` には取り外す直前に保存した自分のハンドル、位置、前方の向きを渡す。

部品の終了時に `Exit` が保留中なら、その場で呼ぶ。部品が残っていても、`BrainSystem` は次の固定ステップの初めに保留中の `Exit` を呼ぶ。判断中に脳を外した場合は、同じ固定ステップで判断を終えた後、表情を更新する前に保留分を処理する。`BrainSystem` をリセットするときも、残っている `Exit` を呼ぶ。[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)・[BrainStep.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainStep.cpp)

`AIModule::PreFixedTick` の順は判断 → 操舵 → 知覚。`BrainSystem::Step` が前の固定ステップまでに公開された知覚の記憶を読み、今回の固定ステップの操舵に要求を渡す。操舵速度が決まった後に知覚を更新する。[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)

`BrainSystem` は固定ステップごとに、脳を持つ Entity から個体番号（`ObjectId`）を読み直す。プレハブなどで部品の初期化後に番号が割り当てられる場合、番号が 0 の間は設定を読み込まず、判断もしない。番号が変わると、新しい番号に合わせて初回の判断時刻をずらし、行動と視線に使う乱数の種を決め直す。

判断は個体ごとに 10 Hz で、初回の時刻を個体番号に応じて 0.1 秒未満の範囲でずらす。予定時刻の早い順、同時なら個体番号の小さい順に処理する。1 固定ステップの上限（既定 32 体）を超えた個体は予定時刻を変えずに次の歩に持ち越す。判断に使う経過時間は初回が 0.1 秒、以後は前回からの秒数（上限 1 秒）。表情は判断の番を待つ個体も含め、読み込み済みの全個体で毎固定ステップ更新する。[BrainStep.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainStep.cpp)

判断中や設定の再読み込み中、終了処理中に、行動の `Enter`、`Update`、`Exit` から `ReloadAnimalArchetypes` や `ReloadArchetype` を呼ぶと、再読み込みを予約する。`OnPropertyApplied` で `ArchetypeName` の変更を受け取った場合も同じである。予約した再読み込みは同じ固定ステップで判断を終えた後、表情を更新する前に行う。ただし、固定ステップの外で予約した分は次の固定ステップの初め（判断の前）に行う。予約した再読み込みの最中に行動からさらに予約した分は、次の固定ステップに回す。予約時の戻り値は `ReloadAnimalArchetypes` が `0`、`ReloadArchetype` が `true` で、読み込みの成否はまだ分からない。

`ArchetypeName` プロパティに名前を直接代入すると、`BrainSystem` は次の固定ステップの初めにその名前で再読み込みを予約する。判断を始める前に個体ごとに登録を確かめ、登録が残っている個体にだけ設定を適用する。[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)

### 黒板に書く値

[Blackboard](../../Library/Modules/AI/Public/AI/Behavior/Blackboard.h) は知覚や行動の値を名前で共有する個体ごとの表である。キーは `Core::Identity`、値は型を記録した共用体 `BBValue`。型は `None`（未設定）、`Float`、`Int`（32 ビット符号付き）、`Bool`、`Vector3`、`Entity`（`Core::EntityHandle`）。型別の読み取りは型が一致したときだけ成功する。数値比較用の `TryGetNumber` は `Float` と `Int` のどちらも `double` で返す。

`BrainSystem` は判断のたびに次の値を書く。`<slot>` はスロット名で、例えば `Target.Leader.Distance` は `Leader` までの水平距離を表す。対象を入れ替えたときや `ClearTarget` で外したときは、その枠の `Perception` と `Target` のキーを消す。

| キー | 型 | 意味 |
|---|---|---|
| `Perception.<slot>.Visible` | `Bool` | 視覚の刺激の強さが正で、刺激からの経過時間が 0 か。 |
| `Perception.<slot>.Strength` | `Float` | その対象から受けた各感覚の刺激の強さの最大値（0～1）。 |
| `Perception.<slot>.Awareness` | `Float` | 対象に気づいている度合い（0～1）。 |
| `Perception.<slot>.LastKnownPos` | `Vector3` | 最後に分かったワールド位置（m）。位置が不明ならキーを消す。 |
| `Perception.<slot>.HasLastKnownPos` | `Bool` | 最終既知位置を使えるか。 |
| `Perception.<slot>.SinceSeconds` | `Float` | 最後に対象を感じてからの秒数。記憶に無ければ `1e6`。 |
| `Target.<slot>.Distance` | `Float` | 判断時の自分の位置から対象の最終既知位置までの水平距離（m）。不明なら −1。 |
| `Target.<slot>.Speed` | `Float` | 最終既知位置の変化から求めた対象の水平の速さ（m/s）。 |
| `Target.<slot>.ApproachSpeed` | `Float` | 観測ごとに測った自分と対象の水平距離が縮まる速さ（m/s）。近づく向きが正。 |
| `Target.<slot>.StillSeconds` | `Float` | 同じ対象の速さが 0.2 m/s 未満で続いた秒数。 |
| `Target.<slot>.Entity` | `Entity` | 割り当てた対象のハンドル。 |
| `Noise.Heard` | `Bool` | 判断に使う経過時間内に強さが正の音を聞いたか。 |
| `Noise.Strength` | `Float` | そのうち最も強い音の強さ（0～1）。聞こえなければ 0。 |
| `Noise.Bearing` | `Float` | その音の方位（rad、−π より大きく π 以下）。正面が 0 で右回りが正。位置が不明なら 0。 |
| `Noise.Position` | `Vector3` | その音の推定位置（m）。音が無いか位置が不明ならキーを消す。 |
| `Affinity.Trust`、`Affinity.Fear`、`Affinity.Curiosity`、`Affinity.Familiarity` | `Float` | 更新後の信頼、恐れ、好奇心、慣れ（各 0～1）。 |
| `Affinity.DistanceMin`、`Affinity.DistanceMax` | `Float` | 好感から求めた距離帯の下限と上限（m）。 |
| `Self.TimeInState` | `Float` | 今の行動を始めてから前回の判断までの秒数。 |
| `Self.Speed` | `Float` | 自分の操舵速度の水平成分の大きさ（m/s）。操舵の部品が無ければ 0。 |

`Target.<slot>.Speed` と `Target.<slot>.ApproachSpeed` は判断時に知覚の記憶が新しくなっているときだけ計算する。同じ観測を使う間は前の値を保つ。判断時刻から [PerceptionMemory](../../Library/Modules/AI/Public/AI/Perception/PerceptionTypes.h) の `SinceObservationSeconds` を引くと、自分と対象の位置を記録した時刻が分かる。知覚の処理が数ステップにまたがっても、どちらの計算にも前回と今回の記録時刻の差（秒）を使う。

前回と今回の観測で同じ対象が見えていれば、対象の水平移動量をこの時間差で割って `Speed` を求める。接近速度（`ApproachSpeed`）には、各観測で記録した自分の目の位置から対象までの水平距離を使う。前回の距離から今回の距離を引き、同じ時間差で割る。

初回の観測や、前回か今回のどちらかで対象が見えなかった場合は、両方の値を 0 にする。見失っている間の移動は再び見えたときの速さに含めない。対象の Entity が存在すれば、見失っている間も `StillSeconds` は増える。[BrainStep.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainStep.cpp)

### 階層状態機械と遷移条件

行動は「C++ の状態 + JSON の遷移」で記述する。遷移条件を再コンパイルせずに調整でき、[IBehavior](../../Library/Modules/AI/Public/AI/Behavior/BehaviorTypes.h) を実装すればビヘイビアツリーやスクリプトも行動として組み込める。

[BehaviorMachine](../../Library/Modules/AI/Private/AI/Behavior/BehaviorMachine.cpp) は [TStateMachine](../../Library/Core/Public/GameMode/TStateMachine.h) を親と子の 2 段に使う。子を持たない状態を葉と呼び、葉だけが行動を実行する。例えば `Calm/Follow` では親が `Calm`、葉が `Follow` で、子を持たない `Afraid` は親自身が葉になる。

1. 黒板を更新し、親の遷移を記述順に評価する。現在の状態から別の状態へ移る条件が最初に成立したところで遷移を要求する。親の要求が無いときだけ、現在の親の中で子の遷移を同じように調べる。
2. 各段の更新の先頭（安全点）で、保留中の要求を受け付けた順に適用する。親を替えるときは子 → 親の順で終了（`Exit`）し、新しい親 → 初期の子の順で入る（`Enter`）。子だけを替えるときは親を保つ。初回は初期状態への要求から始める。
3. 葉に入ると経過時間を 0 に戻す。今回の経過時間を加えて葉の `Update` を呼び、`BehaviorOutput` を受け取る。

行動が `BrainContext::RequestState` で指定した遷移先は最後の 1 件だけを残す。`Update` が終わってからまず現在の親に属する子から、次に親の一覧から名前を探し、次の判断の安全点で適用する。どちらにも無い名前は警告して捨てる。

遷移条件（述語）は `{"key":"Target.Leader.StillSeconds","op":">=","value":4}` のように書く。`key` は空でない文字列。`value` が有限の数値なら `<`、`<=`、`==`、`>=`、`>`、`!=`、真偽値なら `==`、`!=` を使える。`and`（すべて）か `or`（いずれか）だけをキーとするオブジェクトに、条件を 1 件以上並べた配列を渡せる。入れ子は合わせて 16 段まで。結果が決まれば残りを調べない。黒板に無いキーの比較は `!=` でも偽。型が合わない比較も偽で、同じ比較について最初の 1 回だけ警告する。[BehaviorPredicate.cpp](../../Library/Modules/AI/Private/AI/Behavior/BehaviorPredicate.cpp)

### 組み込みの行動と操舵の要求

[組み込みの 6 行動](../../Library/Modules/AI/Private/AI/Behavior/BuiltinBehaviors.cpp) は、指定したスロットが無ければすべて待機（`Idle`、姿勢は `Stand`）を返す。スロット名を省くと先頭の対象を使う。以下の距離帯は好感から求めた範囲を指す。

| 行動 | 移動・姿勢・視線の出力 |
|---|---|
| `Follow` | 対象が見えるか最後に感じてから 5 秒未満なら、対象を見ながら `KeepDistance` で距離帯を保つ。速度は表の接近倍率を使う。ハンドルが無効でも最終既知位置があれば、距離帯の下限を停止半径として `MoveTo` で向かう。それ以外は待機する。 |
| `KeepDistance` | `Alert` で対象を見て、距離帯の上限を新たな下限にする。幅は元の幅と 2 m の大きい方、接近倍率は最大 1。ハンドルが無効なら警戒したまま待機する。 |
| `Flee` | 身をすくめ（`Cower`）、速度倍率 1 で対象から逃げる（`Flee`）。ハンドルが無効ならその姿勢で待機する。 |
| `Wait` | その場で待機し、対象が見えていれば視線を向ける。待機を始めて 4 秒以上たつと座る（`Sit`）。 |
| `Wander` | 速度倍率 0.5 で歩き回る（`Wander`）。 |
| `Investigate` | 状態に入った時点の最終既知位置、無ければ聞こえた音の位置を目的地にする。`Alert` で目的地を見ながら倍率 0.7 の `MoveTo` で向かう。距離帯の下限と 0.5 m の大きい方を停止半径とし、半径内か目的地が無いときは待機する。 |

`BrainSystem` は出力の `GoalKind` に応じて [SteeringAgentComponent](../../Library/Modules/AI/Private/AI/Steering/SteeringAgentComponent.cpp) の `RequestIdle`、`RequestMoveTo`、`RequestKeepDistance`、`RequestFlee`、`RequestWander` を呼ぶ。初回は必ず要求を送り、操舵の部品が替わったときも送り直す。

操舵の部品は要求を受理するたびに要求の版（`Revision`）を更新する。脳は自分の要求が最後に受理されたときの `Revision` を記録し、操舵の部品が今持つ値と違えば、同じ内容でも要求を送り直す。例えば、設定の再読み込み中に `Exit` が操舵を待機に切り替えると `Revision` が変わるため、次の判断で同じ行動に戻るとその要求を送り直す。

部品と `Revision` が同じなら、脳は同じ内容の要求を繰り返し送らない。要求の種類が変わったときか、最後に受理された要求と比べて次の違いがあるときだけ送り直す。

- `MoveTo` は目的地が 0.5 m 以上動いたとき、または停止半径が変わったとき。
- `KeepDistance` は対象が替わったとき、または距離帯の下限か上限が 0.1 m 以上変わったとき。
- `Flee` は対象が替わったとき。

要求を拒否されたら待機を要求する。速度倍率（`SpeedScale`）は要求を出し直すかどうかにかかわらず、判断のたびに 0.1～2 に収めて基準の最高速度に掛ける。緊急度（`Urgency`）は操舵に渡さない。[BrainStep.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainStep.cpp)

`ArchetypeName` を空にしたときや、指定した設定を読み込めずに行動が止まったときは、脳が最後に出した操舵の要求がまだ有効な場合だけ待機に切り替える。指定した名前の設定がない場合や、行動を作れない場合がこれに当たる。脳の要求より後に操舵の部品が別の要求を受理していれば、その要求を保つ。[SteeringAgentComponent.h](../../Library/Modules/AI/Public/AI/Steering/SteeringAgentComponent.h)

`BrainSystem` は設定を再読み込みしても、脳が最後に出した操舵の要求の記録を次の要求まで保つ。再読み込み直後、次の判断の前に `ArchetypeName` を空にして行動を終えた場合も、その要求がまだ有効なら待機に切り替える。[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)

### 好感と距離・表情の関係

各個体は好感を表す 4 つの値、信頼（`Trust`）、恐れ（`Fear`）、好奇心（`Curiosity`）、慣れ（`Familiarity`）を持つ。`SetAffinityBaseline` で個体の基準値と現在値をまとめて指定できる。数値のゲージは表示せず、対象との距離や動き、表情に反映する。

判断のたびに `behavior.affinitySubject` で指定した対象との距離や、周囲の音に応じて値を変える。変化量には判断の経過秒数を掛ける。距離の判定には更新前の距離帯を使う。

| 出来事 | 値の変化 |
|---|---|
| 見えている対象との距離が閾値を超える速さで縮まる | 閾値を超えた分に比例して恐れが増し、信頼が下がる。 |
| 見えている対象が距離帯の中にいる | 信頼と慣れが増す。 |
| 見えている対象が距離帯の下限より近い | 恐れが増す。 |
| 音が聞こえる | 対象が見えるかどうかにかかわらず、最も強い音の強さに比例して恐れと好奇心が増す。 |

出来事を反映した後、各値と基準値の差を半減期ごとに半分にし、結果を 0～1 に収める。[AffinityModel.cpp](../../Library/Modules/AI/Private/AI/Behavior/AffinityModel.cpp) の `AffinityBehaviorMap` は、信頼の値を挟む 2 行の間で各項目を線形補間する。恐れが `fear.threshold` 以下ならそのまま使い、閾値を超えると `fear.row` に近づける。閾値から `fear.full` までを 0～1 に換算した値を `t` とし、恐れの行の重みを `t²(3 − 2t)` とする。`full` 以上では恐れの行で完全に上書きする。

例えば [Quadruped.json](../../Assets/AI/Archetypes/Quadruped.json) では、恐れが 0.55 以下のとき、信頼 0 で 10～16 m、信頼 1 で 2～4 m を好む。恐れが 0.85 以上なら信頼にかかわらず 14～22 m になる。同じ表から接近時の速度倍率、視線の重み、見つめる時間とそらす時間の範囲、対象に対する体の向き、尾と耳の姿勢、頭を下げる度合いも求める。

### 表情と Animator への受け渡し

[AnimalExpressionState](../../Library/Modules/AI/Public/AI/Behavior/AnimalExpressionState.h) は視線の向け先と重み、見つめているかどうか、頭・耳・尾の姿勢、体の傾きと向き、姿勢番号を持つ。`GetExpression` で直近の値を読める。

[ExpressionDriver](../../Library/Modules/AI/Private/AI/Behavior/ExpressionDriver.cpp) は視線の向け先がある間、見つめる時間とそらす時間を交互に取る。個体番号から決めた固定シードの乱数で、表の範囲内から各時間を選ぶ。そらすときは対象の方向から左右どちらかに 35～70 度ずらした 5 m 先を見て、視線の重みの目標を半分にする。体の傾きの目標は `(Curiosity − Fear) / 2`。視線の重みと頭・耳・尾、体の傾きと向きは、目標との差が 0.2 秒で半分になるように変える。

Animator のグラフから、`expression.stances.machine` で指定した姿勢の状態機械を探す。次の表で要求した姿勢の行を左からたどり、クリップ名が未設定の候補は飛ばす。その状態機械にクリップ名と同じ名前の状態があれば、そこで最初に見つかった姿勢を選ぶ。[StanceToClipTable.cpp](../../Library/Modules/AI/Private/AI/Behavior/StanceToClipTable.cpp)

| 要求した姿勢 | 探す順 |
|---|---|
| `Stand` | `Stand` |
| `Alert` | `Alert` → `Stand` |
| `Sit` | `Sit` → `Lie` → `Stand` |
| `Lie` | `Lie` → `Sit` → `Stand` |
| `Cower` | `Cower` → `Lie` → `Sit` → `Alert` → `Stand` |

選んだ姿勢の番号を、表情の出力と Animator の整数パラメータの両方に `StanceId` として書く。前回受理されたクリップと異なるときだけ、`RequestState` で切り替えを求める。姿勢の状態機械が未指定かグラフに無い場合や、候補に合う状態が一つも無い場合は、切り替えを求めない。[ExpressionDriver.cpp](../../Library/Modules/AI/Private/AI/Behavior/ExpressionDriver.cpp)

[AnimatorComponent](../../Library/Core/Public/Component/AnimatorComponent.h) は個体の Entity から探し、見つからなければ直下の子も調べる。視線の向け先があり重みが 0.01 を超えると、`SetLookTarget` に対象の `ObjectId`（0 ならワールド位置）と `expression.lookPriority`（既定 10）を渡す。優先度は大きい方を使い、同じなら置き換える。向け先が無いか重みが 0.01 以下なら、その優先度の登録を消す。

`expression.lookPriority` を変えて設定を読み直すと、前の優先度での登録を消してから、新しい優先度で視線を登録する。

Animator に渡す浮動小数点のパラメータは `GazeWeight`、`HeadLowering`、`EarPose`、`TailPose`、`BodyLean`、`BodyFacing`（体の向き）、`StrideScale`（歩幅の倍率）。グラフに無いパラメータは飛ばす。

### アーキタイプの JSON

[Quadruped.json](../../Assets/AI/Archetypes/Quadruped.json) は `Assets/AI/Archetypes/<名前>.json` の例である。必須なのは `schema`（`ai.animal-archetype.v1`）、`name`（設定名）、`affinity`、`behavior`。同じディレクトリの操舵用の `ai.steering-archetype.v1` とは形式が異なる。ファイルを指す値は `Assets/` を除いた正規化済みの論理パスで書く。[AnimalArchetype.cpp](../../Library/Modules/AI/Private/AI/Behavior/AnimalArchetype.cpp)

| 項目 | キーと範囲 |
|---|---|
| `body` | `radius`、`height` は 0 より大きく 10 m 以下。寸法は設定に保持し、物理形状は変更しない。 |
| `motion` | `locomotion` は運動プロファイルのパス。アーキタイプの読み込み時に参照先を `locomotion.v1` として検証する。`strideScale` は 0 より大きく 4 以下（既定 1）。 |
| `steering` | `maxSpeed` は 0 より大きく 50 m/s 以下、`maxAcceleration` は 0 より大きく 200 m/s² 以下。`turnRateBySpeed` は 0 より大きく 50 以下の数 4 個の配列。`navProfile` はプロファイル名。`flock` で群れの設定を上書きできる。 |
| `steering.flock` | 分離・整列・結合の重み `separation`、`alignment`、`cohesion` は各 0～10（既定は順に 1、0、0）。近傍の水平半径 `radius` は 0～100 m（既定 0 で自動）。飛行時に近傍に含める高低差の上限 `heightBand` は 0～100 m（既定 2 m）。 |
| `senses` | `eyeHeight` は 0～10 m、`fieldOfViewDegrees` は 0 より大きく 360 度以下。`vision`、`hearing`、`smell` は各 0～10。`updateHz` は 0 より大きく 60 Hz 以下。 |
| `behavior` | `machine` は行動の定義のパス（必須）。`affinitySubject` は好感の対象のスロット名。省略時は先頭の対象。 |
| `expression` | `lookPriority` は 0～1000 の整数（既定 10）。`stances` を指定する場合は `clips` が必須。`machine`（姿勢の状態機械名、空文字列可）と `blendSeconds`（0～5 秒、既定 0.25 秒）は任意。 |
| `expression.stances.clips` | `stand`、`alert`、`sit`、`lie`、`cower` に空でないクリップ名か `null` を指定する。省略と `null` は未設定。 |

`motion.locomotion` のファイルを読めない場合や形式が違う場合は、ファイルのパスと理由を知らせてアーキタイプの読み込みを拒否し、前の設定を保つ。読み込みや再読み込みに成功するたびに、検証した値をモーターに直接渡す。パスを変えずにファイルの中身だけを直した場合も反映される。[AnimalArchetype.cpp](../../Library/Modules/AI/Private/AI/Behavior/AnimalArchetype.cpp)・[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)

`steering.flock` を指定すると、操舵の部品は `ArchetypePath` が指す操舵用アーキタイプの `flock` よりも、この設定を優先する。中の 5 項目はどれも省略でき、省いた項目には表に示した操舵の既定値を使う。`radius` が 0 なら、地上ではナビの半径の 2 倍（最低 1 m）、飛行時は 3 m を使う。`steering.flock` を削除して読み直すと上書きを解除する。[FlockSettings.h](../../Library/Modules/AI/Private/AI/Steering/FlockSettings.h)・[SteeringSystem.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringSystem.cpp)

`affinity` のうち `map` と `fear` は必須。`baseline`、`halfLifeSeconds`、`events` とその中の各キーは省略できる。[AffinityModel.h](../../Library/Modules/AI/Private/AI/Behavior/AffinityModel.h)・[AffinityModel.cpp](../../Library/Modules/AI/Private/AI/Behavior/AffinityModel.cpp)

| 項目 | キーと範囲 |
|---|---|
| `baseline`、`halfLifeSeconds` | どちらも `trust`、`fear`、`curiosity`、`familiarity` を持つ。基準値は各 0～1、半減期は各 0 秒より大きい値。 |
| `events` | 接近の閾値 `approachSpeedThreshold`（m/s）、接近時の `approachFearGain`、`approachTrustLoss`、距離帯内の `dwellTrustGain`、`dwellFamiliarityGain`、近すぎるときの `closeFearGain`、騒音の `noiseFearGain`、`noiseCuriosityGain` はすべて 0 以上。 |
| `map` | 2 行以上の配列。各行に `trust` と下記の全出力を指定する。`trust` は先頭を 0、末尾を 1 とし、前の行より大きくする。 |
| `fear` | `threshold`、`full`、`row` が必須。`0 ≤ threshold < full ≤ 1`。`row` には下記の全出力だけを指定し、`trust` は含めない。 |

| 各行の出力 | 範囲 |
|---|---|
| `distance` | 距離帯の `[下限, 上限]`（m）。下限は 0 以上で、上限より小さい。 |
| `approachScale`、`gazeWeight` | 接近倍率は 0 より大きく 4 以下、視線の重みは 0～1。 |
| `gazeHold`、`gazeAvert` | それぞれ `[最短, 最長]`（秒）。`0 < 最短 ≤ 最長 ≤ 30`。 |
| `bodyAngle` | 0～π rad。0 で正対し、π/2 で横を向く。 |
| `tail`、`ear`、`headLowering` | 尾と耳は各 −1～1、頭を下げる度合いは 0～1。 |

### 行動の JSON と再読み込み

[Follower.json](../../Assets/AI/Behaviors/Follower.json) は `Assets/AI/Behaviors/<名前>.json` の例である。各段の状態は 1～16 個で、同じ段の中で名前を重複させない。[BehaviorMachineDefinition.cpp](../../Library/Modules/AI/Private/AI/Behavior/BehaviorMachineDefinition.cpp)

| 場所 | キーと指定方法 |
|---|---|
| ルート | `schema`（`ai.behavior-machine.v1`）、`initial`（初期の親の名前）、`states`（親の配列）が必須。`transitions`（親の遷移の配列）は任意。 |
| 子を持つ親 | `name`、`initial`（初期の子の名前）、`children`（葉の配列）が必須。`transitions`（子の遷移の配列）は任意。`behavior` は併記できない。 |
| 葉 | `name` と `behavior`（登録した行動名）が必須。`target` は対象のスロット名で、省略時は先頭を使う。 |
| `transitions` の各要素 | `from`、`to`、`when`（遷移条件）が必須。遷移元と遷移先は同じ段にある別々の状態を指定する。`from` の `"*"` はその段の全状態に一致し、現在の状態へ戻る遷移は飛ばす。 |

両形式とも、設定名、ナビのプロファイル名、状態名、行動名、スロット名は半角英数字とアンダースコアで 1～64 文字とする。UTF-8 の BOM はあってもよい。構文や文字コードの誤り、64 段を超える入れ子、未知または重複した項目、必須項目の欠落、型違い、非有限値、範囲外の値、参照先の状態が無い定義は拒否する。`lookPriority` に小数点や指数は使えない。黒板のキーの有無は判断時に調べる。[BehaviorJson.cpp](../../Library/Modules/AI/Private/AI/Behavior/BehaviorJson.cpp)

読み込みに失敗すると、`論理パス: 項目のパス 理由` の形で知らせる。配列は 0 から数え、ファイル全体は `$` で示す。例えば `AI/Archetypes/Quadruped.json: affinity.map[1].trust は前の行より大きくしてください`。未登録の行動は個体の状態機械を作るときに検出し、`状態 <親>/<子> の行動 <名前> が登録されていません` と知らせる。

[IAIModule::ReloadAnimalArchetypes](../../Library/Modules/AI/Public/AI/IAIModule.h) はキャッシュ内の行動の定義とアーキタイプを読み直し、その場で読み直した場合は失敗したファイル数を返す。ファイルを読み込めない場合や行動を作り直せない場合、その個体は前の設定と行動を使い続ける。部品単体の `ReloadArchetype` はキャッシュを使って初期状態から作り直す。[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)

全体を読み直すときは、個体ごとに最後に入っていた親と子の名前を覚えておく。次の判断までに何度読み直しても、新しい定義に同じ名前が残っていれば、次の判断でその親と子に入り直す。親が消えたら初期の親から、子だけが消えたらその親の初期の子から始める。好感の現在値は保ち、葉の経過時間は入り直したときに 0 に戻す。

判断中に行動の `Enter`、`Update`、`Exit` から状態機械の停止（`Shutdown`）や再構築（`Rebuild`）を呼び出しても、古い状態はその判断が終わるまで解放しない。[BehaviorMachine.cpp](../../Library/Modules/AI/Private/AI/Behavior/BehaviorMachine.cpp)

設定を読み直すとき、`BrainSystem` は古い行動の `Exit` を呼ぶ前に所有者のハンドルを保存する。`Exit` から戻ると脳の登録を確かめ、World 内の個体なら保存したハンドルで所有者を探し直す。元の Entity が見つからなければ登録を外し、新しい設定を適用しない。[BrainSystem.cpp](../../Library/Modules/AI/Private/AI/Behavior/BrainSystem.cpp)

### 追従のスモーク場面

`Game.exe --ai-follow-smoke` では、信頼の基準値が 0 と 1 の 2 体が同じ対象を追う。対象は 2 m/s で直線 40 m、半径 12 m の半円、障害物 4 個を避ける折れ線の順に進み、各区間の終点で 6 秒止まる。次の判定値は要件案の仮の値であり、実測に基づく値ではない。[AIFollowSmokeRoutine.cpp](../../Game/GameModes/AISmoke/AIFollowSmokeRoutine.cpp)

| 判定 | 合格の条件 |
|---|---|
| 準備と制限時間 | 必要な部品が登録され、2 秒以内に両方の設定を読み込める。場面の開始から 150 秒に達する前に全区間を終える。 |
| 移動中の距離 | 各区間で移動開始から 5 秒以降の各 Tick に水平距離を測る。信頼が低い個体は 10～16 m、高い個体は 2～4 m を範囲とし、各個体が各区間の測定回数の 80% 以上で範囲内に入ること。 |
| 停止 | 対象が止まった後、約 0.25 秒ごとの水平変位から速さを求める。両方とも 3 秒以内に 0.2 m/s 未満になること。最初に下回った測定区間の始点を停止時刻とし、3 秒以降の測定では 0.3 m/s を超えないこと。 |

[Scripts/Test-AIFollow.ps1](../../Scripts/Test-AIFollow.ps1) は Debug（既定）か RelWithDebInfo の Game を起動する。起動前に古い `Game.log` を消し、制限時間（既定 200 秒）内の終了、終了コード 0、今回のログの `AI_SMOKE mode=follow result=pass` の 3 条件で合格とする。場面での失敗は `AI_SMOKE mode=follow result=fail` に最初の理由と区間名が続く。

## 匂いの痕跡

AI モジュールが `ScentTrailService` と登録された `ScentTrail` を所有する。Game は GameThread で `IAIModule::GetScentTrails()` からサービスを借りる。痕跡・照会・嗅ぐ状態は気象の値を引数に取らず、気象のヘッダも include しない。

| `ScentTrail` の項目 | 意味 |
|---|---|
| `Id`、`Name`、`DestinationKey`、`SourceObjectId` | 登録 ID（0 は無効）、名前、目的地のキー、作成元の ObjectId（作成元がなければ 0）。 |
| `Path`、`Strengths`、`Width` | 始点から目的地へ並ぶ折れ線、各点の強度、痕跡の幅。`S` は始点から `Path` に沿って測る 3D の弧長（m）。 |
| `StrengthFalloff` | 照会時は隣接点の強度を線形補間し、`lerp(StartFactor, 1, (S / 経路長)^Exponent)` を掛ける。既定の `StartFactor` は 0.25、`Exponent` は 1。 |
| `bActive`、`bSnapped` | 最寄り点の照会対象か、全点が地面に吸着済みか。 |

**痕跡の作り方**

- **配置マーカー。** シーンの `ScentTrailComponent`（`TargetKey`、`Width`）と、子の並び順に取った `ScentTrailPointComponent`（位置、`Intensity`）が正本で、`*.scenttrail.json` は使わない。XZ だけを求心 Catmull–Rom 曲線（α = 0.5）で結び、水平間隔が最大 0.5 m、弦の誤差が 0.05 m 以下になるよう細分する。Y と強度は元の区間で線形補間する。シーン読み込み後、マーカーの主群の Tick で作成元ごとに 1 回登録する。登録後にマーカーを動かした場合は、シーンを読み直すと反映される。
- **Nav 経路。** 目的地が設定されていれば、嗅ぎ始めに経路を 1 回だけ要求する。成功または部分到達の点列を同じ XZ 曲線で平滑化し、各点の強度を 1 として痕跡に写す。

どちらも `INavTerrainSource::IsHeightAvailable` で高さを取得できる点を調べ、地面に吸着する。未ロードの点は補間した Y を保ち、痕跡全体は `bSnapped = false` のままとなる。`ResnapUnsnapped` が後から吸着し直す。

**照会と表示**

- `Query` は照会位置の Y を使わず、XZ の最寄り点を探す。有限の `hintS` があれば、候補をその前後 5 m の弧長区間に限り、8 の字の交差で離れた枝へ飛ぶのを防ぐ。水平距離が同じならヒントに近い `S`、さらに同じなら先の線分を採る。ヒントなしでは全線分を調べ、同距離なら小さい `S` を採る。`Tangent` は目的地へ向かう接線で、水平距離が `maxLateral` を超えれば結果は無効になる。
- `QueryNearestAny` はアクティブな全痕跡から同じ横距離上限で最寄りのものを選ぶ。痕跡間で同距離なら登録順が早いものを採る。`SetTrailActive` で登録を保ったまま照会対象を切り替えられる。
- `ExtractDisplayWindow` は最寄りの `S` を基準に [−5, +40] m を経路の範囲内で切り出す。両端はその弧長で評価した `Path` 上の点に固定し、内側を Ramer–Douglas–Peucker（RDP）法で間引く。弦の許容誤差は 0.1 m から始め、64 線分を超える間は 1.5 倍ずつ広げる。AI が返すのは表示用の点列までで、帯の描画は別に扱う。

**四足の嗅ぐ操作。** `ScentSniffComponent` は Input 群で `Sniff` の押下を受け、ワールド時間を 1/60 s の固定ステップで進める。`ScentSniffState` はフェードイン 0.4 s → 保持 6 s → フェードアウト 0.4 s → クールダウン 1 s の順に進み、作動中とクールダウン中の再入力を無視する。ポーズ中は進まず、表示強度は前後の固定歩を補間する。

- `OnSniffStarted` はフェードイン開始時、`OnSniffEnded` はフェードアウト終了時に通知する。Game はそれぞれ `Foley.SniffStart`、`Foley.SniffEnd` を名前で鳴らす。バンクにその音がなければ鳴らない。
- 嗅いでいる間は直前の `S` をヒントに追跡し、結果が無効なら `QueryNearestAny` で探す。四足の横距離上限は 20 m。`AnimatorComponent::SetLookTarget` で鼻の視線を最寄り点に向ける（優先度 10）。0.5 s ごとに消えたマーカーの痕跡を外し、未吸着の痕跡を吸着し直す。

時間、表示窓の前後幅、ヒントからの最大移動量、横距離上限はいずれも実測の根拠がない仮値である。`AnimatorComponent` を持たない Entity や、バンクに嗅ぎ音がない場合は、鼻の視線と音は出ない。

## デバッグ描画と対象範囲

格子の印は地表に限り、カメラ位置を中心とする XZ 円内の分だけを `DebugDrawQueue` に送る。既定半径は 24 m、地面からの高さは 0.05 m、1 回の上限は 4096 セル。複数のフラグがあれば表の上から最初に一致した色を使う。

| 印 | 意味 |
|---|---|
| 赤の × | 静的な遮蔽 |
| 橙の × | 崖 |
| 紫の × | 急斜面 |
| 濃い青の × | 深水 |
| 水色の斜線 | 浅瀬 |

`LateTick` は格子と経路の描画に同じカメラ位置と半径を渡す。`SubmitNavPathDebug` は経路の各線分をその XZ 円の内側に切り詰め、呼び出し側が指定した色で描く。経路点の縦線は円内と円周上の点にだけ立てる。描画コードは `NORVES_ENABLE_DEBUG_OUTPUT` で囲み、Debug と RelWithDebInfo にだけ含める。[NavDebugDraw.cpp](../../Library/Modules/AI/Private/AI/Navigation/NavDebugDraw.cpp)・[AIModule.cpp](../../Library/Modules/AI/Private/AI/AIModule.cpp)

`IAIModule::SetSteeringDebugDrawEnabled` はナビの描画とは独立したスイッチで、既定は無効。`LateTick` でカメラから XZ 半径 60 m 以内の有効な個体に、上限適用後の操舵速度を緑、適用前の希望速度を黄で描く。目標は水色の球と個体からの線、`KeepDistance` の上下限は目標を中心とする 2 本の円、`MoveTo` の準備済み経路は青い折れ線で示す。要求の版が変わった直後は古い目標・帯・経路を描かない。Release ではスイッチは無効で `IsSteeringDebugDrawEnabled()` は常に `false`。[SteeringDebugDraw.cpp](../../Library/Modules/AI/Private/AI/Steering/SteeringDebugDraw.cpp)

静的な XZ 足跡は格子にベイクし、動く障害物の足跡はオーバーレイで更新する。`AssetCook` は地形データから地表のタイルを焼き、NVNAV に書き出す。読み込んだタイルは同じ XZ でも層番号で区別する。高さから層を自動で選ぶ処理や、異なる層をつなぐ移動は対象外である。HPA* による階層探索は実測で必要性が示された場合に限る。
