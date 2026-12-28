"""画像、3D モデル、リグの生成記録から資産の生成元をまとめる。"""

import argparse
from dataclasses import dataclass, field
import errno
import json
import math
import ntpath
from pathlib import Path
import re
import sys
from urllib.parse import urlsplit

from provenance_common import (
    MAX_ARRAY_SIZE, MAX_STRING_LENGTH, ProvenanceError, fnv1a64_file, is_block_string,
    load_known_models, match_known_models, read_json, record_path, validate_block,
    validate_output_path, write_json,
)


_ROLES = {"image": ("image",), "model3d": ("shape",), "unirig-report": ("rig", "weights")}
# 大文字・小文字、ハイフン、下線の違いは無視する。各欄は左から順に探す。
_REPORT_KEYS = {
    "input": ("input_path", "input_file", "input_model", "input_mesh", "input_glb", "input",
              "input_model_path", "input_mesh_path", "input_file_path", "source_file", "src_path",
              "input_fbx", "input_glb_path", "input_fbx_path", "mesh_path", "source", "source_path", "src", "mesh"),
    "output": ("output_path", "output_file", "output_model", "output_mesh", "output_glb", "output",
               "output_model_path", "output_mesh_path", "output_file_path", "rigged_file", "dst_path",
               "output_fbx", "output_glb_path", "output_fbx_path", "rigged_model", "rigged_path",
               "rigged_glb", "rigged_fbx", "rigged_mesh", "result_path", "dst"),
    "seed": ("seed", "random_seed", "rng_seed", "inference_seed"),
    "steps": ("steps", "num_steps"),
    "cfg": ("cfg", "cfg_scale"),
    "created": ("created", "created_at", "generated_at", "creation_date", "generation_date", "timestamp",
                "created_utc", "created_time", "date", "datetime"),
    "models": ("models", "model", "model_name", "model_id", "checkpoint", "checkpoint_path",
               "checkpoint_name", "checkpoint_file",
               "ckpt", "ckpt_path", "model_path", "checkpoints", "weights_path"),
}
_MESH_EXTENSIONS = (".glb", ".gltf", ".fbx", ".obj", ".ply", ".stl", ".usdz")
_PRIVATE_KEYS = {"graph", "note", "positive", "negative", "premises"}


def _training(value: str) -> dict:
    parts = value.split("=", 2)
    if (len(parts) < 2 or not all(parts)
            or parts[1] not in ("clear", "terms-apply", "unverified")):
        raise argparse.ArgumentTypeError("学習データの名前と確認状況を指定してください。")
    return dict(zip(("name", "status", "ref"), parts))


def add_license_arguments(parser) -> None:
    parser.add_argument("--license-id", help="資産のライセンスの識別子")
    parser.add_argument("--commercial", choices=("yes", "no", "unknown"), help="資産の商用利用の可否")
    parser.add_argument("--attribution", help="著作者名などの表示内容")
    parser.add_argument("--notes-ref", help="資産のライセンスに関するメモの参照先")


def add_parser(commands) -> None:
    parser = commands.add_parser("normalize", help="生成記録を資産の provenance に変換します。")
    parser.add_argument("--format", choices=_ROLES, required=True, help="生成記録の形式")
    parser.add_argument("--input", type=Path, required=True, help="生成記録の JSON ファイル")
    parser.add_argument("--artifact", type=Path, help="ハッシュを計算する生成物")
    parser.add_argument("--out", type=Path,
                        help="JSON の保存先（省略時は標準出力）。読み込むファイルや登録簿とは別のファイルを指定してください。")
    parser.add_argument("--dry-run", action="store_true",
                        help="--out の指定にかかわらず、ファイルに保存せずに JSON を標準出力に表示します。")
    parser.add_argument("--base", type=Path, default=Path.cwd(), help="記録する相対パスの基準フォルダ")
    parser.add_argument("--registry", type=Path, help="生成物を登録する JSON ファイル（--artifact が必要。相対パスの基準は登録簿のフォルダ）")
    add_license_arguments(parser)
    parser.add_argument("--created", help="資産の生成日時")
    parser.add_argument("--tool-name", help="使用したツールの名前")
    parser.add_argument("--tool-version", help="ツールのバージョン")
    parser.add_argument("--tool-license-file", type=Path, help="ツールのライセンスの本文")
    parser.add_argument("--training-data", type=_training, action="append", default=[],
                        metavar="NAME=STATUS[=REF]", help="学習データの確認状況（clear、terms-apply、unverified）。複数指定できます。")
    parser.set_defaults(run=run)


@dataclass
class Report:
    arguments: list[str] = field(default_factory=list)
    missing: list[str] = field(default_factory=list)
    skipped: list[str] = field(default_factory=list)
    review: list[str] = field(default_factory=list)
    defaulted: set[str] = field(default_factory=set)
    read_paths: list[Path] = field(default_factory=list)

    def text(self, key: str, value: object) -> str:
        if not isinstance(value, str):
            reason = "文字列ではありません"
        elif len(value) > MAX_STRING_LENGTH:
            reason = f"{len(value)} 文字で上限を超えています"
        elif not value:
            reason = "0 文字です"
        elif value.isspace():
            reason = "空白だけです"
        elif not is_block_string(value):
            reason = f"{len(value)} 文字の中に印字できる ASCII 以外の文字があります"
        else:
            return value
        self.skipped.append(f"{key}（{reason}）")
        return ""

    def show(self, block: dict) -> None:
        copied = []
        for key, value in block.items():
            if isinstance(value, list):
                fields = dict.fromkeys(k for item in value for k in item)
                copied.extend(f"{key}[].{k}" for k in fields)
            elif isinstance(value, dict):
                copied.extend(f"{key}.{k}" for k in value)
            else:
                copied.append(key)
        copied = [key for key in copied if key not in self.defaulted]
        copied.extend(self.arguments)
        for heading, messages in (("転記した欄", copied), ("欠けた欄", self.missing),
                                  ("写せなかった欄", self.skipped), ("ライセンスの判定が要る所", self.review)):
            separator = " " if messages is self.review else "、"
            print(f"{heading}　" + (separator.join(dict.fromkeys(messages)) or "なし"), file=sys.stderr)


def _unirig(data: dict, report: Report) -> dict:
    """最上位と直下のオブジェクトだけを調べ、非公開の欄は探索しない。"""
    result = {}
    groups = [data] + [v for k, v in data.items() if isinstance(v, dict) and k.lower() not in _PRIVATE_KEYS]
    for group in groups:
        keys = {k.lower().replace("-", "").replace("_", ""): v for k, v in group.items()}
        for field_name, candidates in _REPORT_KEYS.items():
            if field_name in result:
                continue
            for key in candidates:
                alias = key.replace("_", "")
                if alias not in keys:
                    continue
                value = keys[alias]
                if field_name in ("input", "output"):
                    value = _file_name(key, value, report)
                elif field_name == "created":
                    value = report.text(key, value)
                    if value and not re.match(r"[0-9]{4}", value):
                        report.skipped.append(f"{key}（4 桁の年で始まっていません）")
                        continue
                elif field_name == "models":
                    if isinstance(value, str):
                        value = report.text(key, value)
                    elif not isinstance(value, (dict, list)):
                        report.skipped.append(f"{key}（モデル名、オブジェクト、配列のいずれかが必要です）")
                        continue
                    if value:
                        value = _models(value, report)
                else:
                    value = _number(key, value, report)
                if value:
                    result[field_name] = value
                    break
    if "seed" not in result and "seeds" in data:
        result["seeds"] = data["seeds"]
    return result


def _model_items(models):
    """名前をキーにした表では、文字列の値をモデルのファイル名として扱う。"""
    if isinstance(models, dict) and not models.keys() & {"name", "file", "page", "license", "version"}:
        for i, (name, item) in enumerate(models.items()):
            if name.lower() in _PRIVATE_KEYS:
                continue
            if isinstance(item, str):
                item = {"file": item}
            if isinstance(item, dict):
                item = {"name": name, **item}
            yield f"models[{i}]", item
    elif isinstance(models, list):
        for i, item in enumerate(models):
            yield f"models[{i}]", item
    else:
        yield "models", models


def _model(key, item, report: Report) -> dict:
    if isinstance(item, str):
        item = {"name": item}
    if not isinstance(item, dict):
        report.skipped.append(f"{key}（モデル名またはオブジェクトが必要です）")
        return {}
    model = {}
    for name in ("name", "file", "page", "license", "version"):
        if name in item:
            text = report.text(f"{key}.{name}", item[name])
            if text:
                model[name] = text.replace("\\", "/") if name in ("name", "file", "page") else text
    if "name" not in model:
        try:
            page = urlsplit(model.get("page", "")).path.rstrip("/")
        except ValueError:
            page = ""
        for name in (ntpath.basename(page).removesuffix(".git"), ntpath.basename(model.get("file", ""))):
            if name and report.text(f"{key}.name", name):
                model["name"] = name
                break
        else:
            report.missing.append(f"{key}.name")
            return {}
    return model


def _license_id(path: Path) -> str:
    """名称への言及だけで判定せず、本文に特徴的な文言を照合する。"""
    text = " ".join(path.read_text(encoding="utf-8-sig", errors="replace").lower().split())
    matches = []
    if ("permission is hereby granted, free of charge, to any person obtaining a copy" in text
            and "to deal in the software without restriction" in text
            and "the above copyright notice and this permission notice" in text):
        matches.append("MIT")
    if ("apache license version 2.0, january 2004" in text
            and "terms and conditions for use, reproduction, and distribution" in text
            and "grant of patent license" in text):
        matches.append("Apache-2.0")
    if ("redistribution and use in source and binary forms, with or without modification" in text
            and "redistributions in binary form must reproduce" in text
            and "this software is provided by" in text and "advertising materials" not in text):
        matches.append("BSD-3-Clause" if "neither the name" in text else "BSD-2-Clause")
    if "cc0 1.0 universal" in text and "affirmer" in text and "public license fallback" in text:
        matches.append("CC0-1.0")
    if "creative commons" in text and "license grant" in text and "licensed rights" in text:
        match = re.search(r"attribution(-noncommercial)?(-sharealike|-noderivatives)? 4\.0 international", text)
        if match:
            suffix = {"-sharealike": "-SA", "-noderivatives": "-ND", None: ""}[match[2]]
            matches.append("CC-BY" + ("-NC" if match[1] else "") + suffix + "-4.0")
    return matches[0] if len(matches) == 1 else ""


def _reference(path: Path, base: Path, key: str, report: Report) -> dict:
    name = report.text(key, record_path(path, base))
    if not name:
        report.missing.append(key)
        return {}
    return {"path": name, "hash": fnv1a64_file(path)}


def _matches_model(name: str, models: list[dict]) -> bool:
    """英数字だけを小文字で比べ、モデル名を含む名前、ファイル、配布ページを探す。"""
    def alphanumeric(text: str) -> str:
        return re.sub("[^a-z0-9]", "", text.lower())

    key = alphanumeric(name)
    return bool(key) and any(key in alphanumeric(model.get(field, ""))
                             for model in models for field in ("name", "file", "page"))


def _models(value, report: Report) -> list[dict]:
    models = []
    for key, item in _model_items(value):
        model = _model(key, item, report)
        if model:
            models.append(model)
    return models


def _tools(args, models: list[dict], primary: str, stage: dict, report: Report) -> list[dict]:
    tool_name = report.text("--tool-name", args.tool_name) if args.tool_name is not None else ""
    model_name = models[0]["name"] if models else tool_name
    if primary and args.format == "model3d":
        model_name = primary
        if _matches_model(primary, models):
            primary = ""
    elif primary and args.format == "image" and models:
        stage["args"] = _append_argument(stage["args"], "pipeline", primary, report)
        primary = ""
    if not model_name:
        report.missing.append("models")
        model_name = primary
    if model_name:
        stage["tool"] = model_name
    else:
        report.missing.append("postprocess[].tool")
    version = report.text("--tool-version", args.tool_version) if args.tool_version is not None else ""
    for name in (primary, tool_name):
        if name and not any(m["name"] == name for m in models):
            models.append({"name": name})
    if version and not models:
        report.missing.append("tools[].name")
    tools = []
    for model in models:
        if version and (not tool_name or tool_name == model["name"]):
            model["version"] = version
        for role in _ROLES[args.format]:
            tools.append({"role": role, **model})
    if len(tools) > MAX_ARRAY_SIZE:
        report.skipped.append(f"tools（{len(tools)} 件のうち先頭の {MAX_ARRAY_SIZE} 件だけを記録しました）")
        del tools[MAX_ARRAY_SIZE:]
    return tools


UNKNOWN_LICENSE = {"id": "unknown", "commercial": "unknown"}


def asset_license(args, report: Report) -> dict | None:
    """資産のライセンスを検査し、指定がなければ呼び出し元に判定を任せる。"""
    values = {"id": args.license_id, "commercial": args.commercial,
              "attribution": args.attribution, "notes_ref": args.notes_ref}
    asset = {}
    for key, value in values.items():
        if value is not None:
            text = report.text(f"license.{key}", value)
            if text:
                asset[key] = text.replace("\\", "/") if key == "notes_ref" else text
    report.defaulted.update(f"license.{key}" for key in UNKNOWN_LICENSE if key not in asset)
    if all(value is None for value in values.values()):
        return None
    return {**UNKNOWN_LICENSE, **asset}


def _licenses(args, block: dict, report: Report) -> None:
    asset = asset_license(args, report) or UNKNOWN_LICENSE.copy()
    block["license"] = asset
    if asset["id"].lower() == "unknown" or asset["commercial"] == "unknown":
        report.review.append("資産のライセンスと商用利用の可否を確認してください。")

    if args.tool_license_file:
        report.read_paths.append(args.tool_license_file)
        source = _reference(args.tool_license_file, args.base, "records[].path", report)
        if source:
            block["records"].append(source)
        license_id = _license_id(args.tool_license_file)
        if not license_id:
            report.review.append("--tool-license-file の本文からライセンスを特定できません。")
        elif source:
            for tool in block["tools"]:
                tool.setdefault("license", license_id)

    training = []
    for i, entry in enumerate(args.training_data):
        item = {k: report.text(f"training_data[{i}].{k}", v) for k, v in entry.items()}
        if item["name"]:
            if "ref" in item:
                item["ref"] = item["ref"].replace("\\", "/")
            training.append(item)
    supplied_names = {item["name"].lower() for item in training}
    rules = load_known_models()
    for tool in block["tools"]:
        if "license" not in tool:
            report.review.append("ライセンスが不明なツールがあります。")
        fields = {k: tool.get(k, "") for k in ("name", "file", "page", "license")}
        for rule in match_known_models(rules, **fields):
            if rule.flags:
                report.review.append(rule.description)
            for entry in rule.training_data:
                if entry["name"].lower() not in supplied_names and entry not in training:
                    training.append(entry)
    block["training_data"] = training


def _number(key: str, value, report: Report) -> str:
    if isinstance(value, str):
        return report.text(key, value)
    if isinstance(value, float) and not math.isfinite(value):
        report.skipped.append(f"{key}（有限の数値ではありません）")
        return ""
    if type(value) in (int, float):
        return report.text(key, str(value))
    report.skipped.append(f"{key}（数値または文字列が必要です）")
    return ""


def _seeds(value, report: Report) -> str:
    if isinstance(value, dict):
        seeds = {}
        for i, (name, seed) in enumerate(value.items()):
            if report.text(f"seeds[{i}].name", name) and _number(f"seeds[{i}]", seed, report):
                seeds[name] = seed
    elif isinstance(value, list):
        seeds = [seed for i, seed in enumerate(value) if _number(f"seeds[{i}]", seed, report)]
    else:
        return _number("seeds", value, report)
    return json.dumps(seeds, separators=(",", ":")) if seeds else ""


def _append_argument(args: str, key: str, value: str, report: Report) -> str:
    part = f"{key}={value}"
    combined = f"{args} {part}" if args else part
    if len(combined) > MAX_STRING_LENGTH:
        report.skipped.append(f"{key}（追加すると args が {len(combined)} 文字になり、上限を超えます）")
        return args
    report.arguments.append(key)
    return combined


def _arguments(data: dict, report: Report) -> str:
    """複数の seed は配列の順序や段の名前を保ったまま 1 つの引数にまとめる。"""
    settings = data.get("settings", {})
    if not isinstance(settings, dict):
        report.skipped.append("settings（オブジェクトではありません）")
        settings = {}
    seed = ""
    if "seeds" in data:
        seed = _seeds(data["seeds"], report)
    elif "seed" in data:
        seed = _number("seed", data["seed"], report)
    parts = []
    if seed:
        parts.append(("seed", seed))
    else:
        report.missing.append("seed")
    for key in ("steps", "cfg"):
        if key in data or key in settings:
            number = _number(key, data.get(key, settings.get(key)), report)
            if number:
                parts.append((key, number))
    args = ""
    for key, value in parts:
        args = _append_argument(args, key, value, report)
    return args


def _file_name(key: str, value, report: Report) -> str:
    if isinstance(value, dict):
        names = [name for name in ("path", "file", "filename") if name in value]
        for name in names:
            path = report.text(f"{key}.{name}", value[name])
            if path:
                return path
        if names:
            return ""
    return report.text(key, value)


def _model_output(files, report: Report) -> str:
    """出力先が複数あるときは、主ファイルを特定できた場合だけ採用する。"""
    if isinstance(files, dict):
        for key in ("model", "output", "mesh", "path"):
            if key in files:
                return _file_name(f"files.{key}", files[key], report)
        files = list(files.values())
    if not isinstance(files, list):
        return _file_name("files", files, report)
    paths = [_file_name(f"files[{i}]", f, report) for i, f in enumerate(files)]
    if len(paths) == 1:
        return paths[0]
    candidates = [p for p in paths if p.lower().endswith(_MESH_EXTENSIONS)]
    return candidates[0] if len(candidates) == 1 else ""


def _locate(name: str, folder: Path) -> Path | None:
    path = Path(name.replace("\\", "/"))
    for candidate in (folder / path, path):
        try:
            if candidate.is_file():
                return candidate
        except OSError as error:
            if error.errno != errno.ENAMETOOLONG:
                raise
    return None


def _generation(data: dict, format_name: str, report: Report) -> tuple[str, str]:
    """生成に使ったモデルやパイプラインの名前と生成物のパスを取り出す。"""
    primary = output = ""
    if format_name == "unirig-report":
        return "", data.get("output", "")
    if format_name == "model3d":
        if "model" in data:
            primary = report.text("model", data["model"])
            if primary.lower().endswith(_MESH_EXTENSIONS):
                output, primary = primary, ""
        if "files" in data:
            model_file = _model_output(data["files"], report)
            output = output or model_file
    else:
        if "pipeline" in data:
            primary = report.text("pipeline", data["pipeline"])
        if "image" in data:
            output = _file_name("image", data["image"], report)

    return primary.replace("\\", "/"), output


def _files(args, data: dict, output: str, block: dict, stage: dict, report: Report) -> None:
    """記録のフォルダ、実行したフォルダの順に探し、実ファイルだけを参照する。"""
    input_key, kind = ("input", "model3d") if args.format == "unirig-report" else ("input_image", "image")
    if input_key in data or args.format != "image":
        name = _file_name(input_key, data[input_key], report) if input_key in data else ""
        path = _locate(name, args.input.parent) if name else None
        if path:
            report.read_paths.append(path)
            source = _reference(path, args.base, "inputs[].path", report)
            if source:
                block["inputs"] = [{"kind": kind, **source}]
                stage["input_hash"] = source["hash"]
        else:
            report.missing.append(f"{input_key}（inputs[].hash）")

    artifact = args.artifact or (_locate(output, args.input.parent) if output else None)
    if artifact:
        report.read_paths.append(artifact)
        stage["output_hash"] = block["output_hash"] = fnv1a64_file(artifact)
    else:
        report.missing.append("output_hash（生成物を --artifact で指定してください）")


def normalize(args, report: Report) -> dict:
    data = read_json(args.input, generation_record=True)
    if not isinstance(data, dict):
        raise ProvenanceError("input", "生成記録の最上位には JSON オブジェクトが必要です。")
    if args.format == "unirig-report":
        data = _unirig(data, report)
        models = data.get("models", [])
    else:
        models = _models(data.get("models", []), report)
    source = _reference(args.input, args.base, "records[0].path", report)
    block = {"schema": 1, "origin": "ai_generated", "records": [source] if source else []}
    if args.created is not None or "created" in data:
        created = args.created if args.created is not None else data["created"]
        block["created"] = report.text("created", created)
    if not block.get("created"):
        report.missing.append("created")

    stage = {"args": _arguments(data, report)}
    primary, output = _generation(data, args.format, report)
    _files(args, data, output, block, stage, report)
    block["tools"] = _tools(args, models, primary, stage, report)
    if any(stage.values()):
        if "tool" not in stage:
            stage["tool"] = "unknown"
            report.defaulted.add("postprocess[].tool")
        block["postprocess"] = [stage]
    _licenses(args, block, report)
    return validate_block(block)


def run(args) -> int:
    if args.registry:
        if not args.artifact:
            print("--registry を指定するときは --artifact が必要です。", file=sys.stderr)
            return 2
        args.base = args.registry.parent
    report = Report(read_paths=[args.input])
    block = normalize(args, report)
    out = None if args.dry_run else args.out
    if out:
        target = validate_output_path(out)
        protected = (*report.read_paths, args.registry)
        if any(target == path.resolve() for path in protected if path is not None):
            raise ProvenanceError("--out", "読み込むファイルや登録簿とは別のファイルを指定してください。")
    if args.registry:
        from provenance_registry import store_block

        store_block(args.registry, args.artifact, block, dry_run=args.dry_run)
    if out:
        write_json(out, block)
    else:
        print(json.dumps(block, indent=2))
    report.show(block)
    return 0
