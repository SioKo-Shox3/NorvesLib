# 表示用の PNG 連番から、一般の閃光と赤の閃光が WCAG 2.2 の閾値を超えるかを調べる。
import argparse
from dataclasses import asdict, dataclass
import json
import math
from pathlib import Path
import re
import struct
import sys
import zlib

import numpy as np
from PIL import Image


@dataclass(frozen=True)
class FlashRiskSettings:
    FramesPerSecond: float = 60.0  # エンジンの撮影時の固定時間刻みは 1/60 秒。
    MaxFlashesPerSecond: float = 3.0  # WCAG 2.2 達成基準 2.3.1 で許容する回数。
    MinLuminanceChange: float = 0.1  # WCAG の一般の閃光は最大相対輝度の 10% 以上の変化。
    MaxDarkerLuminance: float = 0.8  # WCAG では暗い側の相対輝度がこの値未満。
    SaturatedRedRatio: float = 0.8  # WCAG 2.2 の飽和した赤は R/(R+G+B) がこの値以上。
    MinRedChromaticityChange: float = 0.2  # WCAG 2.2 では色度差 Δu'v' がこの値を超える。
    MinFlashAreaOfField: float = 0.25  # WCAG では光る面積が 10 度の視野の 25% を超える。
    FieldScreenFraction: float = 87296.0 / 786432.0  # WCAG の注にある 341×256 / 1024×768。
    RedRatioSwing: float = 0.1  # エンジンではこれ未満の赤の割合の変化を雑音として除く。
    NeutralRgbSum: float = 0.01  # エンジンでは線形 RGB の合計がこれ未満なら無彩色とする。


def collect_frames(inputs, pattern):
    """同じ視点の PNG を集め、フレーム番号とパスを時刻順に返す。"""
    paths = []
    for path in inputs:
        if path.is_dir():
            paths.extend(p for p in path.glob(pattern) if p.suffix.lower() == ".png" and p.is_file())
        elif path.is_file() and path.suffix.lower() == ".png":
            paths.append(path)
        else:
            raise ValueError(f"PNG ファイルかフォルダを指定してください（{path}）。")
    if len(paths) < 2:
        raise ValueError("検査には PNG が 2 枚以上必要です。")

    prefixes = set()
    numbers = []
    for path in paths:
        match = re.search(r"\d+$", path.stem)
        prefixes.add(path.stem[:match.start()] if match else path.stem)
        numbers.append(int(match.group()) if match else None)
    if len(prefixes) > 1:
        raise ValueError("複数の視点が混ざっています。--pattern で 1 つの視点に絞ってください。")
    if None in numbers:
        return list(enumerate(sorted(paths, key=lambda p: p.name)))
    return sorted(zip(numbers, paths))


def load_rgb8(path):
    """アルファを合成せずに捨て、16 ビットのグレーは 8 ビットに丸める。"""
    try:
        with Image.open(path, formats=["PNG"]) as image:
            image.load()
            if image.mode in ("I;16", "I;16B", "I;16L", "I;16N", "I"):
                gray = np.rint(np.clip(np.asarray(image), 0, 65535) / 257.0).astype(np.uint8)
                return np.repeat(gray[:, :, None], 3, axis=2)
            return np.asarray(image.convert("RGB"), dtype=np.uint8)
    except (OSError, ValueError, SyntaxError, EOFError, struct.error, zlib.error, Image.DecompressionBombError) as error:
        raise ValueError(f"PNG を読み込めません（{path}）。") from error


def srgb8_to_linear_table():
    """sRGB の符号化値を線形に戻す。"""
    c = np.arange(256, dtype=np.float32) / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def mean_linear_rgb(rgb8, table, cell_px):
    """画面全体または格子ごとに平均する。格子の右端と下端の余りは除く。"""
    height, width = rgb8.shape[:2]
    if cell_px is None:
        return table[rgb8].mean(axis=(0, 1), dtype=np.float64, keepdims=True).astype(np.float32)

    rows, cols = height // cell_px, width // cell_px
    if not rows or not cols:
        raise ValueError("--cell-px が画像の幅または高さを超えています。")
    linear = table[rgb8[:rows * cell_px, :cols * cell_px]]
    cells = linear.reshape(rows, cell_px, cols, cell_px, 3)
    return cells.mean(axis=(1, 3), dtype=np.float64).astype(np.float32)


def make_flash_frame_sample(rgb, settings):
    """格子を 1 列に並べ、相対輝度と、赤の割合・色度をそれぞれ返す。"""
    r, g, b = np.fmax(rgb.reshape(-1, 3).T, 0.0)
    luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b
    total = r + g + b
    neutral = (total < settings.NeutralRgbSum) | (total == 0)
    ratio = np.divide(r, total, out=np.zeros_like(r), where=~neutral)

    # ほぼ黒の領域には D65 の白の色度を使う。輝度は元の色から求めた値を保つ。
    r[neutral] = g[neutral] = b[neutral] = 1.0
    x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b
    y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b
    z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b
    denominator = x + 15.0 * y + 3.0 * z
    return luminance[None, :], np.stack((ratio, 4.0 * x / denominator, 9.0 * y / denominator))


def is_general_transition(a, b, settings):
    """規則 2。輝度差は山と谷を探すときに判定する。"""
    return np.minimum(a[0], b[0]) < settings.MaxDarkerLuminance


def is_red_transition(a, b, settings):
    """規則 3。片端が飽和した赤で、色度差が閾値を超える変化を数える。"""
    du = a[1] - b[1]
    dv = a[2] - b[2]
    return ((np.maximum(a[0], b[0]) >= settings.SaturatedRedRatio)
            & (np.sqrt(du * du + dv * dv) > settings.MinRedChromaticityChange))


class TransitionTracker:
    """規則 1。各列の先頭の成分で山と谷を探し、色度も同じ位置で保存する。"""

    def __init__(self, first, frame_count, threshold, qualifies, settings):
        self.threshold = threshold
        self.qualifies = qualifies
        self.settings = settings
        self.lo = first.copy()
        self.hi = first.copy()
        self.direction = np.zeros(first.shape[1], dtype=np.int8)
        self.anchor = first.copy()
        self.ext = first.copy()
        self.end = np.zeros(first.shape[1], dtype=np.intp)
        self.marks = np.zeros((frame_count, first.shape[1]), dtype=np.uint8)

    def record(self, mask):
        # 反転を確認した時点から、変化が終わった山または谷の位置に戻って印を付ける。
        cells = np.flatnonzero(mask & self.qualifies(self.anchor, self.ext, self.settings))
        self.marks[self.end[cells], cells] = 1

    def advance(self, index, sample):
        value = sample[0]
        waiting = self.direction == 0
        rising = self.direction > 0
        falling = self.direction < 0
        # 同じ値が続くときは最初の極値を保つ。
        extend = (rising & (value > self.ext[0])) | (falling & (value < self.ext[0]))
        reverse = ((rising & (self.ext[0] - value >= self.threshold))
                   | (falling & (value - self.ext[0] >= self.threshold)))
        if reverse.any():
            self.record(reverse)
            self.anchor[:, reverse] = self.ext[:, reverse]
            self.direction[reverse] *= -1

        if waiting.any():
            lower = waiting & (value < self.lo[0])
            higher = waiting & (value > self.hi[0])
            self.lo[:, lower] = sample[:, lower]
            self.hi[:, higher] = sample[:, higher]
            # 初めて幅に達するのは高値か安値を更新したときで、そのフレームが必ず終点になる。
            start = waiting & (self.hi[0] - self.lo[0] >= self.threshold)
            up, down = start & higher, start & lower
            self.anchor[:, up] = self.lo[:, up]
            self.anchor[:, down] = self.hi[:, down]
            self.direction[up] = 1
            self.direction[down] = -1
            extend |= start

        update = extend | reverse
        self.ext[:, update] = sample[:, update]
        self.end[update] = index

    def finish(self):
        # 最後の変化は反転せずに終わっても数える。
        self.record(self.direction != 0)
        return self.marks


def max_field_coverage(mask, field_shape):
    """2 次元の累積和から、視野内で上限を超えた塊の割合の最大値を求める。"""
    height, width = field_shape
    integral = np.zeros((mask.shape[0] + 1, mask.shape[1] + 1), dtype=np.int64)
    sums = integral[1:, 1:]
    np.cumsum(mask, axis=0, out=sums)
    np.cumsum(sums, axis=1, out=sums)
    counts = (integral[height:, width:] - integral[:-height, width:]
              - integral[height:, :-width] + integral[:-height, :-width])
    return int(counts.max()) / (height * width)


def count_in_one_second(marks, numbers, grid, whole_frame, settings):
    """規則 4・5。各フレームで直近 1 秒間の変化を数え、面積と回数で判定する。"""
    if whole_frame:
        # 変化の両端で ScreenArea は常に 1。面積の条件を先に適用する。
        if min(1.0, 1.0 / settings.FieldScreenFraction) <= settings.MinFlashAreaOfField:
            marks = np.zeros_like(marks)
    else:
        scale = math.sqrt(settings.FieldScreenFraction)
        field_shape = tuple(min(n, max(1, int(n * scale + 0.5))) for n in grid)

    fps = settings.FramesPerSecond
    if not math.isfinite(fps) or fps <= 0:
        fps = FlashRiskSettings.FramesPerSecond
    limit = 2 * max(0.0, settings.MaxFlashesPerSecond)
    counts = np.zeros(marks.shape[1], dtype=np.int64)
    start = 0
    peak = 0
    coverage = 0.0
    first_violation = -1
    for j, number in enumerate(numbers):
        counts += marks[j]
        # 番号の差を使い、欠番の時間も含める。ちょうど 1 秒前は除く。
        while number - numbers[start] >= fps:
            counts -= marks[start]
            start += 1
        current = int(counts.max())
        peak = max(peak, current)
        if current <= limit:
            continue
        if not whole_frame:
            fraction = max_field_coverage((counts > limit).reshape(grid), field_shape)
            coverage = max(coverage, fraction)
            if fraction <= settings.MinFlashAreaOfField:
                continue
        if first_violation == -1:
            first_violation = number

    result = {"Violation": first_violation != -1, "FirstViolationFrame": first_violation,
              "MaxFlashesPerSecond": peak / 2.0}
    if whole_frame:
        result.update(TransitionCount=int(marks.sum()), MaxTransitionsInOneSecond=peak)
    else:
        result["MaxFieldCoverage"] = coverage
    return result


def analyze_flash_risk(frames, settings, whole_frame=False, cell_px=None):
    """PNG を 1 枚ずつ読み、規則 6 に従って一般と赤を別々に集計する。"""
    numbers = [number for number, _ in frames]
    missing = sum(max(0, b - a - 1) for a, b in zip(numbers, numbers[1:]))
    if missing:
        print(f"警告　欠番が {missing} 枚あります。その間に起きた閃光は検出できません。", file=sys.stderr)
    table = srgb8_to_linear_table()
    for index, (_, path) in enumerate(frames):
        rgb8 = load_rgb8(path)
        if index == 0:
            size = rgb8.shape[:2]
            if whole_frame:
                cell_px = None
            elif cell_px is None:
                cell_px = max(1, size[1] // 192)
        elif rgb8.shape[:2] != size:
            raise ValueError(f"先頭の画像と大きさが違います（{path}）。")

        rgb = mean_linear_rgb(rgb8, table, cell_px)
        luminance, color = make_flash_frame_sample(rgb, settings)
        if index == 0:
            grid = rgb.shape[:2]
            general = TransitionTracker(luminance, len(frames), settings.MinLuminanceChange,
                                        is_general_transition, settings)
            red = TransitionTracker(color, len(frames), settings.RedRatioSwing, is_red_transition, settings)
        else:
            general.advance(index, luminance)
            red.advance(index, color)

    general_result = count_in_one_second(general.finish(), numbers, grid, whole_frame, settings)
    red_result = count_in_one_second(red.finish(), numbers, grid, whole_frame, settings)
    return {
        "mode": "whole-frame" if whole_frame else "cells", "cell_px": cell_px,
        "fps": settings.FramesPerSecond, "frame_count": len(frames),
        "first_frame": numbers[0], "last_frame": numbers[-1], "missing_frames": missing,
        "settings": asdict(settings), "General": general_result, "Red": red_result,
        "HasViolation": general_result["Violation"] or red_result["Violation"],
    }


def print_report(report):
    mode = "画面全体" if report["mode"] == "whole-frame" else f"一辺 {report['cell_px']} 画素の塊ごと"
    print(f"対象　{report['frame_count']} 枚（番号 {report['first_frame']}〜{report['last_frame']}）、"
          f"{report['fps']:g} fps、{mode}")
    for key, label in (("General", "一般"), ("Red", "赤")):
        result = report[key]
        status = f"違反あり（最初の番号 {result['FirstViolationFrame']}）" if result["Violation"] else "違反なし"
        if "MaxFieldCoverage" in result:
            detail = f"視野内で上限を超えた面積の割合は最大 {result['MaxFieldCoverage']:.2%}"
        else:
            detail = f"変化は計 {result['TransitionCount']} 回、1 秒間に最大 {result['MaxTransitionsInOneSecond']} 回"
        print(f"{label}　{status}。閃光は 1 秒間に最大 {result['MaxFlashesPerSecond']:g} 回。{detail}。")


def main():
    parser = argparse.ArgumentParser(
        description=("同じ視点の PNG 連番から一般の閃光と赤の閃光を検査します。"
                     "ファイル名の末尾の数字をフレーム番号とし、番号のない画像があれば名前順に 0 から番号を振ります。"),
        epilog="終了コードは違反なしで 0、違反ありで 1、入力や出力の誤りで 2 です。",
        add_help=False)
    parser.add_argument("-h", "--help", action="help", help="使い方を表示します。")
    parser.add_argument("inputs", type=Path, nargs="+", help="PNG ファイルまたはフォルダを複数指定できます。")
    parser.add_argument("--pattern", default="*.png", help="フォルダ内のファイル名を絞るパターン（既定は *.png）。")
    parser.add_argument("--fps", type=float, default=FlashRiskSettings.FramesPerSecond,
                        help="1 秒あたりのフレーム数（既定は %(default)g）。")
    parser.add_argument("--whole-frame", action="store_true", help="画面全体の平均色で判定します。")
    parser.add_argument("--cell-px", type=int, help="塊の一辺の画素数（既定は画像の幅を 192 で割った整数部分、最小 1）。")
    parser.add_argument("--json", type=Path, metavar="PATH", help="結果を JSON でも保存します。")
    args = parser.parse_args()
    try:
        if not math.isfinite(args.fps) or args.fps <= 0:
            raise ValueError("--fps には正の有限の数を指定してください。")
        if args.cell_px is not None and args.cell_px < 1:
            raise ValueError("--cell-px には 1 以上の整数を指定してください。")
        frames = collect_frames(args.inputs, args.pattern)
        if args.json and args.json.exists() and any(args.json.samefile(path) for _, path in frames):
            raise ValueError("--json には入力画像と異なる保存先を指定してください。")
        settings = FlashRiskSettings(FramesPerSecond=args.fps)
        report = analyze_flash_risk(frames, settings, args.whole_frame, args.cell_px)
        print_report(report)
        if args.json:
            with args.json.open("w", encoding="utf-8", newline="\n") as stream:
                json.dump(report, stream, ensure_ascii=False, indent=2, allow_nan=False)
                stream.write("\n")
    except (OSError, ValueError, NotImplementedError) as error:
        print(f"検査を完了できませんでした。{error}", file=sys.stderr)
        return 2
    return int(report["HasViolation"])


if __name__ == "__main__":
    sys.exit(main())
