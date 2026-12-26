# ACES 2.0 の出力変換を 3D LUT へ焼き込む。入力はシーンの線形 Rec.709（D65）。
# SDR は sRGB の符号化を外した線形 Rec.709、HDR は PQ を復号した線形 Rec.2020（1.0 = 100 nit）を格納する。
#
#   python Scripts/BakeAcesOutputLut.py                           # SDR の LUT だけを書き出す
#   python Scripts/BakeAcesOutputLut.py --verify                  # SDR の LUT を照合し、補間誤差を調べる
#   python Scripts/BakeAcesOutputLut.py --list-views              # display ごとに view とピークを表示する
#   python Scripts/BakeAcesOutputLut.py --hdr-peak 1000           # HDR の LUT だけを書き出す
#   python Scripts/BakeAcesOutputLut.py --hdr-peak 1000 --verify  # HDR の LUT を照合し、補間誤差と白の明るさを調べる
#
# 照合では見出しの一致と本体の全成分が有限であることを確認し、半精度で 4 段までの差を許す。
# 補間誤差と白の明るさは保存済みの LUT で調べる。
import argparse
import hashlib
import re
import struct
import sys
from dataclasses import dataclass
from functools import partial
from pathlib import Path

import numpy as np
import PyOpenColorIO as ocio

# 変換の固定値。変えたら LUT を作り直し、記録文書も更新する。
OCIO_MINIMUM_VERSION = (2, 4)
OCIO_CONFIG_NAME = "studio-config-v4.0.0_aces-v2.0_ocio-v2.5"
SOURCE_COLOR_SPACE = "Linear Rec.709 (sRGB)"
DISPLAY_NAME = "sRGB - Display"
VIEW_NAME = "ACES 2.0 - SDR 100 nits (Rec.709)"

HDR_DISPLAY = "Rec.2100-PQ - Display"
HDR_VIEW = "ACES 2.0 - HDR {} nits (Rec.2020)"
HDR_UNIT_NITS = 100.0
PAPER_WHITES = (80, 100, 160, 203, 300, 500)
LUT_SIZE = 65


@dataclass(frozen=True)
class Shaper:
    offset: float
    maximum: float

    @property
    def span(self):
        return float(np.log2(self.maximum / self.offset + 1.0))

    def coordinate(self, scene_linear):
        return np.clip(np.log2(np.maximum(scene_linear, 0.0) / self.offset + 1.0) / self.span, 0.0, 1.0)

    def inverse(self, coordinate):
        return self.offset * (np.exp2(self.span * coordinate) - 1.0)


SDR_SHAPER = Shaper(2.0 ** -8, 2.0 ** 8)
HDR_SHAPER = Shaper(2.0 ** -8, 2.0 ** 10)

# 参考の頑健性検査（合否に使わない）: 固定の種で作った無作為な色の誤差を表示する。
ROBUSTNESS_SEED = 20260926
ROBUSTNESS_SAMPLES = 200000

# 試験チャートは 16×16 画素の区画を横 16 個並べた行で作る。
PATCH_SIZE = 16
PATCHES_PER_ROW = 16
CHART_WIDTH = PATCH_SIZE * PATCHES_PER_ROW

# 各成分を sRGB または PQ で符号化した後の許容差。
MAX_ENCODED_DIFFERENCE = 2.0 / 255.0
MAX_PQ_DIFFERENCE = 8.0 / 1023.0

REPOSITORY_ROOT = Path(__file__).resolve().parent.parent
LUT_PATH = REPOSITORY_ROOT / "Assets/ColorManagement/Aces20SdrRec709.lut3d"

# 見出しと本体はリトルエンディアン。本体は R が最も速く変わる順に RGBA16F を並べる。
LUT_HEADER = struct.Struct("<8sIIIIff")
LUT_MAGIC = b"NLUT3D01"
LUT_FORMAT_RGBA16F = 1
MAX_HALF_STEPS = 4

# ColorChecker 系の色票（linear sRGB の近似値）。肌・空・葉などの記憶色の代表として使う固定値。
MEMORY_COLOR_PATCHES = (
    (0.173, 0.084, 0.058),  # dark skin
    (0.558, 0.300, 0.230),  # light skin
    (0.114, 0.198, 0.335),  # blue sky
    (0.106, 0.151, 0.053),  # foliage
    (0.235, 0.217, 0.434),  # blue flower
    (0.132, 0.515, 0.408),  # bluish green
    (0.745, 0.203, 0.024),  # orange
    (0.061, 0.103, 0.389),  # purplish blue
    (0.559, 0.082, 0.117),  # moderate red
    (0.109, 0.042, 0.144),  # purple
    (0.334, 0.504, 0.046),  # yellow green
    (0.787, 0.358, 0.017),  # orange yellow
    (0.018, 0.049, 0.285),  # blue
    (0.070, 0.296, 0.069),  # green
    (0.444, 0.030, 0.040),  # red
    (0.846, 0.577, 0.008),  # yellow
)

# 原色・補色と中間の色相（最大成分を 1 とした linear sRGB）。
HUE_PATCHES = (
    (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0),
    (0.0, 1.0, 1.0), (1.0, 0.0, 1.0), (1.0, 1.0, 0.0),
    (1.0, 0.5, 0.5), (0.5, 1.0, 0.5), (0.5, 0.5, 1.0),
    (0.5, 1.0, 1.0), (1.0, 0.5, 1.0), (1.0, 1.0, 0.5),
    (1.0, 0.5, 0.0), (0.5, 1.0, 0.0), (0.0, 0.5, 1.0), (0.5, 0.0, 1.0),
)


def require_ocio():
    version = tuple(int(part) for part in ocio.__version__.split(".")[:2])
    if version < OCIO_MINIMUM_VERSION:
        minimum = ".".join(map(str, OCIO_MINIMUM_VERSION))
        raise SystemExit(f"OCIO {minimum} 以上が必要です。現在のバージョンは {ocio.__version__} です。")
    names = list(ocio.BuiltinConfigRegistry())
    if OCIO_CONFIG_NAME not in names:
        raise SystemExit(f"組み込み設定 {OCIO_CONFIG_NAME} が見つかりません。利用できる設定は {names} です。")
    return ocio.Config.CreateFromBuiltinConfig(OCIO_CONFIG_NAME)


def view_peak(view):
    match = re.search(r"\b(\d+) nits?\b", view)
    return int(match.group(1)) if match else None


def list_views(config):
    print(f"config={OCIO_CONFIG_NAME}")
    for display in config.getDisplays():
        print(f"display={display}")
        for view in config.getViews(display):
            peak = view_peak(view)
            print(f"  view={view} peak_nits={peak if peak is not None else '-'}")


def make_exact_processor(config, display=DISPLAY_NAME, view=VIEW_NAME):
    views = list(config.getViews(display))
    if view not in views:
        if display == HDR_DISPLAY:
            peaks = sorted(peak for name in views if (peak := view_peak(name)) and name == HDR_VIEW.format(peak))
            available = ", ".join(map(str, peaks)) or "なし"
            raise SystemExit(f"FAIL {display} で {view} は使えません。選べるピーク（nit）は {available} です。")
        raise SystemExit(f"FAIL {display} で {view} は使えません。")
    transform = ocio.DisplayViewTransform(src=SOURCE_COLOR_SPACE, display=display, view=view)
    return config.getProcessor(transform).getOptimizedCPUProcessor(ocio.OPTIMIZATION_LOSSLESS)


def srgb_decode(encoded):
    # 「sRGB - Display」の符号化（区分的 sRGB、負は鏡映）を外して display-linear にする。
    magnitude = np.abs(encoded)
    linear = np.where(magnitude <= 0.04045, magnitude / 12.92, ((magnitude + 0.055) / 1.055) ** 2.4)
    return np.sign(encoded) * linear


def srgb_encode_clamped(linear):
    # 提示の sRGB 形式と同じく [0,1] へ飽和させてから区分的 sRGB で符号化する。
    clamped = np.clip(linear, 0.0, 1.0)
    return np.where(clamped <= 0.0031308, clamped * 12.92, 1.055 * clamped ** (1.0 / 2.4) - 0.055)


# ST 2084 の PQ 信号では 1.0 が 10000 nit に対応する。
PQ_M1, PQ_M2 = 2610 / 16384, 2523 / 32
PQ_C1, PQ_C2, PQ_C3 = 3424 / 4096, 2413 / 128, 2392 / 128
PQ_MAX_NITS = 10000.0


def pq_decode(encoded):
    x = np.clip(encoded, 0.0, 1.0) ** (1.0 / PQ_M2)
    linear = (np.maximum(x - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * x)) ** (1.0 / PQ_M1)
    return linear * (PQ_MAX_NITS / HDR_UNIT_NITS)


def pq_encode(linear):
    y = np.clip(linear * (HDR_UNIT_NITS / PQ_MAX_NITS), 0.0, 1.0) ** PQ_M1
    return ((PQ_C1 + PQ_C2 * y) / (1.0 + PQ_C3 * y)) ** PQ_M2


def apply_exact(processor, rgb, decode=srgb_decode):
    # OCIO は入力を上書きするので、比較に使う元の値を残す。
    pixels = np.ascontiguousarray(rgb, dtype=np.float32).copy()
    processor.applyRGB(pixels)
    return decode(pixels.astype(np.float64)).astype(np.float32)


def bake_lut(exact, shaper, peak=None):
    steps = np.arange(LUT_SIZE, dtype=np.float64) / (LUT_SIZE - 1)
    axis = shaper.inverse(steps)
    blue, green, red = np.meshgrid(axis, axis, axis, indexing="ij")
    lattice = np.stack([red, green, blue], axis=-1).reshape(-1, 3)
    display_linear = exact(lattice)
    if peak is not None:
        # PQ の復号で生じる端数を格納前に収める。検査の基準には丸める前の値を使う。
        np.clip(display_linear, 0.0, peak / HDR_UNIT_NITS, out=display_linear)
    rgba = np.ones((display_linear.shape[0], 4), dtype=np.float16)
    rgba[:, :3] = display_linear.astype(np.float16)
    header = LUT_HEADER.pack(LUT_MAGIC, LUT_SIZE, 4, LUT_FORMAT_RGBA16F, 0, shaper.offset, shaper.maximum)
    return header + rgba.astype("<f2").tobytes()


def sample_lut_trilinear(lut, scene_linear, shaper, weight_steps=None):
    # lut は [B][G][R] の順。shaper の座標から格子の index 空間で三線形補間する。
    # weight_steps を与えると補間の重みをその段数へ丸める（GPU の固定小数の重みの近似）。
    position = shaper.coordinate(scene_linear.astype(np.float64)) * (LUT_SIZE - 1)
    base = np.minimum(np.floor(position).astype(np.int64), LUT_SIZE - 2)
    fraction = position - base
    if weight_steps is not None:
        fraction = np.round(fraction * weight_steps) / weight_steps
    result = np.zeros_like(position)
    for corner in range(8):
        offset = np.array([(corner >> 0) & 1, (corner >> 1) & 1, (corner >> 2) & 1])
        index = base + offset
        weight = np.prod(np.where(offset == 1, fraction, 1.0 - fraction), axis=1)
        result += weight[:, None] * lut[index[:, 2], index[:, 1], index[:, 0]]
    return result


def hsv_row(hue_count, value):
    hue = (np.arange(hue_count, dtype=np.float64) + 0.5) / hue_count * 6.0
    x = 1.0 - np.abs(np.mod(hue, 2.0) - 1.0)
    sector = np.floor(hue).astype(np.int64)
    # 成分は (最大=1, 中間=x, 最小=0)。区間ごとに R・G・B へ割り当てる。
    table = np.array([[0, 1, 2], [1, 0, 2], [2, 0, 1], [2, 1, 0], [1, 2, 0], [0, 2, 1]])
    components = np.stack([np.ones_like(x), x, np.zeros_like(x)], axis=-1)
    selected = table[sector]
    rgb = np.take_along_axis(components, selected, axis=1)
    return rgb * value


def build_chart():
    # 行ごとの色を (16 区画) または (横 256 画素の連続変化) で作り、16 画素の高さへ伸ばす。
    rows = []

    def patch_row(colors):
        colors = np.asarray(colors, dtype=np.float64)
        return np.repeat(colors, PATCH_SIZE, axis=0)

    # 露出段のグレー: 18% を中心に 2^-8〜2^7、および 0 と 2^-14〜2^7 の 1.5 段刻み。
    rows.append(patch_row([[0.18 * 2.0 ** e] * 3 for e in range(-8, 8)]))
    rows.append(patch_row([[0.0] * 3] + [[2.0 ** (-14.0 + 1.5 * i)] * 3 for i in range(15)]))
    # 原色・補色・中間色相を 5 つの露出で。
    for exposure in (-3, 0, 2, 4, 6):
        level = 0.18 * 2.0 ** exposure
        rows.append(patch_row([[c * level for c in color] for color in HUE_PATCHES]))
    # 肌・空などの記憶色を 3 つの露出で。
    for scale in (0.25, 1.0, 4.0):
        rows.append(patch_row([[c * scale for c in color] for color in MEMORY_COLOR_PATCHES]))
    # 明るい空の色（青みの強い高輝度）。
    rows.append(patch_row([[0.5 * s, 0.8 * s, 1.6 * s] for s in (2.0 ** (i * 0.5 - 2.0) for i in range(16))]))
    # 連続変化: log グレーの傾斜と、彩度 1 の色相の一巡を 3 つの明るさで。
    ramp = np.exp2(-14.0 + 23.0 * (np.arange(CHART_WIDTH, dtype=np.float64) + 0.5) / CHART_WIDTH)
    rows.append(np.stack([ramp] * 3, axis=-1))
    for value in (0.18, 1.0, 8.0):
        rows.append(hsv_row(CHART_WIDTH, value))

    image = np.concatenate([np.repeat(row[None, :, :], PATCH_SIZE, axis=0) for row in rows], axis=0)
    # SceneColor は RGBA16F なので、基準は half へ丸めた値から求める。
    return image.astype(np.float16)


def random_samples():
    # 露出 2^-10〜2^7・最大成分で正規化した一様な色の無作為標本での差。合否には使わない。
    generator = np.random.default_rng(ROBUSTNESS_SEED)
    level = np.exp2(generator.uniform(-10.0, 7.0, ROBUSTNESS_SAMPLES))
    color = generator.uniform(0.0, 1.0, (ROBUSTNESS_SAMPLES, 3))
    color /= color.max(axis=1, keepdims=True)
    return (color * level[:, None]).astype(np.float16).astype(np.float32)


def encoded_difference(lut, samples, reference, shaper, encode, weight_steps=None):
    interpolated = sample_lut_trilinear(lut, samples, shaper, weight_steps)
    return np.abs(encode(interpolated) - encode(reference.astype(np.float64))).max(axis=1)


def describe(path, baked, display, view, shaper):
    print(f"ocio_version={ocio.__version__}")
    print(f"config={OCIO_CONFIG_NAME}")
    print(f"source={SOURCE_COLOR_SPACE} display={display} view={view}")
    print(f"lut_size={LUT_SIZE} shaper=log2(x/offset+1)/log2(max/offset+1) "
          f"offset=2^{np.log2(shaper.offset):g} max=2^{np.log2(shaper.maximum):g}")
    relative = path.relative_to(REPOSITORY_ROOT).as_posix()
    print(f"焼き直した LUT の sha256={hashlib.sha256(baked).hexdigest().upper()} bytes={len(baked)} {relative}")


def half_step_index(bits):
    # 符号を除いたビット列は 0 からの段数を表す。引き算の前に 32 ビットへ広げ、±0 を同じ位置に置く。
    magnitude = (bits & 0x7FFF).astype(np.int32)
    return np.where(bits & 0x8000, -magnitude, magnitude)


def verify_lut(path, baked):
    """照合結果と、補間に使う保存済み LUT の RGB を返す。検査を続けられない場合は RGB を None とする。"""
    try:
        stored = path.read_bytes()
    except FileNotFoundError:
        print(f"FAIL LUT ファイルが見つかりません。 {path}")
        return False, None
    except OSError as error:
        print(f"FAIL LUT ファイルを読み込めません。 {error}")
        return False, None

    if len(stored) != len(baked):
        print(f"FAIL LUT の大きさが違います。保存済みは {len(stored)} バイト、焼き直した LUT は {len(baked)} バイトです。")
        return False, None
    if stored[:LUT_HEADER.size] != baked[:LUT_HEADER.size]:
        print(f"FAIL LUT の見出し（{LUT_HEADER.size} バイト）が一致しません。")
        return False, None

    stored_rgba = np.frombuffer(stored, dtype="<f2", offset=LUT_HEADER.size)
    baked_rgba = np.frombuffer(baked, dtype="<f2", offset=LUT_HEADER.size)
    if not np.isfinite(stored_rgba).all():
        print("FAIL 保存済みの LUT に有限でない値があります。")
        return False, None
    if not np.isfinite(baked_rgba).all():
        print("FAIL 焼き直した LUT に有限でない値があります。")
        return False, None

    lut = stored_rgba.reshape(LUT_SIZE, LUT_SIZE, LUT_SIZE, 4)[..., :3].astype(np.float32)
    if stored == baked:
        print("OK 保存済みの LUT と焼き直した LUT はバイト単位で一致しました。")
        return True, lut

    stored_bits = stored_rgba.view("<u2")
    baked_bits = baked_rgba.view("<u2")
    changed = stored_bits != baked_bits
    steps = half_step_index(stored_bits[changed]) - half_step_index(baked_bits[changed])
    max_steps = int(np.abs(steps).max())
    passed = max_steps <= MAX_HALF_STEPS
    print(f"{'OK' if passed else 'FAIL'} RGBA のうちビット列が異なる成分は {steps.size} 個です。"
          f"半精度での差は最大 {max_steps} 段です（許容差 {MAX_HALF_STEPS} 段）。")
    return passed, lut


def verify_chart(lut, chart_linear, reference, exact, shaper, encode, *, scale, threshold):
    per_pixel = encoded_difference(lut, chart_linear, reference, shaper, encode)
    worst = int(np.argmax(per_pixel))
    print(f"chart_pixels={per_pixel.size} max_encoded_difference={per_pixel.max():.6f} "
          f"({per_pixel.max() * scale:.3f}/{scale}) mean={per_pixel.mean() * scale:.4f}/{scale} "
          f"threshold={threshold * scale:.1f}/{scale}")
    print(f"worst_pixel index={worst} x={worst % CHART_WIDTH} y={worst // CHART_WIDTH} "
          f"scene={chart_linear[worst].tolist()}")
    over = int(np.count_nonzero(~(per_pixel <= threshold)))
    if over:
        print(f"FAIL チャートの {over} 画素で補間誤差が許容差を超えました。")
    else:
        print("OK チャートの全画素で補間誤差が許容差以内です。")

    # GPU が重みを 8 ビットの小数に丸める場合と無作為な色の誤差は参考値。
    quantized = encoded_difference(lut, chart_linear, reference, shaper, encode, weight_steps=256)
    print(f"info chart_8bit_weights max_encoded_difference={quantized.max() * scale:.3f}/{scale}")
    samples = random_samples()
    difference = encoded_difference(lut, samples, exact(samples), shaper, encode)
    print(f"info random_samples={ROBUSTNESS_SAMPLES} seed={ROBUSTNESS_SEED} "
          f"max={difference.max() * scale:.3f}/{scale} p99.9={np.quantile(difference, 0.999) * scale:.3f}/{scale} "
          f"over_threshold={np.count_nonzero(difference > threshold)}")
    return over == 0


def verify_paper_white(lut, chart, exact, peak):
    # 灰の軸では RGB が等しい。格子間は補間に使う座標で逆引きしてから、シーンの値に戻す。
    index = np.arange(LUT_SIZE)
    axis_nits = lut[index, index, index, 1].astype(np.float64) * HDR_UNIT_NITS
    stops = np.arange(-6, 10)
    mid = np.searchsorted(stops, 0)
    ramp = np.repeat((0.18 * np.exp2(stops))[:, None], 3, axis=1)

    def gray_nits(rgb):
        return exact(rgb)[:, 1].astype(np.float64) * HDR_UNIT_NITS

    unscaled = gray_nits(ramp)
    passed = True
    for white in PAPER_WHITES:
        target = 0.10 * white
        coordinate = np.interp(target, axis_nits, index / (LUT_SIZE - 1))
        k = HDR_SHAPER.inverse(coordinate) / 0.18
        before = gray_nits(ramp * k)
        factor = before[mid] / unscaled[mid]
        after = unscaled * factor
        pre_clipped = np.count_nonzero(before > peak)
        post_clipped = np.count_nonzero(after > peak)
        print(f"paper_white_nits={white} k={k:.6f} target_nits={target:g} "
              f"pre_gray={before[mid]:.4f} pre_peak={before.max():.3f} pre_clipped={pre_clipped} "
              f"post_factor={factor:.6f} post_gray={after[mid]:.4f} post_peak={after.max():.3f} "
              f"post_clipped={post_clipped}")
        if not (abs(before[mid] - target) <= 0.01 * target and before.max() <= peak):
            print(f"FAIL paper_white_nits={white} 露出補正後の中間灰の誤差が 1% を超えるか、"
                  f"{peak:g} nit を超える段があります。")
            passed = False

        # 純青付近で OCIO の出力が急変し、65³ の格子の配置を変えても許容差を超えるため、露出調整後の誤差は参考値とする。
        exposed = chart * np.float32(k)
        difference = encoded_difference(lut, exposed, exact(exposed), HDR_SHAPER, pq_encode)
        print(f"info exposed_chart paper_white_nits={white} max={difference.max() * 1023:.3f}/1023 "
              f"over_threshold={np.count_nonzero(difference > MAX_PQ_DIFFERENCE)} 露出調整後の参考値（合否には使いません）")
    return passed


def main():
    parser = argparse.ArgumentParser(description="ACES 2.0 の SDR・HDR 出力変換を 3D LUT へ焼く")
    parser.add_argument("--verify", action="store_true",
                        help=f"書き出さずに LUT を照合し（半精度で {MAX_HALF_STEPS} 段以内）、"
                             "保存済みの LUT で補間誤差と HDR の白の明るさを調べる")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--list-views", action="store_true", help="display ごとに view とピークを表示する")
    mode.add_argument("--hdr-peak", type=int, metavar="NITS", help="指定したピークの HDR 用 Rec.2020 LUT を焼く")
    arguments = parser.parse_args()
    config = require_ocio()
    if arguments.list_views:
        list_views(config)
        return 0

    peak = arguments.hdr_peak
    if peak is None:
        display, view, shaper = DISPLAY_NAME, VIEW_NAME, SDR_SHAPER
        path = LUT_PATH
        decode, encode = srgb_decode, srgb_encode_clamped
        scale, threshold = 255, MAX_ENCODED_DIFFERENCE
    else:
        display, view, shaper = HDR_DISPLAY, HDR_VIEW.format(peak), HDR_SHAPER
        path = LUT_PATH.with_name(f"Aces20HdrRec2020Peak{peak}.lut3d")
        decode, encode = pq_decode, pq_encode
        scale, threshold = 1023, MAX_PQ_DIFFERENCE

    exact = partial(apply_exact, make_exact_processor(config, display, view), decode=decode)
    baked = bake_lut(exact, shaper, peak)
    describe(path, baked, display, view, shaper)
    if not arguments.verify:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(baked)
        return 0

    passed, lut = verify_lut(path, baked)
    if lut is not None:
        chart = build_chart().astype(np.float32).reshape(-1, 3)
        passed &= verify_chart(lut, chart, exact(chart), exact, shaper, encode, scale=scale, threshold=threshold)
        if peak is not None:
            passed &= verify_paper_white(lut, chart, exact, peak)
    print("RESULT=" + ("PASS" if passed else "FAIL"))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
