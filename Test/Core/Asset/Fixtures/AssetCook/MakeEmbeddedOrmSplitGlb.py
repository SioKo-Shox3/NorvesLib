# 別々の埋め込み画像から ORM を生成するクック試験用 GLB を作る。
import json
import struct
import zlib
from pathlib import Path


def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def solid_png(rgba):
    width = height = 8
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    row = b"\x00" + bytes(rgba) * width
    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", zlib.compress(row * height, 9))
        + png_chunk(b"IEND", b"")
    )


def make_glb():
    binary = bytearray()
    views = []

    def add_view(data):
        while len(binary) % 4:
            binary.append(0)
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
        binary.extend(data)
        return len(views) - 1

    add_view(struct.pack("<9f", 0, 0, 0, 1, 0, 0, 0, 1, 0))
    add_view(struct.pack("<9f", 0, 0, 1, 0, 0, 1, 0, 0, 1))
    add_view(struct.pack("<6f", 0, 0, 1, 0, 0, 1))
    add_view(struct.pack("<3H", 0, 1, 2))
    image_views = [
        add_view(solid_png((200, 50, 20, 255))),
        add_view(solid_png((64, 8, 16, 255))),
        add_view(solid_png((0, 128, 192, 255))),
    ]
    document = {
        "asset": {"version": "2.0"},
        "buffers": [{"byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
            {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": 3, "type": "SCALAR"},
        ],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
        "nodes": [{"mesh": 0}],
        "scenes": [{"nodes": [0]}],
        "scene": 0,
        "images": [{"bufferView": view, "mimeType": "image/png"} for view in image_views],
        "textures": [{"source": index} for index in range(3)],
        "materials": [{
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicRoughnessTexture": {"index": 2}},
            "occlusionTexture": {"index": 1},
        }],
    }
    encoded = json.dumps(document, separators=(",", ":")).encode("utf-8")
    encoded += b" " * (-len(encoded) % 4)
    binary.extend(b"\x00" * (-len(binary) % 4))
    length = 12 + 8 + len(encoded) + 8 + len(binary)
    return (
        struct.pack("<4sII", b"glTF", 2, length)
        + struct.pack("<I4s", len(encoded), b"JSON") + encoded
        + struct.pack("<I4s", len(binary), b"BIN\x00") + binary
    )


if __name__ == "__main__":
    Path(__file__).with_name("embedded_orm_split.glb").write_bytes(make_glb())
