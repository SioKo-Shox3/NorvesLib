# Scripting

`Core::GEngine` は process-global `ScriptRuntime` を所有する。Application の `Engine::GEngine` は
`World` を所有し、初期化時に borrowed reference として runtime へ渡す。RenderThread は runtime や
live World へアクセスしない。

ScriptRuntime の mutating public API は Initialize で捕捉した GameThread owner だけで実行する。
owner 外は `WrongThread` を返し、destructor は private cleanup path で例外を外へ出さない。
initialized と cleanup-pending は別状態であり、pending resource は owner cleanup または destructor が
解放する。

`Shutdown()` と破棄時の後始末では、最初の `EndPlay` より前に Runtime を終了中にする。
終了中の `World::Spawn` は生成を行わず無効な `EntityRef` を返し、`BindComponent()` は新しい束縛に `NotInitialized` を返す（ScriptComponent は警告をログに出す）。
既存の束縛の `EndPlay` は通常どおり呼ばれ、後始末の後はどの ScriptComponent にも束縛のハンドルが残らない。
エンジンの解放に失敗して cleanup-pending のまま戻った場合は、終了中のまま次の `Shutdown()` を待つ。

Application 初期化は transaction であり、false と C++ exception は同一 ApplicationProcessor の
`Shutdown()` に集約する。Shutdown は到達済み phase を逆順に一度だけ解放する。ScriptRuntime cleanup が
失敗した場合は依存を破棄せず fail-fast する。

frame safe point は `OnUpdate` の後に Begin maintenance、SceneQuery 更新の後に End maintenance を置く。
pause 中も maintenance は実行する。End maintenance は AngelScript の `asGC_ONE_STEP` を一回実行し、
成功 return ごとに `GcStepCount` を増やす。C++ exception と AngelScript callback exception は process
境界を越えない。

`AngelScriptEngineOwner` はエンジン作成前に AngelScript の大域アロケータを設定し、エンジンの解放後に戻す。
再読込では `BeginFrameMaintenance` で候補の束縛を用意し、候補がそろってから束縛とその世代を差し替える。
束縛の世代番号はスクリプトを呼ぶ前に発行し、再読込では候補を作る前に候補の数だけ確保する。
入れ子の束縛には未発行の番号を割り当て、束縛や再読込が失敗しても、最後に発行した番号を巻き戻さない。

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

## ソースの監視

`ScriptSourceTracker` は `BeginFrameMaintenance` で 0.25 秒ごとに束縛中のスクリプトの変更を調べる。
Windows の開発ビルド（Debug・RelWithDebInfo）では、`FileChangeWatcher` がファイルを監視する。
保存後に同じ内容を 2 回続けて確認してから内容を確定するため、検出までの目安は 0.25〜0.5 秒になる。

束縛と論理パスが変わっていない場合、`ScriptSourceTracker` は `FileChangeWatcher` にファイルの状態を問い合わせる。
書き込みが落ち着くのを待っている間はソースを読まない。
ファイルが存在し、確定した内容のハッシュと束縛が使っているソースのハッシュが一致すれば、ソースを読み直さない。
ハッシュが異なる場合やファイルがない場合、監視の基準がまだない場合は、変更通知の有無にかかわらずファイルを直接読んで使用中のソースと比べる。
再束縛の直後にファイルを元の内容に戻すと、確定した内容と使用中のソースが異なるため、通知がなくても次の周期以降に読み直して変更を検出する。

監視中も周期ごとに指定されたパスを解決し直し、リンク先が変わったら新しいファイルを監視に加え、使用中のソースと内容を比べる。
初回やパス・クラス名が変わったときもソースを読む。読み取りに失敗した場合や使用中のソースと内容が異なる間は毎周期読み直す。

それ以外のビルドでは毎周期すべての束縛のソースを読む。どちらの場合も、同じパスの読み取り結果はその周期内で共有する。

## モジュールの共有

**同じスクリプトの同じ版を使う束縛は大域変数を共有する。**
ある束縛で大域変数を書き換えると、ほかの束縛からもその値が見える。束縛ごとに持つ状態はクラスのメンバに置く。

`ScriptModuleCache` は論理パスとソースの内容のハッシュが両方とも一致するモジュールを再利用する。
再読込では変更のあったパスごとにモジュールを取得し、ビルドが必要な場合も 1 パスにつき 1 回で済む。
各束縛はモジュールへの参照を 1 つずつ持ち、最後の参照が返るとキャッシュがモジュールを破棄する。

大域変数の初期化中に論理パスと内容のハッシュが同じスクリプトをもう一度束縛しようとすると、内側の束縛だけが失敗する（`BindFailed`）。
`ScriptRuntime` は理由を警告としてログに出し、モジュールのビルドも大域変数の初期化も 2 回目は行わない。
外側のビルドと束縛はそのまま続く。
同じ論理パスでも内容が違う場合や、別のスクリプトを束縛する場合は、通常どおり必要に応じてモジュールをビルドして束縛する。

たとえば、大域変数の初期化中に同じスクリプトを持つ Entity を作ると、その Entity への束縛が失敗する。
こうした Entity は大域変数の初期化が終わってから `BeginPlay` などで作る。

| `ScriptRuntime` のメソッド | 取得する件数 |
| --- | --- |
| `GetSharedModuleCount()` | キャッシュが現在保持するモジュール数 |
| `GetModuleBuildCount()` | 初期化以降にモジュールの作成を試みた回数。ビルドの失敗も含む |
| `GetModuleShareHitCount()` | 初期化以降に公開済みのモジュールをキャッシュから取得できた回数 |

Stats の `Scripting` カテゴリでモジュールのビルドを計測する区間は `ScriptRuntime::BuildModule`。
コルーチンの再開は毎フレームの `ScriptCoroutine::ResumeFrame` と固定ステップの `ScriptCoroutine::ResumeFixed` に分けて計測する。

## リロード時の状態の引き継ぎ（v2-lite）

再読込では新しいオブジェクトを構築し、旧版の `EndPlay` を呼ぶ。その後、新しいオブジェクトの `BeginPlay` を呼ぶ前に
名前と型がともに一致する `float`・`int`・`bool`・`string`・`Vector3`・`Quaternion` のメンバだけを写す。
型を変えたメンバや追加したメンバには、新しいオブジェクトの初期値が残る。

コルーチンの実行位置や待ち時間は引き継がない。再読込後も必要なコルーチンは `BeginPlay` で開始し直す。
コンパイルに失敗した場合は旧版の束縛とそのコルーチンが動き続ける。

ログ `SCRIPT_RELOAD_STATE` の `copied` は写したメンバの数、`type_mismatch` は新しい側が対象の型で、
旧版の同名のメンバと型が違った数を示す。

操作感を変える数値はメンバの初期値を変えても再読込で元に戻るため、使うたびに設定から読み出す調整値にするとよい。

## FixedTick

スクリプトのクラスは `void Tick(EntityRef, float)` を必ず持ち、`void BeginPlay(EntityRef)`・`void EndPlay(EntityRef)`・
`void FixedTick(EntityRef, float)` は任意で持てる。メソッドは初回の束縛と再読込の候補の両方で `ResolveClassMethods`
の 1 か所から探す。FixedTick を持たないスクリプトの動きは変わらない。

`ScriptRuntime::Initialize` は `ScriptComponent::RegisterTick` の直後に `ScriptComponent::RegisterFixedTick` を呼び、
World の段 `FixedTick` に GameThreadOnly の系 `Script.FixedTick` を登録する。登録済みの系はそのまま使い、登録が
必要なときに失敗すると初期化を中断する。系は `ScriptRuntime::DispatchFixedTick` を呼び、`DispatchFixedTick` は
対象の束縛を slot の番号順に `FixedTickComponent` で呼ぶ。対象は、BeginPlay 済みで有効かつ Tick が有効な Component の
束縛に限る。持ち主は同じ World に属し、階層上で有効かつ Tick が有効である必要がある。Component または持ち主が
破棄予約済みの場合や、FixedTick も `waitFixed` で待つコルーチンも持たない束縛、fault の束縛、この歩の途中で束ねた束縛は飛ばす。
この歩の途中で `BeginPlay` などから入れ子に束ねた束縛も、呼び出し条件を満たせば次の歩から呼ぶ。
失敗した束縛があっても残りの呼び出しを続け、歩の結果は `ExecutionFailed` にする。呼び出しがなかった歩は
最後の結果を変えずに `Success` を返す。

固定ステップの 1 歩の順は次のとおり(`ApplicationProcessor::AdvanceFixedSimulation`)。

1. World の段 `FixedBegin`(物理の `Physics.FixedPre`)
2. フレームの段 `FixedModulePre`(モジュールの PreFixedTick)
3. World の段 `FixedTick`: `Script.FixedTick` → `Physics.CharacterFixed` → `Physics.FixedStep`
4. フレームの段 `FixedModulePost`(モジュールの FixedTick)
5. World の段 `FixedEnd`

固定ステップのループが終わると、World の段 `LateTick` の先頭で、そのフレームの物理通知をまとめて配送する。

段の中の GameThreadOnly の系は登録の順に走る。`ScriptRuntime::Initialize` はモジュールの `InstallAll`
(物理の `PhysicsModule::RegisterWorldSystems`)より前に呼ばれるので、`Script.FixedTick` は物理の系より先に走り、
スクリプトが FixedTick で決めた速度は同じ歩の積分に入る。モジュールの導入を ScriptRuntime の初期化より前へ動かすと
この順が入れ替わる。

固定ステップ中の `Input::Pressed` は `InputMapper::ConsumeFixedPress` で蓄積した押下を取り出す。
フレームごとの押下の読み方を FixedTick で使うと、1 フレームに 0 歩や複数歩が入ったときに押下を
取りこぼしたり重ねて数えたりする。

## コルーチン

コルーチンは処理の途中で時間の経過や条件の成立を待ち、その続きから実行できる。
次の例ではクラスのメソッド `Run` を `CoroutineFn(this.Run)` で `StartCoroutine` に渡す。
`Run` はゲーム内で 0.5 秒待ってからログを出す。

```angelscript
class DelayedLog
{
    void BeginPlay(EntityRef owner)
    {
        StartCoroutine(CoroutineFn(this.Run));
    }

    void Tick(EntityRef owner, float dt) {}

    void Run()
    {
        wait(0.5);
        Log::Info("0.5 秒経過");
    }
}
```

| 型・宣言 | 使い方 |
| --- | --- |
| `funcdef void CoroutineFn()` | コルーチンの本体となる関数の型。引数も戻り値もない。 |
| `funcdef bool Predicate()` | `waitUntil` に渡す、引数を取らず真偽値を返す関数の型。 |
| `Coroutine` | コルーチンを指す値型のハンドル。`bool IsRunning() const` で開始待ち・実行中・待機中かを調べる。 |
| `Coroutine StartCoroutine(CoroutineFn@ fn)` | 呼び出した束縛にコルーチンを登録し、ハンドルを返す。 |
| `void wait(float seconds)` | `Tick` に渡されたゲームの dt で秒数を数える。 |
| `void waitReal(float seconds)` | 時間倍率の影響を受けない実時間の dt（`Unscaled`）で秒数を数える。`TimeSystem` がない場合は `Tick` の dt を使う。 |
| `void waitFrames(int frames)` | 指定したフレーム数だけ待つ。 |
| `void waitFixed(int steps)` | 固定ステップを指定した歩数だけ待つ。 |
| `void yield()` | `waitFrames(1)` と同じく次のフレームまで待つ。 |
| `void waitUntil(Predicate@ condition)` | 次のフレームから毎フレーム条件を調べ、`true` になったら再開する。 |
| `void join(const Coroutine &in other)` | 相手の終了か停止を待つ。すでに終了していればすぐ戻る。自分自身を指定すると例外になる。 |
| `bool Stop(const Coroutine &in other)` | 指定したコルーチンを停止すると `true`、すでに終了しているかハンドルが無効なら `false` を返す。 |

各 `ScriptComponent` の `Tick` が成功した直後に、`ResumeFrame` がその束縛のコルーチンを開始順に調べて再開する。
`StartCoroutine` を呼んだ時点では本体を実行しない。その束縛で次に `ResumeFrame` が走るときに初めて実行する。
`Tick` の中で登録するとその `Tick` の直後に、`ResumeFrame` の途中で登録すると次のフレームに実行を始める。

World は Tick の群と優先度が同じなら Entity を深さ優先でたどる。呼び出しの時点で Entity が階層上で無効か
破棄予約済みなら `Tick` を呼ばず、`waitReal` を含めて待ちも進まない。

各コルーチンの待ちを調べる前と `waitUntil` の条件が成立した直後に、`ScriptComponent` と持ち主の Entity の状態を確かめる。
`FixedTick` と同じく、両方が有効で `Tick` を実行でき、どちらにも破棄予約がなく、束縛が fault 状態にない場合にだけ処理を進める。
`Tick` や先に実行したコルーチンの中でどちらかを無効にしたり、破棄を予約したりすると、
その回は同じ束縛の残りのコルーチンを進めず、待ちの残りも減らさない。
`waitUntil` の条件が成立した直後に再開を見送った場合は、次に再開できるフレームで条件を調べ直さずに続きを実行する。

`waitFixed` だけは固定ステップの中で、束縛の slot 番号順に進む。`FixedTick` があれば成功した直後に再開する。
`waitFixed` でも残りの歩数を減らす前に同じ条件を確かめる。
`FixedTick` を持たない束縛でも、`waitFixed` で待つコルーチンがあれば固定ステップの対象になる。

`wait` と `waitReal` は待ち始めた次のフレームから残り秒数を減らす。`wait(0.5)` で毎回 dt が 0.1 秒なら
5 フレーム目に再開する。秒数が 0 以下なら 1 フレーム待つ。`waitFrames` と `waitFixed` は 1 未満の指定を 1 として扱う。

コルーチンの本体以外で待ちの関数（`yield`・`join` を含む）を呼ぶと例外になる。
本体や `waitUntil` の条件を調べる関数で例外が起きると、`SCRIPT_COROUTINE_EXCEPTION` に関数名と行番号を記録し、
そのコルーチンだけを停止する。束縛とほかのコルーチンは動き続ける。

`EndPlay` に伴う解放、束縛の解除、再読込での差し替えでは、オブジェクトを解放する前にその束縛のコルーチンを
すべて中止する（`Abort`）。待機中を含む同時実行数の上限は `ScriptRuntime` 全体で既定 256（仮の値）。
`ScriptRuntime::SetMaxCoroutines` で変更できる。上限に達すると `StartCoroutine` は例外を出す。

## 実行の上限

束縛はそれぞれ 1 つのコンテキストを持ち、BeginPlay・Tick・FixedTick・EndPlay と再読込の EndPlay・BeginPlay で
使い回す。呼び出しの後は `Unprepare` して関数とオブジェクトの参照を離す。同じ束縛の呼び出しの中から同じ束縛を
呼んだとき(入れ子)だけ、一時のコンテキストを作って終わったら捨てる。コンテキストは束縛を解放するときに返す。
スクリプト呼び出し中に `World::Spawn` などで束縛の表が変わることがある。呼び出しから戻って同じ束縛に触れるときは、
表の番号と世代で引き直す。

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

メッセージのコールバック、コンテキストのコールバック、両方のスタック上限、組み込みの束縛、
固定ステップの系は初期化に必須である。
いずれかを設定または登録できなければエンジンを閉じ、初期化は `LoadFailed` を返す。エンジンを閉じられない
場合は `ExecutionFailed` を返し、後始末を保留する。

## 束縛の登録と公開 API

### 登録の口とモジュールのフック

型・関数・名前空間などの登録には、GameThread 専用の `IScriptBindingRegistry` を使う。実装の
`AngelScriptBindingRegistry` は AngelScript のエンジンを借り、登録に失敗すると宣言の文字列と
出どころを `Scripting` のログに出して `false` を返す。累計の失敗件数は `GetFailureCount` で読める。
`GetEngine` で取得したエンジンに直接登録した場合、その呼び出しは登録の口の集計外になる。

`ScriptRuntime::Impl::RegisterTypes` は `Library/Core/Private/Scripting/Bindings/` の
`ScriptBindingsCore.cpp` → `ScriptBindingsMath.cpp` → `ScriptBindingsEntity.cpp` →
`ScriptBindingsInput.cpp` → `ScriptBindingsQuery.cpp` の順に登録関数を呼ぶ。
Core は add-on・気象・時間・ログ・乱数、Math は数学型と関数、Entity は `EntityRef` と `World`、
Input は入力、Query は物理クエリを登録する。後の登録が、それまでに登録した `string`、`array<T>`、
`Vector2`、`Vector3`、`Quaternion`、`EntityRef` などを使う。組み込みの束縛の登録に失敗すると
ScriptRuntime の初期化を中断する。

`IModule::RegisterScriptBindings(IScriptBindingRegistry&)` は、既定では何もしない。
ScriptRuntime の初期化は `InstallAll` より先に済む。`InstallAll` の成功後、
`ApplicationProcessor` が全モジュールを登録順にたどり、各モジュールに対して
`ScriptRuntime::RegisterModuleBindings` を呼ぶ。失敗はログに出し、残りの登録と起動を続ける。
Core は `IModule` のフックを呼び、Modules へのリンク依存を持たない。

### サービスの借用

`ScriptRuntimeServices` は気象の `EnvironmentSystem`、乱数の `RandomStreamRegistry`、
`InputSystem`、`InputMapper`、`SceneQuery`、`TimeSystem` を Application のエンジンから借りる。
`ScriptBindingContext` が借用先を保持する。実行中のサービスを使う大域関数は
`ScriptBindingContext::FromActiveContext()` で AngelScript のエンジンのユーザーデータから文脈を引く。
`EntityRef` や `EnvironmentRef` のメソッドは値に入っている文脈を使う。借用先が `nullptr` のときは
そのサービスを使えず、束縛の関数は失敗または既定値を返す。

### AngelScript の add-on

AngelScript 2.38.0 の公式 zip から `scriptstdstring`・`scriptarray`・`scriptdictionary`・
`scriptmath`・`scripthelper` と、`scripthelper` が参照する `autowrapper/aswrappedcall.h` を
無改変で収録している。配布元と収録ファイルは [AngelScript の来歴](../ThirdParty/AngelScript.md) と
[`UPSTREAM.json`](../../Library/ThirdParty/angelscript/UPSTREAM.json) に記録している。

Core の登録後は大域の `string`・`array<T>`・`dictionary` と `float sqrt(float)` などの数学関数を
使える。`std::string` は add-on の `string` を受け渡す束縛の境界に限る。受け取った文字列をエンジンで
使うときはすぐ `Container::String` または `Container::StringView` に渡す。

### 数学の値型と `Math`

`Vector2`・`Vector3`・`Quaternion`・`Transform` は大域にある値型で、エンジンの数学型との
受け渡しでは値を写す。表の `void f(...)` は AngelScript に登録するコンストラクタの宣言で、
スクリプトからは型名で構築する。

| 型 | 公開するもの | 宣言 |
| --- | --- | --- |
| `Vector2` | プロパティ | `float x`<br>`float y` |
| `Vector2` | コンストラクタ | `void f()`<br>`void f(float, float)` |
| `Vector2` | メソッド | `Vector2 opAdd(const Vector2 &in) const`<br>`Vector2 opSub(const Vector2 &in) const`<br>`Vector2 opMul(float) const`<br>`Vector2 opMul_r(float) const`<br>`Vector2 opDiv(float) const`<br>`Vector2 opNeg() const`<br>`Vector2 &opAddAssign(const Vector2 &in)`<br>`Vector2 &opSubAssign(const Vector2 &in)`<br>`Vector2 &opMulAssign(float)`<br>`Vector2 &opDivAssign(float)`<br>`bool opEquals(const Vector2 &in) const`<br>`float Length() const`<br>`Vector2 Normalized() const` |
| `Vector3` | プロパティ | `float x`<br>`float y`<br>`float z` |
| `Vector3` | コンストラクタ | `void f()`<br>`void f(float, float, float)` |
| `Vector3` | メソッド | `Vector3 opAdd(const Vector3 &in) const`<br>`Vector3 opSub(const Vector3 &in) const`<br>`Vector3 opMul(float) const`<br>`Vector3 opMul_r(float) const`<br>`Vector3 opDiv(float) const`<br>`Vector3 opNeg() const`<br>`Vector3 &opAddAssign(const Vector3 &in)`<br>`Vector3 &opSubAssign(const Vector3 &in)`<br>`Vector3 &opMulAssign(float)`<br>`Vector3 &opDivAssign(float)`<br>`bool opEquals(const Vector3 &in) const`<br>`float Length() const`<br>`float LengthSquared() const`<br>`Vector3 Normalized() const` |
| `Quaternion` | プロパティ | `float x`<br>`float y`<br>`float z`<br>`float w` |
| `Quaternion` | コンストラクタ | `void f()`<br>`void f(float, float, float, float)` |
| `Quaternion` | メソッド | `Quaternion opMul(const Quaternion &in) const`<br>`Vector3 opMul(const Vector3 &in) const`<br>`bool opEquals(const Quaternion &in) const`<br>`Quaternion Normalized() const`<br>`Quaternion Inverse() const`<br>`Quaternion Conjugate() const`<br>`Vector3 ToEuler() const` |
| `Transform` | プロパティ | `Vector3 position`<br>`Quaternion rotation`<br>`Vector3 scale` |
| `Transform` | コンストラクタ | `void f()`<br>`void f(const Vector3 &in, const Quaternion &in, const Vector3 &in)` |
| `Transform` | メソッド | `Transform opMul(const Transform &in) const`<br>`Vector3 TransformPoint(const Vector3 &in) const`<br>`Vector3 TransformDirection(const Vector3 &in) const`<br>`Vector3 TransformVector(const Vector3 &in) const`<br>`Transform Inverse() const` |

`Math` 名前空間の関数は次のとおり。

| 宣言 |
| --- |
| `float Dot(const Vector3 &in, const Vector3 &in)` |
| `Vector3 Cross(const Vector3 &in, const Vector3 &in)` |
| `float Distance(const Vector3 &in, const Vector3 &in)` |
| `Vector3 Lerp(const Vector3 &in, const Vector3 &in, float)` |
| `Quaternion Slerp(const Quaternion &in, const Quaternion &in, float)` |
| `Quaternion Lerp(const Quaternion &in, const Quaternion &in, float)` |
| `Quaternion LookRotation(const Vector3 &in)` |
| `Quaternion LookRotation(const Vector3 &in, const Vector3 &in)` |
| `Quaternion FromAxisAngle(const Vector3 &in, float)` |
| `Quaternion FromEuler(const Vector3 &in)` |
| `Quaternion FromToRotation(const Vector3 &in, const Vector3 &in)` |
| `float Dot(const Quaternion &in, const Quaternion &in)` |
| `float Angle(const Quaternion &in, const Quaternion &in)` |
| `Quaternion RotateTowards(const Quaternion &in, const Quaternion &in, float)` |

### `EntityRef` の寿命とメソッド

`EntityRef` は文脈・ハンドル番号・世代を持つ値型である。`ScriptBindingContext` はハンドル番号ごとに
`Entity*` と世代を保持する。Entity 自身か祖先に破棄予約が立つと、参照はすぐに無効になる。
破棄、`RemoveInner` による切り離し、または木に属したままの解放で部分木が World の木から外れるときは、
`World::UnbindEntitySubtreeRows` の先頭で除去を通知し、部分木の各 Entity のハンドルの世代を進める。
同じ World 内で `World::ReparentEntity` により親を付け替えても、参照は有効なままである。
参照の単位は Entity なので、ScriptComponent だけが破棄された場合は同じ Entity を参照し続けられる。

| 型 | メソッドの宣言 |
| --- | --- |
| `EntityRef` | `EnvironmentRef GetEnvironment() const` |
| `EntityRef` | `bool IsValid() const` |
| `EntityRef` | `Vector3 GetPosition() const` |
| `EntityRef` | `bool SetPosition(const Vector3 &in)` |
| `EntityRef` | `bool SetAnimFloatByIndex(uint, float)` |
| `EntityRef` | `bool SetAnimIntByIndex(uint, int)` |
| `EntityRef` | `bool SetAnimBoolByIndex(uint, bool)` |
| `EntityRef` | `bool SetAnimTriggerByIndex(uint)` |
| `EntityRef` | `bool SetHoldProfileByIndex(uint)` |
| `EntityRef` | `bool DetachHeldItem()` |
| `EntityRef` | `Quaternion GetRotation() const` |
| `EntityRef` | `bool SetRotation(const Quaternion &in)` |
| `EntityRef` | `string GetName() const` |
| `EnvironmentRef` | `bool SetRain(float, float)` |
| `EnvironmentRef` | `bool SetWind(float, float, float, float)` |
| `EnvironmentRef` | `bool SetCloudCover(float, float)` |
| `EnvironmentRef` | `bool SetFogDensity(float, float)` |
| `EnvironmentRef` | `float GetRain() const` |
| `EnvironmentRef` | `float GetWetness() const` |
| `EnvironmentRef` | `float GetCloudCover() const` |

### 名前空間ごとの宣言

#### `Time`

`Time::dt` は通常のフレームの長さで、`FixedTickComponent` の実行中は固定ステップの長さになる。
`Time::fixedDt` は直近の固定ステップの長さで、最初の固定ステップまでは 0。
`ScriptRuntime::DispatchFixedTick` は、FixedTick を持つスクリプトがない場合も各固定ステップの入口でその長さを記録する。
`Time::now` は `BeginFrameMaintenance` に渡された dt の累計で、負の値や非有限値は 0 として扱う。
`Time::timeScale` は `TimeSystem` の `World / Unscaled` で、借用先がない場合や `Unscaled` が
正でない場合は 1 を返す。

| 宣言 |
| --- |
| `float get_dt() property` |
| `float get_fixedDt() property` |
| `double get_now() property` |
| `float get_timeScale() property` |

#### `Log`

カテゴリ `Script` にログを出す。呼び出し元の節と行を取得できる場合は本文の前に
`<section>:<line>:` を付ける。Release ではログ出力が無効で無音になる。

| 宣言 |
| --- |
| `void Info(const string &in)` |
| `void Warning(const string &in)` |
| `void Error(const string &in)` |

#### `Random`

`RandomStreamRegistry` から `Random::Stream` で選んだ乱数の流れを使う。
`Random::Stream` の列挙値は `Gameplay`・`AI`・`Cosmetic`。

| 宣言 |
| --- |
| `uint NextUInt(Stream)` |
| `float NextFloat(Stream)` |
| `float Range(Stream, float min, float max)` |
| `uint Below(Stream, uint bound)` |

#### `Input`

アクションと軸は登録した名前で `InputMapper` から読む。固定ステップ中の `Pressed` は
`ConsumeFixedPress` で蓄積した押下を消費する。生のキーはキー名の表の綴り (`Space` など) を使う。
[キー名の表](../../Library/Core/Public/Input/InputBindingNames.h)

| 宣言 |
| --- |
| `bool IsActive(const string &in action)` |
| `bool Pressed(const string &in action)` |
| `bool Held(const string &in action)` |
| `bool Released(const string &in action)` |
| `Vector2 Axis(const string &in action)` |
| `bool IsKeyDown(const string &in key)` |
| `bool IsKeyPressed(const string &in key)` |
| `bool IsKeyReleased(const string &in key)` |

#### `Query`

`QueryHit`・`QueryFilter`・`QueryTrigger` は大域にある。`QueryHit.normal` は当たった面の外向き
(対象から問い合わせ側への押し出し向き)である。`Raycast`・`SweepSphere`・`SweepCapsule` は
最も近い当たり 1 件を `hit` に入れ、当たりがなければ `false` を返す。

| 型 | 公開するもの | 宣言・列挙値 |
| --- | --- | --- |
| `QueryHit` | コンストラクタ | `void f()` |
| `QueryHit` | プロパティ | `EntityRef entity`<br>`bool hasEntity`<br>`Vector3 point`<br>`Vector3 normal`<br>`float distance`<br>`float depth`<br>`bool startPenetrating`<br>`uint8 surfaceId` |
| `QueryFilter` | コンストラクタ | `void f()` |
| `QueryFilter` | プロパティ | `uint layerMask`<br>`QueryTrigger trigger`<br>`EntityRef ignoreEntity`<br>`bool staticOnly`<br>`bool excludeHeightFields` |
| `QueryTrigger` | 列挙値 | `Include`・`Exclude`・`Only` |

| 宣言 |
| --- |
| `bool Raycast(const Vector3 &in origin, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())` |
| `array<QueryHit>@ RaycastAll(const Vector3 &in origin, const Vector3 &in direction, float maxDistance, const QueryFilter &in filter = QueryFilter())` |
| `array<QueryHit>@ OverlapSphere(const Vector3 &in center, float radius, const QueryFilter &in filter = QueryFilter())` |
| `array<QueryHit>@ OverlapCapsule(const Vector3 &in pointA, const Vector3 &in pointB, float radius, const QueryFilter &in filter = QueryFilter())` |
| `bool SweepSphere(const Vector3 &in center, float radius, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())` |
| `bool SweepCapsule(const Vector3 &in pointA, const Vector3 &in pointB, float radius, const Vector3 &in direction, float maxDistance, QueryHit &out hit, const QueryFilter &in filter = QueryFilter())` |

#### `World`

`Spawn` はシーンの JSON を読み、読み込みに成功した Prefab をパスごとにキャッシュする。
読み込みに失敗したパスは、次の `Spawn` で読み直す。指定した位置と回転は、ルートを World に追加する前に
Prefab の上書きとして適用するため、`BeginPlay` から参照できる。
スキーマ照合で除外された記録がある場合も、照合と同じ規則で文書の記録と生成する節を組にする。
照合を通った最初のルートの文書上の添字を指す `EntityRefId` のうち、持ち主と参照先がどちらも生成された参照は、
シーンの読み込みと同じ順序で、`SpawnPrefab` が戻った後（`BeginPlay` の後）に、参照先 Entity の新しい `ObjectId` へ張り替える。
`World::Finalize` がルートを破棄している間、`Spawn` は生成を行わず、無効な `EntityRef` を返す。

`Find` は World のルートから木を深さ優先で線形にたどり、破棄予約の部分木を飛ばして、
名前が一致する最初の Entity を返す。`Destroy` は `MarkForDestroy` で破棄を予約する。

| 宣言 |
| --- |
| `EntityRef Spawn(const string &in path, const Vector3 &in position, const Quaternion &in rotation)` |
| `EntityRef Find(const string &in name)` |
| `bool Destroy(const EntityRef &in entity)` |

#### `Camera`

`GetMain` は、`RenderWorld::SetMainCamera` に渡した主カメラのプロキシの生成元を、この World の
`CameraComponent` から探し、その持ち主の Entity を返す。生成元 ID があり、デバッグカメラや手で作った
プロキシのように対応する `CameraComponent` がない場合や、生成元が破棄済みまたは破棄予約済みの場合は、
無効な `EntityRef` を返す。

エンジンがないか、主カメラが未設定などで生成元 ID が 0 のときだけ、有効かつアクティブで破棄予約されていない
`CameraComponent` のうち、描画順が最小のものを選ぶ。描画順が同じなら、World のルートから親を先に深さ優先で
たどって最初に見つかったものを選ぶ。どちらの探索でも破棄予約された部分木は飛ばす。
画角は度、焦点距離はミリメートルで渡す。クリップ面は `0 < nearPlane < farPlane` が必要。

アーム長・オフセット・支点の関数は `SpringArmComponent` を持つ Entity に使う。Game の `FollowCameraComponent` は
その派生なので同じ関数で扱える。`SetPivot` は支点を解決できない `EntityRef` を渡すと、支点を解除して `true` を返す。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `EntityRef GetMain()` | 対応する Entity が見つからなければ無効な `EntityRef` |
| `float GetFieldOfView(const EntityRef &in)` | `0.0f` |
| `bool SetFieldOfView(const EntityRef &in, float degrees)` | `false` |
| `float GetFocalLength(const EntityRef &in)` | `0.0f` |
| `bool SetFocalLength(const EntityRef &in, float millimeters)` | `false` |
| `float GetFocusDistance(const EntityRef &in)` | `0.0f` |
| `bool SetFocusDistance(const EntityRef &in, float distance)` | `false` |
| `float GetNearPlane(const EntityRef &in)` | `0.0f` |
| `float GetFarPlane(const EntityRef &in)` | `0.0f` |
| `bool SetClipPlanes(const EntityRef &in, float nearPlane, float farPlane)` | `false` |
| `float GetArmLength(const EntityRef &in)` | `0.0f` |
| `bool SetArmLength(const EntityRef &in, float length)` | `false` |
| `Vector3 GetTargetOffset(const EntityRef &in)` | ゼロベクトル |
| `bool SetTargetOffset(const EntityRef &in, const Vector3 &in)` | `false` |
| `EntityRef GetPivot(const EntityRef &in arm)` | 支点がなければ無効な `EntityRef` |
| `bool SetPivot(const EntityRef &in arm, const EntityRef &in pivot)` | アームがないか、解決した支点を設定できなければ `false` |

#### `Env`

設定関数は環境が無効か引数に有限でない数があれば `false` を返す。天候の設定と `Manual` モードでの
`SetTimeOfDay` は、`seconds` が正なら `SmoothStep` で遷移し、0 以下なら即時に設定する。
`Manual` での時刻の遷移は 24 時間周期の短い向きに進むため、23 時から 1 時へは 0 時をまたいで進む。

太陽が `Clock` モードのとき、`SetTimeOfDay` は現在から次に来る指定の時刻へ時計を進める。
`seconds` が 0 なら `SkipTo` で飛ばし、`DiscontinuityId` を進める。正なら時計の通常の進行を止め、開始時刻から
次に来る指定の時刻までを `SmoothStep` で補間する。`seconds` 秒で指定の時刻に着き、完了したフレームの余り時間は
捨てて、次の `Tick` から `ClockTimeScale` に従う通常の進行に戻る。例えば、23 時に `ClockTimeScale` が 1800 の状態で
`SetTimeOfDay(1, 2)` を呼び、1 秒ずつ `Tick` を 2 回進めると 1 時になる。

現在の時刻と公開 API の `float` 精度で同じ時刻を指定すると、進行中の遷移を止め、時刻を変えずに `true` を返す。
そのため、有効な `s` を使った `SetTimeOfDay(GetTimeOfDay(), s)` では時刻が変わらない。
遷移を受け付けた時点で `OnChanged(TargetSet)` を 1 回出す。途中と終了時には通知を出さず、`DiscontinuityId` も進めない。
`SkipTo`・`SkipTime`・`LoadState`・`SetImmediate`・`Disable` は進行中の時計の遷移を止める。

`Clock` の間、予定表が決める天候の欄を設定しようとすると `false` を返す。対象の欄は
`EnvironmentSystem::GetClockDrivenFields()` で確認でき、この制限は `EnvironmentRef` の設定関数にも当てはまる。

取得関数は環境の現在の状態を読み、借用先がないときは `0.0f` を返す。環境が有効かは `IsEnabled` で確かめる。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `bool SetRain(float intensity, float seconds)` | `false`。`Clock` の予定表が雨量を決める場合も含む。 |
| `bool SetWind(float directionYawDegrees, float speed, float gust, float seconds)` | `false`。`Clock` の予定表が風向・風速・突風のいずれかを決める場合も含む。 |
| `bool SetCloudCover(float cover, float seconds)` | `false`。`Clock` の予定表が雲量を決める場合も含む。 |
| `bool SetFogDensity(float density, float seconds)` | `false`。`Clock` の予定表が霧の密度を決める場合も含む。 |
| `bool SetTimeOfDay(float hours, float seconds)` | `false`。`Clock` で `seconds` が負の場合も含む。 |
| `float GetRain()` | `0.0f` |
| `float GetWetness()` | `0.0f` |
| `float GetCloudCover()` | `0.0f` |
| `float GetFogDensity()` | `0.0f` |
| `float GetTimeOfDay()` | `0.0f` |
| `float GetWindDirection()` | `0.0f` |
| `float GetWindSpeed()` | `0.0f` |
| `float GetWindGust()` | `0.0f` |
| `bool IsEnabled()` | `false` |

#### `Anim`

名前付きのパラメータと状態機械の関数は `AnimatorComponent` を、再生状態と再生速度の関数は
`SkinnedMeshComponent` を持つ Entity に使う。パラメータの名前や型がグラフと合わない場合、設定は失敗する。
`GetNextState` は遷移先がない場合も空文字列を返す。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `bool SetFloat(const EntityRef &in, const string &in name, float value)` | `false` |
| `bool SetInt(const EntityRef &in, const string &in name, int value)` | `false` |
| `bool SetBool(const EntityRef &in, const string &in name, bool value)` | `false` |
| `bool SetTrigger(const EntityRef &in, const string &in name)` | `false` |
| `bool RequestState(const EntityRef &in, const string &in machine, const string &in state, float seconds)` | `false` |
| `string GetState(const EntityRef &in, const string &in machine)` | 空文字列 |
| `string GetNextState(const EntityRef &in, const string &in machine)` | 空文字列 |
| `double GetNormalizedTime(const EntityRef &in, const string &in machine)` | `0.0` |
| `bool IsTransitioning(const EntityRef &in, const string &in machine)` | `false` |
| `bool SetPlaying(const EntityRef &in, bool playing)` | `false` |
| `bool IsPlaying(const EntityRef &in)` | `false` |
| `bool SetPlaybackRate(const EntityRef &in, float rate)` | `false` |
| `float GetPlaybackRate(const EntityRef &in)` | `0.0f` |

#### `Audio`

Audio モジュールは `IModule::RegisterScriptBindings` を通して登録する。大域の `SoundHandle` は音の再生番号と
世代を持つ値型で、`void f()` で無効な値を作る。音が破棄されたり、鳴り終わって再生枠が解放されたりすると、
既存のハンドルも無効になる。`bool IsValid() const` と `Audio::IsPlaying` は、世代が一致する有効な再生枠があり、
停止要求が出ていない場合に `true` を返す。停止を受け付けた音はフェード中も無効と扱う。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `SoundHandle Play(const string &in name, float volume = 1.0f)` | 無効な `SoundHandle` |
| `SoundHandle PlayAt(const string &in name, const Vector3 &in position, float volume = 1.0f)` | 無効な `SoundHandle` |
| `bool Stop(SoundHandle handle, float fadeSeconds = -1.0f)` | `false` |
| `bool SetVolume(SoundHandle handle, float volume)` | `false` |
| `bool SetPitch(SoundHandle handle, float semitones)` | `false` |
| `bool IsPlaying(SoundHandle handle)` | `false` |

#### `Events`

`OnAnimEvent` は対象の `AnimatorComponent`、`OnSocketAttached` と `OnSocketDetached` は対象の
`SocketAttachmentComponent` を購読する。購読は呼び出したスクリプトの束縛に属する。成功すると 0 以外の
購読 ID を返し、`Unsubscribe` にその ID を渡して解除できる。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `uint64 OnAnimEvent(const EntityRef &in target, EventCallback@ callback)` | `0` |
| `uint64 OnSocketAttached(const EntityRef &in target, EventCallback@ callback)` | `0` |
| `uint64 OnSocketDetached(const EntityRef &in target, EventCallback@ callback)` | `0` |
| `bool Unsubscribe(uint64 id)` | 未知または解除済みの ID なら `false` |

#### `Physics`

Physics モジュールの購読は、対象 Entity の登録済みの `ColliderComponent` に対して行う。成功時の購読 ID は
`Events::Unsubscribe` で解除できる。

| 宣言 | 失敗時の戻り値 |
| --- | --- |
| `uint64 OnHit(const EntityRef &in target, EventCallback@+ callback)` | `0` |
| `uint64 OnOverlapBegin(const EntityRef &in target, EventCallback@+ callback)` | `0` |
| `uint64 OnOverlapEnd(const EntityRef &in target, EventCallback@+ callback)` | `0` |

### 取得の口が無い値

`Anim` の名前付き `float`・`int`・`bool` パラメータとトリガーは設定のみできる。`Audio` の音量とピッチも設定のみできる。

### イベントの型と配送

大域のコールバック型は `funcdef void EventCallback(const ScriptEvent &in)`。`ScriptEvent` は値型で、
`void f()`、`void f(const ScriptEvent &in)`、`ScriptEvent &opAssign(const ScriptEvent &in)` を持つ。

| 型 | 公開するもの | 宣言・列挙値 |
| --- | --- | --- |
| `EventKind` | 列挙値 | `AnimationEvent`・`SocketAttached`・`SocketDetached`・`Hit`・`OverlapBegin`・`OverlapEnd` |
| `ScriptEvent` | プロパティ | `EventKind kind`<br>`EntityRef self`<br>`EntityRef other`<br>`Vector3 point`<br>`Vector3 normal`<br>`float value`<br>`int intValue`<br>`string name` |

`kind` はイベントの種類、`self` は購読の対象 Entity。`self` と `other` はキューに積む時点で `EntityRef` に写す。
使うときは `IsValid()` で確認する。種類ごとに使わない欄は、無効な参照・ゼロ・空文字列のいずれかの既定値になる。

| `kind` | 種類ごとの欄 |
| --- | --- |
| `AnimationEvent` | `name` はイベント名、`value` はイベントに設定された数値。`intValue` は `0` が `Point`、`1` が `Begin`、`2` が `End`。 |
| `SocketAttached` | `Attach` が成立したときにキューに積む。`other` と `name` はその時点の付け先 Entity とソケット名。 |
| `SocketDetached` | `Detach` が装着状態を解除したときにキューに積む。`other` と `name` は取り外す前の付け先 Entity とソケット名。 |
| `Hit`・`OverlapBegin`・`OverlapEnd` | `other` は相手のコライダーの Entity、`point` は接触点、`normal` は接触法線（受け手に合わせて符号を反転）、`value` は法線方向の力積。重なりの開始・終了では `value` は `0.0f`、終了時の接触点と法線は最後の重なりの値。 |

#### 配送の時点とキュー

物理のネイティブ通知は遅延キューに積む。1 フレームに固定ステップが何回あっても、そのループが終わってから、
World の段 `LateTick` の先頭で系 `Script.DeliverEvents` が GameThread でまとめて 1 回配送する。
World の変換更新、`PostPhysics` 以降の群の Tick、`GameplayModule::LateTick` より前に届く。
コールバックからコライダーや Entity を追加でき、追加したコライダーは次のフレームの固定ステップから入る。

フレーム末尾の `EndFrameMaintenance` でも配送を行い、`LateTick` より後にキューに積まれたアニメのイベントや
ソケットの付け外しなどを配送する。ポーズなどで World が進まないフレームはここで配送する。

ソケットの付け外しは、`SocketAttachmentComponent::OnAttached`・`OnDetached` のネイティブ通知を受け、
`Attach` が成立した直後と `Detach` が付け先を消した直後に、対象・付け先・ソケット名をキューに積む。
`EndPlay`・`Finalize`・追従の失敗に伴う取り外しも含む。配送の間に付けて外した場合や、外して同じ付け先の
同じソケットへ付け直した場合も、各操作の通知を 1 件ずつ配送する。通常は発生の順に届く。プロファイルの
切り替えや装着時の混ぜの完了では通知しない。

対象またはその親階層が破棄予約済みであれば、キューに積む時点で `self` は無効になる。付け先を解決できない場合や
付け先またはその親階層が破棄予約済みの場合は、`other` が無効になる。キューに積んだ後で破棄予約や除去が
行われた場合も、該当する参照は使う時点で無効になる。

保留中のキューは全購読で 1024 件まで。満杯になると、先に積んだ項目を残し、新しい項目を捨てる。
破棄件数を数え、最初のあふれで警告をログに出す。配送を始めるときにその回の項目を取り出し、
コールバック中に積んだ項目は次の配送に回す。

#### 購読の自動解除

購読した束縛の `EndPlay` に伴う解放、`UnbindComponent`、再読込での旧版の差し替え、Runtime の終了で購読を解除する。
再読込の候補を作れず旧版が残る場合は、その購読も残る。実行失敗で fault になった束縛の購読はその時点で解除する。
解除済みの購読宛てにキューへ積まれていた項目は、配送時に飛ばす。

#### モジュールから購読の源を足す

モジュールは `IModule::RegisterScriptBindings` で購読関数を登録する。購読関数は GameThread で
`IScriptEventSink::FromActiveScript()` から受け口を取得し、必要に応じて `ResolveEntityRef` で対象を解決する。
`AddSubscription` にコールバックと `IScriptEventSource` を渡すと、成功時は受け口がコールバックの参照を 1 つ保持する。
引数として受けた参照の解放は呼び手が受け持つ。

源は借用されるため、解除までモジュール側で生かす。ネイティブ通知を使う源は、通知の受け手から `EnqueueEvent` に
購読 ID と `ScriptEventPayload` を渡す。状態差分を使う源は、配送直前に GameThread で呼ばれる
`PollScriptEvents` で積める。解除時に一度呼ばれる `OnScriptSubscriptionReleased` でネイティブの通知口を外し、
資源を解放する。以後、その源からはキューに積まない。

### 既知の制限

- `World::Spawn` では、別のルートを指す `EntityRefId` は参照なしになる。
- スキーマ照合で除外された Entity を指す参照は、その参照だけ警告を出して参照なしにする。
  照合後の構造が文書の記録と組にできない場合（クラスの安定 ID か数が合わない場合）は、張り替えをすべて省略して警告を出す。
- シーンの JSON にルートが 2 つ以上ある場合、スキーマ照合を通った最初のルートだけを生成する。
- `World::Find` は木を線形に探索する。
- `Script.DeliverEvents` を World の段 `LateTick` の先頭に置くため、既存の系は名前の接頭辞 `LateTick.` で見分ける。
  別の名前で `ScriptRuntime::Initialize` より前に登録された系は、配送より前に走ることがある。
- 配送は固定ステップの描画補間用の変換を取り込んだ後に走る。固定ステップで補間する Entity の位置をコールバックで
  動かした場合、その位置が描画の補間に入るのは次の固定ステップから。
- アニメのイベントとソケットの付け外しの購読を外すときは、破棄予約中の Entity も探すために World の木をたどる。
  購読が多いシーンでは、終了時や `EndPlay` で走査が重なる。
- 系の実行中に生成した付け先 Entity の ECS の行の作成が後回しになっている場合、行ができる前に付けると `other` が無効になる。
  付け先は通知をキューに積む時点で解決するため、配送までに行ができても、その通知の `other` は無効のままになる。
- `OnAttached`・`OnDetached` のネイティブの受け手が、スクリプトの購読が通知を受ける前に逆の操作を行うと、
  入れ子の通知が先にキューに積まれることがある。例えば `OnAttached` の受け手が `Detach` を呼び、スクリプトに
  取り外しが装着より先に届くことがある。
