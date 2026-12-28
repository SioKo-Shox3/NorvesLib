"""Cycles で高密度メッシュから UV0 へ焼き、画像と被覆を上端から並べて返す。"""

from contextlib import ExitStack, contextmanager
import os

import bpy
import numpy as np

import bake_core
import bpy_stage
import common


def configure_cycles(samples, seed):
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    cycles = scene.cycles
    cycles.device = "CPU"
    cycles.samples = samples
    cycles.seed = seed
    cycles.use_animated_seed = False
    cycles.use_denoising = False
    cycles.use_adaptive_sampling = False


def create_bake_material(base):
    """焼き先の全スロットに同じ材質を割り当て、色と法線の画像ノードを返す。"""
    material = bpy.data.materials.new(name="NorvesBaked")
    material.use_nodes = True
    nodes = material.node_tree.nodes
    nodes.clear()
    output = nodes.new("ShaderNodeOutputMaterial")
    shader = nodes.new("ShaderNodeBsdfPrincipled")
    color = nodes.new("ShaderNodeTexImage")
    normal = nodes.new("ShaderNodeTexImage")
    normal_map = nodes.new("ShaderNodeNormalMap")
    normal_map.uv_map = base.data.uv_layers[0].name
    links = material.node_tree.links
    links.new(shader.outputs["BSDF"], output.inputs["Surface"])
    links.new(color.outputs["Color"], shader.inputs["Base Color"])
    links.new(normal.outputs["Color"], normal_map.inputs["Color"])
    links.new(normal_map.outputs["Normal"], shader.inputs["Normal"])

    if not base.material_slots:
        base.data.materials.append(material)
    else:
        for slot in base.material_slots:
            slot.material = material
    return color, normal


def pack_png(node, path, color_space):
    """同じパスの古い画像がシーンにあっても、保存した PNG を読み直して詰める。"""
    image = bpy.data.images.load(path, check_existing=False)
    image.name = os.path.splitext(os.path.basename(path))[0]
    image.colorspace_settings.name = color_space
    node.image = image
    image.pack()


def image_pixels(image):
    """Blender の下端始まりの画素を、上端始まりの RGB 配列に変換する。"""
    width, height = image.size
    pixels = np.empty((height, width, image.channels), dtype=np.float32)
    image.pixels.foreach_get(pixels.ravel())
    rgb = pixels[::-1, :, :3]
    np.clip(rgb, 0.0, 1.0, out=rgb)
    if image.is_float:
        return rgb
    # 8 ビット画像の値は既に sRGB なので、再度ガンマ変換しない。
    return np.rint(rgb * 255).astype(np.uint8)


@contextmanager
def _bake_image(base, size, srgb):
    """焼く間だけ、シェーダーに接続しない画像ノードをアクティブにする。"""
    nodes = base.active_material.node_tree.nodes
    with ExitStack() as cleanup:
        image = bpy.data.images.new("NorvesBake", width=size, height=size, float_buffer=not srgb)
        cleanup.callback(bpy.data.images.remove, image)
        image.colorspace_settings.name = "sRGB" if srgb else "Non-Color"
        target = nodes.new("ShaderNodeTexImage")
        cleanup.callback(nodes.remove, target)
        target.image = image
        for node in nodes:
            node.select = False
        target.select = True
        nodes.active = target
        yield image


def bake_pass(base, source, kind, size, *, cage_extrusion, max_ray_distance, margin):
    """1 種類を焼く。拡散色は sRGB の uint8、ほかは 0〜1 の float32 で返す。"""
    options = {}
    if kind == "DIFFUSE":
        options["pass_filter"] = {"COLOR"}
    elif kind == "NORMAL":
        options.update(normal_space="TANGENT", normal_r="POS_X", normal_g="POS_Y", normal_b="POS_Z")
    elif kind not in ("AO", "ROUGHNESS", "EMIT"):
        raise bpy_stage.StageError(f"対応していないベイクの種類です。{kind}")

    with _bake_image(base, size, srgb=kind == "DIFFUSE") as image:
        bpy_stage.select_only([source, base], base)
        with bpy.context.temp_override(
            object=base,
            active_object=base,
            selected_objects=[source, base],
            selected_editable_objects=[source, base],
        ):
            result = bpy.ops.object.bake(
                type=kind, use_selected_to_active=True, use_cage=True, cage_object="",
                cage_extrusion=cage_extrusion, max_ray_distance=max_ray_distance,
                margin=margin, margin_type="EXTEND", use_clear=True,
                target="IMAGE_TEXTURES", save_mode="INTERNAL", uv_layer=base.data.uv_layers[0].name,
                **options,
            )
        if "FINISHED" not in result:
            raise bpy_stage.StageError(f"画像のベイクを完了できません。{kind}")
        return image_pixels(image)


def _emission(tree, metallic=None):
    output = tree.get_output_node("CYCLES") or tree.nodes.new("ShaderNodeOutputMaterial")
    emission = tree.nodes.new("ShaderNodeEmission")
    color = emission.inputs["Color"]
    if metallic is not None and metallic.is_linked:
        tree.links.new(metallic.links[0].from_socket, color)
    else:
        value = 1.0 if metallic is None else metallic.default_value
        color.default_value = (value, value, value, 1.0)
    tree.links.new(emission.outputs["Emission"], output.inputs["Surface"])


def _albedo_only(tree, shader):
    # 金属や反射層による拡散色の減衰と、透過による欠落を防ぐ。
    for name in (
        "Metallic", "Specular IOR Level", "Transmission Weight", "Coat Weight",
        "Sheen Weight", "Subsurface Weight", "Alpha",
    ):
        socket = shader.inputs[name]
        for link in list(socket.links):
            tree.links.remove(link)
        socket.default_value = 1.0 if name == "Alpha" else 0.0


def _source_material(original, mode, cleanup):
    if mode == "HIT":
        material = bpy.data.materials.new(name="NorvesHit")
        cleanup.callback(bpy.data.materials.remove, material)
        material.use_nodes = True
        material.node_tree.nodes.clear()
        _emission(material.node_tree)
        return material

    tree = original.node_tree if original else None
    if not tree or not any(node.type == "BSDF_PRINCIPLED" for node in tree.nodes):
        name = original.name if original else "材質なし"
        message = f"「{name}」に Principled BSDF がありません。"
        if mode == "METALLIC":
            raise bpy_stage.StageError(message + "金属度を転写できません。")
        common.log_line("WARNING", {"message": message + "元の材質のまま拡散色を焼きます。"})
        return original

    material = original.copy()
    cleanup.callback(bpy.data.materials.remove, material)
    tree = material.node_tree
    shaders = [node for node in tree.nodes if node.type == "BSDF_PRINCIPLED"]
    if mode == "ALBEDO":
        for shader in shaders:
            _albedo_only(tree, shader)
    else:
        # 未接続のノードより、Cycles の出力に直接つながったシェーダーを優先する。
        output = tree.get_output_node("CYCLES")
        surface = output.inputs["Surface"] if output else None
        shader = shaders[0]
        if surface and surface.is_linked and surface.links[0].from_node in shaders:
            shader = surface.links[0].from_node
        _emission(tree, shader.inputs["Metallic"])
    return material


@contextmanager
def source_materials(source, mode):
    """ALBEDO・METALLIC・HIT の焼きに限って材質を差し替え、例外時も元に戻す。"""
    if mode not in ("ALBEDO", "METALLIC", "HIT"):
        raise bpy_stage.StageError(f"材質の差し替えに対応していない用途です。{mode}")
    with ExitStack() as cleanup:
        if not source.material_slots:
            material = _source_material(None, mode, cleanup)
            if material is not None:
                source.data.materials.append(material)
                cleanup.callback(source.data.materials.pop, index=0)
        else:
            copies = {}
            for slot in source.material_slots:
                original = slot.material
                key = None if mode == "HIT" else original
                if key not in copies:
                    copies[key] = _source_material(original, mode, cleanup)
                if copies[key] != original:
                    cleanup.callback(setattr, slot, "material", original)
                    slot.material = copies[key]
        yield


def bake_hit_mask(base, source, size, *, cage_extrusion, max_ray_distance):
    """白の発光を余白なしで焼く。外れた画素にも値が入る法線やアルファは使わない。"""
    cycles = bpy.context.scene.cycles
    samples = cycles.samples
    try:
        cycles.samples = 1
        with source_materials(source, "HIT"):
            pixels = bake_pass(
                base, source, "EMIT", size, margin=0,
                cage_extrusion=cage_extrusion, max_ray_distance=max_ray_distance,
            )
            return pixels[..., 0] > 0.5
    finally:
        cycles.samples = samples


def mesh_geometry(obj):
    """三角形の添字と、面の角ごとのワールド座標・画像上の UV0 を返す。"""
    mesh = obj.data
    if not mesh.uv_layers or not mesh.loops:
        raise bpy_stage.StageError(f"「{obj.name}」に UV0 を持つ面がありません。")
    mesh.calc_loop_triangles()
    triangles = np.empty((len(mesh.loop_triangles), 3), dtype=np.int32)
    mesh.loop_triangles.foreach_get("loops", triangles.ravel())
    vertices = np.empty((len(mesh.vertices), 3), dtype=np.float32)
    mesh.vertices.foreach_get("co", vertices.ravel())
    indices = np.empty(len(mesh.loops), dtype=np.int32)
    mesh.loops.foreach_get("vertex_index", indices)
    world = np.asarray(obj.matrix_world, dtype=np.float64)
    positions = vertices[indices] @ world[:3, :3].T + world[:3, 3]
    uvs = np.empty((len(mesh.loops), 2), dtype=np.float32)
    layer = mesh.uv_layers[0]
    if hasattr(layer, "uv"):
        layer.uv.foreach_get("vector", uvs.ravel())
    else:
        layer.data.foreach_get("uv", uvs.ravel())
    uvs[:, 1] = 1.0 - uvs[:, 1]
    return triangles, positions, uvs


def uv_coverage(base, size):
    triangles, positions, uvs = mesh_geometry(base)
    try:
        _, mask = bake_core.measure_budget(triangles, positions, uvs, [], size)
    except bake_core.BakeError as error:
        raise bpy_stage.StageError(str(error)) from error
    return mask


def coverage_mask(uv_mask, hits):
    """UV の内側で光線が当たった画素と、内側の画素に占める外れの割合を返す。"""
    if uv_mask.shape != hits.shape:
        raise bpy_stage.StageError("UV の被覆と光線の当たり判定の画像サイズが一致しません。")
    covered = uv_mask & hits
    count = np.count_nonzero(covered)
    if not count:
        raise bpy_stage.StageError("UV0 の内側に光線が当たった画素がありません。")
    total = np.count_nonzero(uv_mask)
    return covered, (total - count) / total
