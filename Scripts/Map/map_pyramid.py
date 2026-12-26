"""合成済みの地図からズームの段を作り、各段のタイルと目録を組み立てる。"""

import numpy as np


def validate_region(region):
    if (not isinstance(region, str) or not region or not region.isascii()
            or any(not (c.isalnum() or c in "_-") for c in region)):
        raise ValueError("地域名には半角英数字、_、- だけを指定してください。")


def _validate_rgba(rgba):
    if (not isinstance(rgba, np.ndarray) or rgba.dtype != np.uint8 or rgba.ndim != 3
            or rgba.shape[2] != 4 or min(rgba.shape[:2]) < 1):
        raise ValueError("地図には空でない uint8 の RGBA 画像（高さ×幅×4）を指定してください。")


def _validate_tile_size(tile_size):
    if type(tile_size) is not int or tile_size < 4:
        raise ValueError("tile_size は 4 以上の整数にしてください。")


def _half_size(rgba):
    height, width = rgba.shape[:2]
    if height % 2 or width % 2:
        rgba = np.pad(rgba, ((0, height % 2), (0, width % 2), (0, 0)), mode="edge")
    # 4 画素の和が 255 を超えてもよいように、加算の前に 16 ビットに広げる。
    total = rgba[::2, ::2].astype(np.uint16)
    total += rgba[::2, 1::2]
    total += rgba[1::2, ::2]
    total += rgba[1::2, 1::2]
    total += 2
    total //= 4
    return total.astype(np.uint8)


def build_levels(rgba, base_limit=2048):
    """長辺が縮小版の上限を超える段だけを、原寸から順に返す。"""
    _validate_rgba(rgba)
    if type(base_limit) is not int or base_limit < 1:
        raise ValueError("base_limit は 1 以上の整数にしてください。")
    levels = []
    while max(rgba.shape[:2]) > base_limit:
        levels.append(rgba)
        if max(rgba.shape[:2]) <= 2 * base_limit:
            break
        rgba = _half_size(rgba)
    return levels


def _tile_regions(width, height, tile_size):
    for y, top in enumerate(range(0, height, tile_size)):
        for x, left in enumerate(range(0, width, tile_size)):
            yield x, y, left, top, min(tile_size, width - left), min(tile_size, height - top)


def split_tiles(level_rgba, tile_size):
    """左上から行ごとにタイルを切り出し、端の余白を右端の列と下端の行で埋める。"""
    _validate_rgba(level_rgba)
    _validate_tile_size(tile_size)
    height, width = level_rgba.shape[:2]
    for x, y, left, top, w, h in _tile_regions(width, height, tile_size):
        tile = level_rgba[top:top + h, left:left + w]
        if w < tile_size or h < tile_size:
            tile = np.pad(tile, ((0, tile_size - h), (0, tile_size - w), (0, 0)), mode="edge")
        yield x, y, tile, w, h


def _tile_path(level, x, y):
    return f"z{level}/{x}_{y}.png"


def tile_files(manifest):
    """目録全体の段・列・行を確かめ、番号だけから出力ファイル名を組み立てる。"""
    if (not isinstance(manifest, dict) or type(manifest.get("version")) is not int
            or manifest["version"] != 1 or not isinstance(manifest.get("levels"), list)):
        raise ValueError("目録の版または段の一覧が正しくありません。")
    paths = []
    for level in manifest["levels"]:
        if not isinstance(level, dict) or not isinstance(level.get("tiles"), list):
            raise ValueError("段にタイルの一覧がありません。")
        index = level.get("level")
        if type(index) is not int or index < 0:
            raise ValueError("段の番号は 0 以上の整数にしてください。")
        for tile in level["tiles"]:
            if not isinstance(tile, dict):
                raise ValueError("タイルの形式が正しくありません。")
            x, y = tile.get("x"), tile.get("y")
            if any(type(n) is not int or n < 0 for n in (x, y)):
                raise ValueError("タイルの列と行は 0 以上の整数にしてください。")
            paths.append(f"tiles/{_tile_path(index, x, y)}")
    return paths


def build_tile_manifest(rgba, region, base_width, base_height, tile_size=512):
    """目録と、目録順に出力先の相対パスと画素を返すイテレータを作る。"""
    validate_region(region)
    _validate_tile_size(tile_size)
    if any(type(n) is not int or n < 1 for n in (base_width, base_height)):
        raise ValueError("縮小版の幅と高さは 1 以上の整数にしてください。")
    levels = build_levels(rgba)
    root = f"Assets/Maps/{region}"
    manifest = {
        "version": 1,
        "region": region,
        "tile_size": tile_size,
        "source_width": rgba.shape[1],
        "source_height": rgba.shape[0],
        "base": {"logical_path": f"{root}/Map.png", "width": base_width, "height": base_height},
        "levels": [],
    }
    for index, image in enumerate(levels):
        height, width = image.shape[:2]
        tiles = []
        for x, y, left, top, w, h in _tile_regions(width, height, tile_size):
            tiles.append({
                "x": x, "y": y,
                "logical_path": f"{root}/{_tile_path(index, x, y)}",
                "uv": [left / width, top / height, (left + w) / width, (top + h) / height],
                "content": [w, h],
            })
        manifest["levels"].append({
            "level": index, "width": width, "height": height,
            "tiles_x": (width + tile_size - 1) // tile_size,
            "tiles_y": (height + tile_size - 1) // tile_size,
            "tile_count": len(tiles), "tiles": tiles,
        })

    # 余白を埋めたタイルを全枚数分メモリに持たず、書き出すときに 1 枚ずつ作る。
    files = ((f"tiles/{_tile_path(index, x, y)}", tile)
             for index, image in enumerate(levels)
             for x, y, tile, _, _ in split_tiles(image, tile_size))
    return manifest, files
