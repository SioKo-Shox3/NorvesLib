# UI の図形を白と被覆率で描き、アトラス画像と領域表を生成する。
import argparse
import json
from pathlib import Path

from PIL import Image, ImageDraw


WIDTH = 256
HEIGHT = 256
SCALE = 4
ICON_SIZE = 32


def rounded_box(width, height, radius, stroke=None):
    mask = Image.new("L", (width * SCALE, height * SCALE))
    bounds = (0, 0, mask.width - 1, mask.height - 1)
    draw = ImageDraw.Draw(mask)
    if stroke is None:
        draw.rounded_rectangle(bounds, radius * SCALE, fill=255)
    else:
        draw.rounded_rectangle(bounds, radius * SCALE, outline=255, width=stroke * SCALE)
    return mask


def new_icon():
    return Image.new("L", (ICON_SIZE * SCALE, ICON_SIZE * SCALE))


def circle_bounds(x, y, radius):
    # Pillow の外接矩形は右端と下端の画素も含む。
    return ((x - radius) * SCALE, (y - radius) * SCALE,
            (x + radius) * SCALE - 1, (y + radius) * SCALE - 1)


def circle_icon(ring=False):
    mask = new_icon()
    draw = ImageDraw.Draw(mask)
    draw.ellipse(circle_bounds(16, 16, 13), fill=255)
    if ring:
        draw.ellipse(circle_bounds(16, 16, 9), fill=0)
    return mask


def stroke_icon(*paths):
    mask = new_icon()
    draw = ImageDraw.Draw(mask)
    for path in paths:
        draw.line([(x * SCALE, y * SCALE) for x, y in path], fill=255, width=4 * SCALE)
        # 端と折れ目を線幅と同じ直径の円で丸める。
        for x, y in path:
            draw.ellipse(circle_bounds(x, y, 2), fill=255)
    return mask


def right_arrow():
    mask = new_icon()
    vertices = [(7, 4), (26, 16), (7, 28)]
    ImageDraw.Draw(mask).polygon([(x * SCALE, y * SCALE) for x, y in vertices], fill=255)
    return mask


def make_atlas():
    coverage = Image.new("L", (WIDTH, HEIGHT))
    regions = {"white": {"rect": [1, 1, 1, 1]}}
    ImageDraw.Draw(coverage).rectangle((0, 0, 2, 2), fill=255)

    def add(name, left, top, mask, border=None, padding=None):
        width, height = mask.width // SCALE, mask.height // SCALE
        region = {"rect": [left, top, width, height]}
        if border is not None:
            region["border"] = border
        if padding is not None:
            region["padding"] = padding
        regions[name] = region
        # 4×4 のサブピクセルを平均し、輪郭の被覆率をアルファに使う。
        coverage.paste(mask.resize((width, height), Image.Resampling.BOX), (left, top))

    add("panel", 8, 0, rounded_box(48, 48, 12), [16]*4, [12]*4)
    add("panel_frame", 64, 0, rounded_box(48, 48, 12, stroke=2), [16]*4, [12]*4)
    add("button", 120, 0, rounded_box(32, 32, 8), [12]*4, [10, 6, 10, 6])
    add("gauge_track", 160, 0, rounded_box(32, 16, 8), [8]*4, [2]*4)
    add("icon_circle", 8, 56, circle_icon())
    add("icon_ring", 48, 56, circle_icon(ring=True))
    add("icon_check", 88, 56, stroke_icon([(5, 16), (12, 23), (27, 8)]))
    add("icon_cross", 128, 56, stroke_icon([(7, 7), (25, 25)], [(25, 7), (7, 25)]))
    arrow = right_arrow()
    add("icon_arrow_right", 168, 56, arrow)
    add("icon_arrow_down", 208, 56, arrow.transpose(Image.Transpose.TRANSPOSE))

    img = Image.new("RGBA", (WIDTH, HEIGHT), (0, 0, 0, 0))
    # 線形補間で色が暗くならないよう、透明部分も RGB は白にそろえる。
    img.paste("white", (0, 0, WIDTH, HEIGHT))
    img.putalpha(coverage)
    return img, {
        "version": 1,
        "image": "UI/ui_atlas.png",
        "width": WIDTH,
        "height": HEIGHT,
        "regions": regions,
    }


def main():
    parser = argparse.ArgumentParser(description="UI の図形アトラスと領域表を生成する。")
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[2] / "Assets/UI",
                        help="出力先のディレクトリ")
    out = parser.parse_args().out
    img, atlas = make_atlas()
    out.mkdir(parents=True, exist_ok=True)
    img.save(out / "ui_atlas.png", format="PNG")
    (out / "ui_atlas.json").write_text(json.dumps(atlas, indent=2) + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
