# 対応ハードウェアの要件

## 目的

この文書は、NorvesLib のゲームが動く GPU の段（対応の段）と、そのために要る Vulkan の版・拡張・機能、GPU の選び方を決める。
数の欄（VRAM・想定の解像度・FPS）はまだ空にしてある。GR109 の計測と、GR88（BC 圧縮）・GR105（VRAM の予算）の後に埋める。

書いてある振る舞いは `Library/Core/Private/RHI/Vulkan/VulkanDevice.cpp` と `Library/Core/Private/RHI/DeviceSelectionPolicy.cpp` のコードを正とする。食い違ったらコードに合わせてこの文書を直す。

## 対応の段

| 段 | どんな GPU か | 扱い | RT の機能 |
|---|---|---|---|
| A | RT に対応した離散 GPU（開発機の RTX 4080 16 GB 相当） | 主な対象 | あり（加速構造・レイクエリ・RT パイプライン） |
| B | RT に対応しない離散 GPU | 確かめる対象 | なし。RT の無い経路で描く |
| C | 統合 GPU・APU | 起動は許すが保証しない | 機体による |

- C を保証しないのは、開発機（Core i9-13900KF）に内蔵の GPU が無く、この段を確かめられないため。
- 型番は、確かめた機体だけを下の「段ごとの確かめの状態」に書く。

## 必須の Vulkan の版・拡張・機能

### GPU の選定で見る必須の条件

GPU の選定（`RHI::Detail::SelectPhysicalDevice`）は、次を全部満たす GPU だけを候補にする。

- 物理デバイスの API の版が Vulkan 1.2 以上（インスタンスも `VK_API_VERSION_1_2` で作る）
- グラフィックスのキューを持つキュー族と、`eCompute` を持つキュー族の両方。Vulkan ではグラフィックスに対応する実装が両方を兼ねるキュー族を必ず持つため、通常は同じキュー族を使う。`eCompute` を持つキュー族がなければ `no_required_queues` で候補から外す。
- デバイスの拡張 `VK_KHR_swapchain`
- 機能 `samplerAnisotropy`

インスタンスの拡張は `VK_KHR_surface` と `VK_KHR_win32_surface`（Windows）。検証レイヤーを使うときだけ `VK_EXT_debug_utils` も足す。

### 論理デバイスで無条件に有効にする機能

論理デバイスを作るとき（`VulkanDevice::CreateLogicalDevice`）に、物理デバイスの対応を見ずに有効にする機能は `samplerAnisotropy` だけ。上の必須の条件で対応を確かめている。

### 対応しているときだけ有効にする機能

次は物理デバイスが対応しているときだけ有効にする（無くても論理デバイスは作れる）。

- `fillModeNonSolid` は対応している GPU で有効にする。無い場合は、ログに `GPU_FEATURE_FALLBACK feature=fillModeNonSolid` を 1 回出す。`VulkanDevice::CreateGraphicsPipeline` は線（`PolygonMode::Line`）と点（`PolygonMode::Point`）のパイプラインを塗り（`PolygonMode::Fill`）で作る。この GPU ではワイヤーフレームのデバッグ表示も塗りになる。
- `VkPhysicalDeviceFeatures`: `drawIndirectFirstInstance`・`multiDrawIndirect`・`shaderInt64`・`textureCompressionBC`・`fragmentStoresAndAtomics`・`geometryShader`・`shaderStorageImageExtendedFormats`・`imageCubeArray`
- sparse（部分常駐）テクスチャ: `sparseBinding`・`sparseResidencyImage2D`・`sparseResidencyAliased`・`shaderResourceResidency`・`shaderResourceMinLod`。sparse の結び付けに使えるキューの族があり、`sparseBinding` と `timelineSemaphore` に対応するときだけ、`timelineSemaphore` と一緒に有効にする
- `VkPhysicalDeviceVulkan12Features`: `drawIndirectCount`・`bufferDeviceAddress`・`shaderSampledImageArrayNonUniformIndexing`。`shaderBufferInt64Atomics`・`shaderSharedInt64Atomics` は `shaderInt64` を有効にできたときだけ

`fillModeNonSolid` 以外の機能が無いときにどの描画が使えなくなるかは、機能ごとにはまだ確かめていない。

## 任意の拡張と、無いときの振る舞い

| 拡張 | 使い道 | 無いとき |
|---|---|---|
| `VK_KHR_acceleration_structure`・`VK_KHR_deferred_host_operations` | 加速構造 | `DeviceCapabilities::RayTracing.bAccelerationStructure` が偽になる |
| `VK_KHR_ray_query` | レイクエリ | `RayTracing.bRayQuery` が偽になる |
| `VK_KHR_ray_tracing_pipeline` | RT パイプライン | `RayTracing.bRayTracingPipeline` が偽になる |
| `VK_NV_cluster_acceleration_structure` | MegaGeometry | 検出して `DeviceCapabilities::MegaGeometry.bSupported` に出すだけで、論理デバイスでは有効にしない |
| `VK_NV_cooperative_vector` | Neural Shaders | 有効にしない（`DeviceCapabilities::NeuralShaders`） |
| `VK_EXT_device_fault` | デバイスロストの詳しい理由 | 有効にしない |
| `VK_EXT_memory_budget` | DEVICE_LOCAL のヒープの予算と使用量 | 有効にしない。予算は取れず、ヒープの大きさだけを返す |

RT の 3 つの能力は、拡張と機能の両方がそろい、Vulkan 1.2 の `bufferDeviceAddress` を有効にできたときだけ立つ（`ResolveRayTracingCapabilities`）。

RT の能力が無いときの描画で、コードで確かめたもの:

- DDGI: `DDGIProbePass` と `LightingPass` の `SupportsDDGILighting` は、`bAccelerationStructure`・`bRayQuery`・`bBufferDeviceAddress`・`bShaderInt64` がそろうときだけ DDGI を使う。
- RT の影: `RayTracingShadowPass` は、`bAccelerationStructure`・`bRayTracingPipeline` が無ければパイプラインを作らない。
- パストレーサー: 起動時にパストレーサーを選んでも、`PathTracingPass::IsSupported` が偽なら `RenderingCoordinator` が警告を出し、既定の Deferred の経路で描く。
- RTGI（`RTGIRayQueryCapability::IsUsable`）も DDGI と同じ 4 つの能力を見る。使えないときの描画の戻り方は、まだ確かめていない。

新しい描画の機能は RT の無い経路を必ず持つ。規則は [`Docs/Architecture/RenderingFlow.md` の「RT の無い経路（必須）」](../Architecture/RenderingFlow.md#rt-の無い経路必須)にある。

## VRAM・想定の解像度・FPS

GR109 の計測と、GR88（BC 圧縮）・GR105（VRAM の予算）の後に埋める。それまではどの欄も「—」のままにする。

| 段 | VRAM | 想定の解像度 | 想定の FPS |
|---|---|---|---|
| A | — | — | — |
| B | — | — | — |
| C | — | — | — |

## 段ごとの確かめの状態

検証済みにするときに、日付・コミット・機体を埋める。

| 段 | 状態 | 日付 | コミット | 機体 |
|---|---|---|---|---|
| A | 未検証 | — | — | — |
| B | 未検証 | — | — | — |
| C | 未検証 | — | — | — |

- A は開発機（RTX 4080）で日々動かしているが、この文書の決めた手順での起動・見た目・FPS の記録はまだ無い。

## GPU の選び方と `--gpu=N`

- 自動の選び方: 必須の条件を満たす全部の候補から、種別（離散 > 統合 > その他（仮想・CPU））、次に DEVICE_LOCAL のヒープ（VRAM）の大きい方、
  次にレイクエリか RT パイプラインのどちらかを使える方、最後に列挙の番号が小さい方を選ぶ。
  RT の判定には論理デバイスの作成と同じ照会結果（拡張と機能。Vulkan 1.2 の `bufferDeviceAddress` を含む）を `ResolveRayTracingCapabilities` に渡す。`GPU_CANDIDATE` の `rt=` にも同じ判定結果を出す。
  必須の条件を満たす統合 GPU でも起動できる。離散 GPU が必須の条件を満たせば、自動では離散 GPU を優先する。
- `--gpu=N`: 物理デバイスの列挙の順の番号（0 から）で GPU を指定する。0 以上の整数でなければ起動引数を無視して自動にする。
  範囲の外の番号や、必須の条件を満たさない番号なら、警告（`GPU_PREFERRED_IGNORED`）を出して自動の選び方へ戻す。GPU が 0 個の場合も範囲外の警告（`GPU_PREFERRED_IGNORED ... reason=out_of_range count=0`）を出す。
- ログ（Debug と RelWithDebInfo だけ。Release はログを出さない）:
  - 候補ごとに `GPU_CANDIDATE index=<N> name="..." type=<種別> vram_mib=<MiB> api=<版> rt=<0|1> result=<selected|lower_rank|not_preferred|rejected> reasons=<札>`
    `not_preferred` は必須の条件を満たしたが `--gpu=N` で別の GPU が選ばれた候補を表す。自動で別の GPU が選ばれた場合は `lower_rank` を出す。
  - 選んだ結果を `GPU_SELECT index=<N> reason="..."`
  - 選んだ GPU を `GPU_SELECTED index=<N> name="..." type=<discrete|integrated|virtual|cpu|other> vram_mib=<MiB> driver=<版>` の 1 行
    `driver=` と `GPU_DRIVER` の `version=` には、NVIDIA は上位から 10・8・8・6 ビットの 4 成分、Windows の Intel は上位 18 ビットと下位 14 ビットの 2 成分（例 `101.5500`）、それ以外は Vulkan の版の詰め方に従う 3 成分を、ドットで区切って出す。
  - 落とした理由の札: `no_required_queues`・`no_swapchain`・`no_sampler_anisotropy`・`api_below_1_2`・`integrated_not_allowed`

## 適合する GPU が無いとき

次のいずれかに当てはまるとき、適合する GPU が無いと判断し、下の窓を出して終了コード 3 で終わる。

- Vulkan のインスタンスの作成が `VK_ERROR_INCOMPATIBLE_DRIVER` を返した（Vulkan 1.2 に対応したドライバーが無い）。
- 物理デバイスの列挙に成功し、GPU が 0 個だった。
- 全部の候補が必須の条件を一つ以上欠いていた。

```
このゲームを動かせる GPU が見つからないため終了します。
必要な環境: Vulkan 1.2 に対応した GPU
検出した GPU: <検出した GPU の名前。無ければ「なし」>
ログ: <ログのパス>
```

- 終了コードを 3 にするのは、自動の台本が「起動できた（0）」「落ちた（1）」と取り違えないようにするため。
- `--no-dialog` など、窓を出さない設定のときは窓を出さず、終了コード 3 だけを返す。
- ログには `FATAL_ERROR kind=NoSuitableGpu gpus=<個数> names="..."` と `FATAL_ERROR_EXIT kind=NoSuitableGpu ... exit_code=3` が出る。

物理デバイスの列挙自体が失敗した場合（メモリ不足など）は `GPU_ENUMERATE_FAILED` を記録し、通常の初期化失敗として扱う。この場合は終了コード 3 を返さない。

デバイスの拡張の列挙（`vkEnumerateDeviceExtensionProperties`）に失敗した場合も、`GPU_EXTENSION_ENUMERATE_FAILED` を記録し、通常の初期化失敗として扱う。GPU の候補を作るときも、選んだ GPU の任意の拡張を選定したり能力を検出したりするときも、この失敗で終了コード 3 は返さない。
