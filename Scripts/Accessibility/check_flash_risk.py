# 表示用の PNG 連番から、一般の閃光と赤の閃光が WCAG 2.2 の閾値を超えるかを調べる。
import argparse
from collections import deque
from dataclasses import asdict, dataclass, replace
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
    NeutralRgbSum: float = 0.0  # 線形 RGB の合計が 0 またはこの値未満なら無彩色とする。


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
    # 8 ビットのうちに同じ塊の同じ色成分を連続して並べ、線形化後は末尾の軸だけで平均する。
    cells = rgb8[:rows * cell_px, :cols * cell_px].reshape(rows, cell_px, cols, cell_px, 3)
    channels = cells.transpose(0, 2, 4, 1, 3).reshape(rows, cols, 3, -1)
    return table[channels].mean(axis=-1, dtype=np.float64).astype(np.float32)


def make_flash_frame_sample(rgb, settings):
    """塊ごとの相対輝度、飽和した赤かどうか、色度を返す。"""
    r, g, b = np.moveaxis(np.fmax(rgb, 0.0), -1, 0)
    luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b
    total = r + g + b
    neutral = (total < settings.NeutralRgbSum) | (total == 0)
    ratio = np.divide(r, total, out=np.zeros_like(r), where=~neutral)

    # 無彩色とみなす領域には D65 の白の色度を使う。輝度は元の色から求めた値を保つ。
    r[neutral] = g[neutral] = b[neutral] = 1.0
    x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b
    y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b
    z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b
    denominator = x + 15.0 * y + 3.0 * z
    return luminance, ratio >= settings.SaturatedRedRatio, 4.0 * x / denominator, 9.0 * y / denominator


class Extrema:
    """規則 1・5（ア）。各位置で向きが決まるか反転した時点を返す。"""

    def __init__(self, first):
        self.lo = first.copy()
        self.hi = first.copy()
        self.direction = np.zeros(first.shape, dtype=np.int8)

    def advance(self, value, width):
        # 上昇中は谷を始点にして山だけを更新する。下降中は山を始点にして谷だけを更新する。
        up = (self.direction <= 0) & (value - self.lo >= width)
        down = (self.direction >= 0) & (self.hi - value >= width)
        self.direction[up] = 1
        self.direction[down] = -1
        np.copyto(self.hi, value, where=up | ((self.direction >= 0) & (value > self.hi)))
        np.copyto(self.lo, value, where=down | ((self.direction <= 0) & (value < self.lo)))
        return up | down


def general_transitions(extrema, marked, luminance, settings):
    """規則 1。向きが決まってから輝度差と暗い側の条件が初めてそろった時点を記録する。"""
    marked[extrema.advance(luminance, settings.MinLuminanceChange)] = False
    anchor = np.where(extrema.direction > 0, extrema.lo, extrema.hi)
    change = ((extrema.direction != 0) & ~marked
              & (np.abs(luminance - anchor) >= settings.MinLuminanceChange)
              & (np.minimum(luminance, anchor) < settings.MaxDarkerLuminance))
    marked |= change
    return np.where(change, extrema.direction, 0)


class RedTracker:
    """規則 2。直前の変化以降で、かつ直近 1 秒以内の色を新しい順に調べる。"""

    def __init__(self, shape):
        self.history = deque()
        self.state = np.zeros(shape, dtype=np.int8)
        self.last = np.zeros(shape, dtype=np.intp)

    def advance(self, i, numbers, red, u, v, settings):
        while self.history and numbers[i] - numbers[self.history[0][0]] >= settings.FramesPerSecond:
            self.history.popleft()

        has_red = red.any()
        direction = np.where(red, 1, -1).astype(np.int8)
        pending = self.state != direction
        for j, was_red, old_u, old_v, had_red in reversed(self.history):
            if not pending.any():
                break
            if not has_red and not had_red:
                continue
            candidates = pending & (j >= self.last) & (red != was_red)
            if not candidates.any():
                continue
            du, dv = u - old_u, v - old_v
            change = candidates & (np.sqrt(du * du + dv * dv) > settings.MinRedChromaticityChange)
            self.state[change] = direction[change]
            self.last[change] = i
            pending[change] = False

        self.history.append((i, red, u, v, has_red))
        return np.where(self.last == i, self.state, 0)


def field_sums(values, field_shape):
    """2 次元の累積和から、視野の位置ごとに塊の値の和を求める。"""
    height, width = field_shape
    integral = np.zeros((values.shape[0] + 1, values.shape[1] + 1), dtype=np.int64)
    sums = integral[1:, 1:]
    np.cumsum(values, axis=0, out=sums)
    np.cumsum(sums, axis=1, out=sums)
    return (integral[height:, width:] - integral[:-height, width:]
            - integral[height:, :-width] + integral[:-height, :-width])


def field_transitions(marks, indices, field_shape, width):
    """規則 5（ア）。視野内で光る面積の増減を先頭から積算し、山と谷をたどる。"""
    shape = tuple(n - f + 1 for n, f in zip(marks.shape[1:], field_shape))
    area = np.zeros(shape, dtype=np.int64)
    extrema = Extrema(area)
    for i in indices:
        area += field_sums(marks[i], field_shape)
        yield i, extrema.advance(area, width)


def count_swaps(marks, indices, numbers, fps, field_shape, width):
    """規則 5（イ）。区間の直前の状態を基準に、同時に入れ替わる面積を数える。"""
    shape = tuple(n - f + 1 for n, f in zip(marks.shape[1:], field_shape))
    # 変化のないフレームから始めた区間は、次の変化から始めた区間に含まれる。
    for start, k in enumerate(indices):
        # 次に変化したときの符号。基準から離れるときは +1、基準に戻るときは −1。
        direction = np.ones(marks.shape[1:], dtype=np.int8)
        prev = np.zeros(shape, dtype=np.int8)
        counts = np.zeros(shape, dtype=np.int64)
        for t in indices[start:]:
            if numbers[t] - numbers[k] >= fps:
                break
            changed = marks[t] != 0
            delta = direction * changed
            np.negative(direction, out=direction, where=changed)
            if np.count_nonzero(changed) < width:
                continue
            total = field_sums(delta, field_shape)
            up = (total >= width) & (prev != 1)
            down = (total <= -width) & (prev != -1)
            counts += up | down
            prev[up] = 1
            prev[down] = -1
            yield numbers[t], int(counts.max())


def count_in_one_second(transitions, numbers, fps):
    """規則 4。ファイル番号の差がちょうど 1 秒以上になった変化を除く。"""
    window = deque()
    counts = 0
    for i, change in transitions:
        if not change.any():
            continue
        while window and numbers[i] - window[0][0] >= fps:
            counts -= window.popleft()[1]
        window.append((numbers[i], change))
        counts += change
        yield numbers[i], int(counts.max())


def summarize(marks, numbers, whole_frame, settings):
    """規則 3〜5。面積の条件を満たす変化の最大回数と、最初に上限を超えた番号を求める。"""
    fps = settings.FramesPerSecond
    indices = np.flatnonzero(marks.any(axis=(1, 2)))
    if whole_frame:
        # 規則 3。変化の両端で画面に占める割合は常に 1。
        if min(1.0, 1.0 / settings.FieldScreenFraction) <= settings.MinFlashAreaOfField:
            indices = indices[:0]
        transitions = ((i, marks[i] != 0) for i in indices)
        swaps = ()
    else:
        scale = math.sqrt(settings.FieldScreenFraction)
        field_shape = tuple(min(n, max(1, int(n * scale + 0.5))) for n in marks.shape[1:])
        # 面積の閾値を厳密に超える最小の塊の数。
        width = math.floor(math.prod(field_shape) * settings.MinFlashAreaOfField) + 1
        transitions = field_transitions(marks, indices, field_shape, width)
        swaps = count_swaps(marks, indices, numbers, fps, field_shape, width)

    limit = 2 * max(0.0, settings.MaxFlashesPerSecond)
    peak = 0
    first = -1
    for series in (count_in_one_second(transitions, numbers, fps), swaps):
        for number, count in series:
            peak = max(peak, count)
            if count > limit and (first == -1 or number < first):
                first = number
    result = {"Violation": first != -1, "FirstViolationFrame": first,
              "MaxTransitionsInOneSecond": peak, "MaxFlashesPerSecond": peak / 2.0}
    if whole_frame:
        result["TransitionCount"] = len(indices)
    return result


def analyze_flash_risk(frames, settings, whole_frame=False, cell_px=None):
    """PNG を 1 枚ずつ読み、一般と赤を別々に集計する。"""
    if not math.isfinite(settings.FramesPerSecond) or settings.FramesPerSecond <= 0:
        settings = replace(settings, FramesPerSecond=FlashRiskSettings.FramesPerSecond)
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
        luminance, red, u, v = make_flash_frame_sample(rgb, settings)
        if index == 0:
            extrema = Extrema(luminance)
            marked = np.zeros(luminance.shape, dtype=bool)
            tracker = RedTracker(luminance.shape)
            general_marks = np.zeros((len(frames), *luminance.shape), dtype=np.int8)
            red_marks = np.zeros_like(general_marks)
        else:
            general_marks[index] = general_transitions(extrema, marked, luminance, settings)
        red_marks[index] = tracker.advance(index, numbers, red, u, v, settings)

    general_result = summarize(general_marks, numbers, whole_frame, settings)
    red_result = summarize(red_marks, numbers, whole_frame, settings)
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
          f"{report['fps']:g} fps、{mode}。面積の条件を満たす変化だけを数えます。")
    for key, label in (("General", "一般"), ("Red", "赤")):
        result = report[key]
        status = f"違反あり（最初の番号 {result['FirstViolationFrame']}）" if result["Violation"] else "違反なし"
        detail = f"変化は計 {result['TransitionCount']} 回、" if "TransitionCount" in result else "視野内の変化は "
        print(f"{label}　{status}。{detail}1 秒間に最大 "
              f"{result['MaxTransitionsInOneSecond']} 回、閃光は 1 秒間に最大 {result['MaxFlashesPerSecond']:g} 回。")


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
