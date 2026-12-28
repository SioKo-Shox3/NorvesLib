"""共通の土台を AI メッシュに張り直し、色と法線を焼く。"""

import os
import sys


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import bpy
import bake_core
import bake_cycles
import bpy_stage
import common
import rig_core


def validate(raw):
    config = rig_core.validate_stage_config(raw)
    if config["stage"] != "rebuild":
        raise rig_core.SettingsError("stage は rebuild にしてください。")
    return config


def align_source(source, base, settings):
    landmarks = settings["landmarks"]
    try:
        if landmarks is not None:
            similarity = rig_core.procrustes_similarity(
                [landmark["source"] for landmark in landmarks],
                [landmark["target"] for landmark in landmarks],
            )
            common.log_line("ALIGN", {
                "mode": "landmarks",
                "points": len(landmarks),
                "scale": similarity.scale,
                "rms_error": similarity.rms_error,
            })
        else:
            base_bounds = bpy_stage.world_bounds(bpy_stage.world_vertices(base))
            similarity = rig_core.bbox_similarity(
                bpy_stage.world_vertices(source),
                *base_bounds,
                settings["source_rotation_deg"],
                settings["bbox_scale_axis"],
                settings["bbox_anchor"],
            )
            common.log_line("ALIGN", {"mode": "bbox", "scale": similarity.scale})
    except rig_core.AlignmentError as error:
        raise bpy_stage.StageError(str(error)) from error

    matrix = similarity.matrix4()
    bpy_stage.transform_object(source, matrix)
    bpy_stage.apply_object_transform(source)
    base["norves_source_to_base"] = rig_core.matrix4_to_flat(matrix)


def smooth_object(obj, factor, iterations):
    modifier = obj.modifiers.new(name="NorvesSmooth", type="SMOOTH")
    modifier.factor = factor
    modifier.iterations = iterations
    bpy_stage.apply_modifier(obj, modifier)


def rebuild_mesh(base, source, settings, body_length):
    source_bvh = bpy_stage.bvh_from_object(source)
    displacement = rig_core.distance_stats(
        bpy_stage.nearest_distances(bpy_stage.world_vertices(base), source_bvh),
        body_length,
    )
    for _ in range(settings["iterations"]):
        modifier = base.modifiers.new(name="NorvesShrinkwrap", type="SHRINKWRAP")
        modifier.target = source
        modifier.wrap_method = settings["wrap_method"]
        modifier.wrap_mode = "ON_SURFACE"
        if settings["wrap_method"] == "PROJECT":
            modifier.use_project_x = False
            modifier.use_project_y = False
            modifier.use_project_z = False
            modifier.use_negative_direction = True
            modifier.use_positive_direction = True
            modifier.project_limit = settings["project_limit"]
        bpy_stage.apply_modifier(base, modifier)
        if settings["smooth_repeat"] > 0:
            smooth_object(base, settings["smooth_factor"], settings["smooth_repeat"])

    residual = rig_core.distance_stats(
        bpy_stage.nearest_distances(bpy_stage.world_vertices(base), source_bvh),
        body_length,
    )
    base_counts = bpy_stage.mesh_counts(base)
    source_counts = bpy_stage.mesh_counts(source)
    common.log_line("MESH_STATS", {
        "stage": "rebuild",
        "base_vertices": base_counts["vertices"],
        "base_triangles": base_counts["triangles"],
        "source_vertices": source_counts["vertices"],
        "source_triangles": source_counts["triangles"],
        "body_length": body_length,
        "residual_max": residual["max"],
        "residual_p95": residual["p95"],
        "residual_max_ratio": residual["max_ratio"],
        "residual_p95_ratio": residual["p95_ratio"],
        "displacement_max": displacement["max"],
        "displacement_p95": displacement["p95"],
        "displacement_max_ratio": displacement["max_ratio"],
        "displacement_p95_ratio": displacement["p95_ratio"],
        "metric": settings["distance_metric"],
        "statistic": settings["distance_statistic"],
        "threshold_ratio": settings["max_distance_ratio"],
    })
    return {"residual": residual, "displacement": displacement}


def bake_images(base, source, settings, output):
    bake_cycles.configure_cycles(settings["bake_samples"], settings["bake_seed"])
    color_node, normal_node = bake_cycles.create_bake_material(base)
    stem = os.path.splitext(os.path.abspath(output))[0]
    color_path = f"{stem}_basecolor.png"
    normal_path = f"{stem}_normal.png"
    size = settings["bake_size"]
    rays = {
        "cage_extrusion": settings["cage_extrusion"],
        "max_ray_distance": settings["max_ray_distance"],
    }
    margin = settings["bake_margin"]
    uv_mask = bake_cycles.uv_coverage(base, size)
    coverage, miss_ratio = bake_cycles.coverage_mask(
        uv_mask, bake_cycles.bake_hit_mask(base, source, size, **rays),
    )
    color = bake_cycles.bake_pass(base, source, "DIFFUSE", size, margin=margin, **rays)
    color = bake_core.dilate(color, coverage, srgb=True)

    normal_source = source
    normal_miss_ratio = miss_ratio
    presmoothed = None
    if settings["normal_presmooth_iterations"] > 0:
        presmoothed = source.copy()
        presmoothed.data = source.data.copy()
        bpy.context.scene.collection.objects.link(presmoothed)
        smooth_object(
            presmoothed,
            settings["normal_presmooth_factor"],
            settings["normal_presmooth_iterations"],
        )
        normal_source = presmoothed
        # 平滑化で面の位置が変わるので、法線用の当たり判定を取り直す。
        coverage, normal_miss_ratio = bake_cycles.coverage_mask(
            uv_mask, bake_cycles.bake_hit_mask(base, normal_source, size, **rays),
        )
    normal = bake_cycles.bake_pass(base, normal_source, "NORMAL", size, margin=margin, **rays)
    normalized, _ = bake_core.normalize_normals(normal, coverage)
    bake_core.write_png(color_path, color)
    bake_core.write_png(normal_path, normalized)
    bake_cycles.pack_png(color_node, color_path, "sRGB")
    bake_cycles.pack_png(normal_node, normal_path, "Non-Color")

    common.log_line("BAKE", {
        "size": size,
        "samples": settings["bake_samples"],
        "seed": settings["bake_seed"],
        "device": "CPU",
        "miss_ratio": miss_ratio,
        "normal_miss_ratio": normal_miss_ratio,
        "presmooth_iterations": settings["normal_presmooth_iterations"],
    })
    return color_path, normal_path, presmoothed


def run(config):
    settings = config["settings"]
    base_objects = bpy_stage.load_scene_from(settings["base"])
    base = bpy_stage.pick_one(
        bpy_stage.meshes(base_objects), settings["base_object"], "土台のメッシュ",
    )
    if not base.data.uv_layers:
        raise bpy_stage.StageError("土台のメッシュに UV がありません。")
    # 共有メッシュの編集が、土台以外のオブジェクトに及ばないようにする。
    if base.data.users > 1:
        base.data = base.data.copy()
    base.data.uv_layers.active_index = 0
    base.data.uv_layers[0].active_render = True

    source = bpy_stage.load_single_mesh(config["input"], settings["source_object"], "AI のメッシュ")
    align_source(source, base, settings)

    body_length = settings["body_length"]
    if body_length is None:
        minimum, maximum = bpy_stage.world_bounds(bpy_stage.world_vertices(source))
        body_length = max(high - low for low, high in zip(minimum, maximum))
        if body_length <= 0:
            raise bpy_stage.StageError("AI のメッシュの箱から体長を求められません。")

    statistics = rebuild_mesh(base, source, settings, body_length)
    try:
        color_path, normal_path, presmoothed = bake_images(
            base, source, settings, config["output"],
        )
    except bake_core.BakeError as error:
        raise bpy_stage.StageError(str(error)) from error
    bpy_stage.remove_objects([source] + ([presmoothed] if presmoothed is not None else []))
    bpy_stage.save_blend(config["output"])

    result = bpy_stage.StageResult(
        inputs=[config["input"], settings["base"]],
        outputs=[config["output"], color_path, normal_path],
    )
    metric = settings["distance_metric"]
    statistic = settings["distance_statistic"]
    ratio = statistics[metric][f"{statistic}_ratio"]
    threshold = settings["max_distance_ratio"]
    if ratio > threshold:
        result.exit_code = 1
        result.message = (
            f"Shrinkwrap の後の距離が体長の比 {ratio} でしきい値 {threshold} を超えました"
            f"（metric={metric} statistic={statistic}）"
        )
    return result


if __name__ == "__main__":
    bpy_stage.run_stage("rebuild", validate, run)
