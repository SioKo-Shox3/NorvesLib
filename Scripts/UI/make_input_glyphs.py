# 入力プロンプト用のグリフを描き、アトラス画像とセル・ラベルの対応表を生成する。
import argparse
import json
import re
from functools import lru_cache
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parents[2]
CELL = 64
COLUMNS = 16
SCALE = 4
INK = "#252525"
EDGE = "#666666"
FACE = "#e8e8e8"

KEY_LEGENDS = {
    "Escape": "Esc", "Backspace": "BackSpace", "Space": "スペース",
    "Up": "↑", "Down": "↓", "Left": "←", "Right": "→",
    "PageUp": "PgUp", "PageDown": "PgDn", "PrintScreen": "PrtSc",
    "NumpadAdd": "+", "NumpadSubtract": "−", "NumpadMultiply": "*",
    "NumpadDivide": "/", "NumpadDecimal": ".", "NumpadEnter": "Enter",
}
SHORT_KEY_LEGENDS = {
    "Backspace": "BkSp", "CapsLock": "Caps", "NumLock": "NumLk", "ScrollLock": "ScrLk",
}
PUNCTUATION = {
    "Semicolon": (";", "セミコロン"), "Equal": ("=", "イコール"),
    "Comma": (",", "コンマ"), "Minus": ("-", "マイナス"),
    "Period": (".", "ピリオド"), "Slash": ("/", "スラッシュ"),
    "GraveAccent": ("\x60", "バッククォート"), "LeftBracket": ("[", "左角括弧"),
    "Backslash": ("\\", "バックスラッシュ"), "RightBracket": ("]", "右角括弧"),
    "Apostrophe": ("'", "アポストロフィ"),
}
MOUSE_LABELS = {
    "left": "左クリック", "right": "右クリック", "middle": "ホイールクリック",
    "x1": "サイドボタン1", "x2": "サイドボタン2", "move": "マウス移動", "wheel": "ホイール",
}
PAD_LABELS = {
    "south": "South", "east": "East", "west": "West", "north": "North",
    "dpad_up": "十字キー上", "dpad_down": "十字キー下",
    "dpad_left": "十字キー左", "dpad_right": "十字キー右",
    "start": "スタート", "back": "バック",
    "left_shoulder": "左ショルダー", "right_shoulder": "右ショルダー",
    "left_trigger": "左トリガー", "right_trigger": "右トリガー",
    "left_stick": "左スティック", "right_stick": "右スティック",
    "left_thumb": "左スティック押し込み", "right_thumb": "右スティック押し込み",
}


def px(*coordinates):
    return tuple(round(value * SCALE) for value in coordinates)


@lru_cache(maxsize=32)
def load_font(filename, size):
    font = ImageFont.truetype(ROOT / "Assets/Fonts" / filename, size,
                              layout_engine=ImageFont.Layout.BASIC)
    try:
        axes = font.get_variation_axes()
    except OSError:
        # 固定フォントには可変軸がない。
        return font
    if any(axis.get("name") == b"Weight" for axis in axes):
        font.set_variation_by_axes([
            400 if axis.get("name") == b"Weight" else axis["default"] for axis in axes
        ])
    return font


def engrave(draw, text, box, size, fill):
    # 字面の実寸で縮小・中央揃えし、矢印や句読点の余白も補正する。
    filename = "Inter-Regular.ttf" if text.isascii() and text.isalnum() else "NotoSansJP.ttf"
    x0, y0, x1, y1 = px(*box)
    size *= SCALE
    while True:
        font = load_font(filename, size)
        left, top, right, bottom = font.getbbox(text)
        width, height = right - left, bottom - top
        if width <= x1 - x0 and height <= y1 - y0:
            break
        ratio = min((x1 - x0) / max(1, width), (y1 - y0) / max(1, height))
        size = max(1, min(size - 1, int(size * ratio)))
    origin = ((x0 + x1 - width) // 2 - left, (y0 + y1 - height) // 2 - top)
    draw.text(origin, text, font=font, fill=fill)


def keyboard_names():
    source = (ROOT / "Library/Core/Public/Input/InputBindingNames.h").read_text(encoding="utf-8-sig")
    table = re.search(r"\bKeyNames\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;", source, re.S)
    if not table:
        raise ValueError("入力名の定義に KeyNames がありません。")
    names = re.findall(r'"([^"]+)"', table[1])
    if not names or len(set(names)) != len(names):
        raise ValueError("KeyNames が空か、キー名が重複しています。")
    return names


def draw_key(draw, name):
    label = KEY_LEGENDS.get(name, name)
    legend = SHORT_KEY_LEGENDS.get(name, label)
    mark = ""
    if name in PUNCTUATION:
        legend, label = PUNCTUATION[name]
    elif name.startswith("Numpad"):
        mark = "Num"
        legend = label = KEY_LEGENDS.get(name, name.removeprefix("Numpad"))
    elif name.startswith("Num") and name[3:].isdigit():
        legend = label = name[3:]
    elif name.endswith(("Shift", "Ctrl", "Alt")):
        mark = name[0]
        legend = label = name.removeprefix("Left").removeprefix("Right")

    draw.rounded_rectangle(px(3, 7, 61, 57), radius=8*SCALE, fill=EDGE, outline=INK, width=2*SCALE)
    draw.rounded_rectangle(px(3, 7, 61, 52), radius=8*SCALE, fill=FACE, outline=INK, width=2*SCALE)
    if mark:
        engrave(draw, mark, (9, 12, 26, 20), 10, EDGE)
    engrave(draw, legend, (8, 22 if mark else 13, 56, 47), 28, INK)
    return label


def arrow(draw, x, y, dx, dy, length, fill):
    # (dx, dy) は矢印が向く単位ベクトル。直交方向の幅で矢じりを描く。
    tip_x, tip_y = x + length * dx, y + length * dy
    base_x, base_y = tip_x - 5 * dx, tip_y - 5 * dy
    draw.line(px(x, y, base_x, base_y), fill=fill, width=3*SCALE)
    draw.polygon(px(tip_x, tip_y, base_x - 4*dy, base_y + 4*dx,
                    base_x + 4*dy, base_y - 4*dx), fill=fill)


def draw_mouse(draw, name):
    draw.rounded_rectangle(px(13, 4, 51, 60), radius=18*SCALE, fill=FACE, outline=INK, width=2*SCALE)
    if name == "move":
        for dx, dy in ((0, -1), (0, 1), (-1, 0), (1, 0)):
            arrow(draw, 32, 32, dx, dy, 14, INK)
        return
    if name == "wheel":
        draw.rounded_rectangle(px(28, 22, 36, 42), radius=4*SCALE, fill=INK)
        arrow(draw, 32, 20, 0, -1, 10, INK)
        arrow(draw, 32, 44, 0, 1, 10, INK)
        return
    # 円弧と矩形をつなぎ、選んだボタンを外形の内側まで塗る。
    if name in ("left", "right"):
        angle = 180 if name == "left" else 270
        draw.pieslice(px(16, 7, 48, 39), angle, angle + 90, fill=INK)
        x0, x1 = (16, 32) if name == "left" else (32, 48)
        draw.rectangle(px(x0, 23, x1, 30), fill=INK)
    draw.line(px(32, 6, 32, 31), fill=EDGE, width=SCALE)
    draw.line(px(15, 31, 49, 31), fill=EDGE, width=SCALE)
    draw.rounded_rectangle(px(28, 13, 36, 27), radius=4*SCALE,
                           fill=INK if name == "middle" else FACE, outline=EDGE, width=SCALE)
    for button, top in (("x1", 32), ("x2", 43)):
        draw.rounded_rectangle(px(10, top, 18, top+9), radius=3*SCALE,
                               fill=INK if name == button else FACE, outline=INK, width=SCALE)


FACE_DOTS = {"south": (32, 31), "east": (40, 23), "west": (24, 23), "north": (32, 15)}
DPAD_ARMS = {
    "up": (26, 9, 38, 24), "down": (26, 40, 38, 55),
    "left": (9, 26, 24, 38), "right": (40, 26, 55, 38),
}


def draw_pad(draw, name):
    if name in FACE_DOTS:
        draw.ellipse(px(3, 3, 61, 61), fill=INK, outline=FACE, width=2*SCALE)
        for position, (x, y) in FACE_DOTS.items():
            draw.ellipse(px(x-3, y-3, x+3, y+3), fill=FACE if position == name else INK,
                         outline=FACE, width=SCALE)
        engrave(draw, PAD_LABELS[name], (11, 37, 53, 50), 16, FACE)
    elif name.startswith("dpad_"):
        draw.polygon(px(23, 6, 41, 6, 41, 23, 58, 23, 58, 41, 41, 41,
                        41, 58, 23, 58, 23, 41, 6, 41, 6, 23, 23, 23),
                     fill=FACE, outline=INK, width=2*SCALE)
        draw.rectangle(px(*DPAD_ARMS[name.removeprefix("dpad_")]), fill=INK)
    elif name in ("start", "back"):
        draw.rounded_rectangle(px(5, 15, 59, 49), radius=17*SCALE, fill=INK, outline=FACE, width=2*SCALE)
        if name == "start":
            for y in (25, 32, 39):
                draw.line(px(22, y, 42, y), fill=FACE, width=2*SCALE)
        else:
            for x, y in ((21, 22), (28, 28)):
                draw.rectangle(px(x, y, x+15, y+13), fill=INK, outline=FACE, width=2*SCALE)
    else:
        side, control = name.split("_")
        label_box = (20, 21, 44, 43)
        if control == "shoulder":
            draw.rounded_rectangle(px(4, 17, 60, 47), radius=8*SCALE, fill=FACE, outline=INK, width=2*SCALE)
        elif control == "trigger":
            draw.rounded_rectangle(px(16, 4, 48, 60), radius=16*SCALE, fill=FACE, outline=INK, width=2*SCALE)
        else:
            draw.ellipse(px(6, 6, 58, 58), fill=INK, outline=FACE, width=2*SCALE)
            draw.ellipse(px(13, 13, 51, 51), fill=FACE)
            if control == "thumb":
                label_box = (22, 17, 42, 33)
                arrow(draw, 32, 35, 0, 1, 12, INK)
        engrave(draw, side[0].upper(), label_box, 25, INK)


def make_atlas():
    keys = keyboard_names()
    count = len(keys) + len(MOUSE_LABELS) + len(PAD_LABELS)
    rows = (count + COLUMNS - 1) // COLUMNS
    height = 1 << (rows * CELL - 1).bit_length()
    image = Image.new("RGBA", (COLUMNS * CELL, height))
    glyphs = []

    def add(prefix, family, name, painter, label=None):
        tile = Image.new("RGBA", (CELL * SCALE, CELL * SCALE))
        drawn_label = painter(ImageDraw.Draw(tile), name)
        column, row = len(glyphs) % COLUMNS, len(glyphs) // COLUMNS
        image.paste(tile.resize((CELL, CELL), Image.Resampling.BOX), (column * CELL, row * CELL))
        glyphs.append({"id": f"{prefix}.{name}", "family": family, "cell": [column, row],
                       "label": drawn_label if label is None else label})

    for name in keys:
        add("kb", "keyboard", name, draw_key)
    for name, label in MOUSE_LABELS.items():
        add("mouse", "mouse", name, draw_mouse, label)
    for name, label in PAD_LABELS.items():
        add("pad", "gamepad_generic", name, draw_pad, label)
    return image, {
        "version": 1, "atlas": "UI/InputGlyphs/input_glyphs.png",
        "width": image.width, "height": image.height, "cell_width": CELL, "cell_height": CELL,
        "unassigned_label": "(未割当)", "glyphs": glyphs,
    }


def main():
    parser = argparse.ArgumentParser(description="入力グリフのアトラス画像と対応表を生成する。")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "Assets/UI/InputGlyphs",
                        help="画像と JSON の出力先")
    output = parser.parse_args().output_dir
    image, atlas = make_atlas()
    output.mkdir(parents=True, exist_ok=True)
    image.save(output / "input_glyphs.png", format="PNG")
    with (output / "input_glyphs.json").open("w", encoding="utf-8", newline="\n") as stream:
        json.dump(atlas, stream, ensure_ascii=False, indent=2)
        stream.write("\n")


if __name__ == "__main__":
    main()
