# Scripting

`Core::GEngine` は process-global `ScriptRuntime` を所有する。Application の `Engine::GEngine` は
`World` を所有し、初期化時に borrowed reference として runtime へ渡す。RenderThread は runtime や
live World へアクセスしない。

ScriptRuntime の mutating public API は Initialize で捕捉した GameThread owner だけで実行する。
owner 外は `WrongThread` を返し、destructor は private cleanup path で例外を外へ出さない。
initialized と cleanup-pending は別状態であり、pending resource は owner cleanup または destructor が
解放する。

Application 初期化は transaction であり、false と C++ exception は同一 ApplicationProcessor の
`Shutdown()` に集約する。Shutdown は到達済み phase を逆順に一度だけ解放する。ScriptRuntime cleanup が
失敗した場合は依存を破棄せず fail-fast する。

frame safe point は `OnUpdate` の後に Begin maintenance、SceneQuery 再構築の後に End maintenance を置く。
pause 中も maintenance は実行する。End maintenance は AngelScript の `asGC_ONE_STEP` を一回実行し、
成功 return ごとに `GcStepCount` を増やす。C++ exception と AngelScript callback exception は process
境界を越えない。

Memory lifecycle は本 phase の対象外である。global allocation と static/process lifetime の設計は別 phase
で扱う。hot reload candidate transaction と generation swap は Phase 4 の対象である。

## コンパイルの診断

`AngelScriptEngineOwner::Initialize` はエンジンを作った直後に `SetMessageCallback` でメッセージのコールバックを
登録する。登録に失敗した場合は初期化を中断する。
AngelScript がコンパイルと型の登録で出す診断は、{section, row, col, type, text} に通し番号を付けて
64 件の輪 `ScriptDiagnostics` に積む。満杯になると古いものから上書きし、通し番号は Initialize で数え直す。
同時にログへ 1 行出す。

```
SCRIPT_DIAGNOSTIC section=<AddScriptSection に渡した論理パス> row=<行> col=<列> type=<error|warning|info> text=<本文>
```

error と warning は警告、info は情報のログとして出す。GameThread からは `ScriptRuntime::GetLatestDiagnosticSerial`
(最後の通し番号。増えたかで新しい診断を知る)、`GetRecentDiagnosticCount`(輪に残る件数)、
`GetRecentDiagnostic(indexFromNewest, out)`(0 が最新)で読む。輪は Shutdown の後も中身を残す。
コンパイルに失敗した再読込は候補を捨て、前の版の束縛を動かし続ける。

## FixedTick

スクリプトのクラスは `void Tick(EntityRef, float)` を必ず持ち、`void BeginPlay(EntityRef)`・`void EndPlay(EntityRef)`・
`void FixedTick(EntityRef, float)` は任意で持てる。メソッドは初回の束縛と再読込の候補の両方で `ResolveClassMethods`
の 1 か所から探す。FixedTick を持たないスクリプトの動きは変わらない。

`ScriptRuntime::Initialize` は `ScriptComponent::RegisterTick` の直後に `ScriptComponent::RegisterFixedTick` を呼び、
World の段 `FixedTick` に GameThreadOnly の系 `Script.FixedTick` を登録する。登録済みの系はそのまま使い、登録が
必要なときに失敗すると初期化を中断する。系は `ScriptRuntime::DispatchFixedTick` を呼び、`DispatchFixedTick` は
対象の束縛を slot の番号順に `FixedTickComponent` で呼ぶ。対象は、BeginPlay 済みで有効かつ Tick が有効な Component の
束縛に限る。持ち主は同じ World に属し、階層上で有効かつ Tick が有効である必要がある。Component または持ち主が
破棄予約済みの場合や、FixedTick を持たない束縛、fault の束縛、この歩の途中で束ねた束縛は飛ばす。
失敗した束縛があっても残りの呼び出しを続け、歩の結果は `ExecutionFailed` にする。呼び出しがなかった歩は
最後の結果を変えずに `Success` を返す。

固定ステップの 1 歩の順は次のとおり(`ApplicationProcessor::AdvanceFixedSimulation`)。

1. World の段 `FixedBegin`(物理の `Physics.FixedPre`)
2. フレームの段 `FixedModulePre`(モジュールの PreFixedTick)
3. World の段 `FixedTick`: `Script.FixedTick` → `Physics.CharacterFixed` → `Physics.FixedStep`
4. フレームの段 `FixedModulePost`(モジュールの FixedTick)
5. World の段 `FixedEnd`

段の中の GameThreadOnly の系は登録の順に走る。`ScriptRuntime::Initialize` はモジュールの `InstallAll`
(物理の `PhysicsModule::RegisterWorldSystems`)より前に呼ばれるので、`Script.FixedTick` は物理の系より先に走り、
スクリプトが FixedTick で決めた速度は同じ歩の積分に入る。モジュールの導入を ScriptRuntime の初期化より前へ動かすと
この順が入れ替わる。

固定ステップの中の入力は `InputMapper::ConsumeFixedPress`・`ConsumeFixedButtonEvent` で取る。フレームごとの
押下の読み方を FixedTick で使うと、1 フレームに 0 歩や複数歩が入ったときに押下を取りこぼしたり重ねて数えたりする。
スクリプトへの入力の公開は別の変更で行う。

## 実行の上限

束縛はそれぞれ 1 つのコンテキストを持ち、BeginPlay・Tick・FixedTick・EndPlay と再読込の EndPlay・BeginPlay で
使い回す。呼び出しの後は `Unprepare` して関数とオブジェクトの参照を離す。同じ束縛の呼び出しの中から同じ束縛を
呼んだとき(入れ子)だけ、一時のコンテキストを作って終わったら捨てる。コンテキストは束縛を解放するときに返す。

コンテキストには `SetLineCallback` で行のコールバックを付け、最初の行と以降 8 行ごとに時計を読む。
`ScriptExecutionLimits::TimeBudgetMilliseconds`(既定 2 ms。仮の値。0 で無制限)の期限に達したら `Abort` する。
束縛の呼び出しでは `Execute` から戻った直後にも期限を確かめる。時間切れのときは次のログを出して
`ExecutionFailed` を返し、その束縛を fault にする。

```
SCRIPT_TIMEOUT path=<スクリプトのパス> class=<クラス名> function=<関数名> budget_ms=<上限> elapsed_ms=<経過>
```

`SetContextCallbacks` で、AngelScript が `Build` のグローバル変数の初期化や `CreateScriptObject` のコンストラクタ、
デストラクタのために内部で要求するコンテキストにも同じ時間上限を適用し、返却時にも期限を確かめる。
グローバル変数の初期化またはコンストラクタが時間切れになると、初回の束縛でも再読込でも候補を破棄する。
再読込ではその版を拒否し、前の版の束縛を動かし続ける。再読込で差し替えた後の BeginPlay が時間切れになった場合は、
新しい束縛が fault になる。

深い再帰は、呼び出し段数の `asEP_MAX_CALL_STACK_SIZE`(`ScriptExecutionLimits::MaxCallStackDepth`。既定 1024)と
スタック容量の `asEP_MAX_STACK_SIZE`(`ScriptExecutionLimits::MaxStackBytes`。既定 1 MiB。0 で無制限)の両方で制限する。
束縛の呼び出しでスクリプトの例外が起きると、次のログを出してその束縛を fault にする。

```
SCRIPT_EXCEPTION path=<スクリプトのパス> class=<クラス名> function=<関数名> line=<行> text=<例外の本文>
```

上限は `ScriptRuntime::SetExecutionLimits` で変え、`GetExecutionLimits` で読む。初期化の前にも呼べて値を覚え、
初期化済みなら両方のスタック上限をすぐエンジンへ当てる。時間が負・NaN・無限、スタック容量が 1〜3 バイト、
または呼び出し段数が 0 の場合は `InvalidArgument` を返す。
呼び出し段数かスタック容量の上限を変えると、束縛ごとに使い回すコンテキストを次の呼び出しで作り直す。
実行中の呼び出しはそのまま終え、コンテキストが実行中でなくなってから作り直す。

メッセージのコールバック、コンテキストのコールバック、両方のスタック上限、固定ステップの系は初期化に必須である。
いずれかを設定または登録できなければエンジンを閉じ、初期化は `LoadFailed` を返す。エンジンを閉じられない
場合は `ExecutionFailed` を返し、後始末を保留する。
