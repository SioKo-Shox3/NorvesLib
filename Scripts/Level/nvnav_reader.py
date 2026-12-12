"""NVNAV v0 と NVPKG の Nav0 を読み、世界座標から通行可否と連結成分を引く。"""

from dataclasses import dataclass, field
import math
from pathlib import Path
import struct
import sys

import numpy as np


_HEADER_SIZE = 128
_RECORD = struct.Struct("<iiQQIHH")
_BLOCKING_FLAGS = 0x1D


class NvnavError(ValueError):
    """読み込みに失敗した理由を CookedNavParseStatus の名前で保持する。"""

    def __init__(self, status, message="NVNAV の読み込みに失敗しました。"):
        self.status = status
        super().__init__(f"{message} ({status})")


@dataclass
class NvnavTile:
    """各チャンネルの第 1 軸はローカル Z、第 2 軸はローカル X。"""

    region_base: int
    region_count: int
    height: np.ndarray
    flags: np.ndarray
    slope_q: np.ndarray
    clearance_q: np.ndarray
    grass_q: np.ndarray
    region: np.ndarray


def _merge_regions(tiles):
    # 境に出ない成分は元の大域番号をそのまま使える。
    parents = {}

    def root(region):
        entry = region
        while region in parents:
            region = parents[region]
        while entry in parents:
            parent = parents[entry]
            parents[entry] = region
            entry = parent
        return region

    def join_edges(first, second, edge, opposite):
        for left, right, left_flags, right_flags in zip(first.region[edge], second.region[opposite],
                                                        first.flags[edge], second.flags[opposite]):
            if left and right and not ((left_flags | right_flags) & _BLOCKING_FLAGS):
                a = root(first.region_base + int(left))
                b = root(second.region_base + int(right))
                if a != b:
                    parents[max(a, b)] = min(a, b)

    for (x, z), tile in tiles.items():
        east = tiles.get((x + 1, z))
        if east is not None:
            join_edges(tile, east, (slice(None), -1), (slice(None), 0))
        south = tiles.get((x, z + 1))
        if south is not None:
            join_edges(tile, south, -1, 0)
    return {region: root(region) for region in parents}


@dataclass
class NvnavGrid:
    """焼いた格子の設定とタイルを保持し、タイル境界をまたぐ大域番号を返す。"""

    origin_x: float
    origin_z: float
    cell_size: float
    tile_cells: int
    tile_min_x: int
    tile_min_z: int
    tile_count_x: int
    tile_count_z: int
    max_walkable_slope_degrees: float
    cliff_step_height: float
    shallow_water_depth: float
    deep_water_depth: float
    source_terrain_hash: int
    payload_hash: int
    tiles: dict[tuple[int, int], NvnavTile]
    _regions: dict[int, int] = field(init=False, repr=False)

    def __post_init__(self):
        self._regions = _merge_regions(self.tiles)

    def world_to_global_cell(self, x, z):
        """世界座標を大域セル座標 (X, Z) に変換する。非有限の座標には None を返す。"""
        cx = (x - self.origin_x) / self.cell_size
        cz = (z - self.origin_z) / self.cell_size
        if not math.isfinite(cx) or not math.isfinite(cz):
            return None
        return math.floor(cx), math.floor(cz)

    def global_cell_center(self, gx, gz):
        """大域セルの中心を世界座標 (X, Z) で返す。"""
        return (self.origin_x + (gx + 0.5) * self.cell_size,
                self.origin_z + (gz + 0.5) * self.cell_size)

    def _cell_at_global(self, gx, gz):
        tile_x, col = divmod(gx, self.tile_cells)
        tile_z, row = divmod(gz, self.tile_cells)
        tile = self.tiles.get((tile_x, tile_z))
        return None if tile is None else (tile, row, col)

    def cell_at(self, x, z):
        """世界座標にある (タイル, 行, 列) を返す。タイルがない位置は None。"""
        coords = self.world_to_global_cell(x, z)
        return None if coords is None else self._cell_at_global(*coords)

    def flags_at(self, x, z):
        """セルの Flags を返す。タイルがない位置は 0。"""
        cell = self.cell_at(x, z)
        if cell is None:
            return 0
        tile, row, col = cell
        return int(tile.flags[row, col])

    def passable_at(self, x, z):
        return self.region_at(x, z) != 0

    def region_at(self, x, z):
        """通れるセルの大域成分番号を返す。通れない位置は 0。"""
        coords = self.world_to_global_cell(x, z)
        return 0 if coords is None else self.region_at_global(*coords)

    def region_at_global(self, gx, gz):
        """大域セルの併合済み成分番号を返す。タイルがないセルや通れないセルは 0。"""
        cell = self._cell_at_global(gx, gz)
        if cell is None:
            return 0
        tile, row, col = cell
        local = int(tile.region[row, col])
        if not local or int(tile.flags[row, col]) & _BLOCKING_FLAGS:
            return 0
        region = tile.region_base + local
        return self._regions.get(region, region)

    def dense_grid(self):
        """タイルの外接範囲を覆う高さ・通行格子（行 Z、列 X）と左上の大域セル座標を返す。"""
        side = self.tile_cells
        gx0, gz0 = self.tile_min_x * side, self.tile_min_z * side
        shape = (self.tile_count_z * side, self.tile_count_x * side)
        heights = np.zeros(shape, dtype=np.float64)
        passable = np.zeros(shape, dtype=bool)
        for (tx, tz), tile in self.tiles.items():
            row, col = tz * side - gz0, tx * side - gx0
            cells = np.s_[row:row + side, col:col + side]
            walkable = (tile.region > 0) & ((tile.flags & _BLOCKING_FLAGS) == 0)
            if np.any(walkable & ~np.isfinite(tile.height)):
                raise NvnavError("InvalidCellData", "通れるナビセルの高さが非有限です。")
            passable[cells] = walkable
            np.copyto(heights[cells], tile.height, where=walkable)
        return heights, passable, gx0, gz0


def _fnv1a(*parts):
    value = 0xcbf29ce484222325
    for part in parts:
        for byte in part:
            value = ((value ^ byte) * 0x100000001b3) & 0xffffffffffffffff
    return value


def _package_nav(data, entry_name):
    if len(data) < 96:
        raise NvnavError("HeaderTooSmall", "NVPKG のヘッダが短すぎます。")
    header, major, minor, endian, record_size, size, count, flags = struct.unpack_from("<IHHIIQII", data, 8)
    table, table_size, names, names_size, blobs = struct.unpack_from("<5Q", data, 40)
    alignment, reserved0, reserved1 = struct.unpack_from("<IIQ", data, 80)
    if (major, minor) != (1, 0):
        raise NvnavError("UnsupportedVersion", "NVPKG の版が未対応です。")
    if endian != 0x01020304:
        raise NvnavError("EndianMismatch", "NVPKG のバイト順が不正です。")
    if header != 96:
        raise NvnavError("HeaderSizeMismatch", "NVPKG のヘッダ長が不正です。")
    if size != len(data):
        raise NvnavError("FileSizeMismatch", "NVPKG のファイル長が一致しません。")
    if flags or reserved0 or reserved1:
        raise NvnavError("ReservedFieldNonZero", "NVPKG の予約欄が不正です。")
    if record_size != 64:
        raise NvnavError("RecordSizeMismatch", "NVPKG のエントリ長が不正です。")
    if (alignment < 8 or alignment & (alignment - 1) or table_size != count * 64
            or table < 96 or table + table_size > names or names + names_size > blobs
            or blobs > size or any(pos % alignment for pos in (table, names, blobs))):
        raise NvnavError("TableLayoutMismatch", "NVPKG の表またはデータの配置が不正です。")

    target = None if entry_name is None else entry_name.encode("utf-8")
    seen = set()
    matches = []
    for pos in range(table, table + table_size, 64):
        name_pos, name_size, kind, compression, flags = struct.unpack_from("<QI4sII", data, pos)
        offset, stored, unpacked, checksum, reserved = struct.unpack_from("<5Q", data, pos + 24)
        if (not name_size or not names <= name_pos <= names + names_size - name_size
                or compression or flags or reserved or stored != unpacked or offset % alignment
                or not blobs <= offset <= size - stored):
            raise NvnavError("InvalidBlob", "NVPKG のエントリの形式または範囲が不正です。")
        name = bytes(data[name_pos:name_pos + name_size])
        if b"\0" in name or (name, kind) in seen:
            raise NvnavError("InvalidBlob", "NVPKG のエントリ名が不正または重複しています。")
        seen.add((name, kind))
        if kind == b"Nav0" and (target is None or name == target):
            matches.append((data[offset:offset + stored], checksum))
    if len(matches) != 1:
        raise NvnavError("InvalidBlob", "指定に一致する NVPKG の Nav0 エントリがちょうど 1 件必要です。")
    nav, checksum = matches[0]
    if _fnv1a(nav) != checksum:
        raise NvnavError("PayloadHashMismatch", "NVPKG の Nav0 エントリのハッシュが一致しません。")
    return nav


def _align64(offset):
    return (offset + 63) & ~63


def _read_nav(data):
    if not data:
        raise NvnavError("InvalidBlob")
    if len(data) < _HEADER_SIZE:
        raise NvnavError("HeaderTooSmall")
    if data[:8] != b"NVNAVv0\0":
        raise NvnavError("BadMagic")
    header, major, minor, endian, flags, size, checksum, source = struct.unpack_from("<IHHIIQQQ", data, 8)
    if (major, minor) != (0, 0):
        raise NvnavError("UnsupportedVersion")
    if endian != 0x01020304:
        raise NvnavError("EndianMismatch")
    if header != _HEADER_SIZE:
        raise NvnavError("HeaderSizeMismatch")
    if size != len(data):
        raise NvnavError("FileSizeMismatch")
    if flags:
        raise NvnavError("ReservedFieldNonZero")
    if _fnv1a(data[:32], data[40:]) != checksum:
        raise NvnavError("PayloadHashMismatch")

    ox, oz, cell, side, min_x, min_z, nx, nz, count, record_size = struct.unpack_from("<ddfIii4I", data, 48)
    if (not all(map(math.isfinite, (ox, oz, cell))) or cell <= 0 or not 1 <= side <= 1024
            or not 1 <= count <= nx * nz):
        raise NvnavError("InvalidGrid")
    bake = struct.unpack_from("<4f", data, 96)
    if not all(math.isfinite(v) and v >= 0 for v in bake):
        raise NvnavError("InvalidBakeSettings")
    if record_size != _RECORD.size:
        raise NvnavError("RecordSizeMismatch")
    table, payload = struct.unpack_from("<QQ", data, 112)
    table_end = _HEADER_SIZE + count * _RECORD.size
    if table != _HEADER_SIZE or payload != _align64(table_end) or payload > size:
        raise NvnavError("TableLayoutMismatch")
    # C++ の座標表にはタイル座標ごとに uint32_t の添字が入る。
    if nx * nz > (2 * sys.maxsize + 1) // 4:
        raise NvnavError("IntegerOverflow")

    cells = side * side
    previous_end = table_end
    previous_coord = None
    next_base = 0
    tiles = {}
    for index in range(count):
        x, z, offset, length, base, regions, reserved = _RECORD.unpack_from(data, table + index * record_size)
        expected = _align64(previous_end)
        if reserved or any(data[previous_end:expected]):
            raise NvnavError("ReservedFieldNonZero")
        if not (min_x <= x < min_x + nx and min_z <= z < min_z + nz):
            raise NvnavError("TileIndexOutOfRange")
        if previous_coord is not None and (z, x) <= previous_coord:
            raise NvnavError("TileOrderMismatch")
        end = offset + length
        if offset != expected or length != cells * 10 or end > size or (index == count - 1 and end != size):
            raise NvnavError("TileRangeMismatch")
        if base != next_base:
            raise NvnavError("RegionBaseMismatch")
        next_base += regions
        if next_base > 0xffffffff:
            raise NvnavError("IntegerOverflow")

        def channel(dtype, start):
            return np.frombuffer(data, dtype, cells, offset + start * cells).reshape(side, side)

        tile = NvnavTile(base, regions, channel("<f4", 0), channel("u1", 4), channel("u1", 5),
                         channel("u1", 6), channel("u1", 7), channel("<u2", 8))
        if np.any(tile.flags & 0xe0):
            raise NvnavError("InvalidCellData")
        if np.any(tile.region > regions):
            raise NvnavError("RegionOutOfRange")
        blocked = (tile.flags & _BLOCKING_FLAGS) != 0
        if np.any(blocked & (tile.region != 0)) or np.any(~blocked & (tile.region == 0)):
            raise NvnavError("RegionFlagsMismatch")
        tiles[x, z] = tile
        previous_end = end
        previous_coord = (z, x)
    return NvnavGrid(ox, oz, cell, side, min_x, min_z, nx, nz, *bake, source, checksum, tiles)


def load_nvnav(path, entry_name=None) -> NvnavGrid:
    """生の NVNAV または NVPKG 内で名前が一致する Nav0 を読む。"""
    try:
        data = memoryview(Path(path).read_bytes())
    except OSError as error:
        raise NvnavError("InvalidBlob", f"ナビのファイルを読み込めません。{error}") from error
    if data[:8] == b"NVPKGv1\0":
        data = _package_nav(data, entry_name)
    return _read_nav(data)
