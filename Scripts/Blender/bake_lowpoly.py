"""高密度メッシュから低ポリメッシュへ Cycles で焼き、静的 glTF と AssetCook の仕様を出力する。"""

import math
import os
from pathlib import Path
import sys
from time import perf_counter


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy
import bake_core
import bake_cycles
import bpy_stage
import common
import export_gltf
import rig_core


def validate(raw):
    config = rig_core.validate_stage_config(raw)
    if config["stage"] != "bake":
        raise rig_core.SettingsError("stage は bake にしてください。")
    return config


def check_paths(inputs, outputs):
    """まだない出力同士の重複と、既存ファイルへの別名やリンクも調べる。"""
    existing = []
    for path in inputs:
        if not path.is_file():
            raise bpy_stage.StageError(f"入力ファイルが見つかりません。{path}")
        existing.append(path)
        existing.extend(bake_core.referenced_files(path))
    directories = {path.parent.resolve() for path in outputs}
    seen = set()
    for path in outputs:
        resolved = path.resolve()
        if resolved in directories or (path.parent.exists() and not path.parent.is_dir()):
            raise bpy_stage.StageError(f"出力ファイルとフォルダの指定が重なっています。{path}")
        if resolved in seen:
            raise bpy_stage.StageError(f"出力先が重複しています。{path}")
        seen.add(resolved)
        if path.exists():
            if not path.is_file():
                raise bpy_stage.StageError(f"出力先がファイルではありません。{path}")
            for other in existing:
                if path.samefile(other):
                    raise bpy_stage.StageError(f"出力先 {path} が {other} と同じファイルです。")
            existing.append(path)


def _outputs(config, output, work, spec_path, spec):
    return [
        work, work.with_suffix(".bin"), output.with_suffix(".bin"),
        *(output.parent / asset["source_path"] for asset in spec["assets"]),
        output.parent / "bake_record.json", spec_path, Path(config["record"]),
    ]


def preflight(config, sources, output, work, spec_path):
    settings = config["settings"]
    if output.suffix != ".gltf":
        raise bpy_stage.StageError("出力ファイルの拡張子は .gltf にしてください。")
    spec = bake_core.asset_set_spec(output.stem, settings["logical_root"], settings["texture_formats"])
    inputs = [Path(path) for path in sources]
    if settings["profile"]:
        profile_path = Path(settings["profile"])
        inputs.append(profile_path)
        profile = common.read_json(profile_path)
        if not isinstance(profile, dict):
            raise bpy_stage.StageError("予算の JSON はオブジェクトで指定してください。")
        bake_core.budget_profile(profile)

    check_paths(inputs, _outputs(config, output, work, spec_path, spec))
    if settings["texture_formats"] == "bc":
        common.log_line("WARNING", {
            "message": "現在の AssetCook --asset-set は BC 形式を受け付けません。一括処理には rgba8 を指定してください。",
        })
    return spec


def _finished(result, operation):
    if "FINISHED" not in result:
        raise bpy_stage.StageError(f"{operation}を完了できません。")


def smooth_low(low):
    """間引きで形が変わった面の法線を作り直す。"""
    mesh = low.data
    if mesh.has_custom_normals:
        bpy_stage.select_only([low], low)
        _finished(bpy.ops.mesh.customdata_custom_splitnormals_clear(), "カスタム法線の削除")
    for name in ("sharp_edge", "sharp_face"):
        attribute = mesh.attributes.get(name)
        if attribute is not None:
            mesh.attributes.remove(attribute)
    mesh.update()


def rename_high(high, low_path):
    """低ポリ側のオブジェクト名に連番が付かないよう、取り込み前に名前を空ける。"""
    extension = Path(low_path).suffix.lower()
    names = {high.name}
    if extension == ".blend":
        with bpy.data.libraries.load(low_path, link=False) as (source, _):
            names.update(source.objects)
    elif extension in (".gltf", ".glb"):
        # 無名のノードが参照するデータの名前も、取り込み中はオブジェクト名になり得る。
        try:
            document = export_gltf.read_export(low_path, extension[1:])
            for key in ("nodes", "meshes", "cameras"):
                names.update(item.get("name") for item in document.get(key, []))
            lighting = document.get("extensions", {}).get("KHR_lights_punctual", {})
            names.update(light.get("name") for light in lighting.get("lights", []))
        except (bpy_stage.StageError, ValueError, TypeError, AttributeError) as error:
            raise bpy_stage.StageError(f"低ポリメッシュの名前を読み取れません。{low_path}") from error

    index = 0
    while f"NorvesBakeHigh_{index}" in names:
        index += 1
    high.name = f"NorvesBakeHigh_{index}"


def prepare_meshes(path, settings):
    bpy_stage.reset_empty_scene()
    high = bpy_stage.load_single_mesh(path, settings["high_object"], "高密度メッシュ")
    bpy_stage.apply_object_transform(high)
    if settings["low"]:
        rename_high(high, settings["low"])
        low = bpy_stage.load_single_mesh(settings["low"], settings["low_object"], "低ポリメッシュ")
        if low.data == high.data:
            low.data = low.data.copy()
        bpy_stage.apply_object_transform(low)
    else:
        low = high.copy()
        low.data = high.data.copy()
        bpy.context.scene.collection.objects.link(low)
        bpy_stage.decimate(low, settings["target_triangles"])
        smooth_low(low)
    bpy_stage.triangulate(low)
    bpy.context.view_layer.update()

    # 変換を適用済みなので、各オブジェクトの箱を同じ座標系で比較できる。
    high_bounds = bpy_stage.world_bounds(high.bound_box)
    low_bounds = bpy_stage.world_bounds(low.bound_box)
    deviation = bake_core.bounds_deviation(high_bounds, low_bounds)
    tolerance = settings["bbox_tolerance"]
    stats = {
        "high_triangles": bpy_stage.mesh_counts(high)["triangles"],
        "low_triangles": bpy_stage.mesh_counts(low)["triangles"],
        "bbox_deviation": deviation, "bbox_tolerance": tolerance,
    }
    common.log_line("MESH_STATS", {"stage": "bake", **stats})
    if deviation > tolerance:
        raise bpy_stage.StageError(f"境界ボックスのずれ {deviation} が許容値 {tolerance} を超えました。")
    return high, low, low_bounds, stats


def project_uv(low, settings):
    bpy_stage.select_only([low], low)
    margin = settings["island_margin"]
    _finished(bpy.ops.object.mode_set(mode="EDIT"), "編集モードへの切り替え")
    try:
        _finished(bpy.ops.mesh.select_all(action="SELECT"), "全ての面の選択")
        _finished(bpy.ops.uv.smart_project(
            angle_limit=math.radians(settings["unwrap_angle_deg"]), island_margin=margin,
        ), "UV の自動展開")
        _finished(bpy.ops.uv.select_all(action="SELECT"), "全ての UV の選択")
        _finished(bpy.ops.uv.pack_islands(
            rotate=True, scale=True, margin_method="FRACTION", margin=margin,
        ), "UV の島の配置")
    finally:
        _finished(bpy.ops.object.mode_set(mode="OBJECT"), "オブジェクトモードへの切り替え")


def prepare_uv(low, settings):
    mesh = low.data
    layers = mesh.uv_layers
    mode = settings["unwrap"]
    limit = settings["max_stretch"]
    if layers:
        reasons, metrics = bake_core.unwrap_reasons(*bake_cycles.mesh_geometry(low), limit)
    else:
        reasons, metrics = bake_core.unwrap_reasons(None, None, None, limit)
    if not layers and mode == "never":
        raise bpy_stage.StageError("低ポリメッシュに UV がありません。unwrap が never のため展開できません。")
    unwrap = mode == "always" or (mode == "auto" and bool(reasons))
    while len(layers) > 1:
        layers.remove(layers[-1])
    if not layers:
        layers.new(name="UVMap")
    layers.active_index = 0
    layers[0].active_render = True
    remaining = reasons
    if unwrap:
        project_uv(low, settings)
        remaining, metrics = bake_core.unwrap_reasons(*bake_cycles.mesh_geometry(low), limit)
    if remaining:
        common.log_line("WARNING", {
            "message": "低ポリメッシュの UV に問題が残っています。", "reasons": remaining,
        })
    # 焼いたアルベドに頂点カラーが重ねて掛かるのを防ぐ。
    while mesh.color_attributes:
        mesh.color_attributes.remove(mesh.color_attributes[0])

    # 一辺を指定した場合も、上下限をそろえて同じ式で実際の密度を得る。
    size = settings["texture_size"]
    size, density = bake_core.texture_size_for(
        metrics["surface_area"], metrics["uv_area"], settings["texels_per_meter"],
        size or settings["min_texture_size"], size or settings["max_texture_size"],
    )
    return {
        "unwrap": mode, "unwrapped": unwrap, "unwrap_reasons": reasons,
        "remaining_reasons": remaining, "texture_size": size, "texels_per_meter": density,
    }


def bake_images(high, low, bounds, settings, details):
    cage, ray, ao_distance = bake_core.bake_distances(
        bounds, settings["cage_extrusion"], settings["max_ray_distance"], settings["ao_distance"],
    )
    rays = {"cage_extrusion": cage, "max_ray_distance": ray}
    size = details["texture_size"]
    margin = settings["bake_margin"]
    seconds = {}
    bake_cycles.configure_cycles(settings["bake_samples"], settings["bake_seed"])
    scene = bpy.context.scene
    if scene.world is None:
        scene.world = bpy.data.worlds.new("NorvesBake")
    scene.world.light_settings.distance = ao_distance
    bake_cycles.create_bake_material(low)

    def bake(kind, role):
        start = perf_counter()
        pixels = bake_cycles.bake_pass(low, high, kind, size, margin=margin, **rays)
        seconds[role] = perf_counter() - start
        return pixels

    start = perf_counter()
    hits = bake_cycles.bake_hit_mask(low, high, size, **rays)
    seconds["hit"] = perf_counter() - start
    coverage, miss_ratio = bake_cycles.coverage_mask(bake_cycles.uv_coverage(low, size), hits)
    with bake_cycles.source_materials(high, "ALBEDO"):
        albedo = bake("DIFFUSE", "albedo")
    normal = bake("NORMAL", "normal")
    try:
        scene.cycles.samples = settings["ao_samples"]
        ao = bake("AO", "ao")[..., 0].copy()
    finally:
        scene.cycles.samples = settings["bake_samples"]
    roughness = settings["roughness"]
    if settings["transfer_roughness"]:
        roughness = bake("ROUGHNESS", "roughness")[..., 0].copy()
    metallic = settings["metallic"]
    if settings["transfer_metallic"]:
        with bake_cycles.source_materials(high, "METALLIC"):
            metallic = bake("EMIT", "metallic")[..., 0].copy()

    details.update(
        version=common.blender_version(), bake_samples=settings["bake_samples"],
        ao_samples=settings["ao_samples"], seed=settings["bake_seed"], margin=margin,
        ao_distance=ao_distance, miss_ratio=miss_ratio, seconds=seconds, **rays,
    )
    common.log_line("BAKE", {"device": "CPU", **details})
    return {
        "albedo": albedo, "normal": normal, "ao": ao, "roughness": roughness,
        "metallic": metallic, "coverage": coverage,
    }


def export_low(low, work, version, culling):
    """焼き先の材質を外し、低ポリメッシュだけを接線付きで書き出す。"""
    low.data.materials.clear()
    material = bpy.data.materials.new(name=work.stem)
    if material.name != work.stem:
        material.rename(work.stem, mode="ALWAYS")
    material.use_backface_culling = culling
    low.data.materials.append(material)
    bpy_stage.select_only([low], low)
    work.parent.mkdir(parents=True, exist_ok=True)
    options = rig_core.gltf_static_export_kwargs(version, str(work))
    _finished(bpy.ops.export_scene.gltf(**options), "静的 glTF の書き出し")
    document = common.read_json(work)
    try:
        attributes = document["meshes"][0]["primitives"][0]["attributes"]
    except (KeyError, IndexError, TypeError):
        raise bpy_stage.StageError("書き出した glTF にメッシュの頂点属性がありません。") from None
    for key in ("POSITION", "NORMAL", "TANGENT", "TEXCOORD_0"):
        if not isinstance(attributes, dict) or key not in attributes:
            raise bpy_stage.StageError(f"書き出した glTF の primitive に {key} がありません。")


def run_bake(config):
    version = export_gltf.check_version(static=True)
    settings = config["settings"]
    sources = [config["input"]]
    if settings["low"]:
        sources.append(settings["low"])
    output = Path(config["output"])
    work = output.parent / "work" / output.name
    spec_path = output.with_suffix(".assetset.json")
    spec = preflight(config, sources, output, work, spec_path)

    high, low, bounds, details = prepare_meshes(config["input"], settings)
    references = []
    if any(Path(path).suffix.lower() == ".blend" for path in sources):
        references = bpy_stage.check_blend_paths(_outputs(config, output, work, spec_path, spec))
    # 材質を一つにまとめても、両面を描いていた面の裏側を消さない。
    slots = low.material_slots if settings["low"] else high.material_slots
    culling = bool(slots) and all(slot.material and slot.material.use_backface_culling for slot in slots)
    # 元の画像の縦横比が UV の展開と島の配置に影響しないようにする。
    low.data.materials.clear()
    for polygon in low.data.polygons:
        polygon.material_index = 0
    details.update(prepare_uv(low, settings))
    images = bake_images(high, low, bounds, settings, details)
    export_low(low, work, version, culling)
    record = bake_core.bake(
        work, output.stem, output.parent, **images, profile=settings["profile"],
        delight_mode=settings["delight"], delight_strength=settings["delight_strength"],
        seed=settings["bake_seed"], device="CPU", sources=[*sources, *references], details=details,
    )
    common.write_json(spec_path, spec)
    warnings = record["budget"]["warnings"]
    common.log_line("BAKE_BUDGET", {
        "profile": record["budget"]["profile"]["name"], **record["metrics"], "warnings": len(warnings),
    })
    for warning in warnings:
        common.log_line("BAKE_BUDGET_WARNING", warning)
    outputs = [item["path"] for item in record["outputs"]]
    outputs.extend([(output.parent / "bake_record.json").as_posix(), spec_path.as_posix()])
    result = bpy_stage.StageResult(inputs=sources, outputs=outputs)
    if settings["strict_budget"] and warnings:
        result.exit_code = 1
        result.message = "予算の警告があるため、出力と記録を保存して終了しました。"
    return result


def run(config):
    try:
        return run_bake(config)
    except (bake_core.BakeError, common.ConfigError) as error:
        raise bpy_stage.StageError(str(error)) from error
    except OSError as error:
        raise bpy_stage.StageError(f"ファイルを読み書きできません。{error}") from error


if __name__ == "__main__":
    bpy_stage.run_stage("bake", validate, run)
