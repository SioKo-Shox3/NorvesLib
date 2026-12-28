"""cook 済みのマニフェストから生成 AI の使用申告を作り、記録の不足を知らせる。"""

import argparse
import json
from pathlib import Path
import sys
import tempfile

SCRIPTS = Path(__file__).resolve().parent
TABLES = SCRIPTS / "AiDisclosure"
sys.path.insert(0, str(SCRIPTS / "Provenance"))

import provenance_common as common
from provenance_common import ProvenanceError
import provenance_report as report
from AiDisclosure import disclosure_check, disclosure_output, schema_validator


# モデルから取り出した画像にはモデルの記録が付き、ORM の source_hash は複数の画像から作るため、それらを含む形式は除く。
SOURCE_HASH_FORMATS = {
    "raw.v0", "nvaud.v0.pcm16",
    "nvtex.v0.r8.linear", "nvtex.v0.rg8.linear",
    "nvtex.v0.2.bc4.linear", "nvtex.v0.2.r16.linear", "nvtex.v0.2.rg16.linear",
    "nvtex.v0.2.bc6h.linear", "nvtex.v0.2.rgba16f.linear", "nvtex.v0.2.bc3.srgb",
}


class DisclosureParser(argparse.ArgumentParser):
    def format_help(self):
        return ("使い方　python -B Scripts/ExportAiDisclosure.py <manifest>... "
                "[--allowlist <json>] [--out-dir <フォルダ>] [--check]\n"
                "マニフェストを 1 つ以上指定し、--out-dir と --check の一方か両方を付けてください。\n"
                "--out-dir に AiDisclosure.json と AiDisclosure.md を書き出します。\n"
                "--check で記録の不足や許可されていないライセンスが見つかると、書き出さずに終了コード 1 を返します。\n"
                "--allowlist で許可するライセンスの一覧を指定できます。既定は Scripts/AiDisclosure/license_allowlist.json です。\n")

    def error(self, message):
        self.exit(2, "引数を確認してください。\n" + self.format_help())


def _require_nonblank(value: object, field: str) -> None:
    if not report.require_text(value, field).strip():
        raise ProvenanceError(field, "空白以外の文字を指定してください。")


def read_weights(path: Path) -> list[dict]:
    data = common.read_json(path)
    source = path.as_posix()
    report.check_keys(data, {"note", "schema", "weights"}, source)
    if not isinstance(data.get("note", ""), str):
        raise ProvenanceError(f"{source} note", "説明を文字列で指定してください。")
    if type(data.get("schema")) is not int or data["schema"] != 1:
        raise ProvenanceError(f"{source} schema", "整数の 1 を指定してください。")
    if not isinstance(data.get("weights"), list):
        raise ProvenanceError(f"{source} weights", "描画用の重みを配列で指定してください。")
    for index, row in enumerate(data["weights"]):
        field = f"{source} weights[{index}]"
        report.check_keys(row, {"name", "path", "page"}, field)
        for key in ("name", "path"):
            _require_nonblank(row.get(key), f"{field}.{key}")
        if "page" in row:
            _require_nonblank(row["page"], f"{field}.page")
    return data["weights"]


def read_assets(paths: list[Path]) -> tuple[list[tuple[dict, dict]], set[disclosure_check.Problem]]:
    entries = {}
    problems = set()
    for path in paths:
        records = report.read_manifest(path)
        # read_manifest が返さない欄を、元の配列の同じ位置から読む。
        assets = common.read_json(path)["assets"]
        for index, (asset, block) in enumerate(records):
            location = f"{path.as_posix()} assets[{index}]"
            raw = assets[index]
            for field in ("logical_path", "kind", "variant", "format", "source_hash"):
                _require_nonblank(raw.get(field), f"{location}.{field}")
            key = asset["logical_path"], asset["kind"], asset["variant"]
            # 入力ファイル全体のハッシュになる形式だけを、マニフェストごとに照合する。
            source = raw["source_hash"]
            output = block.get("output_hash")
            if (block.get("origin") in report.AI_ORIGINS and raw["format"] in SOURCE_HASH_FORMATS
                    and output and source != output):
                problems.add(disclosure_check.Problem(
                    *key, "LINEAGE_BROKEN", "output_hash",
                    f"source_hash={source} と output_hash={output} が一致しません。"
                    "記録した後にファイルが変わっています。加工を記録し直してから cook し直してください。"))
            if key in entries and entries[key][1] != block:
                raise ProvenanceError(f"{path.as_posix()} logical={key[0]} kind={key[1]} variant={key[2]}",
                                      "同じ資産の生成元の記録がマニフェスト間で異なります。")
            entries[key] = ({"logical_path": key[0], "kind": key[1], "variant": key[2]}, block)
    return [entries[key] for key in sorted(entries)], problems


def write_disclosure(directory: Path, inputs: list[Path], data: dict) -> None:
    output = directory / "AiDisclosure.json", directory / "AiDisclosure.md"
    try:
        sources = {path.resolve() for path in inputs}
        for path in output:
            if path.resolve() in sources or path.is_dir():
                raise ProvenanceError(path.as_posix(), "入力と重ならないファイルに書き出せるよう、出力先を確認してください。")
    except RuntimeError as error:
        raise ProvenanceError(directory.as_posix(), "出力先のパスを解決できません。") from error

    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as folder:
        temporary = Path(folder)
        text = json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
        (temporary / output[0].name).write_text(text, encoding="utf-8", newline="\n")
        (temporary / output[1].name).write_text(disclosure_output.markdown(data), encoding="utf-8", newline="\n")
        for path in output:
            (temporary / path.name).replace(path)


def main() -> int:
    parser = DisclosureParser(allow_abbrev=False)
    parser.add_argument("manifests", type=Path, nargs="+")
    parser.add_argument("--allowlist", type=Path, default=TABLES / "license_allowlist.json")
    parser.add_argument("--out-dir", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_intermixed_args()
    if not args.out_dir and not args.check:
        parser.error("出力先か検査の指定が必要です。")

    try:
        allowed = disclosure_check.load_allowlist(args.allowlist)
        rules = common.load_known_models()
        weights = read_weights(TABLES / "rendering_weights.json")
        schema = schema_validator.load_schema(TABLES / "AiDisclosure.schema.json")
        entries, problems = read_assets(args.manifests)
        for asset, block in entries:
            problems.update(disclosure_check.check_asset(asset, block, allowed, rules))
        entries, rendering = disclosure_output.split_weights(entries, weights)
        data = disclosure_output.build_disclosure(entries, rendering)
        errors = schema_validator.validate(data, schema)

        for model in data["models"]:
            if not model["page"]:
                print(f"警告　モデル「{model['name']}」の公式ページが記録されていません。", file=sys.stderr)
        for p in sorted(problems):
            print(f"AI_DISCLOSURE_{p.code} logical={p.logical_path} kind={p.kind} variant={p.variant} "
                  f"field={p.field} {p.reason}", file=sys.stderr)
        for error in errors:
            print(f"AI_DISCLOSURE_SCHEMA_MISMATCH {error}", file=sys.stderr)
        if problems and not args.check and not errors:
            print("--check を付けると、これらの問題がある場合は書き出しを中止します。", file=sys.stderr)
        print(f"問題は {len(problems) + len(errors)} 件です。", file=sys.stderr)
        if errors or (args.check and problems):
            return 1
        if args.out_dir:
            write_disclosure(args.out_dir, [*args.manifests, args.allowlist], data)
    except ProvenanceError as error:
        print(error, file=sys.stderr)
        return 1
    except OSError as error:
        path = Path(error.filename).as_posix() if error.filename else ""
        print(f"{path} ファイルの入出力に失敗しました。", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
