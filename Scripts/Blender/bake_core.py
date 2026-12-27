"""低ポリメッシュに焼いた画像を、numpy で AssetCook 向けに仕上げる。"""

from numbers import Integral, Real
import os
import struct
import sys
import zlib

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fur_maps_core


class BakeError(ValueError):
    """画像や引数が不正な場合、または PNG を読み書きできない場合に送出する。"""


# 緑の向きと焼き込まれた陰影の判定には仮の閾値を使う。
GREEN_MIN_NZ = 0.1
GREEN_MIN_SAMPLES = 16
GREEN_CORRELATION_THRESHOLD = 0.3
DELIGHT_AO_CORRELATION_THRESHOLD = 0.3
DELIGHT_UP_CORRELATION_THRESHOLD = 0.3
DELIGHT_AO_MIN_DENOMINATOR = 0.1
SH_GAIN_MIN = 0.7
SH_GAIN_MAX = 1.4

# 8bit でゼロに最も近いベクトルの長さは √3 / 255。
NORMAL_MIN_LENGTH = 0.01


def read_png(path) -> np.ndarray:
    """PNG を行 0 が上端の (H,W,C) の uint8 配列に読み込む。"""
    try:
        return fur_maps_core.read_png(path)
    except fur_maps_core.FurMapsError as error:
        raise BakeError(str(error)) from None


def write_png(path, pixels):
    """グレー・RGB・RGBA の 8bit 画像を、時刻を含まない PNG に保存する。"""
    if not isinstance(pixels, np.ndarray) or pixels.dtype != np.uint8:
        raise BakeError("PNG の画素は uint8 の配列で指定してください。")
    if pixels.ndim == 2:
        pixels = pixels[..., None]
    if pixels.ndim != 3 or pixels.shape[2] not in (1, 3, 4):
        raise BakeError("PNG の形は (H,W)・(H,W,1)・(H,W,3)・(H,W,4) にしてください。")
    height, width, channels = pixels.shape
    if not 0 < height <= 0x7fffffff or not 0 < width <= 0x7fffffff:
        raise BakeError("PNG の幅と高さは 1〜2147483647 にしてください。")
    rows = np.empty((height, width * channels + 1), dtype=np.uint8)
    rows[:, 0] = 0
    rows[:, 1:] = pixels.reshape(height, -1)
    color_type = {1: 0, 3: 2, 4: 6}[channels]
    header = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    chunk = fur_maps_core._png_chunk
    try:
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with open(path, "wb") as file:
            file.write(fur_maps_core._PNG_SIGNATURE)
            file.write(chunk(b"IHDR", header))
            file.write(chunk(b"IDAT", zlib.compress(rows.tobytes(), 9)))
            file.write(chunk(b"IEND", b""))
    except OSError as error:
        raise BakeError(f"PNG を保存できません。{path}（{error}）") from None


def _array(value, label):
    try:
        array = np.asarray(value)
    except (TypeError, ValueError, OverflowError):
        raise BakeError(f"{label} は数値の配列で指定してください。") from None
    if array.dtype.kind not in "biuf" or not array.size:
        raise BakeError(f"{label} は空でない数値の配列で指定してください。")
    if array.dtype.itemsize > 8:
        raise BakeError(f"{label} の値は 64 ビット以内で指定してください。")
    if array.dtype.kind == "f" and not np.isfinite(array).all():
        raise BakeError(f"{label} に有限でない値があります。")
    return array


def _unit_number(value, label):
    if isinstance(value, (bool, np.bool_)) or not isinstance(value, Real) or not 0 <= value <= 1:
        raise BakeError(f"{label} は 0〜1 の数で指定してください。")
    return float(value)


def _unit_image(image, label):
    if image.dtype == np.uint8:
        return image.astype(np.float64) / 255.0
    if image.dtype.kind != "f" or image.min() < 0 or image.max() > 1:
        raise BakeError(f"{label} は uint8 または 0〜1 の実数の配列で指定してください。")
    return image.astype(np.float64, copy=False)


def _coverage(value, shape):
    mask = _array(value, "被覆マスク")
    if mask.shape != shape or mask.min() < 0:
        raise BakeError(f"被覆マスクは形が {shape} の非負の配列で指定してください。")
    if not mask.any():
        raise BakeError("被覆済みのテクセルが 1 つもありません。")
    return mask


def _to_byte(values):
    return np.floor(np.clip(values, 0, 1) * 255 + 0.5).astype(np.uint8)


def _linear(srgb):
    return np.where(srgb <= 0.04045, srgb / 12.92, ((srgb + 0.055) / 1.055) ** 2.4)


def _srgb(linear):
    return np.where(linear <= 0.0031308, linear * 12.92, 1.055 * linear ** (1 / 2.4) - 0.055)


_SRGB8_TO_LINEAR = _linear(np.arange(256) / 255.0)
# 8 ビットで四捨五入する境界を線形光に戻しておき、画素ごとの累乗を省く。
_SRGB8_BOUNDARIES = _linear((np.arange(255) + 0.5) / 255.0)


def _srgb8(linear):
    return np.searchsorted(_SRGB8_BOUNDARIES, linear, side="right").astype(np.uint8)


def _reduce_level(values):
    """2×2 の和を取る。奇数のときは末尾を重複させずに残す。"""
    height, width = values.shape[1:]
    rows = values[:, ::2].copy()
    rows[:, :height // 2] += values[:, 1::2]
    result = rows[:, :, ::2].copy()
    result[:, :, :width // 2] += rows[:, :, 1::2]
    return result


def _sum_neighbors(values):
    """画像端をまたがずに 3×3 の和を取る。"""
    rows = values.copy()
    rows[:, :-1] += values[:, 1:]
    rows[:, 1:] += values[:, :-1]
    result = rows.copy()
    result[:, :, :-1] += rows[:, :, 1:]
    result[:, :, 1:] += rows[:, :, :-1]
    return result


def _expand(values, height, width):
    """粗い段のテクセル中心から細かい段の中心へ双線形補間する。"""
    rows = np.repeat(values, 2, axis=1)
    delta = (values[:, 1:] - values[:, :-1]) * 0.25
    rows[:, 1:-1:2] += delta
    rows[:, 2::2] -= delta
    rows = rows[:, :height]
    result = np.repeat(rows, 2, axis=2)
    delta = (rows[:, :, 1:] - rows[:, :, :-1]) * 0.25
    result[:, :, 1:-1:2] += delta
    result[:, :, 2::2] -= delta
    return result[:, :, :width]


def _push_pull(values, coverage):
    """値の加重和と被覆の総量を縮小し、元の値がない所だけを補う。"""
    if coverage.all():
        return values.copy()
    # チャネルごとに連続した領域を使い、全チャネルに同じ被覆を適用する。
    levels = []
    sums = np.empty((values.shape[2] + 1, *coverage.shape), dtype=np.float64)
    sums[-1] = coverage
    if coverage.dtype.kind == "f":
        sums[-1] /= sums[-1].max()
    np.multiply(values.transpose(2, 0, 1), sums[-1], out=sums[:-1])
    while not sums[-1].all():
        levels.append(sums)
        sums = _reduce_level(sums)

    filled = sums[:-1] / sums[-1]
    while levels:
        sums = levels.pop()
        filled = _expand(filled, *sums.shape[1:])
        # 島のすぐ外では同じ段の被覆済みの近傍を優先し、遠くの島の色を混ぜない。
        near = _sum_neighbors(sums)
        np.divide(near[:-1], near[-1], out=filled, where=near[-1] > 0)
        np.divide(sums[:-1], sums[-1], out=filled, where=sums[-1] > 0)
    return filled.transpose(1, 2, 0)


def dilate(values, coverage, *, srgb=False) -> np.ndarray:
    """(H,W,C) の未被覆部分を埋める。アルベドには srgb=True を指定する。"""
    image = _array(values, "膨張する画像")
    if image.ndim != 3 or (image.dtype != np.uint8 and image.dtype.kind != "f"):
        raise BakeError("膨張する画像は (H,W,C) の uint8 または実数の配列で指定してください。")
    weights = _coverage(coverage, image.shape[:2])
    if srgb:
        if image.shape[2] not in (3, 4):
            raise BakeError("アルベドには RGB または RGBA が必要です。")
        # AssetCook の BuildNextMip と同じく、RGB は線形光に戻して平均し、アルファはそのまま平均する。
        if image.dtype == np.uint8:
            data = _SRGB8_TO_LINEAR[image]
            if image.shape[2] == 4:
                data[..., 3] = image[..., 3] / 255.0
        else:
            data = _unit_image(image, "アルベド").copy()
            data[..., :3] = _linear(data[..., :3])
        result = _push_pull(data, weights)
        if image.dtype == np.uint8:
            encoded = np.empty_like(image)
            encoded[..., :3] = _srgb8(result[..., :3])
            if image.shape[2] == 4:
                encoded[..., 3] = _to_byte(result[..., 3])
            result = encoded
        else:
            result[..., :3] = _srgb(result[..., :3])
    else:
        result = _push_pull(image, weights)
        if image.dtype == np.uint8:
            result = np.floor(result + 0.5)
    result = result.astype(image.dtype, copy=False)
    np.copyto(result, image, where=weights[..., None] > 0)
    return result


def pack_arm(ao, roughness, metallic, *, shape=None) -> np.ndarray:
    """AO・粗さ・金属度を RGBA8 に詰める。定数だけなら shape=(高さ, 幅) を渡す。"""
    if shape is not None:
        if (not isinstance(shape, (tuple, list)) or len(shape) != 2
                or any(isinstance(n, bool) or not isinstance(n, Integral) or n <= 0 for n in shape)):
            raise BakeError("shape は正の整数 2 個（高さ、幅）で指定してください。")
        shape = tuple(shape)
    channels = []
    for value, label in ((ao, "AO"), (roughness, "粗さ"), (metallic, "金属度")):
        if np.isscalar(value):
            channels.append(_to_byte(_unit_number(value, label)))
            continue
        image = _array(value, label)
        if image.ndim != 2:
            raise BakeError(f"{label} は (H,W) の画像か 0〜1 の定数で指定してください。")
        if shape is not None and image.shape != shape:
            raise BakeError(f"{label} の大きさ {image.shape} が必要な大きさ {shape} と異なります。")
        shape = image.shape
        channels.append(image if image.dtype == np.uint8 else _to_byte(_unit_image(image, label)))
    if shape is None:
        raise BakeError("全チャネルが定数のため、shape に高さと幅を指定してください。")
    result = np.empty((*shape, 4), dtype=np.uint8)
    for index, channel in enumerate(channels):
        result[..., index] = channel
    result[..., 3] = 255
    return result


def _pearson(a, b):
    """変化のない入力や標本がない場合は相関を 0 とする。"""
    if not a.size or np.ptp(a) <= 1e-14 or np.ptp(b) <= 1e-14:
        return 0.0
    x = a - a.mean()
    y = b - b.mean()
    scale = np.sqrt(np.sum(x * x) * np.sum(y * y))
    return float(np.clip(np.sum(x * y) / scale, -1, 1))


def _green_stats(vectors, covered):
    nz = vectors[..., 2]
    valid = covered & (nz > GREEN_MIN_NZ)
    # 2×2 の中心で比較する。4 隅とも有効なときだけ上下・左右の辺で差分を取る。
    cells = valid[:-1, :-1] & valid[:-1, 1:] & valid[1:, :-1] & valid[1:, 1:]
    count = int(cells.sum())
    correlation = 0.0
    convention = "undetermined"
    if count:
        p = np.divide(-vectors[..., 0], nz, out=np.zeros_like(nz), where=valid)
        q = np.divide(-vectors[..., 1], nz, out=np.zeros_like(nz), where=valid)
        # 行 0 が上端なので +V は上の行から下の行を引く。高さ xy なら p=y, q=x で両方とも正。
        dy = p[:-1] - p[1:]
        dx = q[:, 1:] - q[:, :-1]
        correlation = _pearson((dy[:, :-1] + dy[:, 1:])[cells], (dx[:-1] + dx[1:])[cells])
        if count >= GREEN_MIN_SAMPLES and abs(correlation) >= GREEN_CORRELATION_THRESHOLD:
            convention = "opengl" if correlation > 0 else "directx"
    return {"green_curl_correlation": correlation, "green_convention": convention,
            "green_sample_count": count}


def normalize_normals(normal, coverage):
    """接空間の RGB 法線を膨張して単位化し、uint8 画像と被覆部分の統計を返す。"""
    image = _array(normal, "法線マップ")
    if image.ndim != 3 or image.shape[2] != 3:
        raise BakeError("法線マップは (H,W,3) で指定してください。")
    weights = _coverage(coverage, image.shape[:2])
    covered = weights > 0
    vectors = _unit_image(image, "法線マップ") * 2 - 1
    stats = _green_stats(vectors, covered)
    vectors = _push_pull(vectors, weights)
    lengths = np.sqrt(np.einsum("ijk,ijk->ij", vectors, vectors))
    invalid = lengths < NORMAL_MIN_LENGTH
    measured = lengths[covered]
    stats.update({
        "length_mean": float(measured.mean()),
        "length_min": float(measured.min()),
        "positive_z_fraction": float((vectors[..., 2][covered] > 0).mean()),
        "invalid_count": int(invalid[covered].sum()),
    })
    vectors[invalid] = (0, 0, 1)
    lengths[invalid] = 1
    vectors /= lengths[..., None]
    return _to_byte(vectors * 0.5 + 0.5), stats


def map_stats(values, coverage) -> dict:
    """被覆部分の平均・最小・最大を入力の単位のままチャネル順に返す。"""
    image = _array(values, "マップ")
    if image.ndim == 2:
        image = image[..., None]
    if image.ndim != 3:
        raise BakeError("マップは (H,W) または (H,W,C) の配列で指定してください。")
    samples = image[_coverage(coverage, image.shape[:2]) > 0].astype(np.float64)
    result = {"mean": samples.mean(axis=0), "min": samples.min(axis=0), "max": samples.max(axis=0)}
    if not all(np.isfinite(v).all() for v in result.values()):
        raise BakeError("マップの統計が有限の数で表せる範囲を超えました。")
    return {key: value.tolist() for key, value in result.items()}


def _luminance(rgb):
    return rgb[:, 0] * 0.2126 + rgb[:, 1] * 0.7152 + rgb[:, 2] * 0.0722


def _lighting_stats(luminance, ao, up):
    ao_correlation = _pearson(luminance, ao)
    up_correlation = _pearson(luminance, up)
    ao_flag = ao_correlation > DELIGHT_AO_CORRELATION_THRESHOLD
    up_flag = up_correlation > DELIGHT_UP_CORRELATION_THRESHOLD
    return {
        "luminance_mean": float(luminance.mean()),
        "luminance_std": float(luminance.std()),
        "ao_correlation": ao_correlation,
        "up_correlation": up_correlation,
        "ao_flag": ao_flag,
        "up_flag": up_flag,
        "flag": ao_flag or up_flag,
    }


def _sh_basis(normals):
    """実球面調和の 0〜2 次の基底。各項の定数倍は係数に含める。"""
    x, y, z = normals.T
    return np.array((np.ones_like(x), x, y, z, x * y, y * z, z * x, x * x - y * y, 3 * z * z - 1))


def _sh_gain(normals, luminance):
    """小さなブロックごとに正規方程式を集計し、特異な場合も最小ノルム解を使う。"""
    gram = np.zeros((9, 9))
    rhs = np.zeros(9)
    block_size = 65536
    for start in range(0, len(normals), block_size):
        block = slice(start, start + block_size)
        basis = _sh_basis(normals[block])
        gram += basis @ basis.T
        rhs += basis @ luminance[block]
    coefficients = np.linalg.lstsq(gram, rhs, rcond=1e-10)[0]
    mean = luminance.mean()
    if mean == 0:
        return np.ones_like(luminance)
    gains = np.empty_like(luminance)
    for start in range(0, len(normals), block_size):
        block = slice(start, start + block_size)
        fitted = coefficients @ _sh_basis(normals[block])
        gains[block] = mean / np.maximum(fitted, mean / SH_GAIN_MAX)
    return np.clip(gains, SH_GAIN_MIN, SH_GAIN_MAX)


def delight(albedo, ao, object_normals, coverage, *, mode="off", k=1.0, up_axis=(0, 1, 0)):
    """陰影を検出し、指定時だけ補正する。sRGB の uint8 画像と前後の統計を返す。"""
    if mode not in ("off", "ao", "sh"):
        raise BakeError("デライトの方式は off・ao・sh のいずれかで指定してください。")
    k = _unit_number(k, "AO 補正の強さ k")
    image = _array(albedo, "アルベド")
    if image.ndim != 3 or image.shape[2] not in (3, 4) or image.dtype != np.uint8:
        raise BakeError("アルベドは RGB または RGBA の uint8 画像で指定してください。")
    shape = image.shape[:2]
    covered = _coverage(coverage, shape) > 0
    # 全面が被覆されていれば、マスクによる抽出を省いてビューを使う。
    selection = slice(None) if covered.all() else covered.ravel()
    occlusion = _array(ao, "AO")
    if occlusion.shape != shape:
        raise BakeError(f"AO は {shape} の画像で指定してください。")
    occlusion = _unit_image(occlusion.ravel()[selection], "AO")
    normals = _array(object_normals, "オブジェクト空間の法線")
    if normals.shape != (*shape, 3):
        raise BakeError(f"オブジェクト空間の法線は {(*shape, 3)} の配列で指定してください。")
    axis = _array(up_axis, "上向きの軸")
    if axis.shape != (3,) or not axis.any():
        raise BakeError("上向きの軸は長さが 0 でない 3 成分のベクトルで指定してください。")
    normals = normals.reshape(-1, 3)[selection].astype(np.float64, copy=False)
    # 単位法線に近い通常の入力では、全画素分の中間ベクトルを作らず長さを求める。
    with np.errstate(over="ignore", under="ignore"):
        lengths = np.sqrt(np.einsum("ij,ij->i", normals, normals))
    if lengths.min() > 1e-12 and np.isfinite(lengths.max()):
        normals = normals / lengths[:, None]
    else:
        normals = fur_maps_core._unit_vectors(normals)
    up = normals @ fur_maps_core._unit_vectors(axis.astype(np.float64))
    pixels = image.reshape(-1, image.shape[2])[selection, :3]
    rgb = _SRGB8_TO_LINEAR[pixels]
    luminance = _luminance(rgb)
    before = _lighting_stats(luminance, occlusion, up)
    output = image.copy()
    if mode == "off":
        return output, {"before": before, "after": before.copy(), "gain_min": 1.0, "gain_max": 1.0}

    if mode == "ao":
        gain = 1 / np.maximum(1 + k * (occlusion - 1), DELIGHT_AO_MIN_DENOMINATOR)
    else:
        gain = _sh_gain(normals, luminance)
    # 最も明るい成分に合わせて RGB 共通の利得を下げ、色の比を保つ。
    peak = np.maximum(np.maximum(rgb[:, 0], rgb[:, 1]), rgb[:, 2])
    np.divide(1.0, peak, out=gain, where=peak * gain > 1)
    changed = gain != 1
    if changed.any():
        rgb *= gain[:, None]
        corrected = _srgb8(rgb)
        np.copyto(corrected, pixels, where=~changed[:, None])
        output.reshape(-1, image.shape[2])[selection, :3] = corrected
        luminance = _luminance(_SRGB8_TO_LINEAR[corrected])
    return output, {
        "before": before,
        "after": _lighting_stats(luminance, occlusion, up),
        "gain_min": float(gain.min()),
        "gain_max": float(gain.max()),
    }
