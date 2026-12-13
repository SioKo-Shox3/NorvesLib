# 決定論の方針

## 保証の水準（Level 0）

- 同じビルドを同じマシンで動かし、同じ初期状態と MasterSeed から同じ入力とフレーム時間の列を与えると、GameThread のゲーム状態は同じ列をたどる。
- 別マシン・別ビルドでの一致、`sin` や `exp` などの libm の実装差をまたぐ一致、GPU の描画結果の一致は保証の対象外とする。

## 乱数の規約

- ゲームプレイの結果に効く乱数は `ERandomStreamId::Gameplay` と `ERandomStreamId::AI` のストリームからだけ取る。粒子や装飾の揺らぎは `Cosmetic`、音の揺らぎは `Audio` を使う。見た目や音の乱数を取る回数を変えても、ゲームプレイの乱数の列は変わらないようにする。
- `Engine::Engine::GetRandomStreams()` でエンジンが所有する `RandomStreamRegistry` にアクセスする。各ストリームは MasterSeed とストリーム ID のハッシュから派生する。
- ストリームを取得して進めるのは `Initialize` を呼んだ GameThread だけとする。Debug と RelWithDebInfo では、別スレッドからの `GetStream` はエラーをログに出して `nullptr` を返す。Release では検査を省くため、呼び出し側が同じ利用規約を守る。
- `RandomStream` は PCG32 を使う。整数は `NextU32`、`[0, n)` の整数は偏りを除く Lemire 法の `NextUIntBelow(n)`、実数は `NextFloat01` または `NextFloatRange` を使う。`NextFloat01` は上位 24 ビットに 2⁻²⁴ を掛けて `[0, 1)` に変換する。標準ライブラリの `*_distribution` は使わない。
- 散布、草、タイルなどの位置や ID で決まる変化は、状態を持たない `NvHash*` で求める。ストリームは進めない。
- ジョブ並列化（GR108）後は、ジョブ内の乱数を `(EntityId, frame, salt)` のハッシュから求め、結果をインデックス順に縮約する。計算結果をジョブの実行順に依存させない。
- ゲームロジックは `FixedTick` で進め、`Tick` は見た目の補間に限る。可変のフレーム時間でゲームロジックが乱数を取る回数を変えない。
- 旧来の `NorvesLib::Random::Generator`（`Random/Random.h`）のグローバル生成器は `thread_local` で、既定では時刻から種付けする。検証シーンの道具として残し、ゲームプレイには使わない。

## セーブ（GR76）

- MasterSeed と、保存時点の `Gameplay`・`AI` の各ストリームの状態を保存する。`Save()` と `Restore()` は 64 ビットの状態と 64 ビットの増分を持つ `RandomStreamState` を値で扱う。この構造体は自明にコピー可能。文字列には `SaveToHexString()` と `RestoreFromHexString()` で 32 桁の 16 進表現を使う。
- `Cosmetic`・`Audio` は保存対象から外し、読み込み後は MasterSeed から派生し直してよい。

## AngelScript（GR98）

- スクリプトの乱数関数はストリーム ID を引数に取り、どのストリームから取るかをスクリプトに明記する。既定のグローバル乱数は設けない。

## CPU と GPU のハッシュ

- CPU の `Library/Core/Public/Random/RandomHash.h` と GPU の `Assets/Shaders/Common/Hash.glsl` では、同じ入力に対する `NvHash32`（PCG hash）、`NvHashCombine`、`NvHashCell(int3, seed)`、`NvFloorToCell`、`NvHashPosition` の整数結果が完全に一致する。GLSL のハッシュ計算は 32 ビットの `uint` で行い、`shaderInt64` は不要。
- `NvHashToUnit` はハッシュ値 `x` の上位 24 ビット（`x >> 8`）に 2⁻²⁴ を掛ける。同じハッシュ値から CPU と GPU で同じ `[0, 1)` の値を得る。
- `NvHashPosition` は `NvFloorToCell` を使い、座標とセルの大きさのビット列から実数の商を 32 ビット整数演算だけで切り下げてセルを決める。浮動小数点の除算を使わないため、入力のビット列が同じなら CPU と GPU で同じセルになる。無限大や int32 の範囲外は端の値に飽和する。座標が ±0・非正規化数・NaN の場合や、`cellSize` が正の正規化数でない場合はセル 0 になる。GPU で座標を計算したときに丸めで入力のビット列が変わる場合は、保証の対象外。
- GLSL の共通ハッシュ関数には `Nv` を付ける。`RTGI/DiffuseIndirect.comp` 内の `Hash32(uvec2)` との名前の衝突を防ぎ、同じシェーダーに共通ファイルをインクルードできるようにする。

## フレーム時間と固定ステップ（GR126）

raw delta は上限で丸める前のフレーム経過時間を指す。
`ApplicationProcessor::AcquireFrameDeltaNanoseconds` でのみ値を決める。
時間源の優先順位は Replay > Fixed > Live とする。

- Replay は `BeginFrameDeltaReplay` に渡した列を次のフレームから順に使う。
- Fixed は `--fixed-frame-dt=` または `--capture-deterministic` で設定した `FixedFrameClock` の値を使う。
- Live は `steady_clock` で計測した値を使う。

列の最後の値を使った次のフレームで再生を終え、そのフレームから Fixed か Live に戻る。
再生中も毎フレーム計測し、Live に戻ったときに再生中の時間が加わるのを防ぐ。
時間源を切り替えても、固定ステップの累積の余りと固定刻みの端数は保つ。

固定刻み（`--fixed-frame-dt=`）で再生するときは、再生したフレームの経過時間を描画に渡す。
固定刻みが有効な間に再生した経過時間を合計し、固定時計の累積に足して描画の累積時刻を求める。
再生中は固定時計を進めずに端数を保つ。描画の時刻は再生中も進み、固定刻みに戻っても巻き戻らない。

実測（Live）で再生するときはシミュレーションだけが列に従い、描画には壁時計の時刻を使う。
決定的な撮影（`--capture-deterministic`）では再生中も描画の時刻を 1/60 秒ずつ進める。

記録時は毎フレーム `GetLastRawFrameDeltaNanoseconds` で raw delta をナノ秒単位で読む。
初期状態、固定更新の周波数、時間倍率、ポーズの条件が同じなら、
同じ raw delta の列から各フレームの固定ステップの歩数を再現できる。
録画のファイルと UI は入力の再生（GR99）で扱う。

1 フレームで実行する固定ステップは 60 Hz で 8 歩、120 Hz で 16 歩までとし、超過分は捨てる。
ポーズ中は取りこぼしを数えない。累計は統計の `RenderingStats::FixedStepDroppedStepsTotal` に記録する。
ゲームスレッドは `StatsManager::SetFixedStepDroppedStepsTotal` でロックを取って累計を書き込む。
`UpdateRenderingStats` で描画側の統計を反映するときも、この累計を保つ。

初めて取りこぼしたときに `FIXED_STEP_DROPPED dropped=<n> total=<累計> frame=<n>` を警告ログに出す。
以後は前回の警告から raw delta の合計が 5 秒以上になり、取りこぼしがあったときに再び警告する。
警告の間隔は `Library/Core/Private/Engine/FixedStepPolicy.h` で判定する。Release では警告も統計も出さない。

## 既存の利用者（今は変えないもの）

- 草の生成は GPU の式と CPU 側の写しで同じ `GrassHash` を使う。出力を維持する（`Library/Core/Public/Rendering/GrassGenerateReference.h:292`、`Assets/Shaders/Grass/GrassCommon.glsl:103`）。
- 風は CPU と GPU で既存の `WindHash` を使う（`Library/Core/Public/Rendering/Wind.h:46`、`Library/Core/Private/Rendering/Wind.cpp:98`、`Assets/Shaders/Common/Wind.glsl:5`）。
- 粒子は発生口ごとの `RandomState` を `NextUnitFloat` で進める（`Library/Core/Private/Particle/ParticleSystem.cpp:57`、同 `265` 行）。
- フィルムグレインは `MakeFilmGrainFrameSeed` でフレームごとの種を作る（`Library/Core/Private/Rendering/ToneMappingPass.cpp:256`）。
- RTGI はシェーダー内の `Hash32(uvec2)` を使う（`Assets/Shaders/RTGI/DiffuseIndirect.comp:282`）。
- ジョブシステムの `std::random_device` は、ジョブの投入先キューの選択にだけ使う乱数の種を作る。窃取先は次のワーカーから順に走査する。どのワーカーで実行しても計算結果が同じになるようにジョブを書く（`Library/Core/Private/Thread/JobSystem.cpp:44`、同 `340`・`990` 行）。
- 既存の処理は基準の見た目と挙動を保つために置き換えない。新しく書くコードは用途に応じて `RandomStream` または `NvHash*` を使う。

## 再現の手順

- 起動時に MasterSeed を指定するには 10 進の `uint64` を `--seed=<n>` で渡す。未指定または不正値の場合は時刻から種を作る。ログが有効な構成では、実際に使った値と由来が `RANDOM_MASTER_SEED seed=<n> source=arg|clock` の形式でログに 1 行出る。
- 同じビルドとマシンで、ログの `RANDOM_MASTER_SEED seed=<n>` の値を `--seed=<n>` で渡す。同じ初期状態、入力、フレーム時間の列をそろえる。固定のフレーム時間で再現する場合は、両方の起動で `--fixed-frame-dt=` に同じ値を指定する。秒の小数または分数を受け付ける（例 `--fixed-frame-dt=1/60`）。引数の定義は `Library/Core/Private/Engine/ApplicationProcessor.cpp:777` にある。
