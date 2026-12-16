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
ただし、入力の記録か再生を始めるフレームでは、固定ステップを進める前に固定ステップの累積の余りと固定刻みの端数を 0 にする。
刻みと固定時計の有効状態、描画に使う累積時刻は変えない。
これにより、読み込み待ちの間の刻みの違いを 0 番のフレームに持ち越さない。
例えば、固定更新が 60 Hz で `--fixed-frame-dt=1/30` のとき、読み込み待ちが何フレーム続いても、記録の各フレームの固定ステップ数は再生と同じ 2・2・2 になる。
状態だけを記録するときは、累積の余りも固定刻みの端数も 0 にしない。

固定刻み（`--fixed-frame-dt=`）で再生するときは、再生したフレームの経過時間を描画に渡す。
固定刻みが有効な間に再生した経過時間を合計し、固定時計の累積に足して描画の累積時刻を求める。
再生中は固定時計を進めずに端数を保つ。描画の時刻は再生中も進み、固定刻みに戻っても巻き戻らない。

実測（Live）で再生するときはシミュレーションだけが列に従い、描画には壁時計の時刻を使う。
決定的な撮影（`--capture-deterministic`）では再生中も描画の時刻を 1/60 秒ずつ進める。

記録時は毎フレーム `GetLastRawFrameDeltaNanoseconds` で raw delta をナノ秒単位で読む。
初期状態、固定更新の周波数、時間倍率、ポーズの条件が同じなら、
同じ raw delta の列から各フレームの固定ステップの歩数を再現できる。
入力とフレーム時間を保存する形式は[入力の記録と再生および状態の記録](#入力の記録と再生および状態の記録)を参照する。

1 フレームで実行する固定ステップは 60 Hz で 8 歩、120 Hz で 16 歩までとし、超過分は捨てる。
ポーズ中は取りこぼしを数えない。累計は統計の `RenderingStats::FixedStepDroppedStepsTotal` に記録する。
ゲームスレッドは `StatsManager::SetFixedStepDroppedStepsTotal` でロックを取って累計を書き込む。
`UpdateRenderingStats` で描画側の統計を反映するときも、この累計を保つ。

初めて取りこぼしたときに `FIXED_STEP_DROPPED dropped=<n> total=<累計> frame=<n>` を警告ログに出す。
以後は前回の警告から raw delta の合計が 5 秒以上になり、取りこぼしがあったときに再び警告する。
警告の間隔は `Library/Core/Private/Engine/FixedStepPolicy.h` で判定する。Release では警告も統計も出さない。

## 入力の記録と再生および状態の記録

`InputSystem` に注入した入力をフレーム番号とともに記録し、再生時に同じ番号のフレームで注入する。
同じファイルを繰り返し再生し、指定した Entity の位置と回転をフレームごとに CSV で比べる。

### 起動引数と状態の CSV

- `--input-record=<file>` で入力を `.nvinput` ファイルに記録する。
- `--input-replay=<file>` で入力を再生する。既存の記録ファイルを消さないように、再生を指定した場合は読み込みに失敗しても `--input-record` での記録はしない。
- `--state-trace=<csv>` と `--state-trace-entities=<名前,...>` を併せて指定すると、毎フレーム、固定ステップの処理後に各 Entity のワールド座標での位置と回転を CSV に書く。Release でも出力する。
- `--state-trace` の出力先が `--input-replay` または `--input-record` と同じファイルなら、警告を出して状態の CSV を書かない。大文字と小文字、相対パスと絶対パスの違いは区別しない。既存のファイルは識別子を比較し、シンボリックリンクやハードリンク、短い名前（8.3 形式）で同じファイルを指す場合も同一とみなす。識別子を取得できない場合はパスだけで判断する。

名前ごとにルートを順にたどり、深さ優先で `Name` が完全に一致する最初の Entity を選ぶ。
`@active-camera` は有効な主カメラの Entity を選ぶ。自由飛行カメラのように名前がない場合にも使える。

CSV の見出しは `frame,entity,found,px,py,pz,qx,qy,qz,qw` で、1 フレームにつき指定した名前や `@active-camera` ごとに 1 行を書く。
位置と回転の各成分は `%.9g` で出力し、`float` に読み戻したときに元の値を保つ。
該当する Entity が見つからない場合も行を残し、`found=0` として位置と回転の欄を空にする。

### フレームの開始と入力の順序

記録、再生、CSV は同じフレーム番号を使う。通常は `ApplicationProcessor::Run` の最初のフレームを 0 番とする。
`--wait-for-asset-settle` は `--exit-after-rendered-frames=` と併せたときだけ有効で、
この場合はアセットの読み込みが落ち着いた後の最初のフレームを 0 番とする。
記録を始めるときはマウスの絶対位置の基準を取り直す。
再生を始めるときは機器からの入力を遮断する前に基準を取り直す。
記録時は `ReleaseAll` で入力を中立に戻し、先頭に `0 release_all` を記録する。
再生時は最初の入力が `0 release_all` なら、その行で入力を中立に戻す。取消が二重に届かないよう、開始時に別途 `ReleaseAll` は呼ばない。
先頭に `0 release_all` がなければ、再生開始時に `ReleaseAll` を 1 回呼ぶ。

フレームの先頭から次のフレームの先頭までに注入した入力は、`Tick` 中のものも含めてそのフレームに記録する。
再生時は `ApplicationProcessor::Run` で `BeginInputFrame` を呼んだ直後、プラットフォームのメッセージを処理する前に、そのフレームの入力をすべて注入する。
再生中はスクリプトのホットリロードを止め、ソースの変更を調べない。

再生中は入力を評価するときだけ、ウィンドウにフォーカスがあるものとして扱う。
`ApplicationProcessor` はこの状態を `InputMapper`、`InputSystem`、`Router` のコントローラー、アプリのハンドラーに伝えるので、`--window-background` で起動してもアクションを評価できる。
ウィンドウにフォーカスがないまま再生を始めると、入力のフォーカスが切り替わるため、0 番の入力を処理する前に `InputMapper` の取消が 1 回増える。
再生中にウィンドウのフォーカスが移っても、それによる取消は起きない。
入力機器にはウィンドウの実際のフォーカスを伝える。別のウィンドウに移ると振動が止まり、戻るとゲームパッドの状態を読み直して入力の基準にする。

カーソルのモードやクリップ範囲が変わると、ウィンドウはマウスの絶対位置の基準を取り直すよう求める。
フォーカスを失ってモードやクリップ範囲が変わったときも同様に扱う。
記録中はこの要求を `mouse_reset` の行に残す。
再生中はウィンドウからの要求を捨て、再生したマウスの移動量を消さない。
記録した `mouse_reset` の行を再生したときに基準を取り直す。
入力の遮断を解くときにも基準を 1 回取り直す。

再生中に機器からの入力を捨てても、配送の失敗としては扱わない。
遮断を解いた後はゲームパッドのスロットごとに最初に届く `Live` または `Baseline` の値を基準にし、押し続けていたボタンを新しい押下として扱わない。

記録したフレーム数に達したとき、実際に Esc キーを押したとき、またはアプリの終了時に再生を終える。
`ReleaseAll` で押したままの入力を解除し、機器からの入力を再び受け付ける。
再生を終えると、入力のフォーカスをウィンドウの実際の状態に戻す。ウィンドウにフォーカスがなければ、通常のフォーカス喪失時と同じように入力を取り消す。

例外でメインループを抜けたときも、入力機器を止める前に入力の遮断を解き、記録用の観測者を外し、時計とフォーカスを通常の状態に戻す。
入力の記録ファイルと状態の CSV もこの時点で閉じる。

### 再生時の時間と乱数

- 固定刻みならヘッダの刻みからフレームごとの経過時間の列を作る。`--fixed-frame-dt=` の指定と異なる場合は警告し、ヘッダの刻みを使う。可変刻みなら記録した `dt` の列を使う。
- どちらも再生開始時に列を `BeginFrameDeltaReplay` に渡し、「フレーム時間と固定ステップ」の Replay を時間源にする。記録を最後まで再生すると、次のフレームから通常の時間源（Fixed または Live）に戻る。
- 入力の記録か再生を始めるフレームで固定ステップの余りと固定刻みの端数を 0 にする。このため、`--capture-deterministic` を併用しても、各フレームで実行する固定ステップの数は通常の再生と同じになる。撮影時は描画に使う時刻を 1/60 秒ずつ進める。
- `RandomStreamRegistry` の MasterSeed には `--seed=` よりヘッダの `seed` を優先する。

押し続けた時間の判定を再走行でそろえるため、再生中は開始時刻に再生した各フレームの経過時間を足した時刻を `InputMapper` に渡す。
再生終了時に、入力に使った時刻と壁時計の差を求める。以後もその差を壁時計の時刻に足し、入力の時刻が戻らないようにする。

### `.nvinput` の形式（版 1）

UTF-8 で 1 行に 1 件を書く。`#` で始まる行はコメントとする。
ヘッダの先頭は `NVINPUT 1` とし、固定刻みでは `fixed_dt <分子ナノ秒> <分母>`、可変刻みでは `fixed_dt none` を書く。
続く `seed <10進>` までが必須で、次の 2 項目は省略できる。

- `build <実行ファイルのバイト数> <最終更新時刻(FILETIME)>` はビルドを識別する暫定の情報で、再生時に異なっても警告だけを出す。
- `arg <起動引数>` は記録時の起動引数を表す。

本体の各行はフレーム番号で始める。キー名は `InputBindingNames.h` の表に従い、名前のないコードは `#<10進>` と書く。

```text
<frame> key <名前> <pressed|released|repeat>
<frame> mouse_button <名前> <pressed|released> <x> <y>
<frame> mouse_move <x> <y> <0|1>
<frame> scroll <縦> <横>
<frame> raw_mouse <x> <y>
<frame> gamepad <slot> <live|baseline|background> <接続> <ボタンの 16 進> <左x> <左y> <右x> <右y> <左トリガー> <右トリガー> <packet>
<frame> char <コードポイント>
<frame> release_all
<frame> mouse_reset
<frame> dt <ナノ秒>
```

`mouse_reset` はウィンドウからの要求でマウスの絶対位置の基準を取り直したことを表す。引数はない。
`dt` は可変刻みのときだけ、各フレームに 1 行ずつ書く。
ファイルの末尾に `end <フレーム数>` を書く。フレーム数は `Tick` を終えたフレームの数である。
記録を終える時点で最後のフレームの `Tick` が済んでいれば、そのフレームの入力も記録し、可変刻みなら `dt` も書く。

版が違う場合、必須ヘッダが欠けている場合、未知の行や範囲外の値がある場合は読み込みを拒否する。
固定刻みの `fixed_dt` は `FixedFrameClock::SetStep` で設定できる値に限る。分子と分母が正の整数で、刻みが 1 秒以下、分母が 10 億以下という条件を満たさなければ読み込みを拒否する。
フレーム番号が逆行する場合、`dt` に欠落や重複がある場合、途中で切れて `end` がない場合も拒否する。

### 記録と再生を扱うクラスとログ

`Library/Core/Private/Input/` の `InputReplaySession` が記録、再生、CSV 出力をまとめる。
`ApplicationProcessor` は起動引数を解釈し、3 か所で `InputReplaySession` を呼び出す。

- `InputReplayFile` は `.nvinput` の形式とテキスト出力用の `TextFileWriter` を定める。
- `InputRecorder` は [`InputSystem` の観測者](InputFoundation.md#入力の記録と再生時の遮断)として入力を記録し、`InputReplayPlayer` が再生する。
- `StateTraceWriter` は Entity の状態を CSV に書く。

ログが有効な構成では、セッションの開始と終了を `INPUT_SESSION_START` と `INPUT_SESSION_END` で確認できる。
記録時は `INPUT_RECORD_START` と `INPUT_RECORD_END` が出る。再生時はフレーム数や終了理由も出る。

```text
INPUT_REPLAY_START frames=.. events=..
INPUT_REPLAY_END played=.. frames=.. reason=end|escape|shutdown
```

### 再走行で一致を保証する範囲

Level 0 の条件で同じファイルを繰り返し再生したとき、GameThread の World の状態が一致することを保証する。
RenderThread は非同期で動き、描画フレームを飛ばすことがあるため、画像の一致は保証しない。

- 記録時と再生時ではフレーム内で入力を注入する時点が変わるため、記録時の状態との一致は保証しない。たとえばゲームの更新中にポーズメニューを開いて公開の `ReleaseAll` を呼ぶと、記録時にはその場で解除し、再生時にはそのフレームの先頭で `release_all` を処理する。
- 0 番より前のフレームの進み方はアセットの読み込み速度によって変わり得る。
- 記録中にウィンドウのフォーカスが移ると、記録時の状態との一致は保証しない。フォーカスを失うと `InputMapper` がアクションの評価を止め、入力が取り消される。再生時にはこのフォーカスの変化を再現しない。
- 押し続けた時間がちょうど閾値に当たるときは、開始時刻の違いによる浮動小数点の丸めで判定が変わり得る。

`--camera-script=`（`Game/Input/CameraScript.h`）はカメラ専用の台本として、入力の記録と再生とは別に使う。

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
- `Scripts/InputReplays/sandbox-walk.nvinput` は、sandbox で前進と旋回をする 600 フレームの入力を手で書いた見本である。
- `Scripts/Test-InputReplay.ps1` は既定で `--scene=sandbox --fixed-frame-dt=1/60 --input-replay=Scripts/InputReplays/sandbox-walk.nvinput --state-trace=<csv> --state-trace-entities=@active-camera --wait-for-asset-settle --exit-after-rendered-frames=660 --window-background` を指定して Game を 2 回起動する。
  主カメラの状態を記録した CSV を先頭から `-Frames` で指定したフレーム数（既定は 600）だけ比べる。
  2 回とも `INPUT_REPLAY_END` の `played` が比較するフレーム数以上で、比較対象の全行で `found` が `1` になり、両方の CSV が比較範囲で完全に一致したときだけ `INPUT_REPLAY_TEST result=pass` を出力する。
- `Scripts/CaptureScene.ps1 -InputReplay <file> -CaptureFrames <n,...>` は入力を再生しながら `--capture-sequence` で指定した描画フレームを撮影する。`powershell -File` で呼び出すときも `-CaptureFrames 120,300` のようにフレーム番号をカンマで区切って 1 つの引数で渡せる。`metrics.json` の `input_replay` に再生ファイルの SHA-256 と撮影したフレーム番号を記録する。画像の一致は保証しない。
  `-InputReplay` を指定すると、`-Views` を省いても視点ごとに Game を起動する。複数の視点を 1 回の起動で撮る `--capture-views` は使わない。
  `--atmosphere-dump`、`--cloud-dump`、撮影の段取りを含む `--camera-script` など、1 回の起動での撮影が必要な指定を併用すると、起動前に `reason=replay_requires_per_view` で失敗する。
  Release ではログがなく再生の開始を確認できないため、`reason=replay_without_log` で起動を拒む。
  いずれかの起動で Game のログに `INPUT_SESSION_START replay=1` がなければ、撮影は失敗となる。
