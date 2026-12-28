"""全資産の生成元の記録とライセンスを調べ、AI 由来の資産は生成工程とそのつながりも調べる。"""

from collections.abc import Iterator
from dataclasses import dataclass
import json
import math
import ntpath
from pathlib import Path
import re

import provenance_common as common
from provenance_common import ProvenanceError
import provenance_normalize as normalize
import provenance_report as report


_ROLE_GROUPS = ({"image"}, {"shape", "texture"}, {"rig", "weights"}, {"motion"}, {"audio"})
_INPUT_REQUIRED = {"shape", "texture", "rig", "weights", "motion"}


@dataclass(frozen=True, order=True)
class Problem:
    """資産を識別する情報と、修正が必要な欄とその理由。"""

    logical_path: str
    kind: str
    variant: str
    code: str
    field: str
    reason: str


def load_allowlist(path: str | Path) -> frozenset[str]:
    """許可するライセンス名を読み、前後の空白と大文字小文字の違いを除く。"""
    data = common.read_json(path)
    source = Path(path).as_posix()
    report.check_keys(data, {"note", "schema", "licenses"}, source)
    if not isinstance(data.get("note", ""), str):
        raise ProvenanceError(f"{source} note", "説明を文字列で指定してください。")
    if type(data.get("schema")) is not int or data["schema"] != 1:
        raise ProvenanceError(f"{source} schema", "整数の 1 を指定してください。")
    if not isinstance(data.get("licenses"), list):
        raise ProvenanceError(f"{source} licenses", "許可するライセンス名を配列で指定してください。")

    allowed = set()
    for index, name in enumerate(data["licenses"]):
        field = f"{source} licenses[{index}]"
        if not isinstance(name, str) or not name.strip():
            raise ProvenanceError(field, "空白以外の文字を含むライセンス名を指定してください。")
        key = name.strip().casefold()
        if key in allowed:
            raise ProvenanceError(field, f"ライセンス名「{name}」が重複しています。")
        allowed.add(key)
    return frozenset(allowed)


def _check_licenses(block: dict, allowed: frozenset[str], add) -> None:
    def check_name(field: str, owner: str, value: str) -> None:
        name = value.strip()
        if not name:
            add("LICENSE_NOT_ALLOWED", field, f"{owner}のライセンスが未記入です。ライセンス名を記録してください。")
        elif name.casefold() not in allowed:
            add("LICENSE_NOT_ALLOWED", field,
                f"{owner}のライセンス「{name}」は許可の一覧にありません。利用条件と一覧を確認してください。")

    license_info = block["license"]
    commercial = license_info.get("commercial", "unknown")
    if block["origin"] == "human_made":
        if commercial == "no":
            add("LICENSE_NOT_ALLOWED", "license.commercial",
                "商用利用の記録が「no」です。資産の利用条件を確認してください。")
        return
    check_name("license.id", "資産", license_info.get("id", ""))
    if commercial != "yes":
        add("LICENSE_NOT_ALLOWED", "license.commercial",
            f"商用利用の記録が「{commercial}」です。商用利用が許可されている場合だけ yes と記録してください。")
    if block["origin"] not in report.AI_ORIGINS:
        return
    for index, tool in enumerate(block.get("tools", [])):
        check_name(f"tools[{index}].license", f"道具「{tool['name']}」", tool.get("license", ""))


def _enclosed_end(args: str, start: int) -> int | None:
    """引用符や括弧が閉じた直後の位置を返す。閉じていなければ None を返す。"""
    pairs = {'"': '"', "'": "'", "[": "]", "{": "}"}
    closing = [pairs[args[start]]]
    i = start + 1
    while i < len(args):
        char = args[i]
        if char == closing[-1]:
            closing.pop()
            if not closing:
                return i + 1
        elif closing[-1] in "\"'":
            if char == "\\":
                i += 1
        # it's のように語の途中にある一重引用符は文字として読む。
        elif char in '"[{' or (char == "'" and (args[i - 1] in "[{,:=" or args[i - 1].isspace())):
            closing.append(pairs[char])
        elif char in "]}":
            return None
        i += 1
    return None


def _argument_words(args: str) -> list[str]:
    """空白で語を分ける。語頭か最初の = の直後から始まる囲みの中では分けない。

    囲みが閉じていない場合は seed の値だけ末尾まで読み、ほかは次の空白で区切る。
    """
    words = []
    word = re.compile(r"\S+")
    end = 0
    while match := word.search(args, end):
        start, end = match.span()
        value = start
        if args[start] not in "\"'[{":
            key, separator, _ = match[0].partition("=")
            if separator:
                value += len(key) + 1
        if value < end and args[value] in "\"'[{":
            enclosed_end = _enclosed_end(args, value)
            if enclosed_end is None and (args[start:value] in ("seed=", "--seed=")
                                         or (value == start and words and words[-1] == "--seed")):
                words.append(args[start:])
                break
            end = enclosed_end or end
            while end < len(args) and not args[end].isspace():
                end += 1
        words.append(args[start:end])
    return words


def _argument_values(words: list[str], name: str) -> Iterator[str]:
    """名前=値、--名前=値、--名前 値から値を順に返す。--名前 の直後が別の引数なら飛ばす。"""
    option = f"--{name}"
    for index, word in enumerate(words):
        if word.startswith((f"{name}=", f"{option}=")):
            yield word.split("=", 1)[1]
        elif word == option and index + 1 < len(words):
            value = words[index + 1]
            if not re.match(r"--|\w+=", value):
                yield value


def _valid_seed_collection(value: str) -> bool:
    """空の配列やオブジェクトを含まず、すべての値が有限の数値か調べる。"""
    try:
        # 同じキーが複数あっても、先に書かれた値を残す。
        # 整数は桁数にかかわらず有限なので、整数への変換時の桁数制限を避ける。
        data = json.loads(value, parse_int=lambda _: 0, object_pairs_hook=lambda pairs: [v for _, v in pairs])
    except (ValueError, RecursionError):
        return False
    pending = [data]
    while pending:
        item = pending.pop()
        if isinstance(item, list):
            if not item:
                return False
            pending.extend(item)
        elif type(item) is not int and not (isinstance(item, float) and math.isfinite(item)):
            return False
    return True


def _valid_seed(value: str) -> bool:
    if value.startswith(("[", "{")):
        return _valid_seed_collection(value)
    if len(value) >= 2 and value[0] in "\"'" and value[-1] == value[0]:
        value = value[1:-1].strip()
    if value == "none" or re.fullmatch(r"[+-]?[0-9]+", value):
        return True
    if not re.fullmatch(r"[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?", value):
        return False
    return math.isfinite(float(value))


def _valid_model_name(name: str) -> bool:
    return name.strip().casefold() not in ("", "unknown", "null")


def _check_stages(block: dict, rules: list[common.ModelRule], add) -> None:
    tools = block.get("tools", [])
    if not tools:
        add("FIELD_MISSING", "tools", "生成に使ったモデルの名前、役割、ライセンスを tools に記録してください。")
    for index, tool in enumerate(tools):
        if not _valid_model_name(tool["name"]):
            add("FIELD_MISSING", f"tools[{index}].name",
                f"モデルの名前が「{tool['name']}」です。生成に使ったモデルの名前を記録してください。")

    models = [dict(tool, file=ntpath.basename(tool.get("file", ""))) for tool in tools]
    matched_roles = set()
    has_generation = False
    missing_name = False
    for index, row in enumerate(block.get("postprocess", [])):
        field = f"postprocess[{index}]"
        name = row["tool"]
        if not name.strip():
            add("FIELD_MISSING", f"{field}.tool", "工程に使った道具の名前を記録してください。")
            missing_name = True
            continue
        roles = {model["role"] for model in models if normalize._matches_model(name, [model])}
        matched_roles.update(roles)
        unknown = name.casefold() == "unknown"
        root = block["origin"] == "ai_generated" and "input_hash" not in row
        words = _argument_words(row.get("args", ""))
        has_seed = any(word == "--seed" or word.startswith(("seed=", "--seed=")) for word in words)
        # 親フォルダだけに名前がある工程も、対応するモデルがない生成工程として調べる。
        if not (roles or unknown or root or has_seed or common.match_known_models(rules, name=name)
                or normalize._matches_model(name, tools)):
            continue
        has_generation = True
        if unknown:
            add("FIELD_MISSING", f"{field}.tool",
                "生成に使った道具が unknown です。normalize の --tool-name で名前を指定してください。")
        elif not roles:
            add("FIELD_MISSING", f"{field}.tool",
                f"工程の道具「{name}」に対応するモデルが tools にありません。"
                "モデルの名前、役割、ライセンスを tools に記録し、工程の道具と tools の名前をそろえてください。")

        if not any(_valid_seed(value) for value in _argument_values(words, "seed")):
            add("FIELD_MISSING", f"{field}.args",
                f"「{name}」の seed を記録してください。seed を使わない場合は seed=none と書いてください。")
        if "input_hash" not in row and roles and roles <= _INPUT_REQUIRED:
            if "none" not in _argument_values(words, "input"):
                add("LINEAGE_BROKEN", f"{field}.input_hash",
                    f"「{name}」に入力した画像や元のモデルのハッシュを記録してください。"
                    "入力を使わなかった場合は args に input=none と書いてください。")

    # 名前のない工程がどのモデルに対応するかは判断できない。
    if missing_name:
        return
    if not has_generation:
        add("FIELD_MISSING", "postprocess", "生成の工程がありません。使ったモデルと seed を記録してください。")
    for group in _ROLE_GROUPS:
        if matched_roles & group:
            continue
        names = [tool["name"] for tool in tools if tool["role"] in group and _valid_model_name(tool["name"])]
        if names:
            add("FIELD_MISSING", "tools",
                f"「{'、'.join(dict.fromkeys(names))}」に対応する工程がありません。"
                "normalize の --tool-name で工程の道具の名前をそろえてください。")


def _check_lineage(block: dict, add) -> None:
    rows = block.get("postprocess", [])
    known = set()
    # 入力のない工程から順にたどる。循環だけでは出力の作り方を確定できない。
    while True:
        count = len(known)
        for row in rows:
            if "output_hash" in row and ("input_hash" not in row or row["input_hash"] in known):
                known.add(row["output_hash"])
        if len(known) == count:
            break

    fields = {}
    if "output_hash" in block:
        fields[block["output_hash"]] = "output_hash"
    else:
        add("LINEAGE_BROKEN", "output_hash",
            "出荷する資産と記録を結び付けられません。出荷するファイルのハッシュを記録してください。")
    for index, item in enumerate(block.get("inputs", [])):
        fields.setdefault(item["hash"], f"inputs[{index}].hash")
        for key, label in (("kind", "種類"), ("path", "パス")):
            if not item[key].strip():
                add("FIELD_MISSING", f"inputs[{index}].{key}", f"入力した素材の{label}を記録してください。")

    for index, row in enumerate(rows):
        if "output_hash" not in row:
            add("LINEAGE_BROKEN", f"postprocess[{index}].output_hash",
                "この工程で出力したファイルのハッシュを記録してください。")
        for key in ("input_hash", "output_hash"):
            if key in row:
                fields.setdefault(row[key], f"postprocess[{index}].{key}")

    for digest, field in fields.items():
        if digest not in known:
            add("LINEAGE_BROKEN", field,
                f"ハッシュ {digest} の生成元をたどれません。間引きなどの加工や元の素材の記録を補ってください。")

    if "output_hash" not in block:
        return
    connected = {block["output_hash"]}

    def trace_inputs() -> None:
        while True:
            count = len(connected)
            for row in rows:
                if row.get("output_hash") in connected and "input_hash" in row:
                    connected.add(row["input_hash"])
            if len(connected) == count:
                return

    trace_inputs()
    # 出荷する資産から主入力をたどれた場合だけ、主入力以外の素材からもさかのぼる。
    if any(row.get("output_hash") in connected and "input_hash" in row for row in rows):
        primary = {row["input_hash"] for row in rows if "input_hash" in row}
        connected.update(item["hash"] for item in block.get("inputs", []) if item["hash"] not in primary)
        trace_inputs()

    for index, row in enumerate(rows):
        digest = row.get("output_hash")
        if digest and digest not in connected:
            add("LINEAGE_BROKEN", f"postprocess[{index}].output_hash",
                f"出力 {digest} が出荷する資産までつながっていません。後の工程の入力を確認してください。")


def check_asset(asset: dict, block: dict, allowed: frozenset[str], rules: list[common.ModelRule]) -> list[Problem]:
    """マニフェストの資産 1 件について、見つけた問題を並べ替えて返す。"""
    problems = []

    def add(code: str, field: str, reason: str) -> None:
        problems.append(Problem(asset["logical_path"], asset["kind"], asset["variant"], code, field, reason))

    if not block:
        add("RECORD_MISSING", "provenance",
            "生成元の記録がなく、AI 由来かどうか判断できません。"
            "人が作った資産なら origin を human_made、第三者の資産なら third_party として記録を付けてください。")
        return problems
    _check_licenses(block, allowed, add)
    if block["origin"] not in report.AI_ORIGINS:
        return sorted(problems)
    if not block.get("records"):
        add("RECORD_MISSING", "records", "元の生成記録への参照がありません。記録のパスとハッシュを追加してください。")
    for index, record in enumerate(block.get("records", [])):
        if not record["path"].strip():
            add("RECORD_MISSING", f"records[{index}].path", "元の生成記録のパスを記録してください。")
    _check_stages(block, rules, add)
    _check_lineage(block, add)
    return sorted(problems)
