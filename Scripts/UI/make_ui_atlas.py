# UI の図形を白と被覆率で描き、アトラス画像と領域表を生成する。
import argparse
import json
from pathlib import Path
import struct
import zlib


WIDTH = 256
HEIGHT = 256
SAMPLE_OFFSETS = (0.125, 0.375, 0.625, 0.875)


def rounded_box(width, height, radius, stroke=None):
    def contains(x, y):
        # 角の円弧の中心を結ぶ矩形からの距離で、外周と枠の内周を判定する。
        dx = max(radius - x, x - (width - radius), 0)
        dy = max(radius - y, y - (height - radius), 0)
        distance_sq = dx * dx + dy * dy
        return distance_sq <= radius**2 and (
            stroke is None or distance_sq >= (radius - stroke)**2
        )

    return contains


def segment(x, y, ax, ay, bx, by, radius):
    dx, dy = bx - ax, by - ay
    t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy)
    t = min(1, max(0, t))
    return (x - ax - t * dx)**2 + (y - ay - t * dy)**2 <= radius**2


def check_mark(x, y):
    return segment(x, y, 5, 16, 12, 23, 2) or segment(x, y, 12, 23, 27, 8, 2)


def cross(x, y):
    return segment(x, y, 7, 7, 25, 25, 2) or segment(x, y, 25, 7, 7, 25, 2)


def arrow_right(x, y):
    return x >= 7 and 19 * abs(y - 16) <= 12 * (26 - x)


def make_atlas():
    pixels = bytearray(b"\xff\xff\xff\x00") * (WIDTH * HEIGHT)
    regions = {"white": {"rect": [1, 1, 1, 1]}}
    for y in range(3):
        for x in range(3):
            pixels[(y * WIDTH + x) * 4 + 3] = 255

    def draw(name, rect, contains, border=None, padding=None):
        region = {"rect": rect}
        if border is not None:
            region["border"] = border
        if padding is not None:
            region["padding"] = padding
        regions[name] = region
        left, top, width, height = rect
        for y in range(height):
            for x in range(width):
                covered = sum(
                    contains(x + sx, y + sy)
                    for sy in SAMPLE_OFFSETS for sx in SAMPLE_OFFSETS
                )
                pixels[((top + y) * WIDTH + left + x) * 4 + 3] = (255 * covered + 8) // 16

    draw("panel", (8, 0, 48, 48), rounded_box(48, 48, 12), [16]*4, [12]*4)
    draw("panel_frame", (64, 0, 48, 48), rounded_box(48, 48, 12, stroke=2), [16]*4, [12]*4)
    draw("button", (120, 0, 32, 32), rounded_box(32, 32, 8), [12]*4, [10, 6, 10, 6])
    draw("gauge_track", (160, 0, 32, 16), rounded_box(32, 16, 8), [8]*4, [2]*4)
    draw("icon_circle", (8, 56, 32, 32), lambda x, y: (x - 16)**2 + (y - 16)**2 <= 13**2)
    draw("icon_ring", (48, 56, 32, 32), lambda x, y: 9**2 <= (x - 16)**2 + (y - 16)**2 <= 13**2)
    draw("icon_check", (88, 56, 32, 32), check_mark)
    draw("icon_cross", (128, 56, 32, 32), cross)
    draw("icon_arrow_right", (168, 56, 32, 32), arrow_right)
    draw("icon_arrow_down", (208, 56, 32, 32), lambda x, y: arrow_right(y, x))
    return pixels, {
        "version": 1,
        "image": "UI/ui_atlas.png",
        "width": WIDTH,
        "height": HEIGHT,
        "regions": regions,
    }


def png_chunk(kind, data):
    payload = kind + data
    return struct.pack(">I", len(data)) + payload + struct.pack(">I", zlib.crc32(payload))


def encode_png(pixels):
    header = struct.pack(">IIBBBBB", WIDTH, HEIGHT, 8, 6, 0, 0, 0)
    stride = WIDTH * 4
    rows = b"".join(b"\x00" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", zlib.compress(rows, 9))
        + png_chunk(b"IEND", b"")
    )


def main():
    parser = argparse.ArgumentParser(description="UI の図形アトラスと領域表を生成する。")
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[2] / "Assets/UI",
                        help="出力先のディレクトリ")
    out = parser.parse_args().out
    pixels, atlas = make_atlas()
    out.mkdir(parents=True, exist_ok=True)
    (out / "ui_atlas.png").write_bytes(encode_png(pixels))
    (out / "ui_atlas.json").write_text(json.dumps(atlas, indent=2) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
