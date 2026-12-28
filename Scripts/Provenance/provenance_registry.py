"""生成物と処理の登録簿から、資産の生成元をたどって照合する。"""

import json
from pathlib import Path, PurePath
import sys

import provenance_common as common
from provenance_common import (
    MAX_STRING_LENGTH, ProvenanceError, fnv1a64_file, read_json, record_path,
    resolve_path, validate_block, write_json,
)
import provenance_normalize as normalize


_STAGES = ("decimate", "rebuild", "unirig", "retarget", "bake")
_STEP_FIELDS = {
    "stage": _STAGES, "tool": "text", "tool_version": "optional",
    "script": "optional", "script_hash": "optional_hash", "args": "optional",
    "inputs": [{"kind": "text", "path": "text", "hash": "hash"}],
    "output_path": "text", "output_hash": "hash",
}
_TRAINING_ORDER = ("clear", "terms-apply", "unverified")


def add_parsers(commands) -> None:
    register = commands.add_parser("register", help="入力から出力までの処理を登録します。")
    register.add_argument("--stage", required=True, choices=_STAGES, help="処理の種類")
    register.add_argument("--tool", required=True, help="処理に使ったツールの名前")
    register.add_argument("--tool-version", help="ツールのバージョン")
    register.add_argument("--script", type=Path, help="実行したスクリプト")
    register.add_argument("--args", help="処理に渡した引数")
    register.add_argument("--input", type=Path, action="extend", nargs="+", required=True,
                          help="入力ファイル。先頭を主な入力として扱います。")
    register.add_argument("--input-kind", action="append",
                          help="入力の種類（既定は model3d）。全入力に共通なら 1 回、異なる場合は入力順に指定します。")
    register.add_argument("--output", type=Path, required=True, help="出力ファイル")
    register.set_defaults(run=_register)

    chain = commands.add_parser("chain", help="登録簿をたどって cook の入力に生成元の記録を付けます。")
    chain.add_argument("--input", type=Path, required=True, help="cook の入力ファイル")
    chain.add_argument("--out", type=Path, help="保存先（省略時は入力ファイル名に .prov.json を追加）")
    chain.add_argument("--dry-run", action="store_true", help="保存せずに JSON を標準出力に表示します。")
    normalize.add_license_arguments(chain)
    chain.set_defaults(run=_chain)

    verify = commands.add_parser("verify", help="末端の出力ファイルを登録時のハッシュと照合します。")
    verify.set_defaults(run=_verify)
    for parser in (register, chain, verify):
        parser.add_argument("--registry", type=Path, required=True, help="登録簿の JSON ファイル")


def _require_fields(obj: object, keys: tuple[str, ...], location: str) -> None:
    if not isinstance(obj, dict):
        raise ProvenanceError(location, "オブジェクトを指定してください。")
    for key in obj:
        if key not in keys:
            raise ProvenanceError(f"{location}.{key}", "定義されていないキーです。")
    for key in keys:
        if key not in obj:
            raise ProvenanceError(f"{location}.{key}", "必須の欄がありません。")


def _validate_entry(entry: dict, location: str) -> None:
    _require_fields(entry, ("output_hash", "path", "provenance"), location)
    common._validate_string(entry["path"], "text", f"{location}.path")
    common._validate_string(entry["output_hash"], "hash", f"{location}.output_hash")
    block = validate_block(entry["provenance"], f"{location}.provenance")
    if "output_hash" in block and block["output_hash"] != entry["output_hash"]:
        raise ProvenanceError(f"{location}.provenance.output_hash", "登録した生成物のハッシュと一致しません。")
    entry["provenance"] = block


def _script(step: dict) -> str:
    return f"{step['script']}#fnv1a64={step['script_hash']}"


def _validate_step(row: dict, location: str) -> dict:
    step = common._validate_object(row, _STEP_FIELDS, location)
    if not step.get("inputs"):
        raise ProvenanceError(f"{location}.inputs", "入力を 1 件以上指定してください。")
    for i, source in enumerate(step["inputs"]):
        if source["hash"] == step["output_hash"]:
            raise ProvenanceError(f"{location}.inputs[{i}].hash", "入力と出力のハッシュが同じです。")
    if ("script" in step) != ("script_hash" in step):
        raise ProvenanceError(f"{location}.script", "スクリプトのパスとハッシュを両方指定してください。")
    if "script" in step and len(_script(step)) > MAX_STRING_LENGTH:
        raise ProvenanceError(f"{location}.script", f"ハッシュを含めて {MAX_STRING_LENGTH} 文字までです。")
    return step


def _content(row: dict) -> dict:
    return {key: value for key, value in row.items() if key != "order"}


def _validate_order(row: object, field: str, previous: int, orders: set[int]) -> int:
    if not isinstance(row, dict):
        raise ProvenanceError(field, "オブジェクトを指定してください。")
    if "order" not in row:
        raise ProvenanceError(f"{field}.order", "必須の欄がありません。")
    order = row["order"]
    if type(order) is not int or order < 1:
        raise ProvenanceError(f"{field}.order", "1 以上の整数を指定してください。")
    if order in orders:
        raise ProvenanceError(f"{field}.order", "登録順の番号が重複しています。")
    if order < previous:
        raise ProvenanceError(f"{field}.order", "登録順の番号を昇順に並べてください。")
    return order


def _load(path: Path, *, create: bool = False) -> dict:
    if create and not path.exists():
        return {"schema": 1, "blocks": [], "steps": []}
    registry = read_json(path)
    location = path.as_posix()
    _require_fields(registry, ("schema", "blocks", "steps"), location)
    if type(registry["schema"]) is not int or registry["schema"] != 1:
        raise ProvenanceError(f"{location}.schema", "整数の 1 を指定してください。")
    # 登録簿の件数には、個々の生成元の記録にある配列の上限を適用しない。
    orders = set()
    block_keys = set()
    for key in ("blocks", "steps"):
        if not isinstance(registry[key], list):
            raise ProvenanceError(f"{location}.{key}", "配列を指定してください。")
        previous = 0
        for i, row in enumerate(registry[key]):
            field = f"{location}.{key}[{i}]"
            order = _validate_order(row, field, previous, orders)
            orders.add(order)
            previous = order

            content = _content(row)
            if key == "blocks":
                _validate_entry(content, field)
                block_key = (resolve_path(content["path"], path.parent), content["output_hash"])
                if block_key in block_keys:
                    raise ProvenanceError(f"{field}.output_hash", "出力パスとハッシュが同じブロックが複数あります。")
                block_keys.add(block_key)
            else:
                content = _validate_step(content, field)
            registry[key][i] = {**content, "order": order}
    return registry


def _next_order(registry: dict) -> int:
    arrays = (registry["blocks"], registry["steps"])
    return max((rows[-1]["order"] for rows in arrays if rows), default=0) + 1


def _output_path(row: dict) -> str:
    return row["path"] if "path" in row else row["output_path"]


def _latest_by_path(registry: dict, base: Path) -> dict[PurePath, dict]:
    """ブロックと段を通して、出力パスごとに最後に登録した行を返す。"""
    latest = {}
    for rows in (registry["blocks"], registry["steps"]):
        for row in rows:
            source = resolve_path(_output_path(row), base)
            if source not in latest or row["order"] > latest[source]["order"]:
                latest[source] = row
    return latest


def store_block(path: Path, artifact: Path, block: dict, *, dry_run: bool) -> None:
    """出力パスとハッシュが両方とも同じブロックだけを置き換える。"""
    registry = _load(path, create=True)
    base = path.parent
    entry = {"output_hash": block["output_hash"], "path": record_path(artifact, base),
             "provenance": block}
    _validate_entry(entry, "blocks")
    if dry_run:
        return
    blocks = registry["blocks"]
    source = resolve_path(entry["path"], base)
    digest = entry["output_hash"]
    index = next((i for i, row in enumerate(blocks)
                  if row["output_hash"] == digest and resolve_path(row["path"], base) == source), None)
    if index is not None and _content(blocks[index]) == entry:
        latest = _latest_by_path(registry, base)[source]
        if latest["output_hash"] == digest and not any(
            row["output_hash"] == digest for row in blocks[index + 1:]
        ):
            return
    entry["order"] = _next_order(registry)
    if index is not None:
        blocks.pop(index)
    blocks.append(entry)
    write_json(path, registry)


def _register(args) -> int:
    kinds = args.input_kind or ["model3d"]
    if len(kinds) == 1:
        kinds = kinds * len(args.input)
    if len(kinds) != len(args.input):
        print("--input-kind は 1 件か、入力ファイルと同じ件数を指定してください。", file=sys.stderr)
        return 2
    registry = _load(args.registry, create=True)
    base = args.registry.parent
    step = {"stage": args.stage, "tool": args.tool}
    if args.tool_version is not None:
        step["tool_version"] = args.tool_version
    if args.script:
        step["script"] = record_path(args.script, base)
        step["script_hash"] = fnv1a64_file(args.script)
    if args.args is not None:
        step["args"] = args.args
    step["inputs"] = [{"kind": kind, "path": record_path(path, base), "hash": fnv1a64_file(path)}
                      for kind, path in zip(kinds, args.input)]
    step["output_path"] = record_path(args.output, base)
    step["output_hash"] = fnv1a64_file(args.output)
    step = _validate_step(step, "register")
    steps = registry["steps"]
    index = next((i for i, row in enumerate(steps) if _content(row) == step), None)
    if index is not None:
        source = resolve_path(step["output_path"], base)
        latest = _latest_by_path(registry, base)[source]
        if latest["output_hash"] == step["output_hash"] and not any(
            resolve_path(row["output_path"], base) == source or row["output_hash"] == step["output_hash"]
            for row in steps[index + 1:]
        ):
            return 0
    step["order"] = _next_order(registry)
    if index is not None:
        steps.pop(index)
    steps.append(step)
    write_json(args.registry, registry)
    return 0


def _history(registry: dict, output: str):
    """副入力の枝、主入力の枝、その出力の順で、各ハッシュを一度だけ返す。"""
    blocks = {row["output_hash"]: row["provenance"] for row in registry["blocks"]}
    steps = {}
    conflicts = set()
    for row in registry["steps"]:
        key = row["output_hash"]
        if key in steps and steps[key]["inputs"] != row["inputs"]:
            conflicts.add(key)
        steps[key] = row
    if output not in blocks and output not in steps:
        raise ProvenanceError("--input", f"ハッシュ {output} に一致する出力が登録簿にありません。")

    seen = set()
    pending = [(output, False)]
    while pending:
        key, expanded = pending.pop()
        block = blocks.get(key)
        step = steps.get(key)
        if expanded:
            yield block, step
            continue
        if key in seen:
            continue
        seen.add(key)
        if key in conflicts:
            print(f"出力 {key} に対して異なる入力が登録されています。最後に登録した処理を使います。", file=sys.stderr)
        pending.append((key, True))
        sources = (step or {}).get("inputs", []) + (block or {}).get("inputs", [])
        # 同じ入力を段とブロックが指すときにも、先頭の主入力を最後にたどる。
        inputs = {item["hash"]: item["path"] for item in sources}
        for digest, path in inputs.items():
            if digest not in blocks and digest not in steps:
                print(f"入力 {path}（{digest}）の生成元が登録簿にありません。", file=sys.stderr)
            elif digest not in seen:
                pending.append((digest, False))


def _step_row(step: dict, generation: dict | None) -> dict:
    row = {"tool": step["tool"], "input_hash": step["inputs"][0]["hash"],
           "output_hash": step["output_hash"]}
    if "script" in step:
        row["script"] = _script(step)
    args = step.get("args", "")
    if generation and "args" in generation:
        combined = " ".join(filter(None, (args, generation["args"])))
        if len(combined) <= MAX_STRING_LENGTH:
            args = combined
        else:
            print(f"出力 {step['output_hash']} の args が {MAX_STRING_LENGTH} 文字を超えるため、"
                  "登録した処理の引数だけを残します。", file=sys.stderr)
    if args:
        row["args"] = args
    return row


def _merge_license(args, blocks: list[dict]) -> dict:
    report = normalize.Report()
    asset = normalize.asset_license(args, report)
    if asset is not None:
        for message in report.skipped:
            print(f"写せなかった欄　{message}", file=sys.stderr)
        return asset
    first = blocks[0]["license"]
    if all(block["license"] == first for block in blocks):
        return first
    print("生成物ごとにライセンスが異なるため、資産のライセンスの判定が必要です。", file=sys.stderr)
    return normalize.UNKNOWN_LICENSE.copy()


def _postprocess(history: list) -> list[dict]:
    """入力のない生成行を先頭に置き、登録した変換と生成記録が重なる場合は一行にまとめる。"""
    roots = []
    rows = []
    # 入出力の組を先に集め、別のブロックに同じ変換が含まれる場合も照合する。
    pairs = {(step["inputs"][0]["hash"], step["output_hash"]) for _, step in history if step}
    generations = {}
    for block, _ in history:
        for row in (block or {}).get("postprocess", []):
            pair = (row.get("input_hash"), row.get("output_hash"))
            if pair in pairs:
                generations[pair] = row

    for block, step in history:
        for row in (block or {}).get("postprocess", []):
            if "input_hash" not in row:
                roots.append(row)
            elif (row["input_hash"], row.get("output_hash")) not in generations:
                rows.append(row)
        if step:
            pair = (step["inputs"][0]["hash"], step["output_hash"])
            rows.append(_step_row(step, generations.get(pair)))
    return roots + rows


def _add_step_tools(tools: list[dict], step: dict, rules: list[common.ModelRule]) -> None:
    """生成記録にツールの情報がないとき、段から分かる AI の利用を補う。"""
    if step["stage"] == "unirig":
        roles = ("rig", "weights")
    elif common.match_known_models(rules, name=step["tool"]):
        roles = ("motion",) if step["stage"] == "retarget" else ("other",)
    else:
        return
    for role in roles:
        tool = {"role": role, "name": step["tool"]}
        if "tool_version" in step:
            tool["version"] = step["tool_version"]
        if not any(tool.items() <= item.items() for item in tools):
            tools.append(tool)


def _training_data(blocks: list[dict]) -> list[dict]:
    training = {}
    for block in blocks:
        for item in block.get("training_data", []):
            name = item["name"].lower()
            previous = training.get(name)
            if not previous or _TRAINING_ORDER.index(item["status"]) > _TRAINING_ORDER.index(previous["status"]):
                training[name] = item
    return list(training.values())


def _combine(args, history: list, output: str) -> dict:
    blocks = [block for block, _ in history if block]
    if not blocks:
        raise ProvenanceError("--input", "入力をさかのぼっても生成元のブロックがありません。")
    origins = {block["origin"] for block in blocks}
    result = {"schema": 1, "origin": blocks[-1]["origin"] if len(origins) == 1 else "mixed",
              "output_hash": output, "license": _merge_license(args, blocks),
              "tools": [], "records": [], "inputs": [], "postprocess": _postprocess(history),
              "training_data": _training_data(blocks)}
    for block in reversed(blocks):
        if "created" in block:
            result["created"] = block["created"]
            break
    rules = None
    for block, step in history:
        for source in (block, step):
            if not source:
                continue
            for name in ("tools", "records", "inputs"):
                for item in source.get(name, []):
                    if item not in result[name]:
                        result[name].append(item)
        if step and not (block or {}).get("tools"):
            if rules is None:
                rules = common.load_known_models()
            _add_step_tools(result["tools"], step, rules)
    return validate_block(result)


def _chain(args) -> int:
    registry = _load(args.registry)
    output = fnv1a64_file(args.input)
    block = _combine(args, list(_history(registry, output)), output)
    if args.dry_run:
        print(json.dumps(block, indent=2))
    else:
        target = args.out or args.input.with_name(args.input.name + ".prov.json")
        if common.validate_output_path(target) in (args.registry.resolve(), args.input.resolve()):
            raise ProvenanceError("--out", "登録簿や入力ファイルと異なる保存先を指定してください。")
        write_json(target, block)
    return 0


def _verify(args) -> int:
    registry = _load(args.registry)
    used = set()
    for entry in registry["blocks"]:
        used.update(item["hash"] for item in entry["provenance"].get("inputs", []))
    for step in registry["steps"]:
        used.update(item["hash"] for item in step["inputs"])

    status = 0
    for source, row in _latest_by_path(registry, args.registry.parent).items():
        expected = row["output_hash"]
        if expected in used:
            continue
        path = _output_path(row)
        if not Path(source).is_file():
            print(f"PROVENANCE_REGISTRY_MISSING path={path} expected={expected}", file=sys.stderr)
            status = 1
            continue
        actual = fnv1a64_file(source)
        if actual != expected:
            print(f"PROVENANCE_REGISTRY_STALE path={path} expected={expected} actual={actual}", file=sys.stderr)
            status = 1
    return status
