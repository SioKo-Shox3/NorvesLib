# スキンのファーの殻描画

スキン済みの体の面を複数の殻として GBuffer に描き、各殻の断片を UV のセルごとに切り抜いて毛を表す。描画の選択は `GBufferPass.cpp`、距離による殻数は `FurShellLod.cpp`、頂点と断片は `skinned_fur_gbuffer.vert`・`skinned_fur_gbuffer.frag` が担う。GPU の構造体・GBuffer の成分・binding の詳細は [GPU の割り当て表](GpuLayoutRegistry.md) の 1・2・11 節を参照する。

## 殻の配置と速度

殻 0 は体の皮膚面。殻数を `N`、インスタンス番号を `i` とすると、`N > 1` では高さの割合 `h = i / (N - 1)`、`N = 1` では `h = 0` とする。スキニングと頂点アニメを適用した世界位置を `p`、変換後に正規化した世界法線を `n`、毛の力を `F`、`MaxLengthMeters * LengthScale` を `L` とすると、殻の位置は `p + normalize(n + F * h) * L * h`。向きがゼロに近い場合は `n` を使う。

`F` は CPU が渡す毛の力 `furDrawForce.xyz` に、濡れによる垂れ `(0, −1, 0) × kSag × W` と風の力を足した値である。`F = 0` なら殻は体の法線に沿って押し出される。

風が無効か、材質の係数 `WindResponse` が 0 なら、風の力は 0 になる。風が有効で係数が正なら、現在の時刻 `t` と殻を押し出す前の世界位置 `p` から風速ベクトル `v = WindVelocity(p, t, …)` を求める。同じ頂点から押し出す殻はすべて同じ風を受ける。

基準の風速は 5 m/s である。`u = v / (5 m/s)` とし、`u` の長さが 3 を超えるときは向きを保ったまま長さを 3 に縮める。上限を適用した後の `u` に `WindResponse` を掛けると風の力になる。

速度は、前フレームの骨・ワールド変換・時刻で求めた体の位置に、**現在と同じ**殻の変位を足して前のクリップ座標を作り、現在との差から求める近似である。前フレームの毛の向きや殻数の変化を再計算しない。カメラの履歴がない場合は速度を 0 にする。

### 重力と加速度から毛の力を求める

`SkinnedMeshComponent` と同じ Entity に `FurCoatComponent` を 1 つだけ付ける。同じ Entity に複数の `FurCoatComponent` を付けた場合の動作は定めていない。`FurCoatComponent` は毎 Tick、持ち主の世界位置の変化から加速度を求め、スキンに毛の力を渡す。毛の力は毛先の変位を毛の長さに対する比で表した世界空間のベクトルである。次の式の `F` は頂点シェーダーが風や濡れの影響を加える前の値を指す。

`F = 大きさの制限((重力 × GravityScale − 平滑した加速度 × InertiaScale) ÷ Stiffness)`

力の向きを保ち、大きさを `MaxForce`（既定 0.6）までに抑える。既定の重力 `Gravity` は (0, −9.81, 0) m/s² で、静止しているときの力は下向きに約 0.245（9.81 ÷ 40）になる。移動中に加速すると、毛先は加速と逆の方向になびく。世界位置の変化だけを見るため、その場で向きを変えるだけでは回転による力は生じない。

`FurCoatComponent` は `PoseFinalize` と `PostPhysics` の各群の最後に持ち主の位置を読む。そのため、既定の優先度を `int16_t` の最大値（32767）にしている。各群で持ち主を動かす処理の優先度が 32767 より小さければ、移動後の位置を読める。

`bMovesPerFrameInPostPhysics` の既定値は `false`。

| 動かし方 | 設定 |
|---|---|
| 物理やキャラクターの固定ステップで動く | `false` |
| 固定ステップで動く相手に `SocketAttachmentComponent` や `SurfaceAttachComponent` で付いて動く | `false` |
| `World::Tick` より前から `PoseFinalize` までに毎フレーム動く | `false` |
| `PostPhysics` で毎フレーム動く（`SocketAttachmentComponent` で静止したソケットへ移る途中など） | `true` |
| 毎フレーム動く相手に `SocketAttachmentComponent` や `SurfaceAttachComponent` で付いて動く（付いた側は `PostPhysics` で動く） | `true` |

`false` のときは `PoseFinalize` で固定ステップの前の位置を記録し、1 フレームの移動を前半と後半に分けて測る。前半は前回の `PostPhysics` から今回の `PoseFinalize` までの移動量をフレームの経過時間で割る。後半は今回の `PoseFinalize` から `PostPhysics` までの移動量を固定ステップで進んだ時間（実行したステップ数 ÷ 1 秒あたりのステップ数）で割る。後半には `PostPhysics` の中で動いた分も含む。

固定ステップを 1 回も実行しないフレームでは、`PoseFinalize` から `PostPhysics` までの移動も前半に含める。固定ステップ側の加速度は直前の値を使い続ける。ただし、物理の時間そのものが止まっているとき（`FixedStepFrameTiming::InputNanoseconds` が 0）は、固定ステップ側の加速度を 0 にする。

`true` のときは固定ステップの回数にかかわらず、前回と今回の `PostPhysics` での位置の差をフレームの経過時間で割る。固定ステップ側の加速度は常に 0 になる。

どちらの測り方でも、区間の平均速度をその区間の中央での速度とみなし、今回と前回の平均速度の差を両区間の中央どうしの時間差で割る。この時間差は 2 つの区間の長さの平均に等しい。加速度が一定なら、区間の長さが違っても正しい値が求まる。`false` では前半と後半で別々に求めた加速度の和を、`true` ではフレーム全体の加速度をばねに渡す。

経過時間が 0 秒の間の移動量は、次に時間が進んだときにまとめて扱う。移動距離が `TeleportDistance`（既定 3 m）を超えたら瞬間移動とみなす。`false` では前半と後半のうち、しきい値を超えた方だけ速度の記録を消す。`true` では移動全体で判定し、しきい値を超えたらフレーム側の速度の記録を消す。記録を消した側の加速度は瞬間移動した区間と次に平均速度を求める区間で 0 になる。

次の 4 つは対象外とする。

- 設定の自動判別。使う側が動かし方に合わせて設定を選ぶ。
- 同じ Entity で固定ステップの動きと `PostPhysics` での毎フレームの動きが混ざる場合。たとえば、固定ステップで動く相手のソケットへ移る途中は、相手の移動にソケットへ近づく動きが加わる。相手の骨に付いている場合も、その骨がアニメーションで毎フレーム動くと、相手の移動に骨の動きが加わる。
- `PostPhysics` で位置を読んだ後の移動。`Camera` 群以降の移動と、同じ優先度 32767 で `FurCoatComponent` より後に呼ばれる処理による移動がこれに当たる。
- 使う側が `FurCoatComponent` の優先度を既定値から変えた場合。

対象外の場合は、等速で移動していても加速度が変動し、毛がわずかに揺れることがある。

動かし方が変わったら、実行中に設定を切り替えられる。切り替えると速度の記録を初期化するため、その Tick と次の Tick の加速度は 0 になる。ばねの状態は引き継ぐ。

加速度の急な変化をなだらかにするために、ばねを使う。ばねは毎 Tick、フレームの経過時間だけ進む。`FrequencyHz` で追従の速さを、`DampingRatio` で揺れの収まり方を調整する。

毛の力や濡れ度が変わると描画を更新する。どちらも毎フレーム変わり得るため、構成の変更を示す番号（revision）の計算には含めない。これにより、毛がなびいたり濡れたりしても描画履歴を引き継げる。

## 描画の選択と順序

`SkinnedMeshComponent` が `ShadingModel::Fur` の材質を slot ごとに写し、`SkinnedDrawCommands` は slot と材質が一致したスキンの描画へ `Skinned.Fur` を付ける。`GBufferPass` はその写しのあるスキンだけを殻の対象にし、登録済みの `fur_shell` プログラムを選ぶ。複数の殻は同じ頂点・骨パレットを使う `DrawIndexedInstanced` で一度に描き、殻が 1 枚なら通常の `DrawIndexed` とする。

可視バッファの解決を使える場合、Fur は ID のラスタと材質解決から除き、解決後の GBuffer に重ねる。解決を使わない場合や使えず従来の経路に戻る場合は、標準の不透明物の後に重ねる。専用プログラムやパイプラインを使えないときは標準へ戻し、殻の写しを外して体の面だけを描く。標準のパイプラインも得られない場合は描画を飛ばす。影の描画は殻を増やさず体の面だけを使う。

## 距離と視錐台

カメラからスキンの世界境界の中心までの距離で `ComputeFurShellCountContinuous` を呼び、隣接する距離と殻数を線形補間した連続値 `Nf` を 1〜64 に収める。世界境界を使えないときはワールド変換の平行移動を距離の基準にする。負の距離は 0、非有限の距離は材質の `LayerCount` を使う。

材質に距離段がないときは次の仮の表を使い、それぞれの殻数を `LayerCount` で頭打ちにする。最初の距離より近くは最初の値、最後より遠くは最後の値を保つ。

| 距離（m） | 殻数 |
|---|---|
| 3 | 32 |
| 10 | 16 |
| 25 | 8 |
| 50 | 4 |
| 100 | 1 |

材質に段があるときは最大 4 段を使う。最初の距離が 0 より大きい場合だけ `(0 m, LayerCount)` を先頭に足し、その間も補間する。距離は昇順、殻数は減少または同数で、各殻数は材質の上限以下として検査される。

描く殻数は `N = ceil(Nf)`、最後の殻を残す割合は `N > 1` なら `Nf - (N - 1)`、`N = 1` なら 1。近い毛は最後の殻のセルを固定の乱数で間引き、遠い毛は被覆率にこの割合を掛ける。

スキンの局所境界から世界境界を求められたときは、各軸を `MaxLengthMeters * LengthScale * max(1, 使用中の領域の LengthScale)` だけ広げ、視錐台外なら殻ごと落とす。境界を作れない場合にこの拡張判定はできない。

## 毛の断片と GBuffer

Length の R、Flow の RG、DensityClump の RG、Region の R を読み、未解決のマップにはそれぞれ 1、`(0.5, 0.5)`、`(1, 1)`、0 を使う。Region は補間せず `texelFetch` で読み、ID を領域表の範囲に収める。Flow は `2 * rg - 1` で UV 空間の向きに戻し、余接フレームで世界空間の接線に変換して正規化する。向きが中央付近または退化した場合は余接フレームか法線から作った基底を使う。

セル座標は `UV * StrandDensity * DensityClump.r`。整数セルのハッシュから毛の中心と長さを決める。長さの割合の上限を `maxLength = Length.r * region.LengthScale` とし、各毛の長さを `maxLength * mix(0.6, 1.0, random)` とする。根元・毛先の半径と細りの指数から `t = clamp(h / strandLength, 0, 1)`、`radius = mix(TipRadius, RootRadius, pow(1 - t, ThicknessExponent)) * region.ThicknessScale` を求める。

殻 0 以外では、密度または `maxLength` が 0 以下なら破棄する。画素のセル座標の微分の最大が 0.7 以下なら毛の長さより高い殻と、セル内の円の外側を破棄する。円の直径の投影幅は最低 1 画素まで広げ、元の幅と広げた幅の比を被覆率として切り抜く。0.7 より大きい場合は近似した残存率 `clamp((maxLength - h) / (0.4 * maxLength), 0, 1)` と `min(1, PI * radius * radius)` を掛け、被覆率の期待値として切り抜く。TAA 適用時は画素と位相による Hash、それ以外は閾値 0.5 の Test を使う。

殻 0 は毛の切り抜きを通さず皮膚面として残す。アルベドには根元の暗さから毛先の明るさへの補正と、根元ほど強い下毛色の混合を適用する。AO は `mix(AoRoot, 1, pow(h, AoExponent))`、法線は体の法線から流れの接線へ `Tilt * h` で補間して正規化する。GBuffer には金属度 0、領域の一つ目のローブの指数から求めて濡れを適用した粗さ、この AO、`P0` に材質と個体から解決した濡れ度、`P1` に書き込み法線を基準とする流れの角を書く。`P1` の符号化・復号は `Common/FurShading.glsl` の `FurEncodeFlowAngle`・`FurDecodeFlowTangent` が担う。C++ の参照実装 `Library/Core/Private/Rendering/FurGBufferEncoding.cpp` と同じ式に保つ。発光 RGB は 0 である。

マップは既存の `set 0` の binding 3〜6 を Length・Flow・DensityClump・Region に読み替える。これは GR26 が材質ごとのテクスチャ枠を持つまでの暫定である。

## 濡れ

毛の濡れ度 `W` は次の順で最初に指定のある値を使い、0〜1 に収める。

1. `SkinnedMeshComponent::SetFurWetness` で指定した値
2. スキンのインスタンスの `P0`
3. 材質の `P0`

`SetFurWetness` の値は Fur の材質を描くときだけ使う。同じスキンの Fur 以外のスロットでは `P0` は変わらない。`FurCoatComponent` が毎 Tick 濡れ度を書いている間は、乾いた状態（`W = 0`）でも Fur の材質の `P0` は使わない。

### 濡れ度の時間変化

毎 Tick、`PostPhysics` で `FurCoatComponent` が同じ Entity の最初のスキンに `W` を渡す。濡れ度を固定していなければ、渡す前に `AdvanceCoatWetness` で `W` を更新する。スキンがないときや毛の力を計算できないときも濡れ度は進む。更新に失敗したときは直前の値を使う。

雨量 `RainRate`、雨の当たり方、濡れ度 `W`（既定 0）はいずれも単位のない 0〜1 の値である。手動で指定するときは GameThread でそれぞれ `SetRainRate`、`SetRainExposure`、`SetWetness` に渡す。範囲外の値は 0〜1 に収め、無限大や NaN は無視する。

`FurCoatComponent` は雨の当たり方を 2 つの値で持つ。`GetRainExposure()` は `SetRainExposure` で渡した値を、`GetOverheadRainExposure()` は真上の遮蔽物から求めた値を返す。既定はどちらも 1 で、濡れ度の計算には小さい方を `RainExposure` として使う。0 なら雨は当たらず、1 ならすべて当たる。

環境が有効なら、濡れ度を更新するときに現在の環境から風の設定を求める。無効なら描画側の風の設定を使う。持ち主の世界位置で水平風速 `WindSpeed`（m/s）を求め、風が無効なら風速は 0 とする。

通常は描画と同じゲーム時刻で風速を求める。決定的な撮影では、描画に使う時刻を基準フレームから 1/60 秒刻みで数え直す。毛の更新では直前に描いたフレームの時刻に World の経過秒数を足す。このため、基準フレームでは両者の時刻が一致しない。World の時間倍率が 1 でないときも時刻がずれる。

環境の状態には気温と湿度の欄がないため、地表が乾く時間から毛の乾きやすさを求める。環境が有効なら `DryFactor = 900 秒 ÷ 環境の DryTimeConstantSeconds`、無効なら 1 とする。

表の既定値はすべて仮の値である。濡れ度 `Wetness` とこれらの係数は `FurCoatComponent` の `PROPERTY` としてシーンに保存する。身震いの残り時間は保存しない。

| 名前 | 既定値 | 単位 | 意味 |
|---|---:|---|---|
| `DryTimeConstantSeconds` | 120 | 秒 | 無風で `DryFactor = 1` のときに毛が乾く時定数 |
| `WindDryingScale` | 0.2 | 秒/m | 水平風速 1 m/s あたりの乾く速さの増加率。既定では 5 m/s で 2 倍になる |
| `ShakeTimeConstantSeconds` | 0.35 | 秒 | 身震いで水を振り落とす時定数 |

濡れる速さ `a`、乾く速さ `b`、身震いで水を振り落とす速さ `shakeRate` の単位は毎秒である。雨で濡れる速さの定数 `CoatWettingRatePerSecond`（0.1）も仮の値である。

```text
RainExposure = min(GetRainExposure(), GetOverheadRainExposure())
a = 0.1 × RainRate × RainExposure
shakeRate = 1 / ShakeTimeConstantSeconds（身震い中）、それ以外は 0
b = (1 + WindDryingScale × WindSpeed) × DryFactor / DryTimeConstantSeconds + shakeRate
dW/dt = a × (1 − W) − b × W
Weq = a / (a + b)
W(t + dt) = Weq + (W(t) − Weq) × exp(−(a + b) × dt)
```

`a` と `b` が一定の区間ごとに、区間の長さ `dt`（秒）を最後の式に入れて厳密解を求める。`a + b = 0` なら `W` は変わらない。無風で `DryFactor = 1`、身震いなし、係数が既定値のとき、雨量 `RainRate` と式の `RainExposure` がともに 1 なら平衡値 `Weq` は 12/13 になる。雨量、`SetRainExposure` で渡した値、真上の判定結果のいずれかが 0 なら、`Weq` は 0 になる。

### 身震いの始め方と止まり方

- `Shake(秒)` はいつ呼んでも、呼び出し後に最初に濡れ度を更新する区間の終わりから身震いの時間を数える。開始は最大 1 フレーム遅れるが、指定した秒数をすべて使える。部品が止まっている間に呼んだ場合は、再開後の最初の更新の終わりから数える。引数を省くと 1.5 秒続く。有限の正の秒数だけを受け付ける。
- `Shake(秒, 開始までの秒)` で正の待ち時間を指定すると、開始を予約する。待ち時間は、呼び出し後に最初に濡れ度を更新する区間の始めから、この部品の時間で数える。区間の終わりに待ち時間が尽きた場合も、その時点で始める。待ち時間が 0 なら `Shake(秒)` と同じ扱いで、負の値、無限大、NaN なら呼び出しを無視する。
- 同じ Entity の `AnimatorComponent` が再生するクリップに、始まりと終わりを持つ窓イベント `Shake` を付ける。例えばクリップの 0.2 秒から 0.8 秒までなら、メタデータの `events` に `{"name":"Shake","t":0.2,"end":0.8}` を加える。`end` のない点イベントは無視する。書式は [AnimationRuntime の「クリップメタデータと配送」](AnimationRuntime.md#クリップメタデータと配送)を参照。

予約は 1 つだけで、正の待ち時間を指定し直すと前の予約を置き換える。待っている間も進行中の身震いや窓の開閉は続く。予約の有無にかかわらず、開始時に身震いの時間が残っていれば、残り時間と指定時間の長い方を使う。

`Shake` の窓が 1 つでも開いている間は身震いが続く。窓がすべて閉じていても、`Shake(秒)` の時間が残っていれば身震いする。窓が複数重なっても、窓と `Shake(秒)` が重なっても、水を振り落とす速さは変わらない。アニメーションの中断も窓の終了として扱う。

`Shake(秒)` の残り時間は、身震いが始まると窓が開いている間も減る。例えば窓が開いている間に `Shake(1.5)` を呼ぶと、次の濡れ度の更新の終わりから 1.5 秒を数える。その途中で窓が閉じても、1.5 秒が経つまで身震いが続く。

`GetShakeRemainingSeconds()` は窓が 1 つでも開いていれば正の無限大を返す。すべて閉じていれば、進行中の身震いの残り時間と、次の濡れ度の更新の終わりから始める身震いの指定時間のうち、長い方を秒で返す。待ち時間のある予約は含めない。

アニメーションの更新の始めを 0、終わりを 1 として、窓が開閉した時刻を割合で記録する。この割合に World で進んだ秒数を掛ける。時間倍率が違っても、窓が開いている時間の割合は変わらない。アニメーションの更新前に届いた中断は区間の始めに反映する。

`PostPhysics` では窓の開始と終了を受け取った順に反映する。各イベントの時刻を直前のイベントの時刻から今回の更新の終わりまでに収める。その時刻まで濡れ度を進めてから窓を開閉する。最後に残りの時間を進める。窓だけで身震いする場合は、同じフレームで窓が開いて閉じても、その間だけ水を振り落とす。窓が閉じている間に `Shake(秒)` の残り時間が尽きる場合は、その前後で区間を分ける。前の Tick までに届いた未処理のイベントは、次の窓イベントを受け取るときか更新の始めに、時間を進めずに反映する。

`SetWetnessFrozen(true)` で固定するのは `W` だけである。固定中も窓の開閉、身震いの残り時間と予約の待ち時間は更新し、毎 Tick 今の濡れ度をスキンに渡す。既定は `false` で、固定を解除するとその時点の濡れ度から更新を再開する。

| 操作 | 濡れ度 | 身震い | 雨の当たり方（設定値と真上の判定結果の両方） | スキンの濡れ度 |
|---|---|---|---|---|
| コンポーネントの無効化、持ち主の停止 | 保つ | 止める | 保つ | 未指定（−1） |
| 持ち主からの取り外し | 保つ | 止める | 1 に戻す | 未指定（−1） |
| `EndPlay` | 保つ | 止める | 1 に戻す | 未指定（−1） |

表のどの操作でも身震いの予約は消え、雨量の手動指定と濡れ度の固定設定は保たれる。再開時は停止中の時間を加えない。

### 雨量と雨の当たり方の渡し方

濡れ度を固定していないときは、毎 Tick の `PostPhysics` で `FurCoatComponent` が雨量を決める。`SetRainRate` で指定した雨量を環境の雨量より優先し、`SetRainRate(0)` も手動の指定として扱う。手動の指定がない場合は、環境が有効なら `GetState().RainIntensity` をそのまま使い、`GEngine` がないか環境が無効なら 0 を使う。

`ClearRainRateOverride()` で手動の指定を解除すると、環境の雨量に戻る。`GetRainRate()` は呼び出した時点で使う雨量を返す。

`World::Tick` の後の `PostTick` で環境が更新され、その後の `World::LateTick` で `PostPhysics` が実行される。そのため、毛の濡れ度の計算には同じフレームで更新された雨量を使う。

真上の屋根や樹冠は `FurCoatComponent` が自動で判定する。使う側が判定結果を `SetRainExposure` に渡す必要はない。

### 真上の屋根と樹冠

濡れ度の固定中も、`FurCoatComponent` は毎 Tick の `PostPhysics` で持ち主の Entity の原点だけを調べる。`RenderWorld::CollectRainOccluders` は原点のワールド座標 (x, z) に掛かる次の遮蔽物だけを GameThread のデータから集める。RenderThread のデータは読まない。

- 手置きの遮蔽物は `RegisterSkyOccluder` で登録した物のうち、雨を遮る印（`bBlocksRain`）がある物だけを集める。`SkyOccluderComponent` もこの関数で登録する。
- 散布の遮蔽物は `ScatterSystem` がチャンクごとに公開する物のうち、読み込み時の設定で影を落とす MegaGeometry の種だけを集める。`ScatterSpeciesBinding::bCastShadow` が有効で、資産に `ScatterSpeciesFlagNoCastShadow` の印がないことが条件になる。Foliage の種、影を落とさない種、休眠中のチャンク、`ScatterSystem::SetInstanceHidden` で隠した個体は除く。

散布の遮蔽物は `SetChunkDormant`、`PinChunk`、`UnpinChunk`、`SetDistanceResidency` で変わる。`ApplicationProcessor` はストリーミングの更新直後に、`PostTick` が終わるまでの変更をまとめて 1 回公開する。同じフレームの `PostPhysics` ではこの配列を使って雨の当たり方を判定する。`PostTick` が終わった後の固定ステップや `LateTick` での変更は次のフレームの判定に反映する。常駐中の遮蔽物を `SetInstanceHidden` で隠すと、その個体を除いた配列をその場で公開する。

`ScatterSystem::GetMegaComponent` で得た部品の表示や影を直接変えても（`SetVisible`、`SetRangeVisible`、`SetCastShadow`）、集める遮蔽物は変わらない。メッシュの材質が地形かどうかも調べない。

`ComputeOverheadRainExposure` は真上で最も高い天面と原点の高さを比べる。天面が原点より 0.15 m（`OverheadRainSurfaceBiasMeters`）を超えて高いときだけ 0 を返す。遮蔽物がない場合も含め、それ以外は 1 を返す。

地面の濡れに使う雨の遮蔽マップ（`OverheadHeightMapPass`）は、手置きの遮蔽物に加えて描画メッシュの箱や境界球からも屋根を作る。散布の遮蔽物の配列は読まない。毛の判定とは使う遮蔽物もその形も異なる。例えば、遮蔽物を登録していない建物の下では、地面が濡れなくても毛は濡れることがある。建物に `SkyOccluderComponent` を付けると、毛の判定にもその遮蔽物を使う。

### 雨宿りの体積

雨宿りの範囲を決める Entity に `ColliderComponent` を付けて形を設定し、`Game::Gameplay::RainShelterVolume` を追加する。この部品がコライダーをトリガーにする。毛のある側は `ColliderComponent` と `FurCoatComponent` を同じ Entity に付ける。別々の Entity に付けた場合は対象外になる。1 つの Entity に付ける `FurCoatComponent` は 1 つだけとし、複数付けた場合の動作は定めていない。

`RainShelterVolume` は、毛のある側のコライダーが有効な体積と一つでも重なっている間は `SetRainExposure` に 0 を渡し、すべての体積から外れると 1 を渡す。使う側が同じ関数で設定した値は上書きされる。`FurCoatComponent` は真上の判定結果を別に保ち、体積の値と比べて小さい方を濡れ度の計算に使う。

体積の Entity を停止すると、ほかの有効な体積と重なっていない相手には `SetRainExposure` で 1 を渡す。再開後も重なっていれば、次の更新から再び 0 を渡す。

### 濡れた毛から飛ぶ水滴

`FurCoatComponent` は `PostPhysics` の最後に、濡れた表面の点がしきい値より速く動くと水滴を出す。身震いの間は静止した点からも飛ぶ。更新後の濡れ度 `W` が 0 なら点の位置を計算せず、水滴も出さない。

1 点から 1 フレームに出る水滴の個数の期待値を、上限を適用する前の値で示す。`v` は点の速さ（m/s）、`dt` はフレームの秒数、`t` はそのうち身震いしていた秒数である。濡れ度を固定していても `t` は数え、窓と `Shake()` が重なった時間は一度だけ数える。

```text
r = DropletGain × (v − DropletSpeedThreshold)^DropletSpeedExponent   (v > DropletSpeedThreshold)
r = 0                                                             (v ≤ DropletSpeedThreshold)
期待値 = W × (r × dt + DropletShakeRate × t)
```

この期待値を使ってポアソン分布から個数を決める。フレームの放出枠か生存数の空きを超えた分は捨てる。乱数の種は部品の ID と World の Tick 番号から作る。点の速度に、表面の法線を軸とする円錐の内側へ向かう速度を足して初速とする。

#### 点の選び方と速度

標本の 3 頂点の番号が同じ順に並ぶ三角形を LOD0 の索引から探し、その三角形の材質スロットを使う。サブメッシュがなければ全体を 0 番のスロットとして扱う。

毛の材質なら頂点の UV を重心座標で補間し、領域マップから濡れやすさ `s` を求める。三角形や材質が見つからない場合と、毛以外の材質では `s = 0` とする。同じ並びの三角形が複数のスロットにあれば、最も小さい `s` を使う。

材質の読み込み時に領域マップを 1 回だけ読み、同じ画素の R 成分から描画用のテクスチャ（R8、1 ミップ）と CPU の写しを作る。再読み込みに成功すると両方を更新する。テクスチャは材質ごとに持ち、描画中のフレームが使い終わってから手放す。画像の読み取りや復号に失敗すると、材質の読み込みも失敗する。同じパスのテクスチャがキャッシュにあっても使わない。再読み込みに失敗した場合は前のテクスチャと写しを使い続ける。

画像は読めても、ブロック圧縮など CPU で扱えない形式なら描画用のテクスチャだけを読み込む。キャッシュにあればそれを使う。読み込めたら警告を出す。その材質は描画するが、水滴は出さない。

- 選ぶ点の数は `DropletPointCount` と `s > 0` の有効な標本の数のうち、小さい方とする。
- `s` の累積和をその数で等分し、各区間の中央に当たる点を選ぶ。同じ点を複数回選ぶこともある。

`s` は点を選ぶときだけに使い、水滴の個数の期待値には掛けない。選ぶ点の数が同じなら、水滴の総数は `s` の大きさや濡れる面積の割合に応じて減ることはない。体の一部だけが濡れやすい場合はそこに水滴が集中する。多すぎるときは `DropletGain` と `DropletShakeRate` を下げる。

描画用メッシュの ID か世代、各スロットの材質の ID か版、点数の上限が変わると点を選び直す。毎フレーム、骨の姿勢と持ち主のワールド変換から各点の位置と法線を求める。点の速度はワールド空間での今回と前フレームの位置の差を `dt` で割った値である。点を選び直したとき、Tick 番号が途切れたとき、持ち主の移動が `TeleportDistance` を超えたときは速度を 0 とし、その位置から測り直す。

#### 放出数の上限と効果の設定

部品ごとに、`DropletMaxLive` と効果で使える GPU エミッタの容量の合計のうち、小さい方を生存数の上限とする。容量には `Capacity` を使い、0 なら `MaxParticles` を使う。既定の効果では合計 1024 個まで生きられる。`DropletMaxLive` が 0 なら効果を作らず、水滴も出さない。

効果を作るときに、各エミッタの容量に比例して上限の個数を割り振る。端数は次のエミッタに繰り越し、割り当てが 0 のエミッタからは放出しない。GPU は割り当てた枠を順に使い、末尾まで来たら先頭に戻って古い粒を上書きする。描画を休んだときや GPU の時計が粒子の時計より遅れたときも、GPU で生きている水滴の数は上限を超えない。

各フレームでは、放出数を `DropletMaxPerFrame` と生存数の空きの両方に収める。部品は GPU への放出要求が受け付けられた時点で、エミッタごとにその個数を生存数に加える。次に部品を更新したときの粒子の時計（`GetInstanceTime`）を誕生時刻とみなし、`Lifetime` と `LifetimeMax` の長い方が経過するまで数える。衝突で早く消えた分もその間は数に含む。

次の設定はシーンに保存する。既定値はすべて仮の値である。基準放出率は `W = 1` のときの値を示す。

| 名前 | 既定値 | 単位 | 意味 |
|---|---|---|---|
| `bDropletsEnabled` | `true` | — | 水滴を出すかどうか |
| `DropletEffectPath` | `Assets/Vfx/CoatDroplet.vfx.json` | — | 効果ファイルのパス。相対パスは資産のルートから解決する |
| `DropletPointCount` | 256 | 点 | 選ぶ点の上限 |
| `DropletMaxPerFrame` | 64 | 個 | 1 フレームに出す上限 |
| `DropletMaxLive` | 1024 | 個 | 同時に生きている水滴の上限 |
| `DropletGain` | 0.03 | 個/秒/点 | しきい値を 1 m/s 超えたときの基準放出率 |
| `DropletSpeedThreshold` | 1.5 | m/s | 動きで水滴が飛び始める速さ |
| `DropletSpeedExponent` | 2 | 無次元 | しきい値を超えた分を何乗するか |
| `DropletShakeRate` | 4 | 個/秒/点 | 身震い中の基準放出率 |
| `DropletNormalSpeedMin` | 1 | m/s | 法線方向に加える速さの下限 |
| `DropletNormalSpeedMax` | 3 | m/s | 法線方向に加える速さの上限 |
| `DropletConeAngleDegrees` | 25 | 度 | 法線を軸とする円錐の半角 |
| `DropletSizeMin` | 0.004 | m | 水滴の大きさの下限 |
| `DropletSizeMax` | 0.012 | m | 水滴の大きさの上限 |

濡れた毛に放出できる点が見つかったときに初めて効果ファイルを読む。既定の効果には大きさが 4、8、12 mm の GPU エミッタがある。空きのあるエミッタごとに、要求した大きさと `InitSize` の幅の比を求める。その比の対数の絶対値が最も小さいエミッタを選ぶ。空きに収まらない分は次に近いエミッタに回す。寿命は `InitLifetime`、重力は `Acceleration`、画面の深度を使った衝突は `CollisionDepth` で変えられる。

部品や持ち主を止めるか `bDropletsEnabled` を `false` にすると、新たな放出を止めて位置の記録を捨てる。飛んでいる粒は寿命まで動き続ける。`EndPlay`、World や持ち主からの取り外し、部品の破棄で効果を破棄する。`DropletEffectPath` または `DropletMaxLive` を変えると古い効果を破棄するため、飛んでいる粒は消える。次に放出できるときに効果を作り直す。読み込みや作成に失敗した場合や使えるエミッタがない場合は、一度だけ警告し、パスの変更か次の `BeginPlay` まで再試行しない。

### 画素ごとの濡れ

画素の濡れは `w = W × s`。`s` は Region マップの ID から領域の表を引いた `WetSusceptibility` を 0〜1 に収めた値である。殻 0 の皮膚も含む Fur の画素だけに適用し、GBuffer の `P0` に画素の `w` を UNORM8 で書く。

`lum = 0.2126 R + 0.7152 G + 0.0722 B` とすると、色と粗さの式は次のとおり。アルベドの式は明るさの補正と下毛色の混合の後に適用し、粗さには領域の表の一つ目のローブの指数 `PrimaryExponent`（`lobes.z`）を 1〜2048 に収めた `e` から `roughness = (2/(e + 2))^(1/4)` で求めた値を使う。式は `Common/SurfaceWetness.glsl` に材質に依らない形で置き、地面・草・岩の濡れにも使える。

```text
albedo' = mix(albedo, vec3(lum), kDesat × w) × mix(1, kDark, w)
roughness' = mix(roughness, kWetRough, w)
```

長さは `L' = L × mix(1, kShort, w)`、毛の半径は `r' = r × (1 + kThick × w)` とする。近い画素では毛先ほど束を寄せる。毛の中心を、一束の UV 幅 `ClumpSize` に相当する粗い格子（幅は少なくとも 1 セル）の塊の中心へ `kClump × w × G × h` の割合で寄せ、毛のセルの内側に収める。`G` は DensityClump マップの G で、マップがなければ 1、`h` は殻の高さの割合である。垂れは頂点で毛の力に `(0, −1, 0) × kSag × W` を足す。照明では GBuffer の `Albedo.a` から復号した `g = kGloss × w` を使い、Kajiya-Kay の 2 つのローブの指数と強さに `1 + g` を掛ける。

| 係数 | `FurParams` の欄との対応 |
|---|---|
| `kDark` | `1 − WetDarken` |
| `kDesat` | `WetDesaturate` |
| `kWetRough` | 粗さ × `(1 − WetRoughness)` |
| `kShort` | `1 − WetLengthCollapse` |
| `kThick` | `WetThicken` |
| `kClump` | `WetClump` |
| `kSag` | `WetSag` |
| `kGloss` | `WetGloss`（画素の `g = kGloss × w` を `Albedo.a` で照明へ渡す） |

`FurParams` の濡れの欄の既定値はすべて 0 で、各材質の応答を加えない。

`PackFurMaterialGpuParams` は濡れの各応答に `W` を掛けて `wetGeometry`・`wetShading` に詰める。各補間の項は `w` について一次なので、FS は掛け済みの係数と `s` を使って上の `w = W × s` の式を求める。垂れだけは頂点で `s` を読まず、`W` のまま使う。

材質の濡れの応答がすべて 0、または `W = 0` のとき、FS の色・粗さ・毛の切り抜きは濡れを入れる前とビット単位で同じになるよう、差の形で計算し `×1`・`+0` にする。照明は Fur の `P0` を読まず `Albedo.a` の `g` を使う。`WetGloss = 0` または `W = 0` なら `g = 0`・`A = 1.0` となり、照明の掛け算は `×1` で濡れを入れる前と同じになる。応答が 0 でも `W > 0` なら `P0` は `w` になるが、照明の結果には影響しない。

毛の FS は `wetShading.w = WetGloss × W` に領域の `s` を掛けて `g = kGloss × w` とし、Fur の画素の `Albedo.a` に `A = 1 − g × 252/255` を書く。照明は Fur の画素だけ `g = (1 − A) × 255/252` を復号する。`g` の分解能は `1/252`、`A` の下限は `3/255` で空の判定（`A < 0.01`）と重ならない。`g = 0` では `A = 1.0`・復号値 0・倍率 1 がいずれもちょうどになる。汎用の GBuffer・MegaGeometry の書き手は Fur の ID で `A ≥ 0.01` なら 1.0 にそろえ、テクスチャの alpha によるつやを防ぐ。空の印は保つ。

基準のアルベドは乾いたきれいな色を前提とする。AI 生成のアルベドに光や濡れが焼き込まれていると暗化が二重に掛かる。SSR は Fur を飛ばすため、濡れ毛のつやは直接光と IBL で出す。GBuffer の Albedo は 8 bit の線形なので、暗化した暗い毛色では階調が不足する可能性がある（`G6-GR35-WET-CHECK` の撮影で見る）。

合成のファントムの材質に持たせる値の出発点は次のとおりで、エンジンの既定には入れない。腹と顔の色 `#D8DAD4` は線形 RGB で約 `(0.687, 0.701, 0.659)`、線形の輝度で約 0.70。`w = 1` で約 0.43 になる `kDark ≒ 0.62` は、提案「色と明度のルール」（未定）の出発点である。

| 欄 | 値 | 意味 |
|---|---:|---|
| `WetDarken` | 0.38 | `kDark = 0.62` |
| `WetDesaturate` | 0.3 | 仮 |
| `WetRoughness` | 0.3 | 乾いた粗さ 0.5 → 濡れて 0.35 |
| `WetGloss` | 1.0 | 2 つのローブの指数と強さの倍率 `1 + w` |
| `WetLengthCollapse` | 0.3 | `kShort = 0.7` |
| `WetThicken` | 0.5 | 仮 |
| `WetClump` | 0.6 | 仮 |
| `WetSag` | 0.3 | 仮 |

ファントムの材質 `Assets/Materials/Fur/phantom.furmat.json` には、これらの値を入れてある。

## 照明

毛の向き `T` は、GBuffer の `P1` の流れの角と書き込み法線 `N` から `FurDecodeFlowTangent` で復元する。Duff らの基底は `z = 0` で符号が反転する継ぎ目を持つが、書き込みと読み出しで同じ法線を使うので一致する。以下、`V` は点からカメラ、`L` は点から光源への正規化した向き、`H = normalize(V + L)` はハーフベクトルである。

直接光の拡散は、`clamp((N·L + w) / (1 + w), 0, 1) × AO` を拡散 BRDF・光・影に掛ける。ここで `w = FurWrap`、AO は SSAO を重ねる前の GBuffer の材質 AO である。毛の AO は殻の自己遮蔽なので直接光にも掛ける。ほかの材質の直接光には AO を掛けない。

鏡面は Kajiya-Kay の 2 ローブで、`Ti = normalize(T + N × shift_i)`、`sinTH_i = sqrt(max(1 - (Ti·H)², 0))` とする。各ローブは `smoothstep(-1, 0, Ti·H) × sinTH_i^e_i × (e_i + 2) / (2π)`。1 つめは色なし、2 つめには毛色を掛け、それぞれの強さで加算してから光・`max(N·L, 0)`・影を掛ける。指数には下限を適用する前の GBuffer の粗さ `r` を使い、`α = r²`、`e1 = clamp(2 / max(α², 1e-6) - 2, 1, 2048)`、`e2 = max(e1 × FurSecondaryExponentScale, 1)` とする。`FurApplyWetLobes` は GBuffer の `Albedo.a` から復号した `g` を使い、2 つのローブの指数と強さに `1 + g` を掛ける。

毛の FS は、殻 0 の皮膚面を含め `FurStrandRoughnessFromExponent(PrimaryExponent)` で求めた粗さに濡れの補正を掛けて GBuffer に書く。照明は `FurStrandExponentFromRoughness` で `e1` に戻す。乾いた画素の `e1` は、1〜2048 に収めた領域の `PrimaryExponent` に GBuffer の粗さの量子化の範囲で一致する。濡れによって粗さが下がると、上限に達するまで `e1` が大きくなる。GBuffer の粗さの枠は一つのため、二つ目の指数は `e1 × FurSecondaryExponentScale` を下限 1 に収めた値を使う。

逆光の透過は `pow(saturate(V·−L), p) × (1 - AO) × 毛色 × 光 × 強さ × 影` を拡散へ足す。AO は直接光と同じ材質 AO、`p = FurTransmissionPower` である。

環境光（IBL・DDGI・RTGI）は既存の式を使い、面の補正で粗さを少なくとも `FurMinSpecularRoughness` まで上げる。SSAO は殻の深度の段差で荒れるため、Fur の画素では材質 AO に `mix(1, SSAO, FurSsaoWeight)` を掛ける。SSR は Fur の画素を飛ばす。

照明定数の C++ の欄は `ShadingModelLightingConstants`、既定値はすべて仮で、`LightingPass::SetShadingModelLightingConstants` で差し替える。UBO の配置と転送時の値の補正は [GPU の割り当て表](GpuLayoutRegistry.md) を参照する。

| C++ の欄 | 既定値 | UBO の置き場 | 意味 |
|---|---:|---|---|
| `FurWrap` | 0.5 | `shadingModelParams[0].x` | 拡散のラップ量 |
| `FurMinSpecularRoughness` | 0.6 | `shadingModelParams[0].y` | 面の鏡面粗さの下限 |
| `EyeSpecularBoostPerP0` | 3.0 | `shadingModelParams[0].z` | Eye の P0 あたりの鏡面増分 |
| `FurPrimaryShift` | 0.1 | `shadingModelParams[1].x` | 1 つめのローブのずらし |
| `FurSecondaryShift` | -0.1 | `shadingModelParams[1].y` | 2 つめのローブのずらし |
| `FurPrimarySpecularStrength` | 0.05 | `shadingModelParams[1].z` | 1 つめのローブの強さ |
| `FurSecondarySpecularStrength` | 0.05 | `shadingModelParams[1].w` | 2 つめのローブの強さ |
| `FurSecondaryExponentScale` | 0.5 | `furShadingParams.x` | 2 つめの指数の倍率 |
| `FurTransmissionPower` | 8.0 | `furShadingParams.y` | 逆光の透過の指数 |
| `FurTransmissionStrength` | 1.0 | `furShadingParams.z` | 逆光の透過の強さ |
| `FurSsaoWeight` | 0.3 | `furShadingParams.w` | Fur の画素に SSAO を掛ける割合 |

`shadingModelParams[0].w` は予約（0）である。

## 既知の限界

- 表面の標本の表がないメッシュからは水滴が飛ばない。
- ゲームスレッドが材質の読み込み中に領域マップを読むため、大きな画像では読み込みに時間がかかる。
- 水滴の衝突判定には画面の深度だけを使うため、画面の外やほかの物に隠れた面を通り抜ける。
- 持ち主が固定ステップで動き、画面の更新間隔が固定ステップと異なると、点の速度がフレームごとに 0 と大きな値に分かれることがある。同じ移動量でも画面の更新が速いほど、動いたフレームの速度が大きくなり、水滴が増える。
- 骨が少ない骨格では、独立して動く骨がない部分の局所的な揺れからは水滴が飛ばない。
- `FurCoatComponent` は `BeginPlay` で `AnimatorComponent` を購読する。毎フレーム、Animator が更新を終えてからイベントを配るまでの間にも購読先を更新する。部品を付ける順にかかわらず、最初の更新で始まる窓を受け取れる。購読前にすでに始まっていた窓は受け取れない。
- 窓の途中で部品か Animator を止めると、再開してもその窓の残りでは身震いしない。`Shake(秒)` による身震いは Animator を止めても付け替えても続く。
- 可視バッファの解決後に重ねる物は、その可視判定に使う HZB の遮蔽物にならない。影も殻を含まない。
- 殻には環境の濡れ（`Common/WetSurface.glsl`）を直接適用しない。毛の濡れ度 `W` と材質の設定で見た目が決まる。
- スキンの濡れ度やディゾルブの閾値が急に変わっても、構成の番号は変わらない。間接光（RTGI）は過去のフレームを蓄積するため、変化に追いつくまでに時間がかかることがある。
- 速度を求めるときは、前フレームの位置にも現在の殻の変位を流用する。この変位には風、CPU が渡す毛の力、濡れによる垂れが含まれる。
- TAA のないビューでは切り抜きを Test（閾値 0.5）にするため、被覆率が 0.5 未満の細い毛や遠い毛は消える。Hash の時間的な平均は TAA を前提とする。
- 密度マップの R でセル自体の大きさが変わり、値が場所によって変化するとセルが歪む。DensityClump の G と束の幅は濡れの束でだけ使い、乾いた束の強さ `ClumpStrength` は使わない。Flow の長さも整い度としては使わない。
- 頂点の押し出しは全体の `L` に基づく。Length と領域の長さ倍率は断片の残存判定に使い、領域の倍率が 1 を超えても最外殻を `L` より外へ押し出さない。濡れによる長さの縮みも断片の破棄で行い、頂点の押し出しは縮めない。
- アルベドを含むテクスチャは通常の `texture` で読み、sparse の常駐確認・粗いミップへの退避・VT フィードバックを行わない。アルベドが VT の場合、未常駐領域の表示を保証できない。
- アルベドの alpha や材質の `BaseColor`・被覆率、法線・粗さ・発光の各テクスチャは殻シェーダーでは使わない。殻 0 を含め出力の `Albedo.a` には濡れのつや `g` を符号化する。
- 毛の FS（`skinned_fur_gbuffer.frag`）は領域ごとの `PrimaryExponent` を粗さに反映する。GBuffer には二つ目の指数 `SecondaryExponent`（`lobes.w`）とローブのずれ（`lobes.xy`）の枠がない。照明は二つ目の指数を `e1` と `FurSecondaryExponentScale` から求め、ずれには `FurPrimaryShift`・`FurSecondaryShift` を使う。材質の粗さ `furShellParams.w` は毛の FS の参照対象から外れた。
- 束の寄せは毛が自分のセルの中でしか判定されないため、中心をセルの内側に収める。束感は主に塊の境目の分け目として出る。遠い画素の被覆の期待値の分岐には束の寄せがない。
- 垂れには領域の濡れやすさを掛けない。
- 逆光の透過は `1 - AO` を掛けるため、AO が 1 に近い毛先ほど弱くなる。
- パストレーサーと RT にはスキンが入らないため、毛も対象外である（GR104）。

## 人が見るときの見どころ

`--fur-debug` を付けると Rendering3DTest に毛を生やした円筒が 1 つ現れる。`--scene` を省くとランチャーを飛ばしてこのシーンが開く。

```powershell
Game.exe --fur-debug --scene-view=fur-near
Game.exe --fur-debug --scene-view=fur-far --fur-shell-count=32
```

`fur-near`（1 m）、`fur-mid`（3 m）、`fur-far`（10 m）で輪郭と毛の密度を見比べる。カメラを近づけたり遠ざけたりして、殻の枚数が変わるときにちらつかないかを見る。`--fur-shell-count=32` を付けると、どの距離でも 32 枚に固定できる。指定できる範囲は 1〜64 枚で、材質の JSON には保存されない。

円筒は 1 秒周期で左右に振れる。動きに遅れて毛がなびくか、左右の端で一瞬止まったときに重力で毛が下に垂れるかを見る。風で毛先がそよぐ様子も確認する。

次のコマンドで `overview` と上の 3 視点を撮影できる。`-GameArgs` には先頭の `--` を除いた引数を渡す。

```powershell
Scripts/CaptureScene.ps1 -Scene rendering3dtest -GameArgs fur-debug
```

毛の流れ、根元から毛先の色と遮蔽、画面端での消え方を見る。TAA のあるビューとないビューでは、細い毛や遠い毛の残り方も見比べる。逆光で縁が明るくなるか、流れに沿って 2 本のハイライトの帯が出て 2 本目に毛色が付くか、SSAO の on/off で毛の暗さの荒れが少ないか、SSR を on にしても毛の画素に SSR の反射が乗らないかを見る。

### 円筒の毛の濡れ方と乾き方

`--fur-wetness` で円筒の毛の濡れ度を 0〜1 の範囲で固定できる。同じ視点で見比べるには、次のように起動する。

```powershell
Game.exe --fur-debug --scene-view=fur-near --fur-wetness=0
Game.exe --fur-debug --scene-view=fur-near --fur-wetness=0.5
Game.exe --fur-debug --scene-view=fur-near --fur-wetness=1
```

濡れ度を上げたとき、毛が暗く灰に寄り、毛先が束になって短く太く垂れ、ハイライトの帯が細く強くなるかを見る。`W = 0` で乾いた毛の見た目に戻るかも確認する。

身震いで毛の濡れ度が下がる様子を見るには、次のように起動する。

```powershell
Game.exe --fur-debug --scene-view=fur-near --fur-wetness=1 --coat-shake-at=2
```

`--coat-shake-at=<秒>` と `COAT_WETNESS` のログは開発ビルド（Debug と RelWithDebInfo）だけで使える。身震いの指定時刻とログの `time` は、World の経過秒数を足して求める。通常は場面に入った時点を、決定的な撮影では基準フレームの終わりを 0 秒とする。どちらも World の時間倍率に従い、ポーズ中は時刻が進まない。

指定した時刻に円筒が 1 回だけ身震いする。この場合、`--fur-wetness` は最初の濡れ度だけを決め、濡れ度を固定しない。通常の起動で `--coat-shake-at=0` を指定すると、待ち時間のない `Shake()` を呼ぶので、最初に濡れ度を更新するフレームの終わりから身震いが始まる。上の例ではログの `time` が 2 秒になる時点で身震いが始まる。毛が急に明るくなって束がほどけ、その後はゆっくり乾くかを見る。

円筒には表面の標本がないため、水滴は出ず、開発ビルドのログに `COAT_DROPLETS_NO_SAMPLES` が出る。水滴を見るには、表面の標本を `SURF` 節に焼いたスキンのメッシュと、毛の材質、`FurCoatComponent` が必要になる。

ログには `COAT_WETNESS time=<秒> wetness=<0〜1> shake_remaining=<秒>` が出る。身震い中は 0.1 秒ごと、それ以外は 1 秒ごとに記録する。決定的な撮影では、基準フレームの次の Tick の始めに `time=0.000` を 1 回記録する。基準を取り直した場合も、新しい基準フレームの次の Tick から記録する。身震いを予約すると読み込み中も毛が乾くため、0 秒時点の濡れ度は読み込みの長さで変わる。

「ファー材質の編集」の「濡れ度（試験用）」スライダーは、選んだスキンに有効な `FurCoatComponent` が濡れ度を渡しているときはその部品の濡れ度を、それ以外のときは選んだスキンの `P0` を変更する。ポーズ中でも変更は毛の見た目に反映される。

時間による変化を見るには、`Game.exe --fur-debug --scene-view=fur-near --imgui` で起動し、「ファー材質の編集」の「円筒の毛」を見る。`--fur-wetness` も指定した場合は「濡れ度を固定する」のチェックを外す。

画面の「雨の当たり方」には雨宿りの体積が設定した値（`GetRainExposure()`）だけが表示され、真上の判定結果は表示されない。

1. 乾いた状態で「雨量」を 1 に上げると、「濡れ度」が上がる。
2. 雨量を変えずに「雨宿りの体積を円筒に重ねる」にチェックを入れる。箱は画面に出ないが、「雨の当たり方」が 0 になり、濡れ度の上昇が止まって毛がゆっくり乾き始める。
3. チェックを外すと「雨の当たり方」が 1 に戻り、濡れ度が再び上がる。
