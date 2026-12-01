#!/usr/bin/env python3
"""--trace の CSV を Chrome trace の JSON(Perfetto・chrome://tracing で開ける)へ変える。

過去の撮影の CSV も開けるように、今のエンジンの CSV(Library/Core/Private/Debug/Stats.cpp が書く)を読む。

- Scope の行は ph:"X" にする。TimestampUs は区間の終わりに書いた時刻なので、
  ts = TimestampUs − DurationMs × 1000、dur = DurationMs × 1000(マイクロ秒)。
- Frame の行の GameThreadMs などはカウンタ(ph:"C")にする。
- GPU の行は読み戻しの時刻に置いたカウンタにする(GPU の実行の時刻ではない)。
- ts は全事象の最小の ts を 0 にした相対のマイクロ秒(元の基準は metadata.base_timestamp_us)。

使い方:
    python Scripts/ConvertTraceToChrome.py <trace.csv> [--out <trace.json>]

標準ライブラリだけを使う。
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from collections import Counter, defaultdict
from pathlib import Path

FRAME_COUNTER_COLUMNS = (
    "GameThreadMs",
    "RenderPrepareMs",
    "RenderThreadMs",
    "RenderFrameMs",
    "CPUFrameMs",
    "GPUFrameMs",
    "TotalFrameMs",
)
NAMED_THREAD_CATEGORIES = ("GameThread", "RenderThread")
PROCESS_ID = 1
PROCESS_NAME = "NorvesLib (--trace CSV)"
GPU_NOTE = "GPU の行は読み戻しの時刻に置いたカウンタ（実行の時刻ではない）"


def parse_float(text: str | None) -> float | None:
    """空・数でない・有限でない値は None にする。"""
    if text is None:
        return None
    stripped = text.strip()
    if not stripped:
        return None
    try:
        value = float(stripped)
    except ValueError:
        return None
    return value if math.isfinite(value) else None


def parse_int(text: str | None) -> int | None:
    """整数として読む(小数で書かれていれば切り捨てる)。読めなければ None。"""
    if text is None:
        return None
    stripped = text.strip()
    if not stripped:
        return None
    try:
        return int(stripped)
    except ValueError:
        value = parse_float(stripped)
        return int(value) if value is not None else None


def parse_timestamp(text: str | None) -> int | float | None:
    """TimestampUs を読む。UNIX 時刻のマイクロ秒は大きいので、整数なら整数のまま持って桁を落とさない。"""
    if text is None:
        return None
    stripped = text.strip()
    if not stripped:
        return None
    try:
        return int(stripped)
    except ValueError:
        return parse_float(stripped)


def convert(csv_path: Path) -> tuple[dict, dict]:
    """CSV を読み、Chrome trace の辞書と集計(区間・カウンタ・読み飛ばした行の数)を返す。"""
    raw_scopes: list[dict] = []
    raw_counters: list[dict] = []
    thread_categories: dict[int, Counter] = defaultdict(Counter)
    skipped_rows = 0

    with csv_path.open("r", encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        for row in reader:
            kind = (row.get("Type") or "").strip()
            timestamp = parse_timestamp(row.get("TimestampUs"))
            if kind == "Scope":
                duration_ms = parse_float(row.get("DurationMs"))
                thread_id = parse_int(row.get("ThreadId"))
                if timestamp is None or duration_ms is None or thread_id is None:
                    skipped_rows += 1
                    continue
                category = row.get("Category") or ""
                raw_scopes.append(
                    {
                        "name": row.get("Name") or "",
                        "cat": category,
                        "end_us": timestamp,
                        "dur_us": max(duration_ms, 0.0) * 1000.0,
                        "tid": thread_id,
                        "frame": parse_int(row.get("Frame")),
                    }
                )
                thread_categories[thread_id][category] += 1
            elif kind == "Frame":
                values = {}
                for column in FRAME_COUNTER_COLUMNS:
                    value = parse_float(row.get(column))
                    if value is not None:
                        values[column] = value
                if timestamp is None or not values:
                    skipped_rows += 1
                    continue
                raw_counters.append({"name": "Frame", "at_us": timestamp, "args": values})
            elif kind == "GPU":
                duration_ms = parse_float(row.get("DurationMs"))
                if timestamp is None or duration_ms is None:
                    skipped_rows += 1
                    continue
                pass_name = row.get("Name") or "GPU"
                raw_counters.append({"name": "GPU ms", "at_us": timestamp, "args": {pass_name: duration_ms}})
            else:
                skipped_rows += 1

    # 大きな UNIX 時刻から先に最小の整数を引き、相対の値で小数を扱う(倍精度で 0.25 µs の桁落ちを避ける)
    all_timestamps = [scope["end_us"] for scope in raw_scopes] + [counter["at_us"] for counter in raw_counters]
    reference_us = min(all_timestamps) if all_timestamps else 0
    if isinstance(reference_us, float):
        reference_us = math.floor(reference_us)

    starts = [(scope["end_us"] - reference_us) - scope["dur_us"] for scope in raw_scopes]
    counter_times = [float(counter["at_us"] - reference_us) for counter in raw_counters]
    minimum_offset = min(starts + counter_times) if (starts or counter_times) else 0.0
    base_timestamp_us = reference_us + minimum_offset

    x_events = []
    for scope, start in zip(raw_scopes, starts):
        x_events.append(
            {
                "name": scope["name"],
                "cat": scope["cat"],
                "ph": "X",
                "ts": start - minimum_offset,
                "dur": scope["dur_us"],
                "pid": PROCESS_ID,
                "tid": scope["tid"],
                "args": {"frame": scope["frame"]},
            }
        )
    # tid ごとに ts が単調になるように並べる(同じ ts なら長い方=親を先に)
    x_events.sort(key=lambda event: (event["tid"], event["ts"], -event["dur"]))

    counter_events = []
    for counter, at in zip(raw_counters, counter_times):
        counter_events.append(
            {
                "name": counter["name"],
                "ph": "C",
                "ts": at - minimum_offset,
                "pid": PROCESS_ID,
                "args": counter["args"],
            }
        )
    counter_events.sort(key=lambda event: event["ts"])

    metadata_events = [
        {"name": "process_name", "ph": "M", "pid": PROCESS_ID, "tid": 0, "args": {"name": PROCESS_NAME}}
    ]
    for thread_id in sorted(thread_categories):
        most_common_category = thread_categories[thread_id].most_common(1)[0][0]
        thread_name = most_common_category if most_common_category in NAMED_THREAD_CATEGORIES else f"Thread {thread_id}"
        metadata_events.append(
            {"name": "thread_name", "ph": "M", "pid": PROCESS_ID, "tid": thread_id, "args": {"name": thread_name}}
        )

    trace = {
        "traceEvents": metadata_events + x_events + counter_events,
        "displayTimeUnit": "ms",
        "metadata": {
            "source": "--trace CSV",
            "input": csv_path.name,
            "base_timestamp_us": base_timestamp_us,
            "note": GPU_NOTE,
        },
    }
    summary = {"x_events": len(x_events), "counter_events": len(counter_events), "skipped_rows": skipped_rows}
    return trace, summary


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="--trace の CSV を Chrome trace の JSON(Perfetto・chrome://tracing で開ける)へ変える。"
    )
    parser.add_argument("csv", type=Path, help="エンジンの --trace が書いた CSV")
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="書き出す JSON のパス(省略時は入力の隣に <名前>.chrome.json)。親のフォルダが無ければ作る",
    )
    args = parser.parse_args(argv)

    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(errors="replace")

    csv_path: Path = args.csv
    if not csv_path.is_file():
        print(f"入力の CSV がありません: {csv_path}", file=sys.stderr)
        return 2

    out_path: Path = args.out if args.out is not None else csv_path.with_suffix(".chrome.json")

    try:
        trace, summary = convert(csv_path)
    except (OSError, UnicodeDecodeError, csv.Error) as error:
        print(f"CSV を読めませんでした: {csv_path}: {error}", file=sys.stderr)
        return 1

    try:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        with out_path.open("w", encoding="utf-8", newline="\n") as stream:
            json.dump(trace, stream, ensure_ascii=False)
    except OSError as error:
        print(f"JSON を書けませんでした: {out_path}: {error}", file=sys.stderr)
        return 1

    print(
        f"変換しました: {out_path}（区間 {summary['x_events']} 件・カウンタ {summary['counter_events']} 件・"
        f"読み飛ばした行 {summary['skipped_rows']} 行）"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
