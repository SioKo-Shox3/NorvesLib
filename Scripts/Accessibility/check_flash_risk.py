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
    SimultaneousSeconds: float = 0.05  # 塊ごとの判定で同時とみなす時間（秒）。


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


class GeneralTracker:
    """位置ごとに輝度の山と谷を追い、向きが決まるたびに最初の変化を記録する。"""

    def __init__(self, first):
        self.lo = first.copy()
        self.hi = first.copy()
        self.previous = first
        self.direction = np.zeros(first.shape, dtype=np.int8)
        self.last = np.zeros(first.shape, dtype=np.int64)
        self.marked = np.zeros(first.shape, dtype=bool)

    def advance(self, number, value, settings):
        # 向きを忘れた後は、次の向きが決まるまで始点を取り直さない。
        expired = (self.direction != 0) & (number - self.last >= settings.FramesPerSecond)
        self.direction[expired] = 0
        np.copyto(self.lo, self.previous, where=expired)
        np.copyto(self.hi, self.previous, where=expired)
        self.previous = value

        # 上昇中は谷を始点にして山だけを更新する。下降中は山を始点にして谷だけを更新する。
        up = (self.direction <= 0) & (value - self.lo >= settings.MinLuminanceChange)
        down = (self.direction >= 0) & (self.hi - value >= settings.MinLuminanceChange)
        self.direction[up] = 1
        self.direction[down] = -1
        np.copyto(self.hi, value, where=up | ((self.direction >= 0) & (value > self.hi)))
        np.copyto(self.lo, value, where=down | ((self.direction <= 0) & (value < self.lo)))

        self.marked[up | down] = False
        anchor = np.where(self.direction > 0, self.lo, self.hi)
        change = ((self.direction != 0) & ~self.marked
                  & (np.abs(value - anchor) >= settings.MinLuminanceChange)
                  & (np.minimum(value, anchor) < settings.MaxDarkerLuminance))
        self.marked |= change
        self.last[up | down | change] = number
        return np.where(change, self.direction, 0)


class RedTracker:
    """直前の変化以降で、今から 1 秒未満の色を新しい順に調べる。"""

    def __init__(self, shape):
        self.history = deque()
        self.state = np.zeros(shape, dtype=np.int8)
        self.last = np.zeros(shape, dtype=np.intp)

    def advance(self, i, numbers, red, u, v, settings):
        while self.history and numbers[i] - numbers[self.history[0][0]] >= settings.FramesPerSecond:
            self.history.popleft()
        # 最後に数えたフレームが直近 1 秒から外れた位置では、どちらの向きも受け付ける。
        oldest = self.history[0][0] if self.history else i
        self.state[self.last < oldest] = 0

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


class TransitionWindow:
    """各位置の変化を直近 1 秒分だけ残し、ちょうど 1 秒前の変化は除く。"""

    def __init__(self, shape, fps):
        self.fps = fps
        self.history = deque()
        self.counts = np.zeros(shape, dtype=np.int64)

    def advance(self, number, changed):
        while self.history and number - self.history[0][0] >= self.fps:
            self.counts -= self.history.popleft()[1]
        if changed is not None and changed.any():
            self.history.append((number, changed))
            self.counts += changed
        return self.counts


class FlashRiskSummary:
    """一般または赤の変化を 1 枚ずつ集計し、最大回数と最初の違反を記録する。"""

    def __init__(self, shape, whole_frame, settings):
        self.limit = 2 * max(0.0, settings.MaxFlashesPerSecond)
        self.peak = 0
        self.first = -1
        self.whole_frame = whole_frame
        fps = settings.FramesPerSecond
        if whole_frame:
            # 変化の両端で画面に占める割合は常に 1。
            self.enough_area = min(1.0, 1.0 / settings.FieldScreenFraction) > settings.MinFlashAreaOfField
            self.total = 0
            self.window = TransitionWindow(shape, fps)
            return

        self.simultaneous = max(1, math.floor(settings.SimultaneousSeconds * fps + 0.5))
        scale = math.sqrt(settings.FieldScreenFraction)
        self.field_shape = tuple(min(n, max(1, int(n * scale + 0.5))) for n in shape)
        self.threshold = math.prod(self.field_shape) * settings.MinFlashAreaOfField
        positions = tuple(n - f + 1 for n, f in zip(shape, self.field_shape))

        self.last = np.zeros(shape, dtype=np.int64)
        self.direction = np.zeros(shape, dtype=np.int8)
        self.cells = TransitionWindow(shape, fps)
        self.field_last = np.zeros(positions, dtype=np.int64)
        self.field_direction = np.zeros(positions, dtype=np.int8)
        self.window = TransitionWindow(positions, fps)

    def field_count(self, number, mark):
        changed = mark != 0
        counts = self.cells.advance(number, changed)
        self.last[changed] = number
        self.direction[changed] = mark[changed]
        # 新しい変化がなくても、古い変化が抜けると広い側が入れ替わる。
        active = (self.direction != 0) & (number - self.last < self.simultaneous)
        if np.count_nonzero(active) <= self.threshold:
            return int(self.window.advance(number, None).max())

        # 同じ広さなら明るくなる側、赤なら飽和した赤になる側を選ぶ。
        up = field_sums(active & (self.direction > 0), self.field_shape)
        down = field_sums(active & (self.direction < 0), self.field_shape)
        wider = np.where(up >= down, 1, -1)
        eligible = (wider != self.field_direction) | (number - self.field_last >= self.window.fps)
        counted = (np.maximum(up, down) > self.threshold) & eligible
        self.field_direction[counted] = wider[counted]
        self.field_last[counted] = number
        peak = int(self.window.advance(number, counted).max())

        # k が増えるほど面積は減るので、上の回数を超える範囲だけで最大の k を二分探索する。
        high = int(counts[active].max())
        while peak < high:
            k = (peak + high + 1) // 2
            if field_sums(active & (counts >= k), self.field_shape).max() > self.threshold:
                peak = k
            else:
                high = k - 1
        return peak

    def advance(self, number, mark):
        if self.whole_frame:
            if not self.enough_area or not mark[0, 0]:
                return
            self.total += 1
            count = int(self.window.advance(number, mark != 0)[0, 0])
        else:
            count = self.field_count(number, mark)
        self.peak = max(self.peak, count)
        if count > self.limit and self.first == -1:
            self.first = number

    def report(self):
        result = {"Violation": self.first != -1, "FirstViolationFrame": self.first,
                  "MaxTransitionsInOneSecond": self.peak, "MaxFlashesPerSecond": self.peak / 2.0}
        if self.whole_frame:
            result["TransitionCount"] = self.total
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
    for index, (number, path) in enumerate(frames):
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
            general_tracker = GeneralTracker(luminance)
            red_tracker = RedTracker(luminance.shape)
            general_summary = FlashRiskSummary(luminance.shape, whole_frame, settings)
            red_summary = FlashRiskSummary(luminance.shape, whole_frame, settings)
        else:
            general_mark = general_tracker.advance(number, luminance, settings)
            general_summary.advance(number, general_mark)
        red_mark = red_tracker.advance(index, numbers, red, u, v, settings)
        red_summary.advance(number, red_mark)

    general_result = general_summary.report()
    red_result = red_summary.report()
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
