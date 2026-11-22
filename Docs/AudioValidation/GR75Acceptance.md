# GR75 足音の受入れ記録

策定日 2026-11-22

## 判定

**受入れの閾値を固定した。** 確かめはビルドと、作者の聴感（`G16-GR75-AMBIENCE-CHECK`）による。このプロジェクトでは試験を作らないため、下の閾値は接地の解決と音の選び方が満たすべき性質として定める。

## 範囲

接地の通知と位相の累積による接地、足元の照会、歩様と地表による項目の選択、層ごとの音の選択を扱う。強さによる音量・ピッチの変化、乾いた層と濡れた層の等パワーの混合、水深による水しぶき、足の位置での 3D 再生も対象とする。定義の検査・再読込と、明示の無音・未解決・再生失敗の診断を含む。

## 定義

### 足音の JSON（版 1）

```json
{
  "version": 1,
  "gait_names": ["walk", "trot", "canter", "gallop"],
  "no_repeat": true,
  "wetness": { "begin": 0.1, "end": 0.8 },
  "puddle": { "begin_depth": 0.005, "full_depth": 0.05, "splash": ["fs_splash_01", "fs_splash_02"] },
  "intensity": {
    "volume": [[0.0, 0.35], [1.0, 1.0]],
    "pitch_semitones": [[0.0, -1.0], [1.0, 1.0]]
  },
  "entries": {
    "footstep.walk.grass": { "dry": ["fs_grass_01", "fs_grass_02"], "wet": ["fs_grass_wet_01"] },
    "footstep.default.default": { "dry": ["fs_default_01"] },
    "footstep.gallop.water": { "silent": true }
  }
}
```

`version`、`gait_names`、`entries` は必須である。`Reload` は見つけた誤りを `FootstepReloadReport` の診断に集め、一つでもあれば定義全体を拒否する。

| 検査対象 | 拒否する条件 |
|---|---|
| 文書・版・鍵 | JSON を解析できない、必須の欄が欠ける、`version` が 1 以外、または入れ子を含めて未知の鍵がある。 |
| 歩様の名前 | `gait_names` が空、または要素が文字列でない。小文字にそろえた名前が `[a-z0-9_]+` に合わない、`default` である、または重複する。 |
| 項目のキー | `entries` が空、またはキーが `footstep.<歩様>.<地表>` の形に合わない。歩様は `gait_names` の名前か `default`、地表は `[a-z0-9_]+` とする。ASCII 小文字にそろえて重複するキーも拒否する。 |
| 層と無音 | `silent: true` に `dry` または `wet` を併記する。通常の項目で `dry` が欠けるか空、または指定した `wet` が空である。 |
| 音の参照 | 現在の `SoundSystem` がない、`dry`・`wet`・`splash` に未定義の `SoundId` がある、または参照先の定義にステレオの clip が一つでもある。 |
| 強さの曲線 | 有限な [x, y] の組が 2 点以上あることを要する。x が狭義単調増加でない、音量の y が [0, 4] の外、またはピッチの y が [−24, 24] 半音の外なら拒否する。 |
| 濡れ・水深 | 濡れの端点が 0 ≤ begin < end ≤ 1 を満たさない。水しぶきを指定したとき、水深が非有限、0 ≤ begin_depth < full_depth を満たさない、または `splash` が欠けるか空である。 |

### 接地と層の再生

`FootfallPhaseAccumulator` は速度の大きさ × 経過秒数を歩幅（連続する接地間の距離）で割って位相に加える。初期位相は 0 で、最初の 1 歩分を進んだところで足の番号 0 を返す。以後は位相が 1 進むごとに次の足へ移る。出力欄に収まらない接地でも位相と足の順番は進む。

`SubmitFootfall` は歩様と地表で項目を選ぶ。濡れはその項目内の層の利得を決める。`Intensity` を [0, 1] に収め、音量とピッチを区分線形補間で求める。曲線の範囲外では端の値を使う。`wet` があれば t = clamp((Wetness − begin)/(end − begin), 0, 1) とし、乾いた層の利得 g_dry = cos(t·π/2)、濡れた層の利得 g_wet = sin(t·π/2) とする。`wet` がなければ乾いた層の利得は 1 である。`puddle` があれば、水深（m）に対する clamp((PuddleDepth − begin_depth)/(full_depth − begin_depth), 0, 1) を水しぶきの利得とする。利得が 0 になる端点（乾いた層は t = 1、濡れた層は t = 0、水しぶきは水深が `begin_depth` 以下）か、強さから求めた音量が 0 のときだけ層を飛ばし、音量 × 層の利得が正ならそのまま再生に渡す。

足音の定義を有効にするとき、各項目の `dry` と `wet`、水しぶきの `splash` の層ごとに、参照先の音の定義から実クリップを集める。複数の音が同じ資源を参照していても、形式・フレーム数・PCM の内容がすべて等しい別の資源を参照していても、そのクリップは一つの候補とする。この時点で定義を引けなかった音は、その音自体を一つの候補とし、再生を `PlayAt` に任せる。`no_repeat` の既定は true で、層ごとにこれらの候補を入れた袋を Fisher–Yates で混ぜ、一巡するまで順に引く。候補が二つ以上なら、混ぜ直した袋の先頭が直前の候補と同じときは別の位置と入れ替える。候補が一つなら常にそれを使い、`no_repeat` が false なら候補から毎回独立に一様に選ぶ。

## 受入れの閾値

| 項目 | 条件 | 閾値・性質 |
|---|---|---|
| キーの連鎖 | 歩様・地表・濡れを組み合わせ、該当する項目を欠く場合を含める | 濡れの値によらず、下表の順序で最初に存在する項目を使う。明示の無音と未解決を別々に数える。 |
| 袋 | `no_repeat` が true で、同じ層に異なるクリップが n 個（n ≥ 2）。固定のシードで 10,000 回引く | 袋の境目を含めて同じクリップが連続せず、各クリップの出現率は一様な出現率 1/n の ±5% 以内。 |
| 位相と足の順番 | 速度の大きさ v ≥ MinSpeed、歩幅 StrideLength > 0、経過時間 T 秒。出力容量が足り、足は 2 本 | 接地数は v·T / StrideLength の ±1 以内で、足の番号は 0、1 と交互になる。 |
| 低速と反転 | 速度が MinSpeed 未満になる、または進行方向を反転する | MinSpeed 未満では位相を保ち、接地数は 0。方向を反転しても位相は戻らず、同じ接地が重複しない。 |
| 濡れ | `dry` と `wet` のある項目で Wetness を 0 から 1 まで変える | 強さによる音量を掛ける前の利得は g_dry² + g_wet² = 1（±1e-3）。 |
| 再読込 | 有効な定義がある状態で `Reload` に新しい定義を渡す | 通った定義は次の足音の `Update` で有効になり、袋を作り直す。不正な JSON は診断を返し、有効な定義と保留中の定義を保つ。 |

### キーの連鎖の例

探索順は「歩様・地表」→「歩様・default」→「default・地表」→「default・default」で、重複は飛ばす。下表は `gait_names` が上の JSON と同じで、登録項目が `footstep.walk.grass`、`footstep.walk.default`、`footstep.default.rock`、`footstep.default.default` の四つだけの場合である。最後の行だけは共通の既定項目も欠けている。

| 歩様 | 地表 | 使う項目・結果 |
|---|---|---|
| walk | grass | `footstep.walk.grass` |
| walk | sand | `footstep.walk.default` |
| trot | rock | `footstep.default.rock` |
| trot | sand | `footstep.default.default` |
| GaitId 9（範囲外） | grass | 歩様を `default` として引き、`footstep.default.default` |
| trot | sand | `footstep.default.default` もなければ、鳴らさずに診断し、`Rejected` を返す。 |

無音の指定は `silent: true` だけである。その項目で探索を終え、`SilencedCount` を増やす。未解決は `UnresolvedCount` を増やし、最初に探したキーを `LastUnresolvedKey` に残す。

## 既知の限界

`FootfallEvent::Speed` は m/s の値を運ぶが、現在の音量とピッチの写像に使うのは `Intensity` である。`gait_names` の既定の名前 walk・trot・canter・gallop は仮で、歩様の識別子は `locomotion.v1` の番号である。

既定の足音データと、気象・地形・アニメーション・移動からの実入力への接続は `G16-GR75-REAL-INPUTS`、ファイルの監視による再読込は G18 の GR99 の範囲とする。

## 作者が聴くときの見どころ

`G16-GR75-AMBIENCE-CHECK` では、`G16-GR75-REAL-INPUTS` の既定データが入った状態で、歩様をそろえて地表の異なる 3 か所を歩き、足音の違いを聴き分ける。同じ地表では、雨で足元が濡れるにつれて乾いた層から濡れた層へ移る変化を聴く。複数の候補がある層では、歩き続けても同じ足音が続かないことを聴く。
