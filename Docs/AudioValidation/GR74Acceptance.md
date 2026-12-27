# GR74 ストリームの voice の受入れ記録

策定日 2026-11-29

## 判定

Debug の `Game` ターゲットのビルドと、実機での再生（`G16-GR74-STREAM-CHECK`）で判定する。実機での聴感と停止後のキューの挙動は未確認である。このプロジェクトでは試験を作らないため、以下の値は式と動作の定義として固定する。

## 範囲

NVAUD v1 の Vorbis ペイロードを圧縮状態で保持し、voice ごとに必要な分だけ GameThread で PCM16 に復号する経路を扱う。資源の常駐量と、同じ資源から voice を作るたびに必要になる領域は別々に数える。

## 定義

| 項目 | 条件と動作 |
|---|---|
| チャンクとキュー | 1 本は最大 `kAudioStreamChunkFrames` = 4096 フレーム。深さは暫定で `kAudioStreamQueueDepth` = 12 本。48 kHz・等速・満杯なら 12 × 4096 / 48000 = 1.024 秒分。 |
| 作成時の充填 | `CreateStreamVoice` は資源から専用のデコーダを開き、`StartFrame` にシークする。`Created` の間に 12 本または終端まで復号・提出して `Submitted` に進む。 |
| 補充 | GameThread の `Tick` でメールボックスの処理後、遮蔽の更新前に `PumpStreams` が残数を調べる。未完の `Submitted`・`Playing` のキューを最大 12 本まで補い、XAudio2 は各チャンクを自分の環状スロットに写す。提出に失敗した voice は停止処理に移す。 |
| 終わり | ワンショットでは最終データに終端の印を付ける。XAudio2 はチャンク消費を通知せず、自然終了は `OnStreamEnd` で `Drained` を通知する。停止中は残数 0 でも `Drained` に進む。復号失敗時はその時点までのデータを最終チャンクとし、そのチャンクの復号量が 0 なら無音 1 フレームを入れる。 |
| アンダーラン | 復号が未完で、一時停止中でない `Playing` の残数が 0 のとき、`AudioDiagnostics.StreamUnderrunCount` を 1 増やす。補充が成功するまでは同じ途切れを重ねて数えない。空の間は無音になり、復号位置を飛ばさずに再開する。 |
| ループ | `LoopBeginFrame` から区間の終端直前までを繰り返す。長さ指定が 0 なら音源の末尾を終端とする。終端で先頭にシークし、区間長が 4096 の倍数でなくても同じチャンクに続きを詰める。 |
| 休眠からの復帰 | 再開フレームを `desc.StartFrame` に指定して voice を作り直す。新しいデコーダがその位置にシークして最初のチャンクを復号する。 |
| 寿命 | `ActiveVoiceRecord` が資源の参照とフィーダーを保持する。デコーダが借りる圧縮バイト列を有効に保ち、`DestroyVoice`・`AbortVoice`・`Shutdown` での回収時にフィーダー、資源の順に解放する。 |

## 常駐の大きさ

60 秒・48 kHz・ステレオ・16 bit の音源を基準とする。次の比率では型の固定分を除き、PCM と圧縮ペイロードのバイト数を比べる。

| 項目 | 式と値 |
|---|---|
| PCM 資源 | `AudioClipResource::GetMemorySize()` = sizeof(AudioClipResource) + 60 × 48000 × 2 × 2 = 固定分 + 11,520,000 バイト（約 11.5 MB）。 |
| ストリーム資源 | `AudioStreamResource::GetMemorySize()` = sizeof(AudioStreamResource) + 圧縮ペイロードのバイト数（`PayloadSize`）。 |
| PCM の 1/8 以下になる条件 | 圧縮ペイロードが 11,520,000 / 8 = 1,440,000 バイト以下。60 秒の平均ビットレートでは 1,440,000 × 8 / 60 = 192,000 bit/s（192 kbps）以下。 |
| 平均 160 kbps の例 | 160,000 × 60 / 8 = 1,200,000 バイト。PCM の約 1/9.6。 |

実際の Vorbis 資産での値は、cook（`G16-GR74-VORBIS-COOK`）の導入後に記録する。

ステレオの voice を 1 つ作るごとに、フィーダーの復号領域 4096 × 2 ch × 2 バイト = 16,384 バイト、XAudio2 のスロット 12 × 16,384 = 196,608 バイト、およびデコーダの状態が必要になる。これらは資源の `GetMemorySize()` の集計外である。

## 既知の限界

- GameThread のヒッチがキューの残り再生時間（48 kHz・等速・満杯で約 1 秒）を超えると、音が途切れる。次の補充でアンダーランを数え、続きから再生する。
- voice の作成時は、デコーダを開くたびに全 Ogg ページの CRC を調べ、初回の充填で最大 12 本分を復号する。この時間は GameThread が負担する。
- XAudio2 で停止と `FlushSourceBuffers` の後、キューの残数がいつ 0 になるかは、実機で未確認である（`G16-GR74-STREAM-CHECK`）。
- 資源は圧縮ペイロード全体を常駐させる。再生位置に応じたファイルの範囲読みは行わない。

## 作者が聴くときの見どころ

`--audio-smoke=stream` で `SoundSystem` のバンクからストリームを鳴らし、次を確かめる。

1. つなぎ目が滑らかで、区間長が 4096 の倍数でないループ素材を長く鳴らす。区間末尾から先頭へ戻るたびに、余分な無音やクリック音が入らないことを聴く。
2. キューの残り再生時間に収まるヒッチの前後で音が途切れず、`StreamUnderrunCount` が増えないことを確かめる。
3. 残り再生時間を超えるヒッチでは、途切れたあとで音源の続きが聞こえ、`StreamUnderrunCount` が途切れ 1 回につき 1 増えることを確かめる。

## 作者の聴感の確かめ

Windows で `Game` と `AssetCook` を Debug でビルドし、リポジトリのルートで次のどちらかを実行する。`--audio-smoke=stream` には Vorbis の `.ogg` か、libvorbis に対応した `ffmpeg.exe` が要る。下の例では `PATH` にある `ffmpeg.exe` で雨と風の素材を変換する。手元のファイルを使う場合は `-StreamOgg .\a.ogg` を付ける。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1 -Mode stream
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Test-AudioSmoke.ps1 -Mode stream -Minutes 1 -EvidenceDir .\logs\audio\stream
```

台本は毎回、一時フォルダに素材を変換してから Game を起動する。Game の窓は非表示なので、聴きながら気になった時刻を控える。
2 行目の例では `-EvidenceDir` の下に `game\Game.log` と `result.json` が残る。終了後にログの時刻と表の `stage` を照らし合わせる。古い行は `game\Game.1.log` などに分かれることがある。

`stage=stream_started` を 0 秒とする。3 本を同時に繰り返し、途中でゲームスレッドを一時停止する（ヒッチ）。既定は 10 分で、300 秒後に 300 ms 止める。2 行目は 1 分に短縮し、30 秒後に同じ長さだけ止める。長く鳴らしたときの乱れを確かめるには、2 行目から `-Minutes 1` を外して記録を残す。

| 日付 | 構成 | 出力の機器（ヘッドホンかスピーカー） | 聴いた人 |
|---|---|---|---|
| | | | |

聴いた項目の判定に「よい」「直す」「分からない」のいずれかを書き、所見に気づいたことと時刻を記す。

| 番号 | 聴く所（どの行が出ている間か・始まりからの秒） | よい聞こえ方 | 直したい聞こえ方 | 判定 | 所見 |
|---:|---|---|---|---|---|
| 1 | 継ぎ目のクリック。`stage=stream_started` から `stage=stream_done` まで。付属の雨と風は 2・4・6 秒と約 2 秒ごと、持ち込んだ素材はそのループの長さごと | 末尾から先頭へ音が滑らかにつながる。 | 同じ間隔でカチッと鳴るか、一瞬無音になる。 | | |
| 2 | ヒッチの前後。`stage=stream_hitch` の `at` が示す 300 秒付近（短縮時は 30 秒付近） | 停止の前後を通して音が続く。 | 音が途切れるか、再開時に音が飛ぶ。 | | |
| 3 | 3 本を重ねたときの乱れ。0〜600 秒。10 秒ごとの `stage=stream_progress` の `elapsed` と最後の `stage=stream_done` を参照 | 3 本とも終わりまで安定して聞こえる。 | 途中から音が割れる、ばらつく、または一部の音が消える。 | | |
