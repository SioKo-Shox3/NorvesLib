"""高密度、間引きのみ、焼き込み済みのモデルを同じ条件で 1 枚ずつ描く。"""

import math
import os
from pathlib import Path
import sys
import tempfile
from time import perf_counter


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy
import bake_core
import bake_cycles
import bpy_stage
import common
import rig_core


RENDER_FIELDS = {
    "high": ("path", None),
    "decimated": ("path?", None),
    "baked": ("path", None),
    "output_dir": ("path", None),
    "record": ("path", None),
    "target_triangles": ("int?", None, 1, None),
    "width": ("int", 1024, 16, 8192),
    "height": ("int", 1024, 16, 8192),
    "samples": ("int", 64, 1, 4096),
    "seed": ("int", 0, 0, 2147483647),
}

CAMERA_FIELDS = {
    "location": ("vector", None),
    "target": ("vector", None),
    "fov_deg": ("number", 40, 1, 170),
}

SUN_FIELDS = {
    "direction": ("vector", [1, 1, -2]),
    "strength": ("number", 3, 0, None),
    "angle_deg": ("number", 1, 0, 180),
}

WORLD_FIELDS = {
    "color": ("vector", [0.5, 0.5, 0.5]),
    "strength": ("number", 0.5, 0, None),
}

MODELS = ("high", "decimated", "baked")


def _inputs(config):
    return [config[key] for key in MODELS if config[key] is not None]


def _outputs(config):
    return {key: Path(config["output_dir"]) / f"{key}.png" for key in MODELS}


def _check_paths(config):
    # 未作成の出力は絶対パスで、既存のファイルはハードリンクも含めて照合する。
    try:
        inputs = []
        for source in _inputs(config):
            path = Path(source)
            inputs.append(path.resolve())
            if path.is_file():
                inputs.extend(bake_core.referenced_files(path))
        directory = Path(config["output_dir"]).resolve()
        if directory in inputs or (directory.exists() and not directory.is_dir()):
            raise rig_core.SettingsError("output_dir にはフォルダを指定してください。")
        used = inputs + [directory]
        for path in [*_outputs(config).values(), Path(config["record"])]:
            dest = path.resolve()
            exists = dest.exists()
            for other in used:
                if dest == other or (exists and other.exists() and dest.samefile(other)):
                    raise rig_core.SettingsError(f"出力先 {path} が {other} と重なっています。")
            if exists and not dest.is_file():
                raise rig_core.SettingsError(f"保存先にファイルを指定してください（{path}）。")
            used.append(dest)
    except rig_core.SettingsError:
        raise
    except bake_core.BakeError as error:
        raise rig_core.SettingsError(str(error)) from error
    except (OSError, RuntimeError, ValueError) as error:
        raise rig_core.SettingsError("入力と保存先のパスを確認してください。") from error


def validate(raw):
    if not isinstance(raw, dict):
        raise rig_core.SettingsError("描画の設定はオブジェクトにしてください。")
    fields = raw.copy()
    camera = rig_core.validate_fields("camera", fields.pop("camera", None), CAMERA_FIELDS)
    sun = rig_core.validate_fields("sun", fields.pop("sun", {}), SUN_FIELDS)
    world = rig_core.validate_fields("world", fields.pop("world", {}), WORLD_FIELDS)
    config = rig_core.validate_fields("render_compare", fields, RENDER_FIELDS)
    if config["decimated"] is not None and config["target_triangles"] is not None:
        raise rig_core.SettingsError("decimated と target_triangles は同時に指定できません。")
    for key in ("high", "decimated"):
        if config[key] is not None and Path(config[key]).suffix.lower() not in (".glb", ".gltf", ".blend"):
            raise rig_core.SettingsError(f"{key} には .glb、.gltf、.blend のいずれかを指定してください。")
    if Path(config["baked"]).suffix.lower() != ".gltf":
        raise rig_core.SettingsError("baked には焼き込み済みの .gltf を指定してください。")
    if camera["location"] == camera["target"]:
        raise rig_core.SettingsError("camera の location と target は別の位置にしてください。")
    if not any(sun["direction"]):
        raise rig_core.SettingsError("sun.direction の長さを 0 より大きくしてください。")
    if not all(0 <= channel <= 1 for channel in world["color"]):
        raise rig_core.SettingsError("world.color の各成分は 0〜1 にしてください。")
    _check_paths(config)
    return dict(config, camera=camera, sun=sun, world=world)


def _rotation(direction):
    """カメラと太陽光の局所 −Z 軸を指定方向へ向ける XYZ オイラー角を返す。"""
    x, y, z = direction
    horizontal = math.hypot(x, y)
    # 水平面では +Y を正面とし、真上・真下では画面の右を +X に固定する。
    yaw = math.atan2(-x, y) if horizontal else 0.0
    return math.atan2(horizontal, -z), 0.0, yaw


def _setup_scene(config):
    scene = bpy.context.scene
    bake_cycles.configure_cycles(config["samples"], config["seed"])

    # glTF の +Y は取り込み時に Blender の +Z になる。設定の座標は変換しない。
    camera = config["camera"]
    lens = bpy.data.cameras.new("CompareCamera")
    lens.sensor_fit = "HORIZONTAL"
    lens.angle = math.radians(camera["fov_deg"])
    view = bpy.data.objects.new("CompareCamera", lens)
    scene.collection.objects.link(view)
    view.location = camera["location"]
    view.rotation_euler = _rotation([t - p for t, p in zip(camera["target"], camera["location"])])
    scene.camera = view

    sun = config["sun"]
    light = bpy.data.lights.new("CompareSun", "SUN")
    light.energy = sun["strength"]
    light.angle = math.radians(sun["angle_deg"])
    lamp = bpy.data.objects.new("CompareSun", light)
    scene.collection.objects.link(lamp)
    lamp.rotation_euler = _rotation(sun["direction"])

    world = bpy.data.worlds.new("CompareWorld")
    if world.node_tree is None:
        world.use_nodes = True
    nodes = world.node_tree.nodes
    nodes.clear()
    background = nodes.new("ShaderNodeBackground")
    background.inputs["Color"].default_value = (*config["world"]["color"], 1.0)
    background.inputs["Strength"].default_value = config["world"]["strength"]
    output = nodes.new("ShaderNodeOutputWorld")
    world.node_tree.links.new(background.outputs["Background"], output.inputs["Surface"])
    scene.world = world

    scene.display_settings.display_device = "sRGB"
    scene.view_settings.view_transform = "Standard"
    scene.view_settings.look = "None"
    scene.view_settings.exposure = 0
    scene.view_settings.gamma = 1
    render = scene.render
    render.resolution_x = config["width"]
    render.resolution_y = config["height"]
    render.resolution_percentage = 100
    render.film_transparent = False
    render.image_settings.file_format = "PNG"
    render.image_settings.color_mode = "RGB"
    render.image_settings.color_depth = "8"


def _render(config, key, path, output, target=None):
    bpy_stage.reset_empty_scene()
    obj = bpy_stage.load_single_mesh(path, None, "比較用のメッシュ")
    if Path(path).suffix.lower() == ".blend":
        bpy_stage.check_blend_paths([*_outputs(config).values(), Path(config["record"])])
    bpy_stage.apply_object_transform(obj)
    if target is None:
        triangles = bpy_stage.mesh_counts(obj)["triangles"]
    else:
        triangles = bpy_stage.decimate(obj, target)
    if not triangles:
        raise bpy_stage.StageError(f"モデルに三角形がありません（{path}）。")

    _setup_scene(config)
    bpy.context.scene.render.filepath = str(output)
    started = perf_counter()
    try:
        result = bpy.ops.render.render(write_still=True)
    except RuntimeError as error:
        raise bpy_stage.StageError(f"{key} の描画に失敗しました（{error}）。") from error
    seconds = perf_counter() - started
    if "FINISHED" not in result or not output.is_file():
        raise bpy_stage.StageError(f"{key} の描画と PNG の保存を完了できませんでした。")
    common.log_line("RENDER_COMPARE", {"model": key, "triangles": triangles, "seconds": seconds})
    return triangles


def run(config):
    inputs = _inputs(config)
    for path in inputs:
        if not os.path.isfile(path):
            raise bpy_stage.StageError(f"入力モデルが見つかりません（{path}）。")

    outputs = _outputs(config)
    try:
        os.makedirs(config["output_dir"], exist_ok=True)
        # 既存の PNG を今回の結果と取り違えないように、3 枚そろってから移す。
        with tempfile.TemporaryDirectory(dir=config["output_dir"]) as directory:
            images = {key: Path(directory) / path.name for key, path in outputs.items()}
            _render(config, "high", config["high"], images["high"])
            baked_count = _render(config, "baked", config["baked"], images["baked"])
            target = config["target_triangles"]
            if config["decimated"] is None and target is None:
                target = baked_count
            source = config["decimated"] or config["high"]
            _render(config, "decimated", source, images["decimated"], target)
            for key, path in outputs.items():
                images[key].replace(path)
    except OSError as error:
        raise bpy_stage.StageError(f"比較画像を保存できません（{error}）。") from error
    return bpy_stage.StageResult(inputs=inputs, outputs=[str(path) for path in outputs.values()])


if __name__ == "__main__":
    bpy_stage.run_stage("render_compare", validate, run)
