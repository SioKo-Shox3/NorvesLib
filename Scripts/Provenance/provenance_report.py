"""cook のマニフェストから生成 AI の使用申告とライセンス監査の一覧を作る。"""

import argparse
from collections import Counter, defaultdict
from html import escape
import json
import math
from pathlib import Path
import sys
import tempfile

import provenance_common as common
from provenance_common import ProvenanceError


NOTICE = "申告前に、担当者が頒布先の要件に合わせてこの一覧を書き直す必要があります。"
AI_ORIGINS = {"ai_generated", "mixed"}
ORIGINS = {"ai_generated": "AI 生成", "mixed": "AI を含む複数の生成元", "human_made": "人手",
           "third_party": "第三者", "missing": "記録なし"}
CATEGORIES = {"image": "art", "texture": "art", "shape": "3d", "rig": "3d",
              "weights": "3d", "motion": "motion", "audio": "audio", "other": "other"}
LABELS = {"art": "美術", "3d": "3D", "motion": "モーション", "audio": "音", "other": "その他"}
TRAINING_FLAGS = {"unverified": common.FLAG_TRAINING_UNVERIFIED,
                  "terms-apply": common.FLAG_TRAINING_TERMS_APPLY}


def valid_text(value: object) -> bool:
    return isinstance(value, str) and bool(value) and value.isascii() and value.isprintable()


def require_text(value: object, field: str) -> str:
    if not valid_text(value):
        raise ProvenanceError(field, "印字できる ASCII 文字で空でない文字列を指定してください。")
    return value


def record_location(source: str, index: int, asset: dict) -> str:
    logical = asset.get("logical_path")
    label = f"assets[{index}]"
    if valid_text(logical):
        label = "logical_path=" + logical.replace("\\", "/")
    return f"{source} {label} provenance"


def diagnose_json(path: Path) -> None:
    """JSON の読み込みで見つかった重複キーや非有限数の位置を資産ごとに調べる。"""
    duplicate = object()

    def mark_duplicates(pairs):
        obj = {}
        for key, value in pairs:
            obj[key] = duplicate if key in obj else value
        return obj

    def check(value, field):
        if value is duplicate:
            raise ProvenanceError(field, "キーが重複しています。")
        if isinstance(value, float) and not math.isfinite(value):
            raise ProvenanceError(field, "有限の数値を指定してください。")
        if isinstance(value, dict):
            for key, child in value.items():
                check(child, f"{field}.{key}")
        if isinstance(value, list):
            for i, child in enumerate(value):
                check(child, f"{field}[{i}]")

    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"), object_pairs_hook=mark_duplicates)
        if isinstance(data, dict) and isinstance(data.get("assets"), list):
            for index, asset in enumerate(data["assets"]):
                if isinstance(asset, dict) and "provenance" in asset:
                    check(asset["provenance"], record_location(path.as_posix(), index, asset))
    except ProvenanceError:
        raise
    except (OSError, ValueError, RecursionError):
        # 位置を特定できないときは最初の読み込みエラーを使う。
        return


def normalize_license(record: dict, key: str) -> None:
    """監査と一覧ではライセンス名の前後の空白を除き、空になった欄は省く。"""
    value = record.get(key, "").strip()
    if value:
        record[key] = value
    else:
        record.pop(key, None)


def read_manifest(path: Path) -> list[tuple[dict, dict]]:
    source = path.as_posix()
    try:
        data = common.read_json(path)
    except ProvenanceError as error:
        if isinstance(error.__cause__, ProvenanceError):
            diagnose_json(path)
        raise
    if not isinstance(data, dict) or type(data.get("version")) is not int or data["version"] != 1:
        raise ProvenanceError(f"{source} version", "マニフェストの版は整数の 1 で指定してください。")
    assets = data.get("assets")
    if not isinstance(assets, list):
        raise ProvenanceError(f"{source} assets", "資産の配列を指定してください。")

    # ほかの欄に誤りがあっても、生成元の記録の誤りを先に知らせる。
    for index, asset in enumerate(assets):
        if isinstance(asset, dict) and "provenance" in asset:
            location = record_location(source, index, asset)
            block = common.validate_block(asset["provenance"], location)
            normalize_license(block["license"], "id")
            for tool in block.get("tools", []):
                normalize_license(tool, "license")
            asset["provenance"] = block

    result = []
    seen = set()
    for index, asset in enumerate(assets):
        location = f"{source} assets[{index}]"
        if not isinstance(asset, dict):
            raise ProvenanceError(location, "資産をオブジェクトで指定してください。")
        key = {field: require_text(asset.get(field), f"{location}.{field}")
               for field in ("logical_path", "kind", "variant")}
        key["logical_path"] = key["logical_path"].replace("\\", "/")
        identity = tuple(key.values())
        if identity in seen:
            raise ProvenanceError(location, "logical_path、kind、variant の組が重複しています。")
        seen.add(identity)
        result.append(({**key, "manifest": source}, asset.get("provenance", {})))
    return result


def check_keys(obj: object, keys: set[str], location: str) -> None:
    if not isinstance(obj, dict):
        raise ProvenanceError(location, "オブジェクトを指定してください。")
    for key in obj:
        if key not in keys:
            raise ProvenanceError(f"{location}.{key}", "定義されていないキーです。")


def read_allow(path: Path) -> dict[tuple[str, str], str]:
    data = common.read_json(path)
    source = path.as_posix()
    check_keys(data, {"schema", "allow"}, source)
    if type(data.get("schema")) is not int or data["schema"] != 1:
        raise ProvenanceError(f"{source} schema", "整数の 1 を指定してください。")
    if not isinstance(data.get("allow"), list):
        raise ProvenanceError(f"{source} allow", "許可する項目を配列で指定してください。")

    result = {}
    for index, item in enumerate(data["allow"]):
        location = f"{source} allow[{index}]"
        check_keys(item, {"logical_path", "flag", "reason"}, location)
        logical = require_text(item.get("logical_path"), f"{location}.logical_path").replace("\\", "/")
        flag = require_text(item.get("flag"), f"{location}.flag")
        if flag not in common.FLAGS:
            raise ProvenanceError(f"{location}.flag", f"旗の符号 {flag} は定義されていません。")
        reason = item.get("reason", "")
        if not isinstance(reason, str) or any(0xd800 <= ord(c) <= 0xdfff for c in reason):
            raise ProvenanceError(f"{location}.reason", "許可の理由を文字列で指定してください。")
        if (logical, flag) in result:
            raise ProvenanceError(location, "logical_path と flag の組が重複しています。")
        result[logical, flag] = reason
    return result


def find_flags(block: dict, rules: list[common.ModelRule]) -> dict[str, list[dict]]:
    """同じ旗に当たる欄をすべて集める。欄の番号は記録内の配列の順に従う。"""
    reasons = defaultdict(list)

    def add(flag, field, value):
        reason = {"field": field, "value": value}
        if reason not in reasons[flag]:
            reasons[flag].append(reason)

    if not block:
        add(common.FLAG_MISSING_PROVENANCE, "provenance", None)
        return reasons

    license_info = block["license"]
    commercial = license_info["commercial"]
    if commercial == "no":
        add(common.FLAG_NONCOMMERCIAL, "license.commercial", commercial)
    elif commercial == "unknown":
        add(common.FLAG_UNKNOWN_LICENSE, "license.commercial", commercial)
    if "attribution" in license_info:
        attribution = license_info["attribution"]
        add(common.FLAG_ATTRIBUTION_REQUIRED, "license.attribution", attribution if attribution.strip() else None)

    training_names = set()
    for index, entry in enumerate(block.get("training_data", [])):
        if entry["name"].strip():
            training_names.add(entry["name"].casefold())
        status = entry["status"]
        if status in TRAINING_FLAGS:
            add(TRAINING_FLAGS[status], f"training_data[{index}].status", status)

    def match(prefix, values):
        matches = common.match_known_models(rules, **values)
        for rule in matches:
            flags = set(rule.flags)
            # 表の学習データの注意は、同名のデータに確認状況の記載がないときに補う。
            for entry in rule.training_data:
                flag = TRAINING_FLAGS.get(entry["status"])
                if flag and entry["name"].casefold() in training_names:
                    flags.discard(flag)
            # ファイル名と URL の扱いも共通の照合処理にそろえる。
            for key, value in values.items():
                if value and common.match_known_models([rule], **{key: value}):
                    field = f"{prefix}.{key}" if prefix else "license.id"
                    for flag in sorted(flags):
                        add(flag, field, value.replace("\\", "/") if key == "file" else value)

    if "id" in license_info:
        match("", {"license": license_info["id"]})
    else:
        add(common.FLAG_UNKNOWN_LICENSE, "license.id", None)
    ai = block["origin"] in AI_ORIGINS
    tools = block.get("tools", [])
    if ai and not tools:
        add(common.FLAG_UNKNOWN_LICENSE, "tools", None)
    for index, tool in enumerate(tools):
        prefix = f"tools[{index}]"
        if ai and "license" not in tool:
            add(common.FLAG_UNKNOWN_LICENSE, f"{prefix}.license", None)
        match(prefix, {key: tool.get(key, "") for key in ("name", "file", "page", "license")})
    return reasons


def license_groups(groups: dict) -> list[dict]:
    return [{"license": name, "count": len(groups[name]), "assets": groups[name]}
            for name in sorted(groups, key=lambda name: name or "")]


def build_report(paths: list[Path], allow: dict) -> dict:
    rules = common.load_known_models()
    entries = [entry for path in paths for entry in read_manifest(path)]
    entries.sort(key=lambda pair: (pair[1].get("origin") not in AI_ORIGINS,
                                   pair[0]["logical_path"], pair[0]["kind"],
                                   pair[0]["variant"], pair[0]["manifest"]))
    disclosure = []
    asset_licenses = defaultdict(list)
    tool_licenses = defaultdict(list)
    flags = []
    unused = set(allow)
    counts = Counter()
    for asset, block in entries:
        origin = block.get("origin")
        counts[origin or "missing"] += 1
        license_id = block.get("license", {}).get("id")
        asset_licenses[license_id].append(asset)
        tools = []
        for tool in block.get("tools", []):
            tools.append({"name": tool["name"], "version": tool.get("version"),
                          "license": tool.get("license"), "role": tool["role"],
                          "category": CATEGORIES[tool["role"]]})
        # 同じライセンスのツールを複数使った資産も 1 件と数える。
        for name in {tool["license"] for tool in tools}:
            tool_licenses[name].append(asset)
        disclosure.append({**asset, "origin": origin, "created": block.get("created"),
                           "license": license_id, "tools": tools})
        for flag, reasons in sorted(find_flags(block, rules).items()):
            key = (asset["logical_path"], flag)
            unused.discard(key)
            flags.append({**asset, "flag": flag, "reasons": reasons,
                          "allowed": key in allow, "allow_reason": allow.get(key)})

    for logical, flag in sorted(unused):
        print(f"警告　許可に該当する旗がありません。logical_path={logical} flag={flag}", file=sys.stderr)

    return {
        "notice": NOTICE,
        "schema": 1,
        "summary": {"assets": len(entries), "ai_assets": sum(counts[o] for o in AI_ORIGINS),
                    "origins": {o: counts[o] for o in ORIGINS},
                    "flags": len(flags), "remaining": sum(not row["allowed"] for row in flags)},
        "disclosure": disclosure,
        "audit": {"asset_licenses": license_groups(asset_licenses),
                  "tool_licenses": license_groups(tool_licenses), "flags": flags},
    }


CELL_ESCAPES = {ord(c): f"&#{ord(c)};" for c in "\\|`*~"}


def cell(value) -> str:
    """入力の記号が Markdown の区切りや装飾にならないようにする。"""
    if isinstance(value, list):
        return "<br>".join(cell(item) for item in value) or "—"
    if value is None or value == "":
        return "—"
    text = escape(str(value), quote=False)
    text = text.translate(CELL_ESCAPES).replace("](", "]&#40;")
    return "<br>".join(text.splitlines())


def summary_text(summary: dict) -> str:
    return f"資産 {summary['assets']} 件、旗 {summary['flags']} 件（未許可 {summary['remaining']} 件）"


def markdown(report: dict) -> str:
    summary = report["summary"]
    lines = ["# 生成 AI の使用申告とライセンス監査", "", report["notice"], "",
             summary_text(summary),
             "", "## 生成 AI の使用申告", "",
             "、".join(f"{ORIGINS[key]} {count} 件" for key, count in summary["origins"].items())]

    def table(title, headers, rows):
        lines.extend(["", f"### {title}", ""])
        if not rows:
            lines.append("該当なし")
            return
        lines.append("| " + " | ".join(headers) + " |")
        lines.append("|" + "---|" * len(headers))
        for row in rows:
            lines.append("| " + " | ".join(cell(item) for item in row) + " |")

    assets = report["disclosure"]
    split = summary["ai_assets"]
    for title, group in (("生成 AI を使用", assets[:split]), ("人手・第三者・記録なし", assets[split:])):
        rows = []
        for asset in group:
            tools = asset["tools"]
            rows.append([asset["logical_path"], asset["kind"], asset["variant"], asset["manifest"],
                         asset["origin"] or "記録なし", asset["created"], asset["license"],
                         [t["name"] for t in tools], [t["version"] for t in tools],
                         [t["license"] for t in tools], [LABELS[t["category"]] for t in tools]])
        table(f"{title}（{len(group)} 件）",
              ["論理パス", "種類", "バリアント", "マニフェスト", "生成元", "生成日", "資産のライセンス",
               "モデル・ツール", "版", "ツールのライセンス", "用途"], rows)

    def reference(asset):
        return f"{asset['logical_path']}（{asset['kind']} / {asset['variant']}、{asset['manifest']}）"

    audit = report["audit"]
    lines.extend(["", "## ライセンス監査"])
    for key, title in (("asset_licenses", "資産のライセンス"), ("tool_licenses", "ツール・モデルのライセンス")):
        table(title, ["ライセンス", "資産数", "資産"],
              [[g["license"] or "記載なし", g["count"], [reference(a) for a in g["assets"]]]
               for g in audit[key]])

    rows = []
    for flag in audit["flags"]:
        reasons = [f"{r['field']} = {r['value'] if r['value'] is not None else '記載なし'}"
                   for r in flag["reasons"]]
        rows.append([reference(flag), flag["flag"], reasons,
                     "許可済み" if flag["allowed"] else "未許可", flag["allow_reason"]])
    table("旗", ["資産", "旗", "該当する欄と値", "許可", "許可の理由"], rows)
    return "\n".join(lines) + "\n"


def write_report(args: argparse.Namespace, text: str, report: dict) -> None:
    paths = {path.resolve() for path in args.manifests}
    if args.allow:
        paths.add(args.allow.resolve())
    for path in (args.out_md, args.out_json):
        if path:
            try:
                resolved = path.resolve()
            except RuntimeError as error:
                raise ProvenanceError(path.as_posix(), "出力先のパスを解決できません。") from error
            if resolved in paths or path.is_dir():
                raise ProvenanceError(path.as_posix(), "出力には入力と重ならない別々のファイルを指定してください。")
            paths.add(resolved)

    if args.out_md:
        args.out_md.parent.mkdir(parents=True, exist_ok=True)
        # 書き込みが終わるまで既存の一覧を残す。
        with tempfile.TemporaryDirectory(dir=args.out_md.parent) as directory:
            temporary = Path(directory) / "report.md"
            temporary.write_text(text, encoding="utf-8", newline="\n")
            if args.out_json:
                common.write_json(args.out_json, report)
            temporary.replace(args.out_md)
    else:
        if args.out_json:
            common.write_json(args.out_json, report)
        if hasattr(sys.stdout, "reconfigure"):
            sys.stdout.reconfigure(newline="\n")
        sys.stdout.write(text)


class ReportParser(argparse.ArgumentParser):
    def format_help(self):
        return ("使い方　python -B provenance_report.py <manifest>... "
                "[--allow <json>] [--out-md <file>] [--out-json <file>]\n"
                "マニフェストを 1 つ以上指定してください。--allow で許可リストを指定できます。\n"
                "--out-md を省くと Markdown を標準出力に書きます。--out-json で JSON も保存できます。\n"
                "未許可の旗があるときは終了コード 1、入出力に誤りがあるときは 2 を返します。\n")

    def error(self, message):
        self.exit(2, "引数を確認してください。\n" + self.format_help())


def main() -> int:
    parser = ReportParser(allow_abbrev=False)
    parser.add_argument("manifests", type=Path, nargs="+")
    parser.add_argument("--allow", type=Path)
    parser.add_argument("--out-md", type=Path)
    parser.add_argument("--out-json", type=Path)
    args = parser.parse_intermixed_args()
    try:
        allow = read_allow(args.allow) if args.allow else {}
        report = build_report(args.manifests, allow)
        text = markdown(report)
        write_report(args, text, report)
    except ProvenanceError as error:
        print(error, file=sys.stderr)
        return 2
    except OSError as error:
        path = Path(error.filename).as_posix() if error.filename else ""
        print(f"{path} ファイルの入出力に失敗しました。", file=sys.stderr)
        return 2

    summary = report["summary"]
    print(summary_text(summary), file=sys.stderr)
    return int(summary["remaining"] > 0)


if __name__ == "__main__":
    sys.exit(main())
