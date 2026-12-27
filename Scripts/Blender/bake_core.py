"""低ポリメッシュと焼いた画像を AssetCook 向けに仕上げ、予算と照合する。"""

import argparse
import math
from numbers import Integral, Real
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
from time import perf_counter
from urllib.parse import unquote
import zlib

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common
import fur_maps_core
import rig_core
import validate_rig as rig


class BakeError(ValueError):
    """画像・モデル・予算の検査やファイルの読み書きに失敗した場合に送出する。"""


BAKE_FIELDS = {
    "low": ("path?", None),
    "high_object": ("str?", None),
    "low_object": ("str?", None),
    "target_triangles": ("int?", None, 4, 10000000),
    "bbox_tolerance": ("number", 0.005, 0, 0.005),
    "unwrap": ("choice", "auto", ("auto", "always", "never")),
    "max_stretch": ("positive", 4.0),
    "unwrap_angle_deg": ("number", 66, 1, 89),
    "island_margin": ("number", 0.004, 0, 0.25),
    "texels_per_meter": ("positive", 1024),
    "min_texture_size": ("int", 256, 16, 8192),
    "max_texture_size": ("int", 2048, 16, 8192),
    "texture_size": ("int?", None, 16, 8192),
    "bake_samples": ("int", 16, 1, 4096),
    "ao_samples": ("int", 128, 1, 4096),
    "bake_seed": ("int", 0, 0, 2147483647),
    "bake_margin": ("int", 16, 0, 64),
    "cage_extrusion": ("number", 0.02, 0, 1),
    "max_ray_distance": ("number", 0.05, 0, 10),
    "ao_distance": ("positive", 1.0),
    "transfer_roughness": ("bool", False),
    "transfer_metallic": ("bool", False),
    "roughness": ("number", 0.85, 0, 1),
    "metallic": ("number", 0.0, 0, 1),
    "delight": ("choice", "off", ("off", "ao", "sh")),
    "delight_strength": ("number", 1.0, 0, 1),
    "profile": ("path?", None),
    "strict_budget": ("bool", False),
    "logical_root": ("str?", None),
    "texture_formats": ("choice", "rgba8", ("rgba8", "bc")),
}


def _validate_relative_path(path, label):
    """AssetCook が扱える相対パスか、Windows の予約名も含めて調べる。"""
    if (not isinstance(path, str) or not path or path.startswith((" ", "/"))
            or any(not " " <= c <= "~" or c in '\\:*?"<>|' for c in path)):
        raise BakeError(f"{label} には Windows で使える印字可能な ASCII で、/ 区切りの相対パスを指定してください。")
    for part in path.split("/"):
        stem = part.partition(".")[0]
        if part in ("", ".", ".."):
            raise BakeError(f"{label} に空の区間、.、.. は使えません。")
        if part.endswith((".", " ")) or stem.endswith(" "):
            raise BakeError(f"{label} の各区間の末尾にピリオドや空白を付けず、拡張子の直前の空白も除いてください。")
        if re.fullmatch(r"CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|CLOCK\$|COM[1-9]|LPT[1-9]", stem.upper()):
            raise BakeError(f"{label} に Windows の予約名 {part} は使えません。")


def validate_bake_settings(settings, base_dir=None) -> dict:
    """ベイクの設定を正規化し、入力メッシュと解像度、光線の条件を検査する。"""
    result = rig_core.validate_fields("bake", settings, BAKE_FIELDS, base_dir)
    if (result["low"] is None) == (result["target_triangles"] is None):
        raise rig_core.SettingsError("low と target_triangles はどちらか一方だけを指定してください。")
    for key in ("min_texture_size", "max_texture_size", "texture_size"):
        size = result[key]
        if size is not None and size & (size - 1):
            raise rig_core.SettingsError(f"{key} は 2 のべき乗にしてください。")
    if result["min_texture_size"] > result["max_texture_size"]:
        raise rig_core.SettingsError("min_texture_size は max_texture_size 以下にしてください。")
    if 0 < result["max_ray_distance"] <= result["cage_extrusion"]:
        raise rig_core.SettingsError("max_ray_distance は 0 か、cage_extrusion より大きな値にしてください。")
    if result["logical_root"] is not None:
        try:
            _validate_relative_path(result["logical_root"], "logical_root")
        except BakeError as error:
            raise rig_core.SettingsError(str(error)) from None
    return result


# 緑の向きと焼き込まれた陰影の判定には仮の閾値を使う。
GREEN_MIN_NZ = 0.1
GREEN_MIN_SAMPLES = 16
GREEN_CORRELATION_THRESHOLD = 0.3
DELIGHT_AO_CORRELATION_THRESHOLD = 0.3
DELIGHT_UP_CORRELATION_THRESHOLD = 0.3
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


def _bounds(value):
    bounds = _array(value, "境界ボックス").astype(np.float64, copy=False)
    if bounds.shape != (2, 3) or (bounds[0] > bounds[1]).any():
        raise BakeError("境界ボックスは各軸の最小値と最大値を (2,3) の配列で指定してください。")
    return bounds


def bounds_deviation(high_bounds, low_bounds):
    """最小点と最大点の各軸のずれの最大値を、高密度メッシュの対角の長さで割る。"""
    high, low = _bounds(high_bounds), _bounds(low_bounds)
    diagonal = math.dist(*high)
    if not diagonal:
        raise BakeError("高密度メッシュの境界ボックスの対角の長さが 0 です。")
    return float(np.abs(high - low).max()) / diagonal


def bake_distances(low_bounds, cage_extrusion, max_ray_distance, ao_distance):
    """低ポリメッシュの対角に対する割合を、ケージの押し出し距離、光線の最大距離、AO 距離に直す。"""
    diagonal = math.dist(*_bounds(low_bounds))
    return diagonal * cage_extrusion, diagonal * max_ray_distance, diagonal * ao_distance


def texture_size_for(surface_area, uv_area, texels_per_meter, minimum, maximum):
    """面積と目標密度から、2 のべき乗に丸めた画像の一辺と実際の密度を返す。"""
    for value, label in ((surface_area, "3D の面積"), (uv_area, "UV の面積"), (texels_per_meter, "密度")):
        if (isinstance(value, bool) or not isinstance(value, Real)
                or not 0 < value <= sys.float_info.max):
            raise BakeError(f"{label}は正の有限の数にしてください。")
    # 面積の比を直接求めると、極端な縮尺であふれる。対数上の中点は大きい方に丸める。
    exponent = math.log2(texels_per_meter) + (math.log2(surface_area) - math.log2(uv_area)) / 2
    size = max(minimum, min(maximum, 2 ** math.floor(exponent + 0.5)))
    return size, size * math.sqrt(uv_area) / math.sqrt(surface_area)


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
    mean_vector = vectors.mean(axis=(0, 1), where=covered[..., None])
    stats["mean_vector_length"] = float(np.linalg.norm(mean_vector))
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
        # 1 + k * (AO - 1) を、k が 1 でも小さな AO が消えない順に計算する。
        denominator = (1 - k) + k * occlusion
        gain = 1.0 / np.maximum(denominator, sys.float_info.min)
        gain[denominator == 0] = 1.0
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


# glTF の材質を取り替えてもバッファや画像の解釈を変えてはいけない。
_ENCODING_EXTENSIONS = {
    "KHR_draco_mesh_compression", "EXT_meshopt_compression", "KHR_meshopt_compression",
    "KHR_mesh_quantization", "KHR_texture_basisu", "EXT_texture_webp", "EXT_texture_avif",
    "MSFT_texture_dds", "EXT_texture_ktx2", "KHR_texture_ktx2", "GOOGLE_texture_basis",
    "WEB3D_quantized_attributes", "EXT_texture_astc", "EXT_texture_jpegxl",
}
_REPLACED_FIELDS = {"materials", "textures", "images", "samplers"}
_EXPORT = "圧縮を切り、外部の .bin を使う glTF Separate で書き出してください。"
_STATIC = "変形を適用し、静的なメッシュだけを書き出してください。"


def _check_extensions(value, path="root", replaced=False):
    if isinstance(value, list):
        for index, item in enumerate(value):
            _check_extensions(item, f"{path}[{index}]", replaced)
    elif isinstance(value, dict):
        if "extensions" in value:
            names = rig.mapping(value["extensions"], f"{path}.extensions")
            for name in names:
                if name in _ENCODING_EXTENSIONS:
                    raise BakeError(f"{path} に符号化を変える拡張 {name} があります。{_EXPORT}")
                if not replaced:
                    raise BakeError(f"{path} に拡張 {name} があります。この拡張を無効にして書き出してください。")
        for key, item in value.items():
            _check_extensions(item, f"{path}.{key}", replaced or (path == "root" and key in _REPLACED_FIELDS))
    elif isinstance(value, float) and not math.isfinite(value):
        raise BakeError(f"{path} に有限でない値があります。値を有限の数に直して書き出してください。")


def _check_document(doc):
    if doc.get("extensionsRequired", []) != []:
        raise BakeError("extensionsRequired が空の配列ではありません。必須の拡張を外して書き出してください。")
    for name in rig.sequence(doc.get("extensionsUsed", []), "extensionsUsed"):
        if not isinstance(name, str) or name in _ENCODING_EXTENSIONS:
            raise BakeError(f"extensionsUsed に未対応の符号化 {name} があります。{_EXPORT}")
    _check_extensions(doc)
    for image in rig.objects(doc.get("images", []), "images"):
        uri = image.get("uri", "")
        if not isinstance(uri, str) or "\0" in uri:
            raise BakeError("image の URI が不正です。画像を別ファイルに書き出してください。")
        if uri.lstrip().lower().startswith("data:"):
            raise BakeError("image が data URI です。画像を別ファイルに書き出してください。")
    meshes = rig.objects(doc.get("meshes", []), "meshes")
    if len(meshes) != 1:
        raise BakeError("mesh が 1 つではありません。メッシュを 1 つにまとめて書き出してください。")
    mesh = meshes[0]
    primitives = rig.objects(mesh.get("primitives", []), "primitives")
    if len(primitives) != 1:
        raise BakeError("primitive が 1 つではありません。材質を 1 つにまとめて書き出してください。")
    primitive = primitives[0]
    mode = primitive.get("mode", 4)
    if type(mode) is not int or mode != 4:
        raise BakeError("primitive の mode が TRIANGLES ではありません。面を三角形にして書き出してください。")
    attributes = rig.mapping(primitive.get("attributes", {}), "attributes")
    for key in ("POSITION", "NORMAL", "TEXCOORD_0", "indices"):
        if key not in (primitive if key == "indices" else attributes):
            raise BakeError(f"primitive に {key} がありません。位置・法線・UV0・添字を含めて書き出してください。")
    nodes = rig.objects(doc.get("nodes", []), "nodes")
    if (rig.objects(doc.get("skins", []), "skins") or any("skin" in node for node in nodes)
            or any(key.startswith(("JOINTS_", "WEIGHTS_")) for key in attributes)):
        raise BakeError(f"skin またはスキニング用の属性があります。{_STATIC}")
    if "targets" in primitive or "weights" in mesh or any("weights" in node for node in nodes):
        raise BakeError(f"morph target またはその重みがあります。{_STATIC}")
    for animation in rig.objects(doc.get("animations", []), "animations"):
        for channel in rig.objects(animation.get("channels", []), "channels"):
            if rig.mapping(channel.get("target", {}), "target").get("path") == "weights":
                raise BakeError(f"morph target の重みを変えるアニメーションがあります。{_STATIC}")
    return primitive


def referenced_files(path):
    """取り込む glTF または GLB の JSON から、実在する外部バッファと画像を列挙する。"""
    path = Path(path)
    extension = path.suffix.lower()
    if extension not in (".gltf", ".glb"):
        return []
    try:
        if extension == ".glb":
            with path.open("rb") as file:
                magic, version, size, length, kind = struct.unpack("<4sIII4s", file.read(20))
                if (magic != b"glTF" or version != 2 or kind != b"JSON"
                        or length > size - 20 or size != os.fstat(file.fileno()).st_size):
                    raise BakeError(f"{path} の GLB ヘッダーか JSON の長さが不正です。")
                doc = common._parse_json(file.read(length).decode("utf-8"))
        else:
            doc = common.read_json(path)
        rig.mapping(doc, "glTF")
        files = []
        for key in ("buffers", "images"):
            for item in rig.objects(doc.get(key, []), key):
                if "uri" not in item:
                    continue
                uri = item["uri"]
                if not isinstance(uri, str) or not uri:
                    raise BakeError(f"{path} の {key} に不正な URI があります。")
                if uri[:5].lower() == "data:":
                    continue
                decoded = unquote(uri)
                if "\0" in decoded:
                    raise BakeError(f"{path} の {key} の URI にヌル文字があります。")
                source = path.parent / decoded
                if source.is_file():
                    files.append(source)
        return list(dict.fromkeys(files))
    except BakeError:
        raise
    except (rig.ReadError, common.ConfigError) as error:
        raise BakeError(f"{path} の参照先を確認できません。{error}") from None
    except (OSError, ValueError, RecursionError, struct.error):
        raise BakeError(f"{path} の参照先を読めません。ファイルと JSON の形式を確認してください。") from None


def _buffer_path(directory, buffer):
    uri = buffer.get("uri")
    if not isinstance(uri, str) or not uri:
        raise BakeError(f"buffer に外部ファイルの URI がありません。{_EXPORT}")
    if uri.lstrip().lower().startswith("data:"):
        raise BakeError(f"buffer が data URI です。{_EXPORT}")
    if (any(not part or part.endswith(".") for part in uri.split("/"))
            or any(c in "\\:%" or not "!" <= c <= "~" for c in uri) or not uri.lower().endswith(".bin")):
        raise BakeError(f"buffer の URI「{uri}」が不正です。空白・%・.. を使わず / 区切りの相対パスで .bin を書き出してください。")
    return directory / uri


class _StaticGltf(rig.Gltf):
    """外部ファイルを開く前に契約を調べ、必要な属性だけを Gltf で復号する。"""

    def __init__(self, path):
        if path.suffix.lower() != ".gltf":
            raise BakeError(f"GLB など .gltf 以外の形式は扱えません。{_EXPORT}")
        with path.open("rb") as file:
            if file.read(4) == b"glTF":
                raise BakeError(f"ファイルの内容が GLB です。{_EXPORT}")
        self.doc = rig.mapping(common.read_json(path), "glTF")
        self.primitive = _check_document(self.doc)
        buffers = rig.objects(self.doc.get("buffers", []), "buffers")
        if not buffers:
            raise BakeError(f"外部の buffer がありません。{_EXPORT}")
        self.paths = [_buffer_path(path.parent, item) for item in buffers]
        self.buffer_data = []
        for source, item in zip(self.paths, buffers):
            length = rig.integer(item["byteLength"], "buffer.byteLength")
            data = source.read_bytes()
            if not 0 < length <= len(data):
                raise BakeError(f"{source.name} の byteLength が不正です。{_EXPORT}")
            # 宣言長を超える末尾のパディングも書き出し時には保存する。
            self.buffer_data.append(memoryview(data)[:length])
        self.bufferViews = rig.objects(self.doc["bufferViews"], "bufferViews")
        self.views = [self.read_view(item) for item in self.bufferViews]
        self.accessors = rig.objects(self.doc["accessors"], "accessors")
        for item in self.accessors:
            if "sparse" in item or "bufferView" not in item:
                raise BakeError(f"sparse または bufferView のない accessor があります。{_EXPORT}")
            rig.entry(self.views, item["bufferView"], "accessor.bufferView")
            rig.integer(item.get("byteOffset", 0), "accessor.byteOffset")
            component = rig.integer(item["componentType"], "accessor.componentType")
            self.layout(component, item["type"])
            if (not 0 < rig.integer(item["count"], "accessor.count") <= 0xffffffff
                    or not isinstance(item.get("normalized", False), bool)):
                raise BakeError(f"accessor の count または normalized が不正です。{_EXPORT}")

    def attribute(self, key, index, kinds, vertex_count=None):
        item = rig.entry(self.accessors, index, key)
        view = self.bufferViews[item["bufferView"]]
        component = item["componentType"]
        normalized = item.get("normalized", False)
        offset = item.get("byteOffset", 0)
        size = self.layout(component, "SCALAR").size
        if key == "indices":
            valid = component in (5123, 5125) and not normalized and "byteStride" not in view
            if not valid or item["count"] % 3:
                raise BakeError("indices の型・配置または個数が不正です。16 か 32 ビットの符号なし整数で三角形ごとに 3 個ずつ並べて書き出してください。")
        else:
            valid = component == 5126 and not normalized
            if key in ("COLOR_0", "TEXCOORD_1") and normalized:
                valid = component in (5121, 5123)
            if vertex_count is not None and item["count"] != vertex_count:
                raise BakeError(f"{key} の個数が POSITION と異なります。頂点ごとに属性をそろえて書き出してください。")
            if "byteStride" in view and (not 4 <= view["byteStride"] <= 252 or view["byteStride"] % 4):
                raise BakeError(f"{key} の byteStride が不正です。4〜252 の 4 の倍数で書き出してください。")
        if not valid or item["type"] not in kinds:
            fmt = "符号なし整数" if key == "indices" else "32 ビット浮動小数点数"
            raise BakeError(f"{key} の accessor の型に対応していません。{fmt}の {' または '.join(kinds)} で書き出してください。")
        alignment = size if key == "indices" else 4
        if offset % alignment or (view.get("byteOffset", 0) + offset) % size:
            raise BakeError(f"{key} の byteOffset が不正です。先頭を {alignment} バイト境界にそろえて書き出してください。")
        values = np.asarray(self.read_accessor(item))
        if not np.isfinite(values).all():
            raise BakeError(f"{key} に有限でない値があります。頂点の値を直して書き出してください。")
        return values


def _local_matrix(node):
    def vector(key, default):
        values = node.get(key, default)
        if (not isinstance(values, list) or len(values) != len(default)
                or any(type(v) not in (int, float) or not math.isfinite(v) for v in values)):
            raise BakeError(f"node の {key} が不正です。変換を適用して書き出してください。")
        return np.asarray(values, dtype=np.float64)

    if "matrix" in node:
        if node.keys() & {"translation", "rotation", "scale"}:
            raise BakeError("node に matrix と個別の変換が混在しています。変換を 1 つの行列にまとめて書き出してください。")
        return vector("matrix", [0] * 16).reshape(4, 4).T
    rotation = vector("rotation", [0, 0, 0, 1])
    maximum = np.abs(rotation).max()
    if not maximum:
        raise BakeError("node の rotation の長さが 0 です。回転を適用して書き出してください。")
    rotation /= maximum
    x, y, z, w = rotation / np.linalg.norm(rotation)
    matrix = np.eye(4)
    matrix[:3, 3] = vector("translation", [0, 0, 0])
    matrix[:3, :3] = np.array([
        [1 - 2*(y*y + z*z), 2*(x*y - z*w), 2*(x*z + y*w)],
        [2*(x*y + z*w), 1 - 2*(x*x + z*z), 2*(y*z - x*w)],
        [2*(x*z - y*w), 2*(y*z + x*w), 1 - 2*(x*x + y*y)],
    ]) * vector("scale", [1, 1, 1])
    return matrix


def _mesh_matrix(doc):
    if "nodes" not in doc:
        return np.eye(4)
    nodes = doc["nodes"]
    parents = [None] * len(nodes)
    for index, node in enumerate(nodes):
        for child in rig.sequence(node.get("children", []), "children"):
            rig.entry(nodes, child, "children")
            if parents[child] is not None:
                raise BakeError("node の親子関係が重複しています。各子の親が 1 つになるように書き出してください。")
            parents[child] = index

    # 親が一意なので、すべての根からたどって届かない部分にだけ循環がある。
    roots = {i for i, parent in enumerate(parents) if parent is None}
    active = roots
    if "scenes" in doc or "scene" in doc:
        scenes = rig.objects(doc.get("scenes", []), "scenes")
        scene = rig.entry(scenes, doc.get("scene", 0), "scene")
        active = set()
        for index in rig.sequence(scene.get("nodes", []), "scene.nodes"):
            rig.entry(nodes, index, "scene.nodes")
            if index not in roots:
                raise BakeError("scene の直下に親のある node があります。最上位の node だけを scene に登録してください。")
            active.add(index)
    pending = [(index, index in active) for index in roots]
    visited = 0
    selected = None
    while pending:
        index, visible = pending.pop()
        visited += 1
        node = nodes[index]
        if visible and "mesh" in node:
            rig.entry(doc["meshes"], node["mesh"], "node.mesh")
            if selected is not None:
                raise BakeError("既定のシーンで同じ mesh を参照する node が複数あります。メッシュを 1 回だけ配置して書き出してください。")
            selected = index
        pending.extend((child, visible) for child in node.get("children", []))
    if visited != len(nodes):
        raise BakeError("node の親子関係が循環しています。循環を解消して書き出してください。")
    chain = []
    while selected is not None:
        chain.append(nodes[selected])
        selected = parents[selected]
    matrix = np.eye(4)
    for node in reversed(chain):
        matrix = matrix @ _local_matrix(node)
    return matrix


def _transform(matrix, triangles, positions, normals):
    linear = matrix[:3, :3]
    positions = positions @ linear.T + matrix[:3, 3]
    if not np.isfinite(matrix).all() or np.abs(positions).max() > np.finfo(np.float32).max:
        raise BakeError("node の変換後の位置が表現範囲を超えます。位置や倍率を小さくして書き出してください。")
    # GltfNodeTransform と同じく、余因子行列から逆転置と行列式を求める。
    a, b, c = linear
    cofactors = np.array([np.cross(b, c), np.cross(c, a), np.cross(a, b)])
    determinant = np.sum(a * cofactors[0])
    if not math.isfinite(determinant) or determinant == 0:
        raise BakeError("node の変換に逆行列がありません。各軸の倍率を有限の 0 以外の値にして書き出してください。")
    if not np.array_equal(linear, np.eye(3)):
        nonzero = normals.any(axis=1)
        normals = normals @ (cofactors / determinant).T
        lengths = np.hypot.reduce(normals, axis=1)
        if not np.isfinite(lengths).all() or np.any(nonzero & (lengths == 0)):
            raise BakeError("node の変換後の法線が不正です。倍率を見直して書き出してください。")
        np.divide(normals, lengths[:, None], out=normals, where=lengths[:, None] > 0)
    # ExtractMesh が頂点順を反転し、負の行列式では BakeMeshNodeTransform が再度反転する。
    if determinant > 0:
        triangles = triangles[:, [0, 2, 1]]
    return triangles, positions.astype(np.float32), normals.astype(np.float32)


def _load_static(path):
    try:
        model = _StaticGltf(path)
        primitive = model.primitive
        attrs = primitive["attributes"]
        for key, index in attrs.items():
            rig.entry(model.accessors, index, key)
        positions = model.attribute("POSITION", attrs["POSITION"], ("VEC3",))
        count = len(positions)
        normals = model.attribute("NORMAL", attrs["NORMAL"], ("VEC3",), count)
        uvs = model.attribute("TEXCOORD_0", attrs["TEXCOORD_0"], ("VEC2",), count)
        for key, types in (("TANGENT", ("VEC4",)), ("COLOR_0", ("VEC3", "VEC4")), ("TEXCOORD_1", ("VEC2",))):
            if key in attrs:
                model.attribute(key, attrs[key], types, count)
        triangles = model.attribute("indices", primitive["indices"], ("SCALAR",)).reshape(-1, 3)
        if triangles.max() >= count:
            raise BakeError("indices に範囲外の頂点番号があります。頂点と添字をまとめて書き出してください。")
        with np.errstate(over="raise", invalid="raise", divide="raise"):
            try:
                matrix = _mesh_matrix(model.doc)
            except rig.ReadError as error:
                raise BakeError(f"{str(error).rstrip('。')}。シーンとノードの参照を直して書き出してください。") from None
            triangles, positions, normals = _transform(matrix, triangles, positions, normals)
        return model, (triangles, positions, normals, uvs)
    except BakeError:
        raise
    except (rig.ReadError, common.ConfigError) as error:
        raise BakeError(f"{str(error).rstrip('。')}。{_EXPORT}") from None
    except OSError as error:
        raise BakeError(f"入力ファイル {error.filename} を読めません。{_EXPORT}") from None
    except KeyError as error:
        raise BakeError(f"glTF に必須の {error.args[0]} がありません。{_EXPORT}") from None
    except FloatingPointError:
        raise BakeError("node の変換が計算できる範囲を超えました。倍率や位置を見直して書き出してください。") from None
    except (TypeError, ValueError, OverflowError, RecursionError):
        raise BakeError(f"glTF の構造または数値が不正です。{_EXPORT}") from None


def load_geometry(path):
    """cook 時の頂点順で三角形の添字 (T,3)、位置・法線 (N,3)、UV0 (N,2) を返す。"""
    return _load_static(Path(path))[1]


def _replace_material(doc, primitive, name):
    material = {}
    if "material" in primitive:
        try:
            materials = rig.objects(doc.get("materials", []), "materials")
            original = rig.entry(materials, primitive["material"], "material")
        except rig.ReadError:
            raise BakeError("primitive の材質参照が不正です。材質を割り当て直して書き出してください。") from None
        for key, kind in (("name", str), ("doubleSided", bool)):
            if key in original:
                if not isinstance(original[key], kind):
                    raise BakeError(f"材質の {key} が不正です。材質の設定を直して書き出してください。")
                material[key] = original[key]
    primitive.update(mode=4, material=0)
    doc.pop("extensionsUsed", None)
    doc.pop("extensionsRequired", None)
    doc.pop("samplers", None)
    doc["images"] = [{"uri": f"tex/{name}_{role}.png"} for role in ("albedo", "arm", "normal")]
    doc["textures"] = [{"source": index} for index in range(3)]
    material["pbrMetallicRoughness"] = {
        "baseColorFactor": [1, 1, 1, 1], "metallicFactor": 1, "roughnessFactor": 1,
        "baseColorTexture": {"index": 0, "texCoord": 0},
        "metallicRoughnessTexture": {"index": 1, "texCoord": 0},
    }
    material["occlusionTexture"] = {"index": 1, "texCoord": 0}
    material["normalTexture"] = {"index": 2, "texCoord": 0}
    doc["materials"] = [material]


def _validate_asset_name(name):
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]*", name):
        raise BakeError("資産名が不正です。英数字か _ で始め、半角英数字と _ . - だけを使ってください。")


_TEXTURE_FORMATS = {
    "rgba8": {
        "albedo": "nvtex.v0.rgba8.srgb",
        "normal": "nvtex.v0.rgba8.linear",
        "arm": "nvtex.v0.rgba8.linear",
    },
    "bc": {
        "albedo": "nvtex.v0.2.bc7.srgb",
        "normal": "nvtex.v0.2.bc5.linear",
        "arm": "nvtex.v0.2.bc7.linear",
    },
}


def asset_set_spec(name, logical_root=None, texture_formats="rgba8") -> dict:
    """出力先を --source-root に指定する AssetCook の spec v2 を組み立てる。

    現在の --asset-set は BC 形式を受け付けない。画像を一括で処理する場合は rgba8 を使う。
    """
    _validate_asset_name(name)
    _validate_relative_path(name, "資産名")
    if logical_root is None:
        logical_root = f"Models/Generated/{name}"
    _validate_relative_path(logical_root, "logical_root")
    if not isinstance(texture_formats, str) or texture_formats not in _TEXTURE_FORMATS:
        raise BakeError("texture_formats は rgba8 か bc にしてください。")

    def entry(kind, source, asset_format, entry_type, extension):
        logical = f"{logical_root}/{source}"
        return {
            "kind": kind,
            "logical_path": logical,
            "source_path": source,
            "format": asset_format,
            "package_name": Path(source).stem + ".nvpkg",
            "entry_name": logical.rsplit(".", 1)[0] + extension,
            "entry_type": entry_type,
        }

    assets = [entry("model", f"{name}.gltf", "nvmesh.v0.mesh3d.pnt.u32.clustered", "Msh0", ".nvmesh")]
    for role, texture_format in _TEXTURE_FORMATS[texture_formats].items():
        assets.append(entry("texture", f"tex/{name}_{role}.png", texture_format, "Tex0", ".nvtex"))
    return {
        "version": 2,
        "name": name,
        "package_root": f"Cooked/Generated/{name}",
        "default_variant": "default",
        "assets": assets,
    }


def _prepare_gltf(path, name, out_dir, extra_inputs=(), extra_outputs=()):
    _validate_asset_name(name)
    path, out_dir = Path(path), Path(out_dir)
    model, geometry = _load_static(path)
    doc = model.doc
    target = out_dir / f"{name}.gltf"
    buffers = [out_dir / (f"{name}.bin" if len(model.paths) == 1 else f"{name}_{i}.bin")
               for i in range(len(model.paths))]
    inputs = [path, *model.paths, *extra_inputs]
    for image in doc.get("images", []):
        if image.get("uri"):
            inputs.append(path.parent / unquote(image["uri"]))
    _replace_material(doc, model.primitive, name)
    for item, dest in zip(doc["buffers"], buffers):
        item["uri"] = dest.name
    try:
        # PNG を保存する前に、JSON の書き出しと、別名のリンクを含む入出力の重複を検査する。
        common.canonical_json_bytes(doc)
        existing = set()
        for dest in [target, *buffers, *extra_outputs]:
            if not dest.exists():
                continue
            if not dest.is_file():
                raise BakeError(f"出力先 {dest} はファイルではありません。")
            for source in inputs:
                if source.exists() and dest.samefile(source):
                    raise BakeError(f"出力先 {dest} が入力 {source} と同じファイルです。")
            if any(dest.samefile(other) for other in existing):
                raise BakeError(f"出力 {dest} が別の出力と同じファイルを指しています。")
            existing.add(dest)
    except BakeError:
        raise
    except (OSError, ValueError, RecursionError) as error:
        raise BakeError("glTF の内容と入出力のパスを確認してください。") from error
    return model, geometry, target, buffers


def _save_gltf(model, target, buffers):
    out_dir = target.parent
    try:
        out_dir.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=out_dir) as directory:
            stage = Path(directory)
            common.write_json(stage / target.name, model.doc)
            for dest, data in zip(buffers, model.buffer_data):
                (stage / dest.name).write_bytes(data.obj)
            for dest in [*buffers, target]:
                (stage / dest.name).replace(dest)
    except (OSError, ValueError) as error:
        raise BakeError(f"{target} を保存できません。出力先の空き容量と書き込み権限を確認してください。") from error


def rewrite_gltf(path, name, out_dir):
    """静的モデルと外部バッファを保存し、出力した .gltf のパスを返す。PNG は参照だけを作る。"""
    model, _, target, buffers = _prepare_gltf(path, name, out_dir)
    _save_gltf(model, target, buffers)
    return target


def texture_bytes(image_sizes):
    """各画像の (幅, 高さ) から、全ミップを含む RGBA8 の総バイト数を求める。"""
    total = 0
    try:
        for width, height in image_sizes:
            if any(isinstance(n, bool) or not isinstance(n, Integral) or n <= 0 for n in (width, height)):
                raise ValueError
            width, height = int(width), int(height)
            while True:
                total += 4 * width * height
                if width == height == 1:
                    break
                width, height = max(1, width // 2), max(1, height // 2)
    except (TypeError, ValueError):
        raise BakeError("各画像の大きさは正の整数の組（幅、高さ）で指定してください。") from None
    return total


# 実測に基づく調整前の仮の予算。
DEFAULT_PROFILE = {
    "name": "prop",
    "max_triangles": None,
    "max_texture_bytes": texture_bytes([(2048, 2048)] * 3),
    "min_uv_coverage": 0.6,
    "max_stretch": None,
}


def budget_profile(overrides=None):
    """指定した欄だけを既定の予算に上書きし、検査済みの辞書を返す。"""
    profile = DEFAULT_PROFILE.copy()
    if overrides is not None:
        if not isinstance(overrides, dict):
            raise BakeError("予算のプロファイルは辞書で指定してください。")
        for key, value in overrides.items():
            if key not in profile:
                raise BakeError(f"予算に未知の鍵 {key} があります。")
            profile[key] = value
    if not isinstance(profile["name"], str) or not profile["name"].strip():
        raise BakeError("name は空白以外の文字を含む名前にしてください。")
    for key in ("max_triangles", "max_texture_bytes"):
        value = profile[key]
        if value is None and key == "max_triangles":
            continue
        if isinstance(value, bool) or not isinstance(value, Integral) or value <= 0:
            raise BakeError(f"{key} は正の整数で指定してください。")
        profile[key] = int(value)
    profile["min_uv_coverage"] = _unit_number(profile["min_uv_coverage"], "min_uv_coverage")
    value = profile["max_stretch"]
    if value is not None:
        if (isinstance(value, bool) or not isinstance(value, Real)
                or not 0 < value <= sys.float_info.max):
            raise BakeError("max_stretch は正の有限の数か null で指定してください。")
        profile["max_stretch"] = float(value)
    return profile


def _rasterize_uv(corners, shape, corner_normals=None):
    """画像の大きさに合わせて UV を区切り、被覆と必要な場合だけ頂点法線を補間する。"""
    # 大きな三角形でも重心座標の一時配列が画像全体の大きさにならないようにする。
    height, width = shape
    if not (1 <= height <= 8192 and 1 <= width <= 8192):
        raise BakeError("被覆の幅と高さは 1〜8192 にしてください。")
    mask = np.zeros(shape, dtype=bool)
    normals = None if corner_normals is None else np.zeros((*shape, 3), dtype=np.float32)
    tile = min(max(shape), 512)
    pixels = corners * (width, height)
    lower = pixels.min(axis=1)
    upper = pixels.max(axis=1)
    for y in range(0, height, tile):
        for x in range(0, width, tile):
            selected = ((lower[:, 0] <= x + tile) & (upper[:, 0] >= x)
                        & (lower[:, 1] <= y + tile) & (upper[:, 1] >= y))
            if not selected.any():
                continue
            local = (pixels[selected] - (x, y)) / tile
            count = len(local)
            smooth = np.empty((count, 3, 0)) if normals is None else corner_normals[selected]
            values, _, covered = fur_maps_core.rasterize(
                local, np.ones(count, bool), tile, smooth, np.zeros((count, 3), np.int64))
            area = mask[y:y + tile, x:x + tile]
            h, w = area.shape
            area[:] = covered[:h, :w]
            if normals is not None:
                normals[y:y + h, x:x + w] = values[:h, :w]
    return mask, normals


def measure_budget(triangles, positions, uvs, image_sizes, resolution):
    """三角形・位置・UV0 と画像の寸法から、予算の測定値と被覆マスクを返す。"""
    if (isinstance(resolution, bool) or not isinstance(resolution, Integral)
            or not 1 <= resolution <= 8192):
        raise BakeError("被覆の解像度は 1〜8192 の整数で指定してください。")
    return _measure_budget(triangles, positions, uvs, image_sizes, (int(resolution),) * 2)


def _triangle_indices(triangles, count):
    try:
        return fur_maps_core._index_array(triangles, count, "三角形の添字")
    except fur_maps_core.FurMapsError as error:
        raise BakeError(str(error)) from None


_UV_RANGE_ERROR = "面積またはストレッチが計算できる範囲を超えました。位置と UV0 の値を確認してください。"


def _uv_mask(corners, shape):
    try:
        with np.errstate(over="raise", invalid="raise", divide="raise"):
            mask, _ = _rasterize_uv(corners, shape)
    except FloatingPointError:
        raise BakeError(_UV_RANGE_ERROR) from None
    return mask


def uv_coverage(triangles, uvs, shape):
    """三角形の添字と UV0 から (高さ, 幅) の真偽値の被覆マスクを返す。"""
    uvs = _array(uvs, "UV0").astype(np.float64, copy=False)
    if uvs.ndim != 2 or uvs.shape[1] != 2:
        raise BakeError("UV0 は (N,2) の配列で指定してください。")
    if (not isinstance(shape, (tuple, list)) or len(shape) != 2
            or any(isinstance(n, bool) or not isinstance(n, Integral) for n in shape)):
        raise BakeError("被覆の大きさは (高さ, 幅) の整数の組で指定してください。")
    corners = uvs[_triangle_indices(triangles, len(uvs))]
    return _uv_mask(corners, tuple(map(int, shape)))


def _measure_uv(triangles, positions, uvs):
    """被覆を描かずに面積と UV の状態を測る。面積は外積から求めた 2 倍の値で扱う。"""
    positions = _array(positions, "位置").astype(np.float64, copy=False)
    uvs = _array(uvs, "UV0").astype(np.float64, copy=False)
    if positions.ndim != 2 or positions.shape[1] != 3 or uvs.shape != (len(positions), 2):
        raise BakeError("位置は (N,3)、UV0 は (N,2) の配列で指定してください。")
    indices = _triangle_indices(triangles, len(positions))
    points, corners = positions[indices], uvs[indices]
    try:
        with np.errstate(over="raise", invalid="raise", divide="raise"):
            cross = np.cross(points[:, 1] - points[:, 0], points[:, 2] - points[:, 0])
            area = np.hypot.reduce(cross, axis=1)
            a, b = corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0]
            uv_area = np.abs(a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0])
            valid = uv_area > 0
            stretch = 0.0
            total_area = area.sum()
            total_uv_area = uv_area.sum()
            if valid.any() and total_area > 0:
                stretch = float((area[valid] / uv_area[valid]).max() / (total_area / total_uv_area))
    except FloatingPointError:
        raise BakeError(_UV_RANGE_ERROR) from None
    # 境界上の頂点が丸め誤差で画像の外と判定されるのを防ぐ。
    outside = ((corners < -1e-6) | (corners > 1 + 1e-6)).any(axis=(1, 2))
    return {
        "triangles": len(indices),
        "degenerate_triangles": int((area == 0).sum()),
        "surface_area": float(total_area / 2),
        "uv_area": float(total_uv_area / 2),
        "max_stretch": stretch,
        "uv_outside_triangles": int(outside.sum()),
        "zero_uv_triangles": int(((area > 0) & ~valid).sum()),
    }, corners, valid


def _overlap_on_axes(first, second):
    """first の各辺に垂直な軸で、両方向に 1e-5 を超えて食い込む組を返す。"""
    tolerance = 1e-5
    edges = np.roll(first, -1, axis=1) - first
    axes = np.stack((-edges[..., 1], edges[..., 0]), axis=-1)
    axes /= np.hypot(axes[..., 0], axes[..., 1])[..., None]
    # 各辺を原点とすると、自分の三角形の射影は 0 と対頂点の高さの間になる。
    height = np.einsum("ijk,ijk->ij", np.roll(first, 1, axis=1) - first, axes)
    distances = np.einsum("ijkl,ijl->ijk", second[:, None] - first[:, :, None], axes)
    return ((distances.max(axis=2) - np.minimum(height, 0) > tolerance)
            & (np.maximum(height, 0) - distances.min(axis=2) > tolerance)).all(axis=1)


def _has_uv_overlap(corners):
    """外接矩形を階層化し、矩形が交わる組だけを小分けにして分離軸で調べる。"""
    count = len(corners)
    if count < 2:
        return False
    # 全て同じ UV なら、許容幅より薄い場合も 1 組で判定が決まる。
    if (corners == corners[0]).all():
        return bool(_overlap_on_axes(corners[:1], corners[:1])[0])
    # 葉の数を 2 のべき乗にそろえ、余った葉は空の矩形にする。
    size = 1 << (count - 1).bit_length()
    lower = np.full((size, 2), np.inf)
    upper = np.full((size, 2), -np.inf)
    lower[:count] = corners.min(axis=1)
    upper[:count] = corners.max(axis=1)
    centers = np.full((size, 2), np.inf)
    centers[:count] = lower[:count] * 0.5 + upper[:count] * 0.5

    # U と V を交互に使い、各まとまりを中心座標の中央値で二分する。
    order = np.arange(size)
    width, axis = size, 0
    while width > 2:
        groups = order.reshape(-1, width)
        split = np.argpartition(centers[groups, axis], width // 2, axis=1)
        order = np.take_along_axis(groups, split, axis=1).ravel()
        width //= 2
        axis = 1 - axis
    levels = [(lower[order], upper[order])]
    while len(levels[-1][0]) > 1:
        lo, hi = levels[-1]
        levels.append((np.minimum(lo[::2], lo[1::2]), np.maximum(hi[::2], hi[1::2])))

    def intersects(level, left, right):
        lo, hi = levels[level]
        # 同じ枝の中も調べる。葉では自分自身を除き、どの階層でも逆順の組は調べない。
        keep = left <= right if level else left < right
        keep &= (lo[left] < hi[right]).all(axis=1) & (lo[right] < hi[left]).all(axis=1)
        left, right = left[keep], right[keep]
        if not len(left):
            return False
        if not level:
            a, b = corners[order[left]], corners[order[right]]
            return bool((_overlap_on_axes(a, b) & _overlap_on_axes(b, a)).any())
        # 全ての矩形が重なっていても、子の組を一度に 16384 組までしか作らない。
        for start in range(0, len(left), 4096):
            a = left[start:start + 4096, None] * 2 + [0, 0, 1, 1]
            b = right[start:start + 4096, None] * 2 + [0, 1, 0, 1]
            if intersects(level - 1, a.ravel(), b.ravel()):
                return True
        return False

    root = np.array([0])
    return intersects(len(levels) - 1, root, root)


def unwrap_reasons(triangles, positions, uvs, max_stretch):
    """UV を展開し直す理由のリストと測定値の辞書を返す。UV がなければ辞書は空になる。"""
    if uvs is None:
        return ["missing_uv"], {}
    metrics, corners, valid = _measure_uv(triangles, positions, uvs)
    reasons = []
    if metrics["max_stretch"] > max_stretch:
        reasons.append("stretch")
    if metrics["uv_outside_triangles"]:
        reasons.append("outside_uv")
    if metrics["zero_uv_triangles"]:
        reasons.append("zero_uv")
    if _has_uv_overlap(corners[valid]):
        reasons.append("overlap")
    return reasons, metrics


def _measure_budget(triangles, positions, uvs, image_sizes, shape, mask=None):
    metrics, corners, valid = _measure_uv(triangles, positions, uvs)
    byte_count = texture_bytes(image_sizes)
    if mask is None:
        mask = _uv_mask(corners[valid], shape)
    return {
        "triangles": metrics["triangles"],
        "degenerate_triangles": metrics["degenerate_triangles"],
        "texture_bytes": byte_count,
        "uv_coverage": float(mask.mean()),
        "max_stretch": metrics["max_stretch"],
        "uv_outside_triangles": metrics["uv_outside_triangles"],
        # 予算の記録では 3D 側も面積が 0 の三角形を含める。
        "zero_uv_triangles": int((~valid).sum()),
    }, mask


def compare_budget(metrics, profile=None):
    """予算を外れた項目と UV の問題を、項目名・測定値・限度の辞書のリストで返す。"""
    limits = budget_profile(profile)
    warnings = []
    for key, limit in (("triangles", limits["max_triangles"]),
                       ("texture_bytes", limits["max_texture_bytes"]),
                       ("uv_coverage", limits["min_uv_coverage"]),
                       ("max_stretch", limits["max_stretch"]),
                       ("uv_outside_triangles", 0), ("zero_uv_triangles", 0)):
        value = metrics[key]
        if limit is not None and (value < limit if key == "uv_coverage" else value > limit):
            warnings.append({"metric": key, "value": value, "limit": limit})
    return warnings


def _read_map(value, role, inputs, sources):
    """ファイルは入力一覧へ加え、直接渡された配列は形式と画素のハッシュを残す。"""
    if isinstance(value, (str, os.PathLike)):
        inputs.append(Path(value))
        sources[role] = os.fspath(value)
        image = read_png(value)
        return image if role in ("albedo", "normal") else image[..., 0]
    if np.isscalar(value):
        sources[role] = _unit_number(value, role)
        return sources[role]
    image = _array(value, role)
    sources[role] = {"shape": list(image.shape), "dtype": image.dtype.str,
                     "sha256": common.sha256_bytes(np.ascontiguousarray(image))}
    return image


def _arm_shape(channels, default):
    shape = None
    for role, value in channels.items():
        if np.isscalar(value):
            continue
        if value.ndim != 2 or (shape is not None and shape != value.shape):
            raise BakeError("AO・粗さ・金属度の画像は同じ大きさの (H,W) で指定してください。")
        if value.dtype != np.uint8:
            _unit_image(value, role)
        shape = value.shape
    return shape or default


def _ao_for_delight(ao, mask, shape):
    if np.isscalar(ao):
        return np.broadcast_to(ao, shape)
    if ao.shape == shape:
        return ao
    # アルベドのテクセル中心に最も近い AO を使う。島の外の黒は遮蔽に含めない。
    y, x = [((np.arange(n) + 0.5) * m / n).astype(np.intp) for n, m in zip(shape, ao.shape)]
    index = np.ix_(y, x)
    return np.where(mask[index] > 0, ao[index], 255 if ao.dtype == np.uint8 else 1.0)


def bake(gltf, name, out_dir, albedo, normal, *, ao=1.0, roughness=0.85, metallic=0.0,
         coverage=None, profile="prop", delight_mode="off", delight_strength=1.0, seed=0, device=None,
         sources=(), details=None):
    """焼いた画像の配列または PNG のパスからモデルと画像を仕上げ、保存した記録を返す。

    sources の元資産とその外部参照のパスとハッシュは inputs に、details の辞書は blender に記録する。
    """
    start = previous = perf_counter()
    seconds = {}

    def finish(stage):
        nonlocal previous
        now = perf_counter()
        seconds[stage] = now - previous
        previous = now

    if isinstance(seed, bool) or not isinstance(seed, Integral):
        raise BakeError("シードは整数で指定してください。")
    if device is not None and (not isinstance(device, str) or not device.strip()):
        raise BakeError("デバイスには空でない名前を指定してください。")
    if not isinstance(delight_mode, str) or delight_mode not in ("off", "ao", "sh"):
        raise BakeError("デライトの方式は off・ao・sh のいずれかで指定してください。")
    strength = _unit_number(delight_strength, "AO 補正の強さ")
    if details is not None and not isinstance(details, dict):
        raise BakeError("details は辞書で指定してください。")
    inputs = [Path(path) for path in sources]
    references = [ref for path in inputs for ref in referenced_files(path)]
    inputs = list(dict.fromkeys([*inputs, *references]))
    if isinstance(profile, (str, os.PathLike)):
        if profile == "prop":
            profile = {}
        else:
            inputs.append(Path(profile))
            profile = common.read_json(profile)
            if not isinstance(profile, dict):
                raise BakeError("予算の JSON はオブジェクトで指定してください。")
    limits = budget_profile(profile)
    map_sources = {}
    albedo = _read_map(albedo, "albedo", inputs, map_sources)
    normal = _read_map(normal, "normal", inputs, map_sources)
    if (np.isscalar(albedo) or albedo.ndim != 3 or albedo.shape[2] not in (3, 4)
            or albedo.dtype != np.uint8):
        raise BakeError("アルベドは RGB または RGBA の uint8 画像で指定してください。")
    if np.isscalar(normal) or normal.ndim != 3 or normal.shape[2] not in (3, 4):
        raise BakeError("法線マップは RGB または RGBA で指定してください。")
    normal = normal[..., :3]
    if normal.dtype != np.uint8:
        _unit_image(normal, "法線マップ")
    channels = {role: _read_map(value, role, inputs, map_sources)
                for role, value in (("ao", ao), ("roughness", roughness), ("metallic", metallic))}
    shape = albedo.shape[:2]
    shapes = {"albedo": shape, "arm": _arm_shape(channels, shape), "normal": normal.shape[:2]}
    if coverage is not None:
        coverage = _read_map(coverage, "coverage", inputs, map_sources)
        if any(size != shape for size in shapes.values()):
            raise BakeError("被覆マスクを指定するときはすべての画像の幅と高さをそろえてください。")
        coverage = _coverage(coverage, shape)

    out_dir = Path(out_dir)
    paths = {role: out_dir / "tex" / f"{name}_{role}.png" for role in shapes}
    record_path = out_dir / "bake_record.json"
    model, geometry, target, buffers = _prepare_gltf(
        gltf, name, out_dir, inputs, [*paths.values(), record_path])
    config = {"name": name, "maps": map_sources, "profile": limits, "delight": delight_mode,
              "delight_strength": strength, "seed": int(seed), "device": device}
    version = common.blender_version() if "bpy" in sys.modules else None
    record = common.make_record("bake", [gltf, *model.paths, *inputs], config, [], blender_version=version)
    if details is not None:
        record["blender"] = details
    finish("validate")

    triangles, positions, normals, uvs = geometry
    corners = uvs[triangles].astype(np.float64)
    uv_mask, object_normals = _rasterize_uv(corners, shape, normals[triangles])
    masks = {shape: uv_mask if coverage is None else coverage}
    for size in set(shapes.values()):
        if size not in masks:
            masks[size], _ = _rasterize_uv(corners, size)
        _coverage(masks[size], size)
    arm_mask = masks[shapes["arm"]]
    finish("coverage")

    occlusion = _ao_for_delight(channels["ao"], arm_mask, shape)
    corrected, lighting = delight(albedo, occlusion, object_normals, masks[shape],
                                  mode=delight_mode, k=strength)
    del object_normals, occlusion
    lighting.update(mode=delight_mode, strength=strength)
    finish("delight")
    images = {"albedo": dilate(corrected, masks[shape], srgb=True)}
    for role, value in channels.items():
        if not np.isscalar(value):
            channels[role] = dilate(value[..., None], arm_mask)[..., 0]
    finish("dilate")
    images["normal"], normal_stats = normalize_normals(normal, masks[shapes["normal"]])
    finish("normal")
    images["arm"] = pack_arm(**channels, shape=shapes["arm"])
    finish("pack_arm")
    stats = {}
    for role, size in shapes.items():
        mask = masks[size]
        stats[role] = {"width": size[1], "height": size[0], "coverage": float((mask > 0).mean()),
                       **map_stats(images[role], mask)}
    stats["normal"].update(normal_stats)
    finish("statistics")

    for role, path in paths.items():
        write_png(path, images[role])
    finish("png")
    _save_gltf(model, target, buffers)
    finish("gltf")
    sizes = [(w, h) for h, w in shapes.values()]
    metrics, _ = _measure_budget(triangles, positions, uvs, sizes, shape, uv_mask)
    warnings = compare_budget(metrics, limits)
    finish("budget")
    record.update(outputs=[common.path_entry(path) for path in [target, *buffers, *paths.values()]],
                  metrics=metrics, maps=stats, delight=lighting, seed=int(seed), device=device,
                  budget={"profile": limits, "warnings": warnings}, seconds=seconds)
    finish("record")
    seconds["total"] = previous - start
    common.write_record(record_path, record)
    return record


class _ArgumentParser(argparse.ArgumentParser):
    def error(self, message):
        self.print_usage(sys.stderr)
        raise BakeError("引数が正しくありません。--help で必須の引数と指定できる値を確認してください。")


def _channel_arg(value):
    try:
        return float(value)
    except ValueError:
        return Path(value)


def main(argv=None):
    """PNG と glTF を処理し、予算超過で失敗させる場合も記録を残す。"""
    parser = _ArgumentParser(description="焼いた画像と低ポリメッシュを AssetCook 向けに仕上げる。",
                             add_help=False, allow_abbrev=False)
    parser._optionals.title = "オプション"
    parser.add_argument("-h", "--help", action="help", help="使い方を表示して終了する")
    parser.add_argument("--gltf", required=True, help="外部バッファを使う入力 .gltf")
    parser.add_argument("--name", required=True, help="資産名")
    parser.add_argument("--out", required=True, metavar="DIR", help="出力先")
    parser.add_argument("--albedo", required=True, metavar="PNG", help="アルベド")
    parser.add_argument("--normal", required=True, metavar="PNG", help="接空間の法線")
    parser.add_argument("--ao", type=_channel_arg, default=1.0, help="環境遮蔽の PNG または定数（既定 1）")
    parser.add_argument("--roughness", type=_channel_arg, default=0.85, help="粗さの PNG または定数（既定 0.85）")
    parser.add_argument("--metallic", type=_channel_arg, default=0.0, help="金属度の PNG または定数（既定 0）")
    parser.add_argument("--coverage", metavar="PNG", help="被覆マスク（省略時は UV0 から計算）")
    parser.add_argument("--profile", default="prop", help="prop または予算の JSON ファイル")
    parser.add_argument("--strict-budget", action="store_true", help="予算の警告があれば終了コード 2 を返す")
    parser.add_argument("--delight", choices=("off", "ao", "sh"), default="off", help="陰影の補正方式（既定 off）")
    parser.add_argument("--delight-strength", type=float, default=1.0, help="AO 補正の強さ（既定 1）")
    parser.add_argument("--seed", type=int, default=0, help="記録するシード（既定 0）")
    parser.add_argument("--device", help="記録するデバイスの名前")
    try:
        args = parser.parse_args(argv)
        if not args.out:
            raise BakeError("出力先を指定してください。")
        record = bake(args.gltf, args.name, args.out, args.albedo, args.normal,
                      ao=args.ao, roughness=args.roughness, metallic=args.metallic,
                      coverage=args.coverage, profile=args.profile, delight_mode=args.delight,
                      delight_strength=args.delight_strength, seed=args.seed, device=args.device)
        warnings = record["budget"]["warnings"]
        common.log_line("BAKE_BUDGET", {"profile": record["budget"]["profile"]["name"],
                                        **record["metrics"], "warnings": len(warnings)})
        for warning in warnings:
            common.log_line("BAKE_BUDGET_WARNING", warning)
        before = record["delight"]["before"]
        if before["flag"]:
            common.log_line("BAKE_DELIGHT", {"mode": args.delight, **before})
        code = 2 if args.strict_budget and warnings else 0
        common.log_line("BAKE_RESULT", {"status": "budget_exceeded" if code else "ok",
                                        "record": str(Path(args.out) / "bake_record.json")})
        return code
    except OSError as error:
        common.log_line("BAKE_RESULT", {"status": "error", "error": f"ファイルを読み書きできません。{error}"})
        return 1
    except (ValueError, OverflowError, RecursionError) as error:
        common.log_line("BAKE_RESULT", {"status": "error", "error": str(error)})
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
