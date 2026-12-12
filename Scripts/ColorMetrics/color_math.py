# 撮影した PNG（8bit の sRGB の表示値）の明度と彩度の分布を OKLab で数える計算部。
# sRGB 8bit → 線形（256 要素の表）→ OKLab（Björn Ottosson の行列）→ L・C=√(a²+b²)・h の順に変換し、
# L の分位点・ヒストグラム・明度の帯の内外の割合、C の分位点・ヒストグラム、C が閾値を超える画素の色相の分布、
# 色相の規則ごとの面積と C の超過、互換の値（Rec.709 の平均輝度・白飛び・黒つぶれ）を返す。
# 彩度を HSV の S で測ると暗部で過大になるので、OKLab の C で測る。
#
# CLI は Scripts/ColorMetrics.py、規則の読み込みと判定は color_rules.py。このモジュールは計算だけを持つ。
# 互換の値の定義は Scripts/CaptureStartupScene.ps1 の StartupCaptureMetrics.Measure と同じ
# （アルファは合成せずに捨て、R・G・B の 8bit の値をそのまま使う）。
# numpy と Pillow を使う（無ければ python -m pip install --user numpy pillow）。
import numpy as np
from PIL import Image

L_HISTOGRAM_BINS = 16
C_HISTOGRAM_BINS = 16
C_HISTOGRAM_MAX = 0.16
HUE_BINS = 12
HUE_CHROMA_FLOOR = 1e-4
DEFAULT_BAND = (0.25, 0.95)
DEFAULT_HUE_CHROMA_THRESHOLD = 0.03
L_PERCENTILES = (1, 5, 25, 50, 75, 95, 99)

_HUE_BIN_DEGREES = 360.0 / HUE_BINS
_SIXTEEN_BIT_MODES = ("I;16", "I;16B", "I;16L", "I;16N", "I")
_ALPHA_MODES = ("RGBA", "LA", "PA", "RGBa", "La")


def round_floats(value, digits=6):
    """辞書や列の中の Python の float を小数点以下 digits 桁に丸める。辞書の鍵と順は保つ。"""
    if isinstance(value, (bool, int, str)) or value is None:
        return value
    if isinstance(value, float):
        return round(value, digits)
    if isinstance(value, dict):
        return {key: round_floats(item, digits) for key, item in value.items()}
    if isinstance(value, list):
        return [round_floats(item, digits) for item in value]
    if isinstance(value, tuple):
        return tuple(round_floats(item, digits) for item in value)
    return value


def _sixteen_bit_to_gray8(image):
    # 16bit のグレー（I;16 系）と I は 0〜65535 を 257 で割って丸め、8bit にする
    values = np.asarray(image).astype(np.float64)
    return np.clip(np.rint(np.clip(values, 0.0, 65535.0) / 257.0), 0, 255).astype(np.uint8)


def image_format(path):
    """Pillow が判定した画像の形式名を返す。開けなければ OSError。"""
    with Image.open(path) as image:
        return image.format


def load_rgb8(path):
    """画像を (H, W, 3) の uint8 で読む。アルファは合成せずに捨てる。"""
    with Image.open(path) as image:
        image.load()
        if image.mode in _SIXTEEN_BIT_MODES:
            gray = _sixteen_bit_to_gray8(image)
            return np.repeat(gray[:, :, None], 3, axis=2)
        if image.mode != "RGB":
            image = image.convert("RGB")
        return np.array(image, dtype=np.uint8)


def load_mask(path, height, width):
    """領域のマスクを (H, W) の bool で読む。

    アルファを持つ画像（P・L・RGB の透過情報も含む）はアルファが 128 以上の画素を True にする。
    アルファが無い画像はグレーの値が 128 以上の画素を True にする。
    寸法が (height, width) と違えば ValueError。
    """
    with Image.open(path) as image:
        image.load()
        if (image.height, image.width) != (height, width):
            raise ValueError("マスクの寸法 %dx%d が画像の寸法 %dx%d と違う: %s"
                             % (image.width, image.height, width, height, path))
        has_alpha = image.mode in _ALPHA_MODES or (
            image.mode in ("P", "L", "RGB") and "transparency" in image.info
        )
        if has_alpha:
            alpha = np.asarray(image.convert("RGBA"), dtype=np.uint8)[:, :, 3]
            return alpha >= 128
        if image.mode in _SIXTEEN_BIT_MODES:
            return _sixteen_bit_to_gray8(image) >= 128
        return np.asarray(image.convert("L"), dtype=np.uint8) >= 128


def srgb8_to_linear_table():
    """sRGB の 8bit の値 0〜255 を線形の値へ写す 256 要素の表（float64）。"""
    c = np.arange(256, dtype=np.float64) / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


_SRGB8_TO_LINEAR = srgb8_to_linear_table()


def _check_rgb8(rgb8):
    array = np.asarray(rgb8)
    if array.dtype != np.uint8 or array.ndim < 1 or array.shape[-1] != 3:
        raise ValueError("色の配列は最後の次元が 3 の uint8 でなければならない（dtype=%s shape=%s）"
                         % (array.dtype, array.shape))
    return array


def rgb8_to_oklab(rgb8):
    """(..., 3) の uint8 の sRGB を OKLab の (L, a, b)（それぞれ (...) の float64）にする。"""
    linear = _SRGB8_TO_LINEAR[_check_rgb8(rgb8)]
    r = linear[..., 0]
    g = linear[..., 1]
    b = linear[..., 2]
    l_ = np.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b)
    m_ = np.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b)
    s_ = np.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b)
    lightness = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_
    a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_
    b_axis = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_
    return lightness, a, b_axis


def rgb8_to_lch(rgb8):
    """(..., 3) の uint8 の sRGB を (L, C, h) にする。C=√(a²+b²)、h は度で [0, 360)。"""
    lightness, a, b = rgb8_to_oklab(rgb8)
    chroma = np.hypot(a, b)
    hue = np.mod(np.degrees(np.arctan2(b, a)), 360.0)
    # 負のごく小さい角は mod で 360.0 に丸まるので 0 に戻す
    hue = np.where(hue >= 360.0, 0.0, hue)
    return lightness, chroma, hue


def _masked_pixels(rgb8_image, mask):
    rgb = np.asarray(rgb8_image)
    if rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise ValueError("画像は (H, W, 3) の uint8 でなければならない（dtype=%s shape=%s）" % (rgb.dtype, rgb.shape))
    height, width = rgb.shape[:2]
    if mask is None:
        return rgb.reshape(-1, 3), width, height
    mask = np.asarray(mask, dtype=bool)
    if mask.shape != (height, width):
        raise ValueError("マスクの寸法 %s が画像の寸法 %s と違う" % (mask.shape, (height, width)))
    return rgb[mask], width, height


def lc_arrays(rgb8_image, mask=None):
    """mask が True の画素（None なら全画素）の L と C を 1 次元の配列で返す。参照画像との比較用。"""
    pixels, _, _ = _masked_pixels(rgb8_image, mask)
    lightness, chroma, _ = rgb8_to_lch(pixels)
    return lightness, chroma


def wasserstein_1d(u, v):
    """2 つの 1 次元の標本の経験分布の 1 次 Wasserstein 距離 ∫|F_u(x) − F_v(x)| dx を厳密に求める。標本数は違ってよい。"""
    u_sorted = np.sort(np.asarray(u, dtype=np.float64).ravel())
    v_sorted = np.sort(np.asarray(v, dtype=np.float64).ravel())
    if u_sorted.size == 0 or v_sorted.size == 0:
        raise ValueError("Wasserstein 距離の標本が空")
    values = np.sort(np.concatenate((u_sorted, v_sorted)))
    deltas = np.diff(values)
    u_cdf = np.searchsorted(u_sorted, values[:-1], side="right") / u_sorted.size
    v_cdf = np.searchsorted(v_sorted, values[:-1], side="right") / v_sorted.size
    return float(np.sum(np.abs(u_cdf - v_cdf) * deltas))


def hue_in_range(h, hue_from, hue_to):
    """色相 h（度）が範囲に入るかを bool の配列で返す。hue_from > hue_to は一周を跨ぐ範囲。"""
    hue_from = float(hue_from)
    hue_to = float(hue_to)
    if hue_from == hue_to:
        raise ValueError("色相の範囲の始めと終わりが同じ: [%g, %g]" % (hue_from, hue_to))
    h = np.asarray(h, dtype=np.float64)
    if hue_from < hue_to:
        return (h >= hue_from) & (h < hue_to)
    return (h >= hue_from) | (h < hue_to)


def measure(rgb8_image, mask=None, band=DEFAULT_BAND, hue_chroma_threshold=DEFAULT_HUE_CHROMA_THRESHOLD,
            hue_rules=(), digits=6):
    """画像の明度と彩度の分布を数えて dict で返す。

    rgb8_image は (H, W, 3) の uint8、mask は (H, W) の bool か None（None は全画素）。
    hue_rules は {"name", "hue_range": [from, to], "chroma_threshold", "max_chroma"} の dict の列。
    割合の分母はすべて測った画素の数（mask の後）。
    浮動小数は Python の float で、小数点以下 digits 桁に丸める（既定は 6、None なら丸めない）。
    戻り値の鍵: width・height・pixel_count・pixel_ratio・L（mean・p1〜p99・histogram・band）・
    C（mean・p50・p95・p99・p99_9・max・histogram）・hue（chroma_threshold・bins・bin_degrees・
    above_threshold_ratio・ratios）・hue_rules（name・hue_range・chroma_threshold・max_chroma・pixel_ratio・
    area_ratio・chroma_exceed_ratio・chroma_max）・compat（rec709_mean_luma_8bit・clipped_white_ratio・crushed_black_ratio）。
    """
    pixels, width, height = _masked_pixels(rgb8_image, mask)
    count = int(pixels.shape[0])
    if count == 0:
        raise ValueError("測る画素が 0 個（マスクで全部除かれた）")
    lo, hi = float(band[0]), float(band[1])
    if not lo < hi:
        raise ValueError("明度の帯は lo < hi でなければならない: [%g, %g]" % (lo, hi))
    hue_chroma_threshold = float(hue_chroma_threshold)
    if hue_chroma_threshold < 0.0:
        raise ValueError("色相を数える C の閾値が負: %g" % hue_chroma_threshold)

    lightness, chroma, hue = rgb8_to_lch(pixels)

    l_percentiles = np.percentile(lightness, L_PERCENTILES)
    l_counts, _ = np.histogram(np.clip(lightness, 0.0, 1.0), bins=L_HISTOGRAM_BINS, range=(0.0, 1.0))
    below = int(np.count_nonzero(lightness < lo))
    above = int(np.count_nonzero(lightness > hi))

    c_percentiles = np.percentile(chroma, (50, 95, 99, 99.9))
    c_inside = chroma <= C_HISTOGRAM_MAX
    c_counts, _ = np.histogram(chroma[c_inside], bins=C_HISTOGRAM_BINS, range=(0.0, C_HISTOGRAM_MAX))
    c_overflow = count - int(np.count_nonzero(c_inside))

    chromatic_for_hue = chroma > hue_chroma_threshold
    hue_bins = np.clip(np.floor(hue[chromatic_for_hue] / _HUE_BIN_DEGREES).astype(np.int64), 0, HUE_BINS - 1)
    hue_counts = np.bincount(hue_bins, minlength=HUE_BINS)

    has_hue = chroma > HUE_CHROMA_FLOOR
    rule_results = []
    for rule in hue_rules:
        hue_from, hue_to = rule["hue_range"]
        selected = has_hue & hue_in_range(hue, hue_from, hue_to)
        selected_count = int(np.count_nonzero(selected))
        threshold = rule.get("chroma_threshold")
        max_chroma = rule.get("max_chroma")
        area_ratio = None
        if threshold is not None:
            area_ratio = float(np.count_nonzero(selected & (chroma > float(threshold))) / count)
        exceed_ratio = None
        if max_chroma is not None:
            exceed_ratio = float(np.count_nonzero(selected & (chroma > float(max_chroma))) / count)
        rule_results.append({
            "name": rule["name"],
            "hue_range": [float(hue_from), float(hue_to)],
            "chroma_threshold": None if threshold is None else float(threshold),
            "max_chroma": None if max_chroma is None else float(max_chroma),
            "pixel_ratio": selected_count / count,
            "area_ratio": area_ratio,
            "chroma_exceed_ratio": exceed_ratio,
            "chroma_max": float(chroma[selected].max()) if selected_count else 0.0,
        })

    luma = pixels.astype(np.float64) @ np.array((0.2126, 0.7152, 0.0722))
    clipped_white = int(np.count_nonzero(np.all(pixels == 255, axis=1)))
    crushed_black = int(np.count_nonzero(np.all(pixels == 0, axis=1)))

    result = {
        "width": int(width),
        "height": int(height),
        "pixel_count": count,
        "pixel_ratio": count / (width * height),
        "L": {"mean": float(lightness.mean())},
    }
    for percentile, value in zip(L_PERCENTILES, l_percentiles):
        result["L"]["p%d" % percentile] = float(value)
    result["L"]["histogram"] = {
        "range": [0.0, 1.0],
        "bins": L_HISTOGRAM_BINS,
        "ratios": [float(value / count) for value in l_counts],
    }
    result["L"]["band"] = {
        "lo": lo,
        "hi": hi,
        "inside_ratio": (count - below - above) / count,
        "below_ratio": below / count,
        "above_ratio": above / count,
    }
    result["C"] = {
        "mean": float(chroma.mean()),
        "p50": float(c_percentiles[0]),
        "p95": float(c_percentiles[1]),
        "p99": float(c_percentiles[2]),
        "p99_9": float(c_percentiles[3]),
        "max": float(chroma.max()),
        "histogram": {
            "range": [0.0, C_HISTOGRAM_MAX],
            "bins": C_HISTOGRAM_BINS,
            "ratios": [float(value / count) for value in c_counts],
            "overflow_ratio": c_overflow / count,
        },
    }
    result["hue"] = {
        "chroma_threshold": hue_chroma_threshold,
        "bins": HUE_BINS,
        "bin_degrees": _HUE_BIN_DEGREES,
        "above_threshold_ratio": float(np.count_nonzero(chromatic_for_hue) / count),
        "ratios": [float(value / count) for value in hue_counts],
    }
    result["hue_rules"] = rule_results
    result["compat"] = {
        "rec709_mean_luma_8bit": float(luma.mean()),
        "clipped_white_ratio": clipped_white / count,
        "crushed_black_ratio": crushed_black / count,
    }
    return result if digits is None else round_floats(result, digits)
