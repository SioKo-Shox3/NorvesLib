# 音声の構成と更新順序

音声は、バックエンドに依存しない論理サウンド層と voice の寿命管理を、
実際の出力に接続するアダプタに分けている。

## 層の構成

```text
Game / AudioComponent / AudioGameModeOwner
          ↓
ISoundSystem / SoundSystem ← SoundBank ← AudioClipLoader
          ├──→ AudioMixerDomain ← IAudioMixer ← IAudioModule::GetMixer()
          │          │
          ↓          ↓
         IAudioService
          ↓
IAudioBackend → XAudio2Backend または NullAudioBackend
```

| 層・要素 | 役割 |
|---|---|
| `NorvesAudioDomain` | バックエンド非依存の静的ライブラリ。`Library/Modules/Audio/CMakeLists.txt` に構成がある。 |
| `IAudioMixer` / `AudioMixerDomain` | 音声モジュールが所有するミキサーの公開窓口と実装。バスの構成・音量・ダッキングの状態を保持し、サービスに反映する。 |
| `IAmbienceMixer` / `AmbienceMixerImpl` | 環境入力からループ音の層を混ぜ、リバーブの環境を渡す。 |
| `AudioZoneComponent` | リスナーの位置で屋内度とリバーブを上書きする領域を定める。 |
| `IAudioService` | voice の生成・再生・停止・破棄、世代付きハンドル、PCM の保持とイベントを管理し、ストリームの voice の補充を行う。 |
| `ISoundSystem` / `SoundSystem` | 音の定義とバンク、フェード、同時発音の制限と奪取、cooldown・dedupe、持ち主のキーを扱う。 |
| `SoundBank` | JSON のバンクを解析し、音の定義とクリップの参照を検証する。 |
| `SoundClip` | 音の定義と再生中のインスタンスが使うクリップ。PCM とストリームのどちらか一方の資源を共有する。 |
| `AudioClipLoader` | `ParseCookedAudio` が返す `Codec` に従い、NVAUD v0・v1 の PCM16 は `AudioClipResource`、v1 の Vorbis は `AudioStreamResource` として読み込む。 |
| `AudioStreamResource` | NVAUD v1 の Vorbis ペイロードを圧縮のまま保持し、voice ごとに独立したデコーダを作る。 |
| `NullAudioBackend` | 音を出さずに voice を扱う。PCM はワンショットの開始時とループの停止時に終端を通知する。ストリームは開始後、一時停止していない間だけ、`GetVoiceQueuedBufferCount` の問い合わせごとに提出済みのチャンクを 1 本消費する。自然終了の `Drained` は終端の印が付いたチャンクを消費したときだけ通知する。 |
| `AudioComponent` | Entity に属する音の再生と持ち主の寿命を結び付ける。 |
| `AudioGameModeOwner` | GameMode を包み、退場後にそのモードのキーに属する音を停止する。 |
| `NorvesAudioBackend_XAudio2` | XAudio2 を使って voice を実出力するプラットフォーム側のアダプタ。 |
| `NorvesModule_Audio` | XAudio2 バックエンドとドメインをつなぎ、音声モジュールを登録する。 |

## バンクのクリップと再生方式

バンクの各定義は `clips` に音声のパスを並べる。cook 済みの音声がなく、ばらのファイルが見つかった場合は PCM16 の WAV だけを読み、成功すると `AUDIO_COOKED_MISSING` を出す。
ばらの `.ogg` は読み込めない。Vorbis で再生するには `.ogg` を NVAUD v1 に cook しておく。どちらの方式も 44.1 kHz と 48 kHz のモノラルとステレオに対応する。

定義ごとに `stream` を真偽値で指定できる。省略すると先頭のクリップから再生方式を決める。Vorbis なら `true`、PCM16 なら `false` になる。定義内のクリップはすべて同じ方式で再生できる必要がある。

| 拒否する条件 | 診断の理由 | `Detail` |
|---|---|---|
| `stream` が真偽値ではない | `InvalidValue` | `stream` |
| `stream` が `true` で PCM16 を含む、`false` で Vorbis を含む、または省略時に両方を含む | `StreamMismatch` | 食い違いの内容と該当するクリップのパス |
| NVAUD のコーデックが未対応 | `UnsupportedCodec` | クリップのパス |
| `spatial` が `3d` でステレオを含む | `SpatialStereoClip` | クリップのパス |

バンクは該当する定義だけを拒否し、ほかの定義を読み続ける。コードから直接 `RegisterDefinition` を呼ぶ場合も、`bStream` と `IsStream()` が一致しないクリップがあれば `Rejected` を返す。

`SoundSystem` は PCM とストリームを同じ `Instance` で管理する。フェード、優先度、奪取、バスの選択、休眠、3D の処理、持ち主ごとの停止は共通である。

### クリップごとのループと音量

バンクの `loop` と再生時に選んだクリップから、ループするかどうかを決める。

| `loop` | `SoundLoopMode` | 再生方法 |
|---|---|---|
| 省略 | `FromClip` | NVAUD v1 のヘッダにループ区間があるクリップだけを繰り返す。 |
| `true` | `On` | どのクリップも繰り返す。 |
| `false` | `Off` | どのクリップも 1 回だけ再生する。 |

同じ定義にループ区間のあるクリップとないクリップを混ぜられる。環境音の層に指定できるのは、どのクリップを選んでもループする定義だけである。

ループする場合は次の順で区間を決める。

1. バンクの定義に `loop_begin_frame` と `loop_length_frames` の少なくとも一方があれば、値が 0 でも定義の区間を使う（`bHasLoopRange` が真）。省いた項目は 0 とする。開始が 0 なら先頭から、長さが 0 なら末尾まで繰り返す。
2. 両方を省き、クリップにループ区間があれば、`loop: true` の場合もその区間を使う。終端のフレームは含めず、長さは終端から開始を引いて求める。
3. どちらにも区間がなければ、クリップ全体を繰り返す。

ループしない場合に定義の開始か長さが 0 以外なら、`IsPlayableVoiceDesc` の検査で再生を断り、`InvalidState` を返す。

定義の `volume_db` に選んだクリップの `GainDb` と音量の揺らぎを dB 単位で足し、基本の音量を `BaseGain = 10^((volume_db + GainDb + 揺らぎ) / 20)` で求める。同時発音数が全体の上限に達すると、`IsLowerVoiceRank` は優先度が同じ声の音量を `BaseGain × 再生の音量 × フェード利得` で比べる。ばらの WAV と NVAUD v0 はループ区間を持たず、`GainDb` は 0 dB である。

## Game の既定の組み立て

音声を有効にした通常起動では、`Game/GameApplicationHandler.cpp` の
`OnPreInitialize` が `AudioModuleOptions::bAllowNullBackendFallback` を有効にして登録する。
XAudio2 の生成または初期化に失敗すると `NullAudioBackend` へ切り替え、
`AUDIO_BACKEND fallback=null reason=...` を記録する。
`IAudioModule::GetBackendStatus()` から種類・フォールバックの有無・理由を取得できる。

`--m9-world-smoke` と `--audio-smoke` の全モードでは `NullAudioBackend` へのフォールバックを許可しない。
`--audio-smoke` は値を付けないと雨と足音を鳴らす。`spatial`、`stream`、`ambience` の指定とログの読み方は[「起動しての音の確かめ」](#起動しての音の確かめ)を参照。

通常起動の `OnPostInitialize` は音声モジュールがあれば既定のバンク
`Assets/Audio/Banks/default.soundbank.json` を論理パス
`Audio/Banks/default.soundbank.json` で読み、結果を `AUDIO_BANK ...` に記録する。
読み込みは同期で行い、不正な定義については診断を返す。

既定のバンクには 17 件の音の定義がある。

| 用途 | 件数 | 音の名前 |
|---|---:|---|
| `--audio-smoke` の雨と足音 | 2 | `Ambience.RainLoop`、`Foley.Footstep` |
| 環境音 | 4 | `Ambience.Wind`、`Ambience.RainLight`、`Ambience.RainHeavy`、`Ambience.GrassRustle` |
| 足音 | 9 | 草・土・岩・その他の 4 種類に乾いた音と濡れた音が各 1 件。水しぶきは `Footstep.Splash` |
| 打音 | 2 | `Impact.Light`、`Impact.Heavy` |

WAV はすべて `Scripts/GenerateProvisionalAudio.py` で生成した `Assets/Audio/Provisional/` の仮の合成音である。
各定義の `source_ref` に「仮・合成」と生成スクリプトのパスを記録している。
既定のバンクと同じく、これらの WAV と足音・環境音・イベントの JSON は配布用の自動変換（cook）に登録していない。
cook の有無にかかわらず、`AssetSystem` には `Assets/` を除いた同じ論理パスを渡す。
音を差し替えるときは、バンクの `clips` と出所を表す `source_ref` を設定する。

## 起動しての音の確かめ

音声を有効にした Game で、次のいずれかを指定する。`spatial`、`stream`、`ambience` は `NORVES_GAME_AUDIO` が定義され、`NORVES_BUILD_DEVELOPMENT` が有効な構成（Debug、RelWithDebInfo）に限る。この 3 モードは Release に含まれない。

| Game の引数 | 台本の `-Mode` | 鳴らす音 |
|---|---|---|
| `--audio-smoke` | `basic`（既定） | 雨音を 3 秒かけて立ち上げ、足音を 50 ms 間隔で 100 回鳴らす。 |
| `--audio-smoke=spatial` | `spatial` | 雨音を半径 5 m で正面から右回りに 2 周させる（1 周 8 秒）。正面で 16 秒かけて 5 m から 25 m まで離して戻す。続く 7 秒は打音に合わせて雨音を下げ、最後の 8 秒は打音の残響を変える。 |
| `--audio-smoke=stream` | `stream` | `Audio/Banks/audio_smoke_stream.soundbank.json` から Vorbis のストリームを 3 本同時に繰り返し再生する。途中でゲームスレッドを一時停止する（ヒッチ）。 |
| `--audio-smoke=ambience` | `ambience` | 雨を強めてから弱め、濡れ具合に応じた足音を草・土・岩の順で鳴らす。既定では 3 秒ごとに地表、9 秒ごとに歩様を替える。 |

どのモードでも `GameAudioInputs::Install` は呼ばない。`ambience` は `Audio/Footsteps.json` と `Audio/Ambience/Default.ambience.json` を自分で読み込み、合成した地表から地表名・濡れ具合・水深を返す。雨量は指定時間の最初の 4 割で 0 から 1 に上げ、次の 2 割で 1 に保ち、残りの 4 割で 0 に戻す。地表は 3 秒ごとに替える。指定時間が 18 秒未満なら、その 1/6 を間隔とする。地表が一巡するたびに歩様を替える。

| Game の追加引数 | 台本の引数 | モード | 意味と範囲 |
|---|---|---|---|
| `--audio-smoke-minutes=<m>` | `-Minutes` | `stream` | 再生時間。0 分を超え 1440 分以下。小数も指定できる。既定は 10 分。 |
| `--audio-smoke-hitch-at=<s>` | `-HitchAtSeconds` | `stream` | 再生開始からヒッチまでの秒数。0 以上で再生時間未満。既定は再生時間の半分。 |
| `--audio-smoke-hitch-ms=<ms>` | `-HitchMs` | `stream` | 停止時間。0〜10000 の整数で、既定は 300 ms。0 なら止めない。 |
| `--audio-smoke-rain-seconds=<s>` | `-RainSeconds` | `ambience` | 雨が強まり、やむまでの時間。5〜3600 秒で、既定は 40 秒。 |

Game は未知のモード、同じ引数の重複、モードに合わない引数、数値に変換できない値や範囲外の値を受け取ると、日本語で `LOG_ERROR` を出して起動を止める。台本もモードに合わない引数があれば Game を起動する前にエラーを出す。

### 台本の使い方

Windows で `Game` と `AssetCook` を同じ構成でビルドし、リポジトリのルートで `Scripts/Test-AudioSmoke.ps1` を実行する。台本は毎回、一時フォルダに素材を変換してから Game を起動する。音が鳴り始めるまでに変換の時間がかかる。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1 -Mode spatial -EvidenceDir .\logs\audio\spatial
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1 -Mode stream -Minutes 1 -HitchAtSeconds 20 -HitchMs 300
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1 -Mode ambience -RainSeconds 20
```

`-Configuration` は `Debug`（既定）か `RelWithDebInfo`、`-BuildDirectory` の既定は `build` である。
`-TimeoutSeconds` で Game の終了を待つ上限を秒で指定する。省略時または 0 のとき、`basic` と `spatial` では 180 秒待つ。`stream` では再生時間に 180 秒、`ambience` では雨の時間に 120 秒を加えた長さを上限とする。

`stream` では `-StreamOgg` で Vorbis の `.ogg` を 1〜3 本指定する。3 本に満たないときは先頭から順に繰り返して 3 本にする。省略時は `-FfmpegPath` か `PATH` で見つけた libvorbis 対応の `ffmpeg.exe` で弱い雨・強い雨・風の WAV を変換する。
`powershell -File` ではコンマで並べた値が一つの文字列になる。複数のファイルを渡すときは PowerShell 内で直接呼ぶ。

```powershell
.\Scripts\Test-AudioSmoke.ps1 -Mode stream -StreamOgg a.ogg,b.ogg
```

`-BuildDirectory`、`-EvidenceDir`、`-StreamOgg`、`-FfmpegPath` の相対パスはすべてリポジトリのルートから数える。
Game の窓は非表示である。`-EvidenceDir` を指定すると、終了後に保存先の `game\Game.log` で聴いた時刻と各行を照らし合わせ、`result.json` で台本の判定を確認できる。分割された古い行は `game\Game.1.log` などに残る。

### 台本が判定する条件

Game が制限時間内に終了コード 0 で終わり、`stage=failure` がなく、共通の行とモードの行が所定の順序と書式で並ぶことを確かめる。`bank_loaded` の件数は既定のバンクの定義数と一致し、`shutdown` の後に `AUDIO_SMOKE stage=` の行がないことが条件である。

| モード | ログで確かめる条件 |
|---|---|
| `basic` | 雨の立ち上がりが 3000 ms で、足音は成功 100 回、失敗 0 回。 |
| `spatial` | 周回は 30 行以上で距離は 5.0 ± 0.2 m。30〜150 度では右、210〜330 度では左の利得が大きく、両側の記録がある。`virtual=1` があり、休眠と復帰が同数で各 1 回以上。打音は 3 回で `min_gain` は 0.5 未満、`end_gain` は 0.9 以上。閉鎖度は 0.1 未満から下がらずに 1.000 に達する。 |
| `stream` | 3 本で開始・終了し、指定どおりの停止時間を要求する。ヒッチの記録と集計は各 1 回（`-HitchMs 0` なら 0 回）。終了時の `underruns` は 0。`-AllowUnderruns` を付けるとバッファが空になった回数を判定から外す。 |
| `ambience` | 環境音と層の記録があり、休眠・復帰が各 1 回以上。草・土・岩の接地がそろい、各接地の `key` と `resolved` が足音の定義に合い、`result=played` である。足音の `unresolved` と、足音・環境音の `play_failed` はすべて 0。 |

台本は条件を満たすと `AUDIO_SMOKE result=pass` を出して終了コード 0 を返す。準備・起動・時間切れ・ログの照合で失敗すると `AUDIO_SMOKE result=fail reason=...` を含む例外を出し、終了コードは 1 になる。
聞こえ方は作者が[空間音響](../AudioValidation/GR73Acceptance.md#作者の聴感の確かめ)、[ストリーム](../AudioValidation/GR74Acceptance.md#作者の聴感の確かめ)、[環境音と足音](../AudioValidation/GR75Acceptance.md#作者の聴感の確かめ)の表に記す。

### Game のログの行

`LOG_INFO` は 1 行に一つの出来事を記録する。`%.1f`、`%.2f`、`%.3f`、`%.4f` は小数点以下の桁数を示す。`%u`、`%llu`、`%zu` は整数、`%s` は文字列である。`< >` は実際の値か候補を示す。
共通の最初の 2 行に続いてモードごとの行が入り、最後に `shutdown` が出る。`<n>` は既定のバンクから読み込んだ定義数である。

```text
AUDIO_SMOKE stage=registered
AUDIO_SMOKE stage=bank_loaded sounds=<n>
AUDIO_SMOKE stage=shutdown voices=0 callbacks=0 shutdown_complete=1
```

`basic` では雨の開始と足音の集計を記録する。

```text
AUDIO_SMOKE stage=rain_started fade_in_ms=3000
AUDIO_SMOKE stage=footsteps played=%u failed=%u
```

`spatial` ではカメラの位置を最長 2 秒待ち、取得できなければ原点を使う。方位は正面が 0 度、右が 90 度、背後が 180 度、左が 270 度である。`spatial`、`distance`、`reverb` は 0.5 秒ごと、`duck` は 0.25 秒ごとに記録する。`virtual=1` は休眠中を示す。

```text
AUDIO_SMOKE stage=spatial_started listener=<camera|origin> radius=5.0 period=8.0 laps=2
AUDIO_SMOKE stage=spatial azimuth=%.1f gainL=%.4f gainR=%.4f dist=%.3f
AUDIO_SMOKE stage=spatial_done laps=2
AUDIO_SMOKE stage=distance dist=%.3f gainL=%.4f gainR=%.4f virtual=<0|1>
AUDIO_SMOKE stage=distance_done virtualize=%llu devirtualize=%llu
AUDIO_SMOKE stage=duck gain=%.4f
AUDIO_SMOKE stage=duck_done triggers=3 min_gain=%.4f end_gain=%.4f
AUDIO_SMOKE stage=reverb enclosure=%.3f decay=%.3f room_hf=%.1f
AUDIO_SMOKE stage=reverb_done enclosure=1.000 decay=%.3f room_hf=%.1f
```

`stream` の `fill_ms` は 3 本の初回充填に使った復号時間である。`stream_progress` は 10 秒ごとに出る。平均と最大は初回充填を除き、復号したフレームごとに 3 本の復号時間を合計して求める。`stream_hitch` は停止後に出る。`at` は停止開始時の経過秒、`slept_ms` は実際の停止時間である。指定した停止時刻が再生終了の直前でも、先に停止し、次の更新で復号時間と音が途切れた回数を集計してから `stream_done` を出す。

```text
AUDIO_SMOKE stage=stream_started streams=3 minutes=%.2f hitch_at=%.1f hitch_ms=%u fill_ms=%.3f
AUDIO_SMOKE stage=stream_hitch at=%.3f requested_ms=%u slept_ms=%.1f
AUDIO_SMOKE stage=stream_progress elapsed=%.1f underruns=%llu decode_ms_avg=%.3f decode_ms_max=%.3f
AUDIO_SMOKE stage=stream_done streams=3 elapsed=%.1f hitches=%u underruns=%llu frames=%llu decode_frames=%llu decode_ms_avg=%.3f decode_ms_max=%.3f
```

`ambience` は 0.5 秒ごとに全体と各層を記録する。`dormant=1` は休眠中を示す。`footstep` は接地ごとに出る。`resolved` は該当する項目がなければ `none` になる。足音の集計後も全層が休眠するまで環境音の記録が続く。

```text
AUDIO_SMOKE stage=ambience_started rain_seconds=%.1f layers=%u surfaces=3 surface_source=synthetic
AUDIO_SMOKE stage=ambience elapsed=%.1f rain=%.3f active=%u dormant=%u
AUDIO_SMOKE stage=ambience_layer id=%s gain=%.4f dormant=<0|1>
AUDIO_SMOKE stage=footstep key=%s resolved=%s foot=%u gait=%u surface=%s wetness=%.2f result=<played|failed>
AUDIO_SMOKE stage=footsteps_done submitted=%llu played=%llu unresolved=%llu play_failed=%llu
AUDIO_SMOKE stage=ambience_done sleep=%llu wake=%llu play_failed=%llu
```

音声の再生や終了処理などに失敗すると、Game は `LOG_ERROR` で次のいずれかの行を出し、終了コード 1 を返す。理由には英小文字と `_` を使う。終了処理で声・コールバック・未処理のイベントが残った場合は 2 行目の書式で各件数も記録する。

```text
AUDIO_SMOKE stage=failure reason=<英小文字と_>
AUDIO_SMOKE stage=failure reason=shutdown_not_drained voices=%u callbacks=%u pending_events=%zu
```

## バスとミキサー

バス構成と音量の正本は、音声モジュールが所有する `AudioMixerDomain` にある。GameThread からは `IAudioModule::GetMixer()` でそのモジュールの `IAudioMixer` を参照する。バスの親子関係はコードで固定し、`Se`、`Ambient`、`Music`、`Ui` の親はすべて `Master` とする。

XAudio2 は各バスに 2 ch・48 kHz の submix voice を作る。source voice は作成時の send で出力バスへ、子バスは Master の submix へ、Master の submix は mastering voice へ送る。`ProcessingStage` は `kAudioBusCount − 深さ` で決まり、深さ 1 の子（段 4）を深さ 0 の Master（段 5）より先に処理する。Null バックエンドはバスの作成状態と音量を保持する。

既存の 4 引数の `IAudioBackend::CreateVoice`（ハンドル、フォーマット、周波数比の上限、mailbox）は仮想関数のままで、既定の実装では送り先を Se に設定して記述構造体版へ渡す。

### voice の送り先と音量

`SoundSystem` は選んだクリップごとに、次の順で最初に決まったバスを `AudioVoiceDesc::OutputBus` に設定する。

1. バンクの音の定義に `bus` があれば、そのバスを使う。値は `master`、`se`、`ambient`、`music`、`ui` のいずれか。
2. NVAUD のカテゴリがあれば、`Sfx` と `Footstep` は Se、`Ambience` は Ambient、`Music` は Music、`Ui` は Ui に送る。
3. どの指定もなければ Se に送る。定義の `category` は送り先に使わない。

同梱の `Ambience.RainLoop` はバンクで `bus: ambient` を指定しているため、クリップのカテゴリに関係なく Ambient に送られ、Ambient のスライダーで雨音を調整できる。

`GetBusVolume` が返すバス自身の線形ゲインは `10^(volume_db/20) × slider² × ダッキングの線形利得 × ポーズ用の利得`。スライダーは [0, 1] に収め、二乗の写像を仮に使う。ポーズ対象のバスには `SetPauseGain` の値、対象外には 1 を掛ける。`GetEffectiveBusGain` は、そのバスから Master までの各ゲインを一度ずつ掛けた値を返す。

音量の設定は `SoundSystem::SetMasterVolume` から Master のスライダーへ、`SetCategoryVolume` から Effect は Se、Ambience は Ambient のスライダーへ反映する。通常のモジュール構成では全体・区分の音量をバスで一度だけ掛ける。ミキサーを結合せずに `SoundSystem` を使う場合だけ、従来どおり voice 側で両方を掛ける。

### ダッキング

`SoundSystem::Update` は毎フレーム、インスタンスの回収と停止処理の後で、活動中の物理 voice を出力バス別に数え、定義の `duck_tag`（任意の空でない文字列）を集め直す。休眠中と物理 voice に停止を発行済みのものは除く。回収されたインスタンスは次の集計に残らない。

規則はトリガのバスに 1 件以上の活動があるか、指定タグが集計に含まれると作動する。活動中は目標を `duck_db` とし、保持時間を毎フレーム `hold_ms` に戻す。活動が消えた後は、保持時間が尽きるまで同じ目標を保つ。フレームの途中で保持時間が尽きたら、そのフレームの残り時間を release に使い、0 dB へ戻し始める。

減衰は dB 上の 1 次系で、1 フレームごとに `現在値 += (目標値 − 現在値) × (1 − exp(−dt/τ))` とする。時間の単位は ms。深くするときは τ = AttackMs / 5、戻すときは τ = ReleaseMs / 5 とし、τ = 0 なら即座に目標値にする。目標が 0 dB のときだけ、減衰の絶対値が 0.001 dB 未満になったところで 0 dB に丸める。同じバスに複数の規則が掛かるときは、そのフレームで最も深い減衰を線形利得に変換する。

`SoundSystem::Shutdown` が呼ぶ `ResetActivity()` とミキサーの `Shutdown()` は、全規則の減衰を 0 dB、残りの保持時間を 0 ms、全バスのダッキングの線形利得を 1 に即座に戻す。

### リバーブ

屋外・森・屋内の 3 プリセットは、それぞれ I3DL2 の `PLAIN`・`FOREST`・`ROOM` を基にした 13 欄の値を持つ。`MakeDefaultAudioReverbPreset` が返す既定値と、同梱の `Assets/Audio/Mixer.json` の値は一致する。

`IAudioMixer::SetReverbEnvironment` に `AudioReverbEnvironment{Enclosure, CanopyDensity}` を渡す。閉鎖度 `Enclosure` は屋外で 0、屋内で 1、樹冠密度 `CanopyDensity` は開けた場所で 0、密な森で 1 とする。初期値はどちらも 0。環境音のミキサーが環境の標本とゾーンの設定からこの入力を求める。ミキサーは有限値を [0, 1] に収めて目標として保存する。どちらかが非有限なら両方の目標を保ち、`InvalidState` を返す。

1. `UpdateReverb` はフレームごとに閉鎖度と樹冠密度を個別に平滑化する。各入力を `x += (目標 − x) × (1 − exp(−dt / τ))` で寄せる（dt は秒、τ = 0.25 秒）。更新後の目標との差が 1e-4 未満なら目標にそろえる。
2. 平滑化した樹冠密度を c、閉鎖度を e とし、13 欄のそれぞれで `lerp(lerp(Outdoor, Forest, c), Indoor, e)` を求める。ここで `lerp(a, b, t) = a + (b − a) × t`。e = 1 なら樹冠密度にかかわらず屋内の値になる。
3. 送信は前回の試行から 0.1 秒以上空ける。サービスに結び付けた後の初回と `ReapplyBackendState()` の後だけは、変化量を問わず現在値を送る。`ReapplyBackendState()` は待ち時間も満たした状態に戻す。送信成功後は、各欄の「前回成功値との差の絶対値 ÷ その欄の範囲幅」の最大値が 0.005 を超えたときだけ送る。`ApplyConfig` や `Mixer.json` の再読み込みでも前回成功値を保持し、同じ基準で比較する。両入力が目標に達しても、バックエンドの値には閾値以下の差が残ることがある。

`IAudioService::SetReverbParameters` はサービスの状態と 13 欄の値を検査し、バックエンドの SPI `IAudioBackend::SetReverbParameters` に渡す。XAudio2 は Master バスの作成時に、エンジンと同じ DLL から `CreateAudioReverb` を動的に取得する。生成したリバーブ効果を専用の 2 ch・48 kHz の submix に載せ、その出力を Master バスに送る。更新時は mB の値を整数に丸め、I3DL2 の値をネイティブ形式に変換して効果に適用する。

`SoundSystem` は voice の作成時に `AudioVoiceDesc::ReverbSendGain` を 3D では 1、2D では 0 に設定し、サービスがその値をバックエンドへ渡す。3D の声はドライ音を選択した出力バスに送り、2 本目の send でリバーブの submix に送る。ウェット側の行列は、距離利得とパンを含むドライ側の左右の係数に、`ReverbSendGain` と、声の出力バスから Master の手前までの各バスの音量の積を掛ける。経路上のバスの音量が変わると、XAudio2 はそのバスを経由する声のウェット側の行列を更新する。2D の声には 2 本目の send を作らない。

Se・Ambient などのバスにミキサーが設定する音量には、ダッキングとポーズの倍率が含まれる。子バスの音量を下げるとリバーブへの送りも下がるが、すでに submix に入った音の残響は減衰し終わるまで残る。Master の音量は submix の出力が Master を通るときに掛かる。XAudio2 がリバーブの submix を作れなかった場合も、声はドライ音だけで鳴る。この場合、`SetReverbParameters` は `BackendFailure` を返す。ミキサーは未送信のまま、前回の試行から 0.1 秒経過した最初の更新でパラメータの送信を再試行する。

### Mixer.json の書式と読み込み

最初の `SoundSystem::LoadBank` で、バンクと同じ AssetSystem から論理パス `Audio/Mixer.json`（実ファイル `Assets/Audio/Mixer.json`）を一度だけ読む。明示的に `IAudioMixer::LoadConfig` を試行済みなら自動読み込みは省く。UTF-8 の JSON オブジェクトで、`version` は数値の 1 が必須。`buses`、`ducking`、`reverb_presets` は省略できる。

| 欄 | 値と省略時の扱い |
|---|---|
| `buses` | 小文字のバス名をキーとするオブジェクト。指定のないバス・項目は既定値を使う |
| `volume_db` / `pause` | 各バスの基準音量（−96 ～ +12 dB、既定 0 dB）とポーズ対象かどうか（真偽値）。既定の対象は Se・Ambient・Music |
| `ducking` | 規則の配列。既定は空で、同梱の設定も 0 件。規則の採否と値は聴感で決める |
| `trigger_bus` / `trigger_tag` | 規則ごとにいずれか一方が必須。小文字のバス名、または定義の `duck_tag` に照合する空でない文字列 |
| `target` / `duck_db` | 下げるバスの小文字名と、目標の減衰量（−96 ～ 0 dB）。両方必須 |
| `attack_ms` / `hold_ms` / `release_ms` | 各 0 ～ 60000 の整数。省略時は順に 100、0、500 ms |

`reverb_presets` は `outdoor`、`forest`、`indoor` をキーとするオブジェクトで、各プリセットもオブジェクトである。プリセットと個々の欄は省略でき、省いた部分には該当するプリセットの既定値を使う。各欄は有限の数値で、下表の範囲には両端を含む。

| キー | 内容 | 範囲 |
|---|---|---|
| `wet_dry_mix` | 効果の出力に占めるウェット音の割合 | 0 ～ 100 % |
| `room` / `room_hf` | 室内の残響レベル / その高域の相対レベル | 各 −10000 ～ 0 mB |
| `room_rolloff_factor` | 残響の距離減衰係数 | 0 ～ 10 |
| `decay_time` | 残響の減衰時間 | 0.1 ～ 20 秒 |
| `decay_hf_ratio` | 高域の減衰時間の比 | 0.1 ～ 2 |
| `reflections` / `reflections_delay` | 初期反射のレベル / 遅延 | −10000 ～ 1000 mB / 0 ～ 0.3 秒 |
| `reverb` / `reverb_delay` | 後期残響のレベル / 遅延 | −10000 ～ 2000 mB / 0 ～ 0.1 秒 |
| `diffusion` / `density` | 残響の拡散度 / 密度 | 各 0 ～ 100 % |
| `hf_reference` | 高域の基準周波数 | 20 ～ 20000 Hz |

ファイルが見つからない場合や、未知のプリセット名・未知の欄・キーの重複・型違い・範囲外の値など不正な項目が一つでもある場合は、設定全体に既定値を適用して再生を続ける。診断ごとに `AUDIO_MIXER config=default reason=... detail=...` を記録する。

`ReapplyBackendState()` は Master から順に全バスの作成を試み、続いて全バスの現在の音量を再送する。音声モジュールの初期化は、サービスの初期化後に全バスの作成と音量の反映が成功したときだけ完了する。バスの設定に失敗すると `AUDIO_MIXER bus_setup=failed result=<n>` を記録する。使用中のバックエンドが Null 以外で、切替が許可されていれば、`bus_setup_failed` を理由に Null バックエンドへ切り替え、全バスの作成と音量の反映をやり直す。切替できない場合や再試行にも失敗した場合は、初期化済みのサービスを停止し、モジュールの初期化は失敗を返す。

バックエンドの再初期化に成功すると、音声モジュールは `ReapplyBackendState()` でバスを復元する。`SoundSystem::OnBackendDeviceLost()` は再生中のループ音のうち、停止要求のないものを休眠に移す。`SoundSystem::Update` がその後の復帰を処理する。

## 持ち主のキー

`SoundPlayParams::OwnerKey` の 0 は持ち主なしを表す。

- `AudioComponent` は `Initialize` で最上位ビットが 0 の連番を取得し、使用済みのキーは再利用しない。キーを使い切ると再生できない。
- `AudioComponent::Play` は自分のキーを設定して `PlayGlobal` を呼ぶ。`StopAll` は自分のキーの音を停止する。
- `AudioComponent::Finalize` は `ReleaseOwner` を呼ぶ。ループは定義の既定値でフェード停止し、停止要求のないワンショットは持ち主を外して鳴り切る。
- GameMode のキーは `GetGameModeOwnerKey(id)` で求める。最上位ビットは 1、残りはモード ID のハッシュなので Component のキーと重ならない。
- モード内の再生側が `SoundPlayParams::OwnerKey` にそのキーを指定する。`AudioGameModeOwner` は包んだモードの `Leave` 後に `StopOwner` を呼び、ループもワンショットもフェード停止する。

キーの採番と退場処理は `Library/Modules/Audio/Private/Audio/AudioComponent.cpp` と
`Library/Modules/Audio/Private/Audio/AudioGameModeOwner.cpp` にある。

## 初期化・毎フレームの更新・終了

音声の公開操作とモジュールの駆動は GameThread 専用である。
XAudio2 の callback は別スレッドから届きうるが、voice の状態はそこで更新しない。

1. `ModuleRegistry::InstallAll` は、全モジュールに登録順で `Install` と `RegisterReflectedTypes` を行い、その後に登録順で `Initialize` する。音声は `AudioComponent` の型を登録し、サービスを初期化する。
2. `ApplicationProcessor` は `OnPostInitialize` より前に `InstallAll` を呼ぶ。失敗した場合は到達した段階に応じて逆順にロールバックする。
3. 毎フレームの `PostUpdate.ModuleTick` は `ModuleRegistry::TickAll` を呼ぶ。登録は `GameThreadOnly` で、描画用の World 同期とスクリプト後処理の後、`OnPreRender` と描画の前に実行する。
4. シミュレーションの進行を止めている間も、通常のモジュール更新は続く。音声モジュールは音の出来事の列を進め、リスナーの位置と遮蔽の照会条件を決めてから `IAudioService::Tick()` を呼ぶ。
5. サービスの `Tick` は callback が各 voice のメールボックスに入れた `Drained` / `VoiceError` を消費して状態を進め、古い世代や終了後の通知を扱う。メールボックスを消費した後、遮蔽を更新する前に、ストリームの voice ごとにキューの不足分を補う。
6. サービスの更新後、音声モジュールはリスナーと音源の位置を同期し、ゾーンを選ぶ。続いて足音、イベント、環境音の順に更新する。最後に `SoundSystem::Update` が `Drained` の voice を破棄して論理インスタンスを回収し、フェード、音量、停止、休眠と復帰を処理する。詳しくは[1 フレームの更新](#1-フレームの更新)を参照。
7. 終了時は `ModuleRegistry::ShutdownAll` が登録の逆順で終了する。音声モジュールは `SoundSystem` を終了し、ミキサーとサービスの結合を外してからサービスを終了する。サービスは callback を静止させてから voice とバックエンドを破棄する。

呼び出し元は `Library/Core/Private/Module/ModuleRegistry.cpp` と
`Library/Core/Private/Engine/ApplicationProcessor.cpp`、音声の更新は
`Library/Modules/Audio/Private/Audio/AudioServiceModule.cpp`、
イベント処理は `Library/Modules/Audio/Private/Audio/AudioDomain.cpp` にある。
`AudioComponent` 自身は毎フレームの Tick を登録しない。
[Docs/Architecture/TickStages.md の AudioComponent の行](TickStages.md#component-の割り当て表)も参照。

## 現在の再生範囲

`PlayGlobal` と、`Spatialization` が `None`(既定)の `AudioComponent` は 2D で鳴り、位置を使わない。
`PlayAt` の位置は dedupe の判定に使い、3D の条件を満たすとき(次の節)は定位にも使う。3D の音源は持ち主の Entity の位置に毎 Tick 追従する。

## GR73 の 3D 再生

`PlayGlobal` は常に 2D で再生する。`PlayAt` は、`SoundPlayParams::Spatialization == World3D` または定義の `spatial` が `3d` のときに 3D になる。`AudioComponent::Play` は既定の `None` では従来どおり `PlayGlobal` を呼び、`World3D` では持ち主の位置で `PlayAt` を呼ぶ。3D 再生で選んだ clip がステレオなら `Rejected` を返す。バンクの読み込み時も、ステレオの clip を含む `3d` 定義を拒否する。

`AudioComponent` の距離設定は `MinDistance`（既定 1 m）、`MaxDistance`（50 m）、`Rolloff`（`InverseClamped`、`Linear`、`LogDb`、`Table`。既定は `InverseClamped`）。`DopplerScale` の既定は 1。`OcclusionMode` は既定の `None` では遮蔽を評価せず、`Evaluator` で評価する。背後の音量と高域の減衰はどちらのモードでも有効になる。

### リスナーの選択

音声モジュールは `RegisterReflectedTypes` で `AudioListenerComponent` の型を登録する。この Component は `Initialize` で音声モジュールに登録し、`Finalize` で解除する。`Priority` が最大のものを選び、同値なら持ち主の ObjectId が最小のものを使う。Component がなければメインカメラを使う。

| `Mode` | リスナーの位置と向き |
|---|---|
| `MainCamera` | メインカメラの位置と向き |
| `Entity` | 持ち主の Entity の位置と向き |
| `Hybrid` | 位置は持ち主の Entity（頭のソケットに付けた子 Entity など）、向きはメインカメラ |

リスナーの取得口は `IAudioListenerSource`。MainCamera 版は `Install` で保持した `Core::Engine::Engine*` から `GetRenderWorld().GetRenderingCoordinator().GetMainCamera()` を取得し、`IsValid()` を確かめて読む。`MainCamera` はカメラ、`Entity` は持ち主、`Hybrid` は両方を必要とする。必要な入力が一つでも欠けたら、`AudioListenerState` 全体を原点、CameraProxy の既定の基底（右 +X、上 +Y、前 −Z）、速度 0 に戻す。初回だけ `AUDIO_LISTENER fallback=origin reason=<no_camera|entity_missing>` を記録する。通常の速度は位置の差分/dt で求め、リスナーの選択が変わったフレームと、フォールバックに入るフレーム・復帰するフレームでは 0 にする。

### 1 フレームの更新

`AudioServiceModule::Tick` は `ModuleRegistry::TickAll` から呼ばれる。`GameApplicationHandler::OnLateUpdate` で確定した同じフレームのカメラを使う。

1. `AudioNoiseQueue::Advance(deltaSeconds)` で音の出来事の列を進める。サービスがない場合と `Shutdown` 後はここで終わり、サービスを更新しない。
2. `AudioListenerResolver::Resolve` でリスナーを決める。解決できたら位置と照会条件を遮蔽の更新器に渡し、失敗したら両方を消す。
3. `IAudioService::Tick()` が出力機器の変更と voice の終了・エラー通知を処理し、ストリームを補充する。最後に遮蔽を評価し、背後の高域の減衰と合わせて声ごとに反映する。
4. `ClearResolvedListenerPosition` で更新器から今回の位置と照会条件を消す。バックエンドが再初期化された場合はバスの復元と `SoundSystem` への通知を処理する。
5. `SoundSystem::SetListener` にリスナーの状態を渡し、登録された音源を同期する。`AudioComponent` のうち `Spatialization == World3D` のものは、`ISoundSystem::IsAudible` が真のインスタンスへ、持ち主の `Entity::GetWorldTransform()` の位置を `ISoundSystem::SetEmitterPosition` で渡す。有効なハンドルでは物理 voice に停止を発行するまで `IsAudible` が真なので、フェードアウト中も音源は持ち主に追従する。休眠中も `IsAudible` は真で、インスタンスは復帰の判定に使う位置を受け取り続ける。
6. リスナーの位置でゾーンを選び、環境音のミキサーに位置とゾーンの設定を渡す。`FootstepSystemImpl::Update`、`AudioEventBindingImpl::Update`、`AmbienceMixerImpl::Update` の順に呼ぶ。
7. `SoundSystem::Update(dt)` が各 3D インスタンスの音源速度を位置の差分/dt で求める。`ComputeAudioSpatial` にリスナーと音源の状態を渡し、下表の値を求める。

| 係数 | 反映先 |
|---|---|
| 距離利得 × 等パワーの左右のパン係数 | `IAudioService::SetVoiceOutputGains` に左右の線形利得を渡す。近距離ほどパンは中央に寄る。3D の voice に `SetVoicePan` は使わない |
| ピッチの周波数比 × ドップラー比 | `SoundSystem` が 1/1024（`kAudioMinVoiceFrequencyRatio`）から voice 作成時の上限までに丸め、`IAudioService::SetVoiceFrequencyRatio` に渡す。有限の低いピッチで比が 0 になっても下限で鳴る。最終ピッチを pitch（半音）とすると、3D の voice 作成時の上限は min(max(12, pitch) + 12, 120) 半音（`kAudioMaxVoicePitchSemitones` = 120）。pitch > 120 の再生は既存の voice を奪う前に `InvalidState` で拒否する |
| 背後の音量倍率 | voice の音量（`BaseGain` × 再生の音量 × フェード利得）に一度だけ掛ける |
| 背後の高域の係数 | `AudioOcclusionUpdater` は次の `Tick` で `GetSpatialVoices` から係数 F を読み、−20·log10(F) dB を遮蔽による高域損失に足して、声ごとに一つのローパスに反映する。`UntrackVoice` で外した声は除く |

左右の利得は両方とも前回の適用値との差が ε = 1e-4 以下なら更新を省く。3D の周波数比は再生開始時から丸めて送り、送信に成功した比を保存する。毎フレームの更新と `SetPitch` では丸めた比をこの保存値と同じ ε で比較する。3D の voice の音量にも同じ ε を使い、音量が非ゼロから厳密に 0 になるときは送る。

環境音のミキサーが使う `SetVolumeExact` と `SetPitchExact` はこの ε で更新を省かず、最後に適用した音量・周波数比と少しでも違えば送る。それ以外の検査と戻り値は `SetVolume`・`SetPitch` と同じである。環境音のミキサーが使う `PlayGlobalDormant`・`PlayAtDormant` で休眠状態から始めた再生では、`Update` ごとに求めた音量（音源のフェードイン・停止のフェード・背後の音量倍率を含む）が物理 voice に最後に適用した値と少しでも違えば、差が ε 以下でも送る。送れなければ次の `Update` で送り直す。この再生でも、`Update` で左右の利得と周波数比を比べるときは同じ ε を使う。2D の voice の音量は完全一致のときだけ更新を省く。

`MinDistance` 以上離れた真後ろでの音量減衰は 6 dB、高域の係数は 0.5。`MinDistance` の内側では、近距離の広がりと同じ係数 s = d/MinDistance で背後の効果も弱まる。式と受入れ条件は [GR73 3D 定位とリスナーの受入れ記録](../AudioValidation/GR73Acceptance.md)を参照。

3D の定位（`AudioSpatial.cpp`）は `Library/Core/Public/Scene/AcousticDistance.h` の `EvaluateAcousticDistanceGain` で距離利得を求める。`ComputeAcousticDistanceGainDb` はこの関数で `InverseClamped` の利得を求め、dB に換算する。音の伝わり方を評価する `AcousticTransmissionEvaluator` は `ComputeAcousticDistanceGainDb` を呼ぶ。AI の聴覚（`HearingModel.cpp`）と `NoiseSinkBridge` は `ComputeHearingRadiusThresholdDb` を通じて同じ関数を呼ぶ。

`StimulusEvaluation.cpp` の `ComputeHearingSearchRadius` は聞こえる可能性のある音を探す半径を決める。まず `ComputeAcousticDistanceGainDb` で聴覚の閾値となる利得を求め、感度や風の影響を考慮して候補に必要な最低利得を計算する。最低利得が −120 dB より大きく 0 dB 未満なら、`ComputeAcousticDistanceForGainDb` で距離を逆算する。0 dB 以上なら基準距離を使う。どちらも丸め誤差で候補を落とさないように半径を少し広げる。閾値か最低利得が無音の下限（−120 dB）以下なら、探索半径を上限にする。

利得と距離を求める両関数の宣言は `Library/Core/Public/Scene/AcousticTransmission.h` にある。`ComputeAcousticDistanceForGainDb` は距離を対数目盛りで二分探索し、利得が目標以上になる最も遠い距離を返す。`NoiseSinkBridge` も `Loudness` を可聴半径に換算するときにこの関数を使う。

### 遮蔽とローパス

`ISoundSystem::GetSpatialVoices(outVoices)` は出力配列をクリアし、活動中の 3D インスタンスのうち、有効な物理 voice を持ち、休眠中でも停止発行済みでもないものを 1 声 1 件で格納する。列挙時点でサービスがその世代の物理 voice を `Playing` で保持している声だけを含む。`AbortVoice` の直後やサービスの `Shutdown` の直後には、次の `SoundSystem::Update` を待たずに対象から外れる。一時停止中の声は状態が `Playing` のままなので含む。フェードアウト中でも物理 voice への停止発行前なら含む。`OcclusionMode` の値で列挙対象を絞り込まない。所有スレッド以外からの呼び出しや終了後は出力配列が空になる。記録は論理サウンド層の `SoundSystem` が所有する。モジュールが `SoundSystem` をサービスに結び付けている間は、`IAudioService::GetSpatialVoices(outVoices)` からも同じ記録を列挙できる。結び付いていなければ出力配列は空になる。サービスの終了後も `IAudioService::GetSpatialVoices` は空の配列を返す。

| `AudioSpatialVoiceRecord` の欄 | 内容 |
|---|---|
| `Instance` / `Voice` | 論理インスタンス / 物理 voice のハンドル |
| `EmitterPosition` / `ListenerPosition` | 反映済みの音源位置 / `SoundSystem::SetListener` で最後に渡した位置。`SetEmitterPosition` で予約した位置は次の `Update` 後に現れる |
| `OcclusionMode` / `RearHighFrequencyFactor` | 遮蔽モード / 背後の音の高域に掛ける係数（1 で減衰なし） |
| `SoundClass` / `Priority` | 声の音響分類 / 優先度（大きいほど優先） |

`SoundSystem` が `IAudioOcclusion::TrackVoiceAcoustics` で遮蔽を追跡するのは、`SpatialSettings.OcclusionMode == AudioOcclusionMode::Evaluator` の 3D の声だけである。物理 voice の開始時に音源位置、定義の `sound_class`（既定は `ambient`）、優先度を渡す。既定の `None` の声も `GetSpatialVoices` に含まれるので、追跡せずに背後の高域を調整できる。

休眠への移行、破棄、停止時に `UntrackVoice` で追跡を外す。声の奪取や休眠のための停止に失敗し、声が鳴り続ける間は追跡と平滑化中の値を保つ。

`UntrackVoice` を呼ぶと、`AudioOcclusionUpdater` はその声のバックエンドを更新しない。`GetSpatialVoices` に声が残っていても、背後の音に掛けるローパスは送らない。もともと背後の処理だけを受けていた声も同様である。同じハンドルを `TrackVoiceAcoustics` で再登録するか、再生が終わるまで除外を続ける。状態が `Drained`、`Destroyed`、`Quarantined` のいずれかになったとき、またはハンドルが無効になったときに再生終了とみなす。

音声モジュールは `IAudioService::Tick()` の前に `SetResolvedListenerPosition` で位置と照会条件を渡す。遮蔽の評価にはこの Tick で決めた位置を使う。`GetSpatialVoices` の `ListenerPosition` は参照しない。`MainCamera` では主カメラの位置と既定の条件を使う。`Entity` と `Hybrid` では `AudioListenerComponent` の持ち主の位置を使い、持ち主のハンドルを `PhysicsQueryFilter::IgnoreEntity` に入れる。

Game は `IAudioModule::SetListenerQueryFilterSource` で `IAudioListenerQueryFilterSource` の実装 `ListenerOcclusionFilter` を登録する。リスナー自身の体で音が遮られないよう、この実装が持ち主の Entity とその子孫から剛体とコライダーを探し、`IgnoreBodies` と `IgnoreColliders` に重複を除いて各 4 件まで入れる。位置を解決できなかったときとサービスの更新直後に、`ClearResolvedListenerPosition` で位置と条件をまとめて消す。登録を外した後や終了後に以前の除外条件は残らない。

`IAudioOcclusion::SetListenerPosition` で明示した位置があれば、既定の照会条件でその位置を優先する。少なくとも 1 声を評価した時点で明示位置を消費し、評価する声がなければ保留する。明示位置も解決した位置もないときは経路を評価しない。

音声モジュールは `Install` でエンジンの評価器をサービスに渡す。サービスは単調時計で経過時間を測り、初回は 0 秒、以後は最大 0.1 秒として `AudioOcclusionUpdater::Tick` を呼ぶ。更新器は `GetSpatialVoices` の記録から `UntrackVoice` で外した声を除き、残りの声の背後の係数を読む。次に破棄済みの声や停止処理に入った声を追跡から外す。音源位置と背後の係数には、再生開始時か直近の `SoundSystem::Update` で求めた値を使う。今回の `SoundSystem::Update` で始まった声や更新した値は次の Tick から対象になる。

1. `Assets/Data/Acoustics.json` の `voiceBudgetPerFrame` は 1 フレームの評価上限、`updateHz` は各声の再評価頻度を決める。評価器と更新器の既定はどちらも 4 声、10 Hz。評価済みの声は前回評価からの待ち時間が 1 周期に達すると候補になり、スコアは「待ち時間 + 優先度の加点」となる。未評価の声は登録時点で期限に達したものとし、スコアは「登録からの経過時間 + 1 周期 + 優先度の加点」とする。加点はどちらも最大 1 周期で、スコアの大きい順に予算まで評価する。待ち時間は次に評価するまで伸び続けるため、新しい声が入り続けても評価済みの声に順番が回る。
2. `AcousticTransmissionEvaluator::Evaluate` が音源からリスナーまでの経路を調べ、音の分類ごとの免除を反映する。距離減衰は左右の出力に掛けるため、更新器は `GainDb` から距離利得を引く。差し引いた後の利得と `HighFrequencyLossDb` をそれぞれ 0 dB から時定数 0.15 秒の 1 次遅れで平滑化する。
3. 背後の係数 `RearHighFrequencyFactor` を F とし、高域損失を −20·log10(F) dB とする。追跡中の声では、平滑化した遮蔽の高域損失に背後の損失を足し、合計を一度だけ遮断周波数に換算する。既定の `None` で背後の処理だけを受ける声では利得を 0 dB とし、背後の損失だけで遮断周波数を決める。
4. 更新器は `IAudioService::SetVoiceAcoustics` に利得と遮断周波数をまとめて渡す。呼び出しは 1 声につき 1 Tick で最大 1 回で、前回の成功値からの変化が小さければ省く。ただし、遮蔽を初めて評価した後は、遮蔽を含む値の送信に成功するまで、前回と同じ値でも送る。`BackendFailure` の後は変化の大きさにかかわらず次の Tick で再送する。サービスは呼び手の音量に遮蔽の線形利得を掛けて `SetVoiceVolume` に渡し、遮断周波数を `SetVoiceFilter` に渡す。

`TryGetVoiceAcoustics` は追跡していない声には `false` を返す。追跡中も、評価した遮蔽を含む値の送信に成功するまでは `false` を返す。背後の分だけを送れた場合も同じである。初めて遮蔽を含む値を送れた後は `true` を返し、最後に送信に成功した利得と遮断周波数を `outCurrent` に書き込む。次の送信に失敗して再送を待つ間も、この値を返す。

`ComputeHighFrequencyCutoffHz` は `Assets/Data/Acoustics.json` の `hfLossToCutoff` に従い、損失 0〜30 dB を 20,000〜800 Hz に対数補間する。真後ろで F = 0.5 のとき、背後だけの損失は約 6.02 dB で、遮断周波数は `20,000 × (800 / 20,000)^(6.02 / 30)` Hz（約 10.48 kHz） になる。

XAudio2 は出力サンプルレートを fs として、遮断周波数 f を fs/6 以下に収めてから `2·sin(π·f/fs)` でフィルタ係数に変換する。1/Q = 1 では係数の上限が素通しに相当する。48 kHz 出力では約 8 kHz 以上が素通しになるため、背後の効果だけでは高域の変化はほとんど聞こえない。

### 休眠(virtual voice)

開始時の距離が `MaxDistance` × 1.05 を超える 3D の要求に対し、`PlayAtClip` は受付判定の前に `Rejected` を返す。インスタンスとハンドルは作らず、乱数の状態も、クールダウン・重複抑制・クリップ選択の記録も変えない。`PlayAt` はこの距離でも休眠状態で再生を始められる。

1 回に送る PCM の上限は 2 GiB（`kAudioMaxVoicePcmBytes`、XAudio2 の単一バッファの上限）である。`IsPlayableVoiceDesc` は PCM16 ではクリップ全体、ストリームでは復号した 1 チャンク分のバイト数を調べる。上限を超えると休眠で始める場合も `InvalidState` を返し、ハンドルを発行しない。

休眠中も論理インスタンスと `SoundInstanceHandle` は有効である。`SoundSystem::Instance` は定義から写した値、選んだ `SoundClip`、音量・ピッチ・位置を保持する。物理の voice は手放し、`Voice` は無効の値になる。

再生開始時に形式とフレーム数を控える。PCM16 では PCM 本体を共有し、ストリームでは `CookedAudioData` をコピーして圧縮したバイト列を共有する。再生中や休眠中に元の資源が `Unload()` されても、控えた形式とフレーム数から再生位置を計算できる。復帰時には共有している PCM から `AudioClipResource` を、または `CookedAudioData` の写しから `AudioStreamResource` を作り直す。

| `SoundSystem::Instance` の欄 | 意味と更新条件 |
|---|---|
| `bVirtual` | 現在休眠中なら真。距離と呼び出し側のどちらか一方でも理由があれば休眠を望み、両方が外れたら復帰を試みる |
| `bVirtualByDistance` | 3D のみ。`Update` の空間計算で得た距離 d（`AudioSpatialResult::Distance`）が MaxDistance × 1.05 を超えたら立て、d ≤ MaxDistance で外す。その間の帯では前の値を保ち、距離による切替は交差ごとに最大 1 回とする。倍率 1.05 は `SoundSystem.cpp` の定数 `kSoundVirtualEnterDistanceScale` の仮の値 |
| `bVirtualRequested` | `ISoundSystem::SetInstanceAudible(SoundInstanceHandle handle, bool bAudible)` の `false` で立て、`true` で外す。物理の voice の切替は次の `Update` で行う |

`SetInstanceAudible` は古いハンドルに `StaleHandle`、停止要求後に `InvalidState`、呼び出し側の指定が今と同じなら `AlreadyInState`、変更を受け付けたら `Success` を返す。環境音のミキサーは −55 dB 未満で `false`、−52 dB を超えたら `true` を渡す。再生中は休眠しても `IsPlaying` と `IsAudible` は真である。

`Update` は休眠を望む物理の voice に停止要求がなければ、`IAudioService::AbortVoice` でバックエンドの `StopVoice` と `DestroyVoice` を同期で順に行う。停止済みの voice の破棄やバッファの解放に失敗した場合はサービスが隔離する。破棄済みまたは隔離済みなら、インスタンスは `Voice` を空にして `bVirtual` を立てる。停止自体に失敗して voice がまだ鳴っている場合は、物理の voice を保持し、次の `Update` で休眠を再び試す。停止要求を受けてフェードアウト中の音は、そのまま停止まで進める。`PlayAt` の時点で d > MaxDistance × 1.05 の 3D 音源は、物理の voice を作らず休眠状態で開始する。

再生位置 `PlayFrame` は clip のフレーム単位の `double` である。毎 `Update` で dt（秒）× サンプルレート × 周波数比だけ進める。周波数比は 2D ではピッチの比、3D ではピッチの比 × ドップラー比を、いずれも [1/1024, voice 作成時の上限] に収めた値とする。物理の voice がある間も同じ時計で再生位置を近似する。

ループは `LoopEnd` に達したら [LoopBegin, LoopEnd) に折り返す。`LoopLength` が 0 なら `LoopEnd` は clip の末尾である。休眠中のワンショットは末尾に達した `Update` で完了として回収し、ハンドルは古くなる。休眠中もフェード利得は進める。音量・ピッチ・位置の変更は値だけを保持し、サービスは呼ばない。

休眠中に `Stop`、`StopOwner`、ループに対する `ReleaseOwner`、定義の登録解除、バンクの解放で停止要求を受けたインスタンスは、次の `Update` で voice を作らずに回収する。`Shutdown` は休眠中を含めてすべてのインスタンスを回収する。

復帰には、物理の voice の数（`ActiveInstanceCount − VirtualVoiceCount`）が `MaxConcurrentVoices` 未満で、同じ定義の物理の voice の数も `MaxInstances` 未満であることを要する。`MaxInstances` が 0、または定義が登録解除済みなら定義ごとの制限はない。休眠中のインスタンスはどちらの上限にも数えず、定義の `StopOldest` と優先度による奪取の対象からも外す。復帰のためにほかの voice は奪わず、空きがなければ休眠のまま次の `Update` で再び試す。

`StartInstanceVoice` は再開位置を 64 ビットのフレーム番号で `AudioVoiceDesc::StartFrame` に指定し、PCM16 なら `CreateVoice`、Vorbis なら `CreateStreamVoice` で物理の voice を作り直す。再開位置は `floor(PlayFrame)` をループなら `LoopEnd` の手前、ワンショットならクリップの末尾の手前に収めたフレームとする。下限はどちらも 0 である。ループ区間に入る前に復帰したときは、その位置から続きを鳴らしてループに入る。現在の音量と、3D では左右の利得と周波数比、2D ではピッチを送って再生を開始する。失敗時は休眠を保ち、次の `Update` で再び試す。

| `AudioDiagnostics` の欄 | 型 | 数え方 |
|---|---|---|
| `VirtualVoiceCount` | `uint32_t` | 現在休眠しているインスタンス数。休眠状態で開始した音も含む |
| `VirtualizeCount` | `uint64_t` | 物理の voice を手放して休眠に移るたびに 1 増える。休眠状態での開始は数えない |
| `DevirtualizeCount` | `uint64_t` | 休眠から物理の voice への復帰に成功するたびに 1 増える |

この 3 欄は `StolenVoiceCount` と同じく論理サウンド層が数え、ボイス層では 0 のままとする。`SoundSystemDiagnostics::ActiveInstanceCount` は休眠中を含む論理インスタンス数である。

休眠・復帰の切替にフェードは掛けない。距離による切替点では距離利得が 0 であり、呼び出し側の指定では環境音のミキサーが −55 dB 未満で休眠させるため、切替の段差は聞こえない前提である。受入れの閾値は [GR73 3D 定位とリスナーの受入れ記録](../AudioValidation/GR73Acceptance.md#受入れの閾値)を参照。

## GR74 のストリームの voice

**作成。** `AudioStreamResource` は `AudioClipResource` とは独立した資源で、NVAUD v1 の `CookedAudioData` を圧縮のまま保持する。`Load` はコーデックが Vorbis であること、復号後の PCM16 の形式、総フレーム数、ループ指定時の範囲を検査する。さらにデコーダを一度開き、`SampleRate`・`ChannelCount`・`TotalFrames` が資産のヘッダと一致することを確かめる。`GetMemorySize()` は `sizeof(AudioStreamResource) + PayloadSize` を返す。

`IAudioService::CreateStreamVoice(stream, desc, outHandle)` は PCM と同じ条件で再生指定を検査する。PCM サイズの上限はチャンク 1 本分に適用する。`CreateDecoder()` で voice 専用のデコーダを作り、`AudioStreamFeeder` が `desc.StartFrame` へシークする。バックエンドには `bStreaming` を真にして渡し、ループはフィーダーが処理する。XAudio2 の出力バス、リバーブへの送り、`XAUDIO2_VOICE_USEFILTER` は PCM と同じである。`Created` の間に 1 本最大 4096 フレームを復号し、12 本または音源の終端までキューを満たしてから `Submitted` に進む。

**補充。** GameThread の `Tick` はメールボックスを消費した後、遮蔽の更新前に `PumpStreams` を呼ぶ。`GetVoiceQueuedBufferCount(handle, outCount)` で残数を読み、12 本に足りるまでチャンクを 1 本ずつ復号する。`SubmitVoiceChunk(handle, span, bEndOfStream)` を受けた XAudio2 は空きのある環状キューの次のスロットへ PCM を写して提出するので、フィーダーは同じ復号領域を再利用できる。補充の提出に失敗した voice は停止処理に移す。

復号と補充を GameThread に置くのは、専用スレッドからのアクセスが XAudio2 バックエンドの `m_Voices` の再配置や `DestroyVoice` と競合するのを避けるためである。キューの深さは仮に 12 本とし、48 kHz・等速なら満杯で 1.024 秒分を保持する。

**終わり。** ワンショットは最後の実データを含むチャンクに終端の印を付ける。復号やループのシークに失敗したら、そのチャンクで復号済みのフレームを終端とし、まだ 1 フレームもなければ無音 1 フレームを提出する。XAudio2 のストリームでは `OnBufferEnd` から通知を送らず、自然終了は `XAUDIO2_END_OF_STREAM` を付けた最終チャンクの `OnStreamEnd` だけで `Drained` とする。メールボックスは同じ voice の未処理通知を 1 件に合流するため、チャンクの消費まで送ると先の消費通知が最後の `Drained` を飲み込む。消費はキューの残数から読み、停止中（`Stopping`）も残数が 0 になれば `Drained` に進む。開始前（`Submitted`）の補充に失敗した voice は通知もキューの消費も起きないため、すぐに `Drained` にする。

`AudioDiagnostics.StreamDecodeNanoseconds` は、voice 作成時の初回充填を含め、復号に使った時間の累計をナノ秒で表す。Release では 0 である。

**アンダーラン。** 復号するデータが残り、一時停止していない `Playing` の voice のキューが空なら、`AudioDiagnostics.StreamUnderrunCount` を 1 増やす。空の間は無音で時間が進み、同じ途切れを重ねて数えない。補充が成功すると、飛ばさずに次のフレームから鳴り、次のアンダーランを数えられる。GameThread がキューの保持時間を超えて止まると、その間は音が途切れる。

**ループ。** `CreateStreamVoice` はループの開始と終端を 64 ビットのフレーム位置でフィーダーに渡す。`LoopLengthFrames` が 0 なら音源の末尾を終端とする。フィーダーは区間の終端を含めずに復号し、終端で `LoopBeginFrame` にシークして同じチャンクの残りを埋める。区間長が 4096 の倍数でなくても、終端直前と先頭のフレームは隙間なく並ぶ。

**再生位置の指定。** `SoundSystem` はバンクの Vorbis を鳴らすときも、休眠から復帰するときも `IAudioService::CreateStreamVoice` を呼ぶ。`desc.StartFrame` には初回は 0、復帰時は休眠中も進めていた再生位置を渡す。サービスが新しいデコーダをそのフレームまでシークして復号を始める。

**寿命。** `ActiveVoiceRecord` は `DestroyVoice`・`AbortVoice`・`Shutdown` で voice を回収するまで、資源の参照、圧縮ペイロードを含む `AssetBlob` の写し、フィーダーを保持する。写しは圧縮バイト列を複製せずに所有権を共有するため、再生中に資源が `Unload` されてもデコーダはバイト列を読める。解放時にはフィーダーを先に、写しと資源の参照を後に手放す。常駐量の式と聴感の確認項目は [GR74 ストリームの voice の受入れ記録](../AudioValidation/GR74Acceptance.md)を参照。

## GR75 の足音

音声モジュールが足音の仕組みを所有し、`IAudioModule::GetFootstepSystem()` で `IFootstepSystem` を返す。定義の再読込、接地の通知、地表の照会、位相の累積、毎フレームの更新はすべて GameThread で行う。部品は `Library/Modules/Audio` の `NorvesAudioDomain` にある。

| 置き場 | 役割 |
|---|---|
| `Public/Audio/FootstepSystem.h` | `IFootstepSystem` は接地と定義を受け取る。`FootfallEvent` は Entity、足の番号、足のワールド位置、速度、歩様の番号、強さを運ぶ。`ISurfaceQuery` は足の位置から地表名・濡れ・水深を返す。`IFootstepSurfaceFallback` は地表名に対応する定義がないときに試す名前を返す。 |
| `Public/Audio/FootstepSystem.h`、`Private/Audio/FootfallPhaseAccumulator.cpp` | `FootfallPhaseAccumulator` は接地の印がない動きで前の接地からの距離を `double` で持ち越し、速度の大きさ × 経過秒数を加える。累計が歩幅以上になるたびに接地し、足の番号を順に返す。 |
| `Private/Audio/FootstepDefinition.h` / `.cpp` | `FootstepDefinition` は足音の JSON を解析・検査し、接地の強さを音量とピッチに写す曲線を評価する。 |
| `Private/Audio/FootstepSystemImpl.h` / `.cpp` | `FootstepSystemImpl` は地表に合う項目を引き、層ごとに音を選んで鳴らす。有効な定義と次の更新で使う定義を持つ。 |

### 1 回の接地から再生まで

1. アニメーションの接地の印 `Foot.<脚>.Down`、または `FootfallPhaseAccumulator` が返した足の番号をもとに、呼び出し側が `FootfallEvent` を組み立てる。`SubmitFootfall` は有効な定義を使い、その場で接地を解決する。
2. `SetSurfaceQuery` で借りた `ISurfaceQuery` の `Query(event.Position)` で足元を調べる。供給がなければ地表名は `default`、`Wetness` と `PuddleDepth` は 0 とする。空の地表名も `default` とする。
3. `footstep.<歩様>.<地表>` の地表名を、照会で得た名前、`SetSurfaceFallback` で登録した `IFootstepSurfaceFallback` が返す名前、`default` の順に試す。代わりの名前からは空の名前、重複、`default` を除き、先頭から最大 8 件を使う。指定の歩様で見つからなければ、歩様を `default` にして同じ順で探す。最初に見つかった項目を使う。`silent: true` は明示の無音である。最後まで見つからなければ鳴らさず、最初のキーを `LastUnresolvedKey` に記録して `Rejected` を返す。登録と検索には同じ FNV-1a ハッシュ関数を使い、キーの長さに制限はない。
4. 各項目の `dry` と `wet`、水しぶきの `splash` の層ごとに、有効なクリップを `(SoundId, クリップの添字)` の組で集める。定義を引けない音と、有効なステレオクリップを一つでも含む音は丸ごと外し、`FOOTSTEP_SOUND_EXCLUDED` で警告する。無効なクリップは飛ばす。再生方式、復号後の形式、フレーム数、ヘッダを除いた音声データがすべて等しいクリップは一つの候補にまとめる。Vorbis は圧縮したまま比べる。PCM が同じで `GainDb` だけが異なるクリップも同じ音として扱う。
5. `Intensity` を [0, 1] に収め、曲線から音量と半音単位のピッチを求める。濡れに応じて乾いた層から濡れた層へ等パワーで移り、補間係数 t が 1 なら乾いた層、0 なら濡れた層の利得は 0 になる。濡れた層がなければ乾いた層の利得は 1 である。水しぶきは水深に応じて重ね、水深が `begin_depth` 以下なら利得は 0 である。音を指定した層で利得と音量がともに正なら再生の対象となる。候補が空なら、その層を鳴らさずに `PlayFailedCount` を増やす。
6. `no_repeat` が true なら層ごとの袋の読み位置にある候補を取り出し、false なら毎回独立に一様に選ぶ。選んだクリップを `SoundSystem::PlayAtClip` で指定し、`World3D` で接地時の足のワールド位置に鳴らす。`Volume` は音量 × 層の利得、`PitchSemitones` は曲線で求めた値とする。
7. 袋の読み位置は取り出した時点で保ち、再生に成功したときだけ直前の候補を更新して一つ進める。クールダウン、重複の抑止、発音数の上限などで失敗した層は `PlayFailedCount` に数え、その接地では別の候補を試さずに見送る。聞こえる距離の外で休眠から始まるために `PlayAtClip` が `Rejected` で断った層も同様に扱う。同じ読み位置で失敗が `kRefusalLimit`（3）回続くと、読み位置を保ったまま候補を入れ替える。交換先からは直前に鳴った候補を除き、同じ読み位置でまだ試していない候補を優先する。まずその巡の残りを探し、なければ読み位置より前を探す。直前以外の候補を全部試したら、今拒否された候補の印だけを残し、同じ順でもう一巡する。再生に成功したときと候補を作り直したときは、すべての印を消す。交換先がなければ同じ候補を次の接地で試す。候補が二つ以上なら、袋を混ぜ直すときも先頭を直前に鳴った候補と異なるものにする。

歩様の識別子は `locomotion.v1` の歩様の番号（0〜3）である。音のキーに使う名前は足音の JSON の `gait_names[GaitId]` から引く。範囲外の番号は `default` とする。地表名は `ISurfaceQuery` から受け取り、ASCII の大文字と小文字を区別せずに照合する。

`FootstepRuntimeDiagnostics` の `LastRequestedKey` は最後の接地で最初に調べたキー、`LastResolvedKey` は選んだ項目のキーである。該当する項目がなければ `LastResolvedKey` は空で、Release では両方とも空である。

### 再読込と 1 フレームの更新

`Reload(bytes)` は現在の `SoundSystem` の定義に照らして JSON と参照先の音を検査する。通れば定義を保留し、不正なら有効な定義と保留中の定義を保ち、診断を返す。音声モジュールの `Tick` はリスナーと音源の位置を同期した後、イベントの `Update` の直前に `FootstepSystemImpl::Update` を呼ぶ。ここで保留中の定義を有効にし、層ごとの候補と袋を作り直す。以降の接地から新しい定義を使う。

`SoundSystem` は `RegisterDefinition` で登録したとき、`UnregisterDefinition` で登録を外したとき、`Shutdown` で定義を消去したときに、`GetDefinitionVersion` が返す版を増やす。`LoadBank`・`UnloadBank` による登録・解除もこの版に反映される。足音は `Update` と各接地の再生前に版を比べ、変わっていれば全層の候補と袋を作り直す。`SetSoundSystem` で結び直した後も、次の更新または再生前に作り直す。

各層は直前に再生したクリップの再生方式・形式・フレーム数を控え、音声データを共有する。候補を作り直すときはこの控えと各候補を照合する。元のクリップが `Unload` された後に同じ中身のクリップが登録し直されても、直前に鳴ったものとみなす。足音の定義を切り替えるときは、同じキーの項目の `dry` と `wet` がそれぞれの写しを引き継ぎ、水しぶきの写しは共通の `splash` が引き継ぐ。`no_repeat` が true で異なる候補が二つ以上あれば、候補や袋を作り直した後の最初の再生でも、そのクリップが続かない。音声モジュールの `Shutdown` は `FootstepSystemImpl::Shutdown` を呼び、`SoundSystem`、地表の照会先、代わりの名前の登録を外し、各層の候補と直前のクリップの写しを手放す。足音の定義と診断は保つ。`Initialize` の中で `SoundSystem` を作り直すときは `SetSoundSystem` で結び直し、各層の直前のクリップの写しを引き継ぐ。

Game が接地と地表を調べる方法は[「GR75 の実の入力」](#gr75-の実の入力)、定義の例と受入れ条件は [GR75 足音の受入れ記録](../AudioValidation/GR75Acceptance.md)を参照。

## GR75 の環境音

環境音のミキサーは GameThread で環境入力を読み、ループ音を層ごとに混ぜる。リスナーが音のゾーンに入ると、そのゾーンが屋内度とリバーブの目標を決める。

| 置き場（`Library/Modules/Audio/` 以下） | 役割 |
|---|---|
| `Public/Audio/AmbienceMixer.h` | `IAmbienceMixer` の操作、環境入力の供給口と標本、層の状態、再読込の診断、時定数・休眠閾値・位相の既定値。 |
| `Private/Audio/AmbienceDefinition.h` / `.cpp` | JSON と参照先の音を検査し、入力名を解決して各層のゲイン曲線とピッチ曲線を評価する。 |
| `Private/Audio/AmbienceMixerImpl.h` / `.cpp` | 有効・保留中の定義を持ち、層の平滑化・混合、再生と休眠、リバーブへの環境の送信を行う。 |
| `Public/Audio/AudioZoneComponent.h`、`Private/Audio/AudioZoneComponent.cpp` | ゾーンの形・屋内度・リバーブ・優先度・時定数を持ち、`Initialize` / `Finalize` で音声モジュールの `IAudioZoneHost` に登録・解除する。 |
| `Private/Audio/AudioZoneResolver.h` / `.cpp` | 登録口 `IAudioZoneHost` を定め、リスナーの位置を含むゾーンから一つを選ぶ。 |

### 環境音の JSON（版 1）

`*.ambience.json` は UTF-8 のオブジェクトで、先頭の BOM は省略できる。

| 場所 | キー | 型・条件 | 省略時 |
|---|---|---|---|
| ルート | `version` | 数値の 1 | 必須 |
| ルート | `layers` | 層のオブジェクトの配列。空配列も可 | 必須 |
| 層 | `id` | 層を識別する空でない文字列。定義内で一意 | 必須 |
| 層 | `sound` | 登録済みのループ音の名前を表す空でない文字列 | 必須 |
| 層 | `curves` | 入力名をキー、ゲイン曲線を値とするオブジェクト。各曲線の y は [0, 1]。`{}` は重み 1 | 必須 |
| 層 | `tau_sec` | 層の重みを平滑化する時定数。有限の正の `float` に収まる数値（秒） | 1.0 秒（仮） |
| 層 | `pitch_curve` | 入力名をキー、ピッチ曲線を値とするオブジェクト。各曲線の y は [−12, 12] 半音。和もこの範囲に収める | 空の曲線集合（0 半音） |
| 層 | `spatial` | 文字列 `"2d"` または `"3d"`。3D の音は有効なステレオクリップを含められない | `"2d"` |
| 層 | `offset` | 3D 専用。リスナーからのワールド座標系の変位を表す有限の数値 3 個の配列（m） | `[0, 0, 0]` |
| 層 | `group` | 空でない文字列。同名の層を等パワーで混ぜる | グループなし |
| 層 | `bus` | `"se"`、`"ambient"`、`"music"`、`"ui"` のいずれか。初回の再生と休眠からの復帰で層の音を出すバス。音の定義の `bus` とクリップのカテゴリより優先する。`SnapTo` のフェードもこのバスの単位で進む | `"ambient"` |

曲線は `[[x, y], …]` の形で、有限の数値の組を 1 点以上並べる。x は `float` の範囲で狭義単調増加とする。点と点の間は線形補間し、範囲外は近い端点の y を使う。入力名は小文字で完全一致する。`wind_speed` は風速（m/s、下限 0）、`time_of_day_hours` は時刻（[0, 24) に折り返す）。`rain`、`wind_gust`、`fog`、`indoor`、`canopy_density`、`grass_density`、`wetness`、`cloud_cover`（雲量）は [0, 1] に収める。供給のない欄と非有限の入力値は 0 とする。

`Reload(bytes, report)` は定義全体を検査する。通れば `Success` と層数を返し、次の `Update` の先頭で適用する。拒否時は `Rejected` と理由・箇所・説明を返し、有効な定義と、それまで保留していた定義を両方保つ。

| `AmbienceRejectReason` | 拒否する条件 |
|---|---|
| `NoSoundSystem` | 音を照会する `SoundSystem` が接続されていない。 |
| `ParseError` | 入力が空、または UTF-8 の JSON として解析できない。 |
| `UnsupportedVersion` / `MissingField` | `version` が数値の 1 以外なら前者。版を含め、必須キーが欠けていれば後者。 |
| `UnknownKey` / `UnknownInput` | ルートまたは層に未知のキーがあれば前者。曲線に未知の入力名があれば後者。 |
| `InvalidValue` | 型・値域・点や変位の要素数が不正、曲線に点がない、名前が空、キーや曲線の入力名が重複、バス名や空間形式が無効、2D に `offset` がある場合など。 |
| `DuplicateLayer` / `NonMonotonicCurve` | 層の `id` が重複する場合は前者。曲線の x が直前の x と等しいか小さい場合は後者。 |
| `MissingSound` / `NonLoopingSound` / `SpatialStereoClip` | 音が未登録、ループしないクリップが一つでもある、3D 層の参照先に有効なステレオクリップが一つでもある場合の順。 |
| `GroupZeroWeight` | 無音の閾値 `kAmbienceGroupSilenceWeight`（0）を使い、全層の最大の重みが 0（`float` の積が 0 に丸まる場合を含む）の group を拒否する。正の重みを持つ層が 1 つでもあれば受理する。例えば同じ group に雨量の曲線が `[[0, 6e-7]]` と `[[0, 9e-7]]` の 2 層がある場合は受理され、実行時は重みの比を保って正規化し、ゲイン `(0.5547002, 0.8320503)` で鳴る。層ごとに、各ゲイン曲線の最大値を入力の有効範囲（`rain` などは [0, 1]、`wind_speed` は [0, +∞)、`time_of_day_hours` は [0, 24)）内で求める。各入力は独立なので、これらの最大値を実行時の `EvaluateWeight` と同じ順序で `float` として掛け、[0, 1] に丸めた値がその層の最大の重みになる。`"rain": [[0, 0], [1, 0], [2, 1]]` は雨量の有効範囲で常に 0 になる。`"rain": [[0, 1e-25]], "fog": [[0, 1e-25]]` は両方の最大値が正でも `float` の積が 0 になる。どちらの例も、その層だけの group は拒否する。曲線の不正で別の診断が出た層は鳴りうる層として扱い、その group には二次的な `GroupZeroWeight` を出さない（定義はその層の診断で拒否される）。 |

### 音声モジュールへの接続と Tick の順序

`AudioServiceModule` がミキサーを所有し、`IAudioModule::GetAmbienceMixer()` は `IAmbienceMixer*` を返す（所有しないモジュールは `nullptr`）。モジュールの生成時に `SetReverbTarget` でモジュールの `AudioMixerDomain` を一度だけ結ぶ。`AudioMixerDomain` はバックエンドを作り直しても同じものを使うので、結び直さない。初期化時とバックエンドの再作成時は、`SoundSystem` を作るたびに `SetSoundSystem` で再生先を結び、`SoundSystem` の破棄前に外す。モジュールの終了時には `AmbienceMixerImpl::Shutdown` で層の再生を止めて借用先を外し、定義と累積診断を保つ。`RegisterReflectedTypes` には `AudioZoneComponent` を登録する。

通常の Module Tick は次の順で進む。シミュレーションの進行 gate の外で動き、平滑化とフェードには実時間の `deltaSeconds` を使う。

1. 音の出来事の列を進め、リスナーを決めてから `IAudioService::Tick()` を呼ぶ。遮蔽の評価に使った位置と照会条件を消し、必要に応じて出力機器の変更に対処する。続いて `SoundSystem::SetListener` でリスナーを渡し、音源位置を同期する。
2. リスナーが既定の姿勢へ退避している間はゾーンなしとする。それ以外は `SelectAudioZone(登録済みのゾーン, リスナーの位置)` で選ぶ。選ばれたゾーンは `AmbienceZoneOverride` の `bActive` を立て、`Indoor` と `TimeConstantSeconds` を移す。`ReverbOverride` が `None` 以外なら `bHasReverbPreset` を立て、対応するプリセットを移す。環境音のミキサーに `SetListenerPosition` と `SetZoneOverride` で渡す。
3. `FootstepSystemImpl::Update` → `AudioEventBindingImpl::Update` → `AmbienceMixerImpl::Update` → `SoundSystem::Update`。

### 環境音のミキサーの 1 フレーム

1. 保留中の定義を適用する。`id`・`sound`・`spatial` が同じ層は重みの平滑化の履歴とゲインを引き継ぐ。`bus` も同じなら再生を続け、`bus` が変わった場合は新しいバスで再生し直す。引き継がない音は 0.5 秒でフェード停止する。再読込で名前と構成員が同じ group は、履歴と保持の状態、各層の保持の比を引き継ぐ。新しい group と構成員が変わった group は履歴を持たず、保持に入ると等配分になる。
2. `SnapTo` のフェード中はミキサーが専用に保持した標本を使う。それ以外は `IAudioEnvironmentSource` があればその標本を読み、なければ最後に置いた手動の標本を使う。どちらの場合も、屋内度はゾーンの時定数で選択中のゾーンの `Indoor`、または標本の `Indoor` へ寄せ、その屋内度で曲線を評価する。
3. 各層のゲイン曲線の値を掛けて目標の重みを求め、`現在値 += (目標 − 現在値) × (1 − exp(−deltaSeconds / tau_sec))` で平滑化する。`SnapTo` を受けた次の `Update` からフェードが終わる `Update` までは平滑化を飛ばし、目標の重みをそのまま使う。新しい層の初回は目標の重みから始める。ピッチは `pitch_curve` の値の和で決める。
4. group の層の平滑化後の重みの最大が 0 を超えれば、各層の重みを二乗和の平方根（`double`）で割って等パワー（Σg² = 1）にする。小さい重みどうしの比も保つ。全層の平滑化後の重みが 0 に入った `Update` で一度だけ保持の比を決める。履歴があれば直前の `Update` で出した各層のゲイン、履歴がなければ等配分の `1 / √層数` を使う。保持に入った `Update` ではフェードの始点を各層の直前のゲインに置く。全層が 0 の間は保持の比を目標にし、`SnapTo` を重ねても比を決め直さない。正の重みに戻ると保持を解く。履歴のある group がフェードの途中で保持に入ると、始点と目標がともに直前のゲインになるのでその比で止まり、全層が 0 のままフェードが終われば終点もそのゲインになる。判定には定義の検査と共通の `ExceedsAmbienceGroupSilence` と `kAmbienceGroupSilenceWeight`（0、`Private/Audio/AmbienceDefinition.h`）を使う。group のない層は平滑化後の重みをそのまま使う。
5. `SnapTo(sample, fadeSeconds)` は値域に丸めた標本をフェード用に保持し、最後に置いた手動の標本にも同じ値を置く。フェード中の `SetEnvironmentSample` は手動の標本だけを更新する。フェードの始点は各層の現在のゲイン、終点は手順 4 のゲインで、進み具合は同じバスの層で共有する。group のない層はゲインを線形補間する。group のある層は始点と終点のゲインを二乗して補間し、補間値の和が 1 になるよう group 内で正規化してから各層の値の平方根を取る。これでフェード中も Σg² = 1 を保つ。フェードが終わる `Update` で各層のゲインは目標（group 内は手順 4 のゲイン。全層 0 のときは保持の比）に浮動小数点の丸めの範囲で一致する。その次の `Update` から供給元の標本、供給元がなければ最後に置いた手動の標本を使う。`fadeSeconds`（既定 1.5 秒、仮）が 0 なら次の `Update` で目標に移り、その次の `Update` から通常の入力に戻る。負または非有限なら `InvalidState` で状態を保つ。
6. ループの論理インスタンスは休眠状態で作る。フェード後のゲインが −55 dB 未満なら休眠し、−52 dB を超えると復帰する。両閾値の間と境界値では状態を保つ。復帰位相は固定シード `kAmbiencePhaseSeed` の乱数から 1 復帰に 1 回だけ引き、再試行にも同じ値を使う。物理 voice の解放が遅れて位相を設定できないときは、その声をそのまま起こす。
7. 3D の層はリスナー位置に `offset` を足して音源位置を更新する。起きている層には、前回送った値との差が音量で 1e-4 以上、ピッチで 1e-3 半音以上のときに送る。値が前の `Update` から変わらないときと、`SnapTo` のフェードが終わる `Update` から送った値が層の値にそろうまでは、前回送った値と少しでも違えば送る。送れなければ次の `Update` で送り直す。送信には `SoundSystem::SetVolumeExact` と `SetPitchExact` を使うので、3D の層でも物理 voice に最後に適用した値と少しでも違えばその値が届く。各層は休眠を指定して再生を始めるため、`SoundSystem` が `Update` ごとに求める音量（バンクの `fade_in_ms` による音源のフェードインと背後の音量倍率を含む）も、物理 voice に最後に適用した値と少しでも違えば送る。音源のフェードインが終わる `Update` でも物理 voice の音量は目標に届く。送れなければ次の `Update` で送り直す。リスナーの向きや位置に応じて毎フレーム計算し直す左右の利得とドップラー（周波数比）は、ほかの 3D の音と同じく、前回の適用値との差が ε = 1e-4 以下なら送らない。休眠中の層には送らず、起きた `Update` から同じ規則で送る。最後に屋内度と樹冠の密度からリバーブの環境を更新する。

### ゾーンの選択とリバーブ

判定に物理やコライダーは使わない。箱は持ち主の位置と回転で置き、箱の軸ごとに半分の大きさと比較する。球は持ち主の位置からの距離と半径で判定する。寸法に持ち主の拡縮は掛けず、どちらも境界を含む。複数に入っているときは `Priority` が大きい方、同値なら持ち主の `ObjectId` が小さい方、それも同じなら登録リストで先にある方を選ぶ。

屋内度は選んだゾーンの時定数（既定 0.8 秒、仮）で一次平滑し、外へ出たら最後のゾーンの時定数で標本の屋内度に戻す。リバーブの目標は `{屋内度の目標, 樹冠の密度}`。ゾーンがプリセットを指定した場合は Outdoor で `{0, 0}`、Forest で `{0, 1}`、Indoor で `{1, 0}` を目標とする。リバーブの両成分は屋内度と同じ係数で寄せる。環境の初回の更新だけ目標をそのまま使う。`SnapTo` はこの平滑化に影響しない。接続後の初回送信に成功すると、以後はどちらかの成分が前回成功値から 1e−5 以上変わったときだけ `IAudioMixer::SetReverbEnvironment` に渡す。

気象と草の密度を音声に渡す方法は[「GR75 の実の入力」](#gr75-の実の入力)、定義の例と聴き方は[環境音の受入れ記録](../AudioValidation/GR75Acceptance.md#環境音)を参照。

## GR75 の音のイベント

ゲーム側がイベント名を送ると、音声側は対応表から再生設定を調べる。`IAudioModule::GetEventBinding()` が返す `IAudioEventBinding` は GameThread で使う。以下の音声側のパスは `Library/Modules/Audio` からの相対パスである。

| 置き場 | 役割 |
|---|---|
| `Public/Audio/AudioEventBinding.h` | 定義を渡す `Reload`、名前を送る `Post`、検査結果と実行時の診断を公開する。 |
| `Private/Audio/AudioEventDefinition.cpp` | 版 1 の JSON と参照先の音を検査し、イベント名で引ける表を作る。 |
| `Private/Audio/AudioEventBindingImpl.cpp` | 保留中の表を有効にし、登録された名前を 1 回の再生要求に変換する。 |

1. `Reload` に渡す JSON の最上位には `version`（数値の 1）と `events`（イベント名をキーとするオブジェクト）が必要である。名前は 1〜128 バイトで、使える文字は `a-z`、`0-9`、`.`、`_`、`-`。先頭と末尾に `.` は使えない。空の `events: {}` は 0 件の定義として受理する。
2. 各イベントには登録済みの音を指す空でない文字列 `sound` が必要である。任意の `volume_db` は −96〜12 dB、`pitch` は −24〜24 半音の有限値で、どちらも既定は 0。`3d` は真偽値（既定は false）、`duck_tag` は文字列（既定は空）である。
3. 検査を通れば `Reload` は新しい定義を保留し、`Success` を返す。次の音声モジュールの `Tick` で、足音の `Update` の直後、`SoundSystem::Update` の前にイベントの `Update` が定義を有効にする。検査に失敗すれば `Rejected` と診断を返し、有効な定義も保留中の定義も保つ。
4. `Post(eventName, position, ownerKey)` に有効な定義がなければ、`DroppedNoDefinitionCount` を増やし `InvalidState` を返す。定義があっても名前が未登録なら無音とし、呼ぶたびに `UnknownEventCount` を増やして `Rejected` を返す。`AUDIO_EVENT_UNKNOWN` の警告は名前ごとに初回だけ出す。警告済みの名前は定義を適用し直しても保ち、同じ名前で再び警告しない。
5. 登録済みなら `3d` が true のときは指定位置で `World3D` の `PlayAt`、false のときは `PlayGlobal` を 1 回だけ呼び、再生の結果を返す。`SoundPlayParams` の `Volume` に `10^(volume_db/20)`、`PitchSemitones` に `pitch`、`OwnerKey` に `ownerKey`、`DuckTag` にイベントの `duck_tag` を渡す。タグが空なら音の定義の `duck_tag` でダッキングの規則を引く。サウンドシステムが既に外れていれば再生せず、`InvalidState` を返す。

検査で返す `AudioEventRejectReason` と該当条件は次のとおり。定義ファイルの置き場と監視は、この対応表の範囲外である。

| 拒否理由 | 条件 |
|---|---|
| `ParseError` | JSON が空、解析できない、または最上位がオブジェクトでない。 |
| `UnsupportedVersion` | 数値の `version` が 1 以外である。 |
| `UnknownKey` | 最上位またはイベントの再生設定に未知のキーがある。 |
| `MissingField` | `version`、`events`、各イベントの `sound` のいずれかが欠ける。 |
| `InvalidValue` | 値の型または範囲が不正、音の名前が空、あるいはイベント数が上限を超える。 |
| `InvalidName` | イベント名の長さ、文字、または両端の形式が不正である。 |
| `DuplicateName` | イベント名が重複する。 |
| `MissingSound` | `sound` が未登録の音を指す。 |
| `SpatialStereoClip` | `3d` が true で、音の定義に有効なステレオクリップが含まれる。 |
| `NoSoundSystem` | 参照先の音を検査するサウンドシステムがない。 |

## GR75 の衝突の音

| 置き場 | 役割 |
|---|---|
| `Public/Audio/ImpactSoundMap.h`、`Private/Audio/ImpactSoundMap.cpp` | `ImpactSoundMap` は法線方向の力積（N·s）を `float` で受け、線形音量とバリエーションを返す。 |
| `Game/Gameplay/Audio/ImpactSoundBinding.h` / `.cpp` | `Game::Gameplay::Audio::ImpactSoundBinding` はコライダーの衝突通知を受け、選んだ音の再生を接触点で要求する。 |

1. `Configure` で閾値 `ThresholdImpulse`、上限 `MaxImpulse`、音量の両端 `MinVolume` と `MaxVolume`、弱い順の `Variations` を設定する。不正な設定は受理せず、前の設定を保つ。
2. `Bind` が `ColliderComponent::AddOnHit` に登録した受け手は、通知の `PhysicsContactEvent::NormalImpulse` を `ImpactSoundMap::Evaluate` に渡す。未設定、非有限、または閾値未満なら無音となる。
3. 閾値ちょうどで音量は `MinVolume`、上限で `MaxVolume` となり、その間は線形に補間する。音量は単調非減少で、バリエーションは閾値から上限までを候補数で等分した区間ごとに弱い順に切り替わる。上限以上の有限な力積では最大音量と最後の候補に固定する。
4. 音が選ばれた通知では、受け手がその音量と設定済みの `OwnerKey` を使い、`Contact.Point` で `World3D` の `PlayAt` を 1 回呼ぶ。同じ接触で相手側のコライダーにも結線があれば、それぞれが自分の通知に対して 1 回ずつ要求する。

`NorvesAudioDomain` のリンク先は `Core` と `NorvesAudioDecode` で、力積の写像には Physics の型を使わない。`PhysicsContactEvent` を扱う結線は両方のモジュールを使える Game に置く。結線はコライダーとサウンドシステムを借用するため、呼び手はコライダーの登録解除と音声モジュールの破棄のどちらよりも先に `Unbind` する。`Bind` は呼ぶたびに新しい購読の状態を作る。付け替え時とデストラクタでも `Unbind` を呼び、購読を無効にしてからコライダーの登録を外す。Physics が配送前に写した通知も、その購読が無効なら結線に触れない。同じ配送中に付け替えても前のコライダーの接触で新しい結線が鳴ることはなく、破棄しても通知が破棄済みの結線に届くことはない。各シーンへの取り付けはこの範囲外である。

## GR75 の音の出来事

| 置き場 | 役割 |
|---|---|
| `Public/Audio/AudioNoiseEvents.h`、`Private/Audio/AudioNoiseQueue.cpp` | `AudioNoiseQueue` は `AudioNoiseEvent` を固定 256 件のリングに保持し、読み手ごとのカーソルで渡す。 |
| `Private/Audio/SoundSystem.cpp` | 共通の再生入口 `SoundSystem::Play` が `PushNoiseEvent` を呼び、再生要求から出来事を作る。 |
| `Private/Audio/AudioServiceModule.cpp` | 各音声モジュールが列をメンバとして所有する。`IAudioModule::GetNoiseQueue()` は GameThread の読み手に `const AudioNoiseQueue*` を貸す。 |
| `Game/Gameplay/Audio/NoiseSinkBridge.h` / `.cpp` | `NoiseSinkBridge` が列を読み、振幅を可聴半径に換算して AI の `INoiseSink` に渡す。 |

1. ゲームの更新中に `PlayGlobal`、`PlayAt`、`PlayAtClip` が要求されると、`Play` が音の定義を引き、音量・ピッチの有限性・フェード・位置と、3D の場合は音源設定を検査する。ここを通過し、定義の `noise_radius > 0` なら、`PushNoiseEvent` がその場で出来事を 1 件渡す。振幅は倍精度で計算し、`Volume` が 0 なら 0、それ以外は `float` の最大有限値で頭打ちにして列に渡す。列は位置・半径・振幅が有限で、半径が正、振幅が 0 以上のものを受け取る。有効な再生引数なら振幅のあふれで出来事を落とさない。
2. `PlayAtClip` は距離のために休眠で始まる要求を、出来事を積んだ後で断る。続く受付判定でクールダウン、重複抑制、定義の同時発音数による `reject_new` のいずれにも該当しなければ、音量の揺らぎ、ピッチの揺らぎ、クリップの順に決める。選んだクリップの `GainDb` を含む基本の音量を求め、必要なら奪取の候補を決める。

   受付後にピッチの上限、クリップの有効性、ループ区間を含む voice の設定を検査する。3D ではステレオのクリップも断る。音量の検査まで通れば、候補がある場合にその声を奪い、休眠しない音は voice を作成して再生する。直前のクリップの記録は、再生が成功したときに、選んだクリップへ更新する。選んだクリップが無効、voice の設定で再生できない、3D でステレオのいずれかで断ったときも更新し、次の要求で別のクリップを選べるようにする。受付、ピッチの上限、音量の検査、声の奪取、voice の作成・開始で失敗したときは更新しない。どの段階で再生に失敗しても、積んだ出来事は 1 件残る。デバイスの有無や `NullAudioBackend` の使用もこの件数を変えない。
3. `GameApplicationHandler::OnLateUpdate` の末尾で `GameAudioInputs::Tick` が `NoiseSinkBridge::Tick` を呼ぶ。`NoiseSinkBridge` は `CreateCursor()` で作った専用のカーソルを保持し、毎フレーム `Read` で未読の出来事を古い順に 32 件ずつ読み、AI に送る。作成後に積まれた未失効の出来事だけが対象で、AI が拒否したものも再送しない。他の読み手のカーソルは進めない。
4. 続いて音声モジュールの `Tick` が `Advance(deltaSeconds)` で列のフレーム番号を 1 増やし、経過秒数で列の時刻を進める。出来事は追加から 1 秒で失効する。満杯のリングでは最も古い出来事を上書きし、それが未失効のときだけ `GetDroppedNoiseEventCount()` の値を 1 増やす。`Shutdown` は列の全件を捨てる。
5. AI は次の固定ステップの `AIModule::PreFixedTick` で `m_Perception.Step(dt)` を呼び、受け取った音を知覚の処理に使う。`NoiseSinkBridge` が読み終えた後に追加された出来事は、次の読み取りまで列に残っていれば、そのときに AI に届く。

| `AudioNoiseEvent` の欄 | 値 |
|---|---|
| `Position` | `PlayGlobal` では音声モジュールの `Tick` が `SetListener` で最後に渡したリスナーのワールド位置。`Tick` はゲームの更新後に走るため、そのフレームの `Tick` より前の要求には直前の `Tick` の位置を使う。`PlayAt`・`PlayAtClip` では指定したワールド位置。 |
| `RadiusMeters` | 音の定義の `noise_radius`（m）。 |
| `Loudness` | 音の定義の `10^(volume_db/20)` × 再生要求の `Volume` を倍精度で計算し、`float` の最大有限値で頭打ちにした振幅。クリップを選ぶ前に記録するため、クリップの `GainDb` や音量の揺らぎを含まない。バス、マスター、ユーザーの音量も含まない。 |
| `Category` | 音の定義の `sound_class`。 |
| `SourceObjectId` | 再生要求の `OwnerKey`。0 は持ち主なし。 |
| `Frame` | 積んだ時点の列のフレーム番号。 |
| `SourceEntity` | `SoundPlayParams::SourceEntity`。発生元の Entity を示すハンドル。無効なら発生元なし。 |

`NoiseSinkBridge` は各出来事を `NoiseEvent` に変換し、`INoiseSink::Submit` に渡す。`Position` はそのまま使い、`Category` を `Kind` に移す。`Lifetime` は列の有効期間と同じく既定で 1 秒。`SourceCollider` には `SourceEntity` が指す Entity とその子孫から最初に見つけた有効なコライダーを使う。子が別の知覚者や刺激源なら、その子と子孫を除く。発生元を特定できない場合やコライダーが見つからない場合は無効なハンドルを渡す。

`AudioNoiseEvent::Loudness` は振幅 A、`NoiseEvent::Loudness` は無風で遮蔽がないときの可聴半径 R′（m）を表す。A が 0 以下または非有限なら送らない。

振幅による変化 `20·log10(A)` の絶対値が 0.000001 dB 未満なら、定義の半径 R をそのまま使う。それ以外では `NoiseSinkBridge` が音の分類ごとの基準距離と R を `ComputeHearingRadiusThresholdDb` に渡し、半径 R での利得 T(R) を求める。目標の利得は `T(R) − 20·log10(A)` となる。

目標が 0 dB 以上なら、基準距離以内では利得が一定なので R × A を `FLT_TRUE_MIN` から基準距離までの範囲に収めて R′ とする。目標が負なら、AI の候補探索と同じ `ComputeAcousticDistanceForGainDb` で R′ を求める。この関数は基準距離から `kAcousticDistanceMaxM`（1,000,000 m）までの範囲を、両端の幾何平均で最大 40 回二分する。

再生要求の時点で記録するため、プレイヤーの音量設定、出力機器、空いている voice の数は AI への入力に影響しない。同梱の `Assets/Audio/Banks/default.soundbank.json` には `noise_radius` を指定した音がないため、このバンクの音は列に入らず、AI にも届かない。

## GR75 の実の入力

四足に足音を取り付けた GameMode がある間、Game は気象と足元の草の密度を環境音のミキサーに渡す。足音は四足の接地ごとに、その脚の位置で地表と濡れ具合を調べて鳴らす。

| 置き場 | 役割 |
|---|---|
| `Game/Gameplay/Audio/AmbienceEnvironmentSource.h` / `.cpp` | `AmbienceWindClock` が風の時刻を管理する。`AmbienceEnvironmentSource` はその時刻と気象、リスナーの位置（取得できなければメインカメラの位置）、草の密度から環境音の標本を作る。 |
| `Game/Gameplay/Audio/TerrainSurfaceQuery.h` / `.cpp` | `SceneQuery::QueryGround` で足元の地形や静的なコライダーを探し、`QuerySurface` の `Primary` の登録名を小文字で返す。濡れ具合と水たまりの深さも返す。足音の定義を探すときは、その表面から親へ順に代わりの名前を挙げる。 |
| `Game/Gameplay/Audio/QuadrupedFootstepComponent.h` / `.cpp` | アニメーションの接地の印か移動距離から、脚ごとの接地を通知する。 |
| `Game/Gameplay/Audio/GameAudioInputs.h` / `.cpp` | 定義を読み、リスナーの除外条件を登録する。毎フレーム風の時計を進め、音の出来事を AI に渡す。四足に足音を取り付けた GameMode がある間は、環境音の入力元と地表の照会先も管理する。 |
| `Assets/Audio/Footsteps.json` | 歩様の名前、地表ごとの音、濡れ具合や接地の強さに応じた音の変化を定める。 |
| `Assets/Audio/Ambience/Default.ambience.json` | 弱い雨、強い雨、風、草擦れの各層の音量と、突風による風の音の高さを定める。 |
| `Assets/Audio/Events.json` | 5 つのイベント名を 2 種類の打音に対応付ける。 |

### 起動から終了まで

1. `GameApplicationHandler::OnInitialize` で、シーンを作る前に `QuadrupedFootstepComponent::RegisterTick` を呼び、物理更新後の `PostPhysics` 群に足音の処理を登録する。
2. `OnPostInitialize` で既定のバンクの読み込みが成功し、診断が空なら `GameAudioInputs::Install` を呼ぶ。`--audio-smoke`、`--m9-world-smoke`、`--m9-world-compare` では呼ばない。
3. `Install` はバンクと同じ `AssetSystem` で足音、環境音、イベントの順に JSON を読み、各定義を `Reload` に渡す。対応する機能がなければその定義を飛ばす。成功時は `AUDIO_DATA load=ok` に種類（`kind`）、論理パス（`path`）、件数（`count`）を記録する。失敗時は `AUDIO_DATA load=failed` に理由を記録し、残りの読み込みを続ける。受理された定義は音声モジュールの次の更新で有効になる。
   読み込み後は `Engine` への参照を保持し、風の時計（`AmbienceWindClock`）がなければ作る。以前の登録を外してから `SetListenerQueryFilterSource` で `ListenerOcclusionFilter` を登録する。音の出来事の列と AI モジュールの両方があれば、列と `GetPerception()` の戻り値を使って `NoiseSinkBridge` を作る。
4. `AttachQuadruped` で四足に初めて足音を取り付けるときに、入力元と照会先を作って登録する。詳しくは「四足の接地」を参照。
5. 毎フレーム、`OnLateUpdate` の末尾で `GameAudioInputs::Tick` が風の時計を進め、`NoiseSinkBridge` があれば音の出来事を AI に送る。
6. `GameApplicationHandler::OnPreShutdown` の冒頭で `GameAudioInputs::Uninstall` を呼ぶ。足音を取り付けた GameMode の `scope`（`GameModeScope`）が残っていても、`ReleaseAudioBindings` がその場で `NoiseSinkBridge` を破棄し、`SetListenerQueryFilterSource(nullptr)` で除外条件の登録を外す。`Teardown` も最初に `ReleaseAudioBindings` を呼ぶ。
   `scope` がなければ、そのまま風の時計を破棄して `Engine` への参照を外す。残っていれば、環境音の入力元と地表の照会先、後始末の登録、風の時計、`Engine` への参照を保つ。

   続いて `GameModeStateMachine::Shutdown` がスタックの上から順に各 GameMode の `Leave` を呼び、それぞれの `scope` の後始末を行う。入力を使う最後の `scope` では、Entity を破棄する前（`BeforeEntities`）にミキサーと足音システムの登録を `nullptr` に戻し、入力元と照会先を破棄する。入力元は風の時計と `Engine` を参照しているので、風の時計を破棄して `Engine` への参照を外すのはその後である。

   GameMode の後始末の間は音声モジュールも動いている。`World::Finalize` の後、`RenderWorld::Shutdown` の中で音声を含む全モジュールが停止する。その後に `OnShutdown` を呼ぶ。

### 環境音の入力

`AmbienceEnvironmentSource` は気象（`EnvironmentSystem`）が有効なときだけ、雨量・濡れ具合・雲量・霧・時刻を `AudioEnvironmentSample` に渡す。気象が無効ならこの 5 欄は 0 になる。

風速と突風には、気象が有効なら気象が決めた風（`Resolve().Wind`）を使う。無効なら GameMode が `SetWindParameters` で設定した場面の風を `RenderingCoordinator::GetWindParameters()` で取得する。
草の密度は気象の有無にかかわらず足元で調べる。

| 欄 | 値の求め方 |
|---|---|
| `Rain` | 気象が有効なときだけ雨量 `RainIntensity` を渡す。 |
| `WindSpeed` | 気象または場面の風を使い、リスナーの位置で `EvaluateWind` が返す風速ベクトルの水平成分の長さ（m/s）を求める。 |
| `WindGust` | `WindSpeed` と同じ風、位置、時刻で求めた `WindGustNoise` に `GustStrength` を掛け、0〜1 に収める。 |
| `Fog` | 気象が有効なときだけ、基準距離を仮に 100 m として `1 − exp(−FogDensityAtBaseHeight × 100)` を求め、0〜1 に収める。 |
| `TimeOfDayHours` | 気象が有効なときだけ時刻 `TimeOfDayHours`（時）を渡す。 |
| `Indoor` | 0。リスナーが屋内ゾーンに入るとミキサーがゾーンの屋内度を使う。 |
| `CanopyDensity` | 樹冠の密度は 0。 |
| `GrassDensity` | 気象の有無にかかわらず、標本を取る Entity の足元（X、Z）で `GrassField` から草の密度を読む。対象や有効な標本がなければ 0。 |
| `Wetness` | 気象が有効なときだけ濡れ具合 `Wetness` を渡す。 |
| `CloudCover` | 気象が有効なときだけ雲量 `CloudCover`（0〜1）を渡す。曲線の入力名は `cloud_cover`。 |

風速と突風は `IAudioModule::TryGetResolvedListener` で取得したリスナーの位置で求める。位置を取得できなければメインカメラの位置を使い、カメラも無効なら原点を使う。リスナーの位置を取得できないのは、音声モジュールがないとき、初回の `Tick` より前、リスナーを解決できず原点に退避している間である。風が無効なら風速と突風はともに 0 とする。

風の時計は `Install` で作り、毎フレーム進める。環境音の入力元を作る前から経過秒を積算し、入力元を作り直しても同じ時計を使い続ける。
通常は描画と同じく `World` の経過秒を使い、標本を取るときに積算値を `WindClockSeconds` に渡す。一時停止中の加算は 0 秒とする。`Tick` と `SampleEnvironment` の両方で時計を更新しても、シミュレーションの通し番号が同じなら 1 回しか加算しない。

### 足元の地表と音

`TerrainSurfaceQuery::Query` は `SceneQuery::QueryGround` で足元の地形と静的なコライダーを調べる。トリガーは除く。既定では足元の 0.25 m 上から 1 m 下までを探す。当たったらコライダー、接触点、法線を `SceneQuery::QuerySurface` に渡す。当たらなければ元の足元の位置で表面を調べる。

1. `QuerySurface` はコライダーに表面の指定があれば、その表面を優先する。`TerrainSurfaceQuery::Query` は主な表面（`Primary`）の登録名を小文字にして返す。表面が決まらず名前が空なら、足音には `default` を使う。
2. 足音システムはまず登録名で定義を探す。見つからなければ、Game が `IFootstepSystem::SetSurfaceFallback` で登録した `IFootstepSurfaceFallback` の候補を順に試す。`TerrainSurfaceQuery` はこのインターフェースを実装し、`AppendFallbackNames` で足元の表面から親へ順にたどる。各表面の空でない `Audio.FootstepSet` を小文字にして候補に加える。
3. どの候補にも定義がなければ、最後に `default` を試す。歩様ごとの検索順は[「1 回の接地から再生まで」](#1-回の接地から再生まで)を参照。

同梱の `Assets/Data/Surfaces.json` と `Assets/Audio/Footsteps.json` では、`dirt_mud` は `mud`、`grass_tall` は `grass` の定義で鳴る。どちらもその表面の `Audio.FootstepSet` に指定された名前である。`concrete` には専用の定義がないため、親の `rock` の定義で鳴る。`metal`、`water_shallow`（候補名 `water`）、`wood` には親をたどっても専用の定義がなく、`footstep.default.default` の音が鳴る。

`Footsteps.json` の 9 項目は全歩様に共通で、キーは `footstep.default.<地表名>` である。

| 地表名 | 乾いた音 | 濡れた音 |
|---|---|---|
| `grass`、`moss` | `Footstep.Grass.Dry` | `Footstep.Grass.Wet` |
| `dirt`、`soil`、`gravel`、`mud`、`sand` | `Footstep.Dirt.Dry` | `Footstep.Dirt.Wet` |
| `rock` | `Footstep.Rock.Dry` | `Footstep.Rock.Wet` |
| `default` | `Footstep.Default.Dry` | `Footstep.Default.Wet` |

`Wetness01` を 0〜1 に収めて `Wetness` に渡す。0.2 以下なら乾いた音だけ、0.8 以上なら濡れた音だけを使い、その間では両方を混ぜる。
水たまりの深さには `PuddleDepthM` を使い、負の値は 0 m にする。濡れ具合と深さのうち、非有限の値は 0 とする。深さが 0.005 m を超えると `Footstep.Splash` が加わり、0.05 m で水しぶきの利得が 1 になる。現在の `TerrainSurfaceProvider` が返す深さは 0 m なので、地形からの入力だけでは水しぶきは鳴らない。

### 四足の接地

四足を生成する GameMode は `registerMode` に渡す生成関数で `GameApplicationHandler::GetAudioInputs()` の戻り値を `audioInputs` として受け取る。音声を組み込まないビルドでは `nullptr` が返るので、足音を付ける処理を省く。
GameMode の `Enter` などで四足を作った後、`audioInputs->AttachQuadruped(world, scope, animatorEntity)` を呼ぶ。`world` と `scope` には `GameModeContext` の `WorldRef` と `ScopeRef` をそれぞれ渡す。`animatorEntity` は `AnimatorComponent` を持つ Entity である。

`AttachQuadruped` はその Entity に `QuadrupedFootstepComponent` を取り付け、すでにあれば再利用する。`Install` 前などで `Engine` または風の時計がない場合は `nullptr` を返す。`Uninstall` を呼んでから次の `Install` までは入力の破棄を待っている間も `nullptr` を返す。
指定した `world` が `Engine` または Entity の `World` と異なる場合、Entity に `AnimatorComponent` がない場合、足音の部品を作れない場合も `nullptr` を返す。

最初の取り付けに成功すると、環境音の入力元と地表の照会先を作る。環境音のミキサーがあれば `SetEnvironmentSource` で入力元を登録する。足音システムがあれば、`SetSurfaceQuery` と `SetSurfaceFallback` に同じ `TerrainSurfaceQuery` を渡す。
渡した `scope` ごとに、Entity を破棄する前（`BeforeEntities`）に実行する後始末を 1 回だけ登録する。同じ `scope` で再び取り付けると、その `scope` に今回の Entity を記録し、取り付け順の末尾に移す。

複数の GameMode が重なると、足音を取り付けた各 `scope` が入力元と照会先を共有する。草の密度は最後に足音を取り付けた Entity の足元で調べる。GameMode の後始末でその `scope` の記録を外すと、草の密度を調べる対象を、残った `scope` の中で最後に足音を取り付けた Entity に戻す。
最後の `scope` の後始末では、ミキサーと足音システムがそれぞれ登録時と同じかを確かめる。同じ相手には `nullptr` を渡して登録を外し、その後で入力元と照会先を破棄する。
実行中に GameMode を抜けるときは風の時計を残す。アプリの終了で `Uninstall` が先に呼ばれていれば、続けて風の時計を破棄し、`Engine` への参照を外す。

入力の破棄を待っている間に同じ `Engine` で `Install` を呼び直すと、`Uninstall` による終了処理を取り消す。`GameAudioInputs` のデストラクタや、別の `Engine` を渡した `Install` は `scope` の後始末を待たずに `Teardown` を呼ぶ。登録を外して入力元と照会先を破棄し、風の時計を破棄してから元の `Engine` への参照を外す。

ランチャーなど、どの GameMode も `AttachQuadruped` を呼ばない間は入力元も照会先も作られない。ミキサーは手動の入力値（既定は 0）を使うため、既定のままでは環境音のどの層も鳴らない。

足音の部品は同じ Entity の `AnimatorComponent::OnEvent` を購読する。中断されていない `Point`（時点）と `Begin`（区間の開始）だけを接地の印として受け取る。

同期グループのない複数のクリップから、同じ脚の接地の印が重なって届くことがある。足音の部品は脚ごとに、最後に受け付けた印の更新番号（`AnimEventInfo::Batch`）、更新内の時刻（`OffsetSeconds`）、印を受けた時点の Animator の更新の通し番号（`AnimatorComponent::GetRootMotionFrame().UpdateSerial`）を記録する。
印が届くと、同じ脚の前回の記録と比べる。通し番号と `Batch` が一致し、`OffsetSeconds` の差の絶対値が 1e-4 秒以下のときだけ、同じ接地とみなして重複した分は送らない。

Animator が出来事を配送していないときに `UpdateAnimation` を呼ぶと、グラフを進める前に通し番号が 1 増える。
資源の不足や不正な時間の幅を理由に更新を断るときも、通し番号は 1 増える。
配送中に `UpdateAnimation` を呼ぶと、通し番号も根の移動の記録も溜めた時間も変えずに `false` を返す。
接地の印（`Point` と `Begin`）が出来事の列に加わるのは、グラフを進める処理（`AnimationEventQueue::Update`）の中だけである。

グラフを差し替えたり（`SetGraph`）取り外したり（`Detach`）しても通し番号は変わらない。Animator は出来事の列を作り直し、`Batch` は 0 に戻る（`AnimationEventQueue::Reset`）。`UpdateAnimation` を呼ぶたびに `MarkUpdateWithoutTime` で 1 進み、グラフを進めた更新では `AnimationEventQueue::Update` でさらに 1 進むので、差し替えの直後に成功した更新で最初に届く印の `Batch` は 2 になる。`Batch` の値そのものに意味は無く、利用側（足音の部品と足 IK）は大小と一致だけを比べる。
新しい列に最初の印が加わるのはその後の `UpdateAnimation` なので、通し番号は前の記録より大きい。脚、`Batch`、`OffsetSeconds` が前のグラフの記録と一致しても、この印は別の接地として送る。

Animator は配送中（`AnimationEventQueue::Dispatch`）に `SetGraph` を受け付けない。
別の購読者が `SetFrozen` で一時停止を切り替えても、`UpdateAnimation` を呼んでも、1 回の配送中は通し番号が変わらない。
このため、同じ脚の同じ接地を示す印が重なって届いても、足音の部品は `FootfallEvent` を 1 回だけ送る。

全脚の記録を消すのは、`BeginPlay` の開始時、購読の開始時と解除時、`Tick` で `Enabled` が無効だと分かったときである。

接地位置には `SkinnedMeshComponent` から取得した足先のソケットのワールド位置を使う。取得できなければ Entity のワールド位置を使う。

| 脚の番号 | 脚 | 接地の印 | ソケット |
|---:|---|---|---|
| 0 | 左前 | `Foot.LF.Down` | `Toe.LF` |
| 1 | 右前 | `Foot.RF.Down` | `Toe.RF` |
| 2 | 左後ろ | `Foot.LH.Down` | `Toe.LH` |
| 3 | 右後ろ | `Foot.RH.Down` | `Toe.RH` |

歩様はアニメーションの整数パラメーター `GaitId` を 0〜255 に収めて渡す。読めないときは 0 とする。
番号が 4 以上なら歩幅と最高速度だけは番号 0 の行から取り、足音には元の番号を渡す。

足音の部品は持ち主の Entity から親を順にたどり、最も近い有効な `QuadrupedLocomotionComponent` を探す。
見つかれば `GetParams().Gaits` から歩様に応じた歩幅（`StrideLength`）と最高速度（`SpeedMax`）を読む。接地中は `GetOutput().Speed` が示す足場に対する速さを使い、接地していない間は 0 とする。

見つからなければ `PostPhysics` で持ち主の前回と今回のワールド位置から水平移動距離を求める。この距離を経過秒数で割った値が速さになる。接地の印はこの更新より先に届くので、印を受け取ったときは直近の更新で求めた速さを使う。
この場合は次の表に示す `QuadrupedLocomotionParams` の既定値を使う。歩幅は `SetStrideLengths` に歩様番号順で 4 つの正の有限値を渡して変更できる。

| `GaitId` | `gait_names` | 四脚が一巡する歩幅（m） | 最高速度（m/s） |
|---:|---|---:|---:|
| 0 | `walk` | 0.8 | 2 |
| 1 | `trot` | 1.4 | 4 |
| 2 | `canter` | 2.0 | 7 |
| 3 | `gallop` | 2.8 | 12 |

接地の強さは `0.35 + 0.65 × 速さ / 最高速度` を 0〜1 に収めた値である。最高速度が正の有限値でなければ 0.35 とする。

足音の部品はアニメーションのグラフで、クリップの節ごとに接地の印（`Foot.*.Down`）を送れる最低重みを記録する。
`Events` の印には各イベントの `MinWeight` を使う。`bMarkerEvents` が有効な節では `Markers` の印も対象にし、その最低重みを 0.3 とする。印が複数あれば、その中で最小の値を節の最低重みとする。
グラフを差し替えると全節の最低重みを計算し直す。クリップのメタデータの版（`GetMetadataRevision()`）が変わると、そのクリップを使う節の最低重みを計算し直す。

Animator が示す節の重みが正で、その節の最低重み以上なら、その節は印を送れる。こうした節が 1 つでもある間は、印を受け取ったときだけ `SubmitFootfall` に接地を送る。
次の接地までの進み具合を位相と呼ぶ。印を送れる節がある間は位相をリセットし、移動距離を積算しない。印を受け取ったフレームでは、その後に重みやメタデータが変わっても移動距離を数えない。

印を送れる節が 1 つもない間だけ、`FootfallPhaseAccumulator` で最初の移動から位相を進める。速さが `MinSpeed`（既定 0.2 m/s）以上の間だけ移動距離を積算する。
歩幅の 1/4 を進むたびに左後ろ → 左前 → 右後ろ → 右前（2 → 0 → 3 → 1）の順で接地を送り、端数を次の更新に持ち越す。
印から位相に戻るときや、歩様・歩幅・`MinSpeed` の変更で位相を計算し直すときは、最後に接地を送った脚の次の脚から始める。
