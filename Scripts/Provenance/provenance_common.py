"""資産の生成元の記録を読み書きし、欄の検査とモデルの照合を行う。"""

from dataclasses import dataclass
import json
import math
import ntpath
import os
from pathlib import Path, PurePath, PureWindowsPath
import re
import stat
import struct
import sys
import tempfile
from urllib.parse import unquote


FLAG_NONCOMMERCIAL = "noncommercial"
FLAG_UNKNOWN_LICENSE = "unknown-license"
FLAG_TERRITORY = "territory"
FLAG_ATTRIBUTION_REQUIRED = "attribution-required"
FLAG_TRAINING_UNVERIFIED = "training-unverified"
FLAG_TRAINING_TERMS_APPLY = "training-terms-apply"
FLAG_MISSING_PROVENANCE = "missing-provenance"
FLAGS = frozenset({
    FLAG_NONCOMMERCIAL, FLAG_UNKNOWN_LICENSE, FLAG_TERRITORY,
    FLAG_ATTRIBUTION_REQUIRED, FLAG_TRAINING_UNVERIFIED,
    FLAG_TRAINING_TERMS_APPLY, FLAG_MISSING_PROVENANCE,
})

MAX_STRING_LENGTH = 1024
MAX_ARRAY_SIZE = 64
_FNV_OFFSET = 0xcbf29ce484222325
_FNV_PRIME = 0x100000001b3


def configure_utf8() -> None:
    """端末とリダイレクト先のどちらにも UTF-8 で出力する。"""
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")


configure_utf8()


class ProvenanceError(ValueError):
    """記録を処理できなかった欄の位置と理由を示す。"""

    def __init__(self, path: str, reason: str):
        self.path = path
        self.reason = reason
        super().__init__(f"{path}: {reason}")


def _unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ProvenanceError(repr(key), "キーが重複しています。")
        result[key] = value
    return result


def _finite_number(text: str) -> float:
    value = float(text)
    if not math.isfinite(value):
        raise ProvenanceError(text, "有限の数値を指定してください。")
    return value


def read_json(path: str | Path, *, generation_record: bool = False) -> object:
    """生成記録に限り、不正なバイトを置き換え、重複キーと有限でない数値を許す。"""
    source = Path(path)
    errors = "replace" if generation_record else "strict"
    checks = {} if generation_record else {
        "object_pairs_hook": _unique_object,
        "parse_constant": _finite_number,
        "parse_float": _finite_number,
    }
    try:
        with source.open(encoding="utf-8-sig", errors=errors) as stream:
            return json.load(stream, **checks)
    except OSError as error:
        raise ProvenanceError(source.as_posix(), "ファイルを読み込めません。") from error
    except UnicodeDecodeError as error:
        raise ProvenanceError(source.as_posix(), "UTF-8 として読み取れません。") from error
    except json.JSONDecodeError as error:
        raise ProvenanceError(source.as_posix(),
                              f"{error.lineno} 行 {error.colno} 列で JSON の形式が不正です。") from error
    except ProvenanceError as error:
        raise ProvenanceError(f"{source.as_posix()} {error.path}", error.reason) from error
    except (ValueError, RecursionError) as error:
        raise ProvenanceError(source.as_posix(), "JSON の値を読み取れません。") from error


def validate_output_path(path: Path) -> Path:
    """道具のフォルダへの保存を断り、入力との照合用に解決済みのパスを返す。"""
    try:
        tool_dir = Path(__file__).resolve().parent
        # 書き込み時に置き換えるリンク自体と、そのリンク先の両方を調べる。
        entry = path.parent.resolve() / path.name
        try:
            resolved = path.resolve(strict=True)
        except FileNotFoundError:
            resolved = path.resolve()
    except (RuntimeError, OSError) as error:
        raise ProvenanceError(path.as_posix(), "保存先のパスを解決できません。") from error
    if entry.is_relative_to(tool_dir) or resolved.is_relative_to(tool_dir):
        raise ProvenanceError(path.as_posix(), "道具のフォルダには保存できません。別の保存先を指定してください。")
    return resolved


def write_json(path: str | Path, obj: object) -> None:
    """出力先のフォルダ内で UTF-8、BOM なし、LF で書き、閉じてから置き換える。"""
    target = Path(path)
    try:
        target.parent.mkdir(parents=True, exist_ok=True)
        # 非公開の作業フォルダ内で通常の権限（umask 適用後）で作成する。
        with tempfile.TemporaryDirectory(dir=target.parent) as directory:
            temporary = Path(directory) / "data.json"
            with temporary.open("x", encoding="utf-8", newline="\n") as stream:
                json.dump(obj, stream, ensure_ascii=False, allow_nan=False, indent=2)
                stream.write("\n")
            if os.name == "posix":
                try:
                    mode = target.stat().st_mode
                except FileNotFoundError:
                    pass
                else:
                    temporary.chmod(stat.S_IMODE(mode))
            temporary.replace(target)
    except OSError as error:
        raise ProvenanceError(target.as_posix(), "ファイルを書き込めません。") from error
    except (TypeError, ValueError, RecursionError) as error:
        raise ProvenanceError(target.as_posix(), "値を JSON に変換できません。") from error


def _fnv_update(value: int, data: bytes) -> int:
    prime = _FNV_PRIME
    # XOR と乗算では上位ビットが下位に影響しないので、64 ビットへの切り詰めをまとめる。
    end = len(data) - len(data) % 4
    for a, b, c, d in struct.iter_unpack("4B", memoryview(data)[:end]):
        value = (value ^ a) * prime
        value = (value ^ b) * prime
        value = (value ^ c) * prime
        value = ((value ^ d) * prime) & 0xffffffffffffffff
    for byte in data[end:]:
        value = ((value ^ byte) * prime) & 0xffffffffffffffff
    return value


def fnv1a64_bytes(data: bytes) -> str:
    return f"{_fnv_update(_FNV_OFFSET, data):016x}"


def fnv1a64_file(path: str | Path) -> str:
    """ファイルを 1 MiB ずつ読み、全体の FNV-1a64 を返す。"""
    value = _FNV_OFFSET
    try:
        with open(path, "rb") as stream:
            while chunk := stream.read(1024 * 1024):
                value = _fnv_update(value, chunk)
    except OSError as error:
        raise ProvenanceError(Path(path).as_posix(), "ファイルを読み込めません。") from error
    return f"{value:016x}"


def _absolute_path(path: str | PurePath) -> PurePath:
    # Linux で Windows の記録を開いたときもドライブ名と共有名を保つ。
    if os.name != "nt" and PureWindowsPath(path).is_absolute():
        return PureWindowsPath(ntpath.normpath(path))
    return Path(os.path.abspath(path))


def record_path(path: str | PurePath, base_dir: str | PurePath) -> str:
    """基準フォルダ内は相対パス、外は別ドライブも含めて絶対パスで記録する。"""
    absolute = _absolute_path(path)
    base = _absolute_path(base_dir)
    if absolute.is_relative_to(base):
        return absolute.relative_to(base).as_posix()
    return absolute.as_posix()


def resolve_path(path: str | PurePath, base_dir: str | PurePath) -> PurePath:
    """記録した相対パスの起点を基準フォルダに戻す。"""
    if PureWindowsPath(path).is_absolute() or Path(path).is_absolute():
        return _absolute_path(path)
    return _absolute_path(_absolute_path(base_dir) / path)


def is_block_string(value: object) -> bool:
    """必須文字列として記録できるかを調べる。空白だけの文字列も許す。"""
    return (isinstance(value, str) and 0 < len(value) <= MAX_STRING_LENGTH
            and value.isascii() and value.isprintable())


# 辞書の順が出力順。タプルは必須の列挙値、リストは省略できる配列の要素を表す。
_TRAINING_FIELDS = {"name": "text", "status": ("clear", "terms-apply", "unverified"), "ref": "optional"}
_BLOCK_FIELDS = {
    "schema": "schema",
    "origin": ("ai_generated", "human_made", "third_party", "mixed"),
    "created": "optional",
    "tools": [{
        "role": ("image", "shape", "texture", "rig", "weights", "motion", "audio", "other"),
        "name": "text", "version": "optional", "file": "optional",
        "license": "optional", "page": "optional",
    }],
    "records": [{"path": "text", "hash": "hash"}],
    "inputs": [{"kind": "text", "path": "text", "hash": "hash"}],
    "postprocess": [{
        "tool": "text", "script": "optional", "args": "optional",
        "input_hash": "optional_hash", "output_hash": "optional_hash",
    }],
    "output_hash": "optional_hash",
    "license": {
        "id": "text", "commercial": ("yes", "no", "unknown"),
        "attribution": "optional", "notes_ref": "optional",
    },
    "training_data": [_TRAINING_FIELDS],
}


def _validate_array(value: object, fields: dict, path: str) -> list[dict]:
    if not isinstance(value, list):
        raise ProvenanceError(path, "配列を指定してください。")
    if len(value) > MAX_ARRAY_SIZE:
        raise ProvenanceError(path, f"配列の要素は {MAX_ARRAY_SIZE} 個までです。")
    return [_validate_object(item, fields, f"{path}[{i}]") for i, item in enumerate(value)]


def _validate_string(value: object, rule: str | tuple, path: str) -> str:
    if not isinstance(value, str):
        raise ProvenanceError(path, "文字列を指定してください。")
    if rule == "optional" and not value:
        return value
    if rule in ("hash", "optional_hash") and not re.fullmatch("[0-9a-f]{16}", value):
        raise ProvenanceError(path, "ハッシュは 0〜9 と a〜f を使って 16 桁で指定してください。")
    if not value:
        raise ProvenanceError(path, "必須の文字列は空にできません。")
    if len(value) > MAX_STRING_LENGTH:
        raise ProvenanceError(path, f"文字列は {MAX_STRING_LENGTH} 文字までです。")
    if not is_block_string(value):
        raise ProvenanceError(path, "印字できる ASCII 文字だけを使ってください。")
    if isinstance(rule, tuple) and value not in rule:
        raise ProvenanceError(path, "定義されていない値です。")
    return value


def _validate_object(obj: object, fields: dict, path: str) -> dict:
    if not isinstance(obj, dict):
        raise ProvenanceError(path, "オブジェクトを指定してください。")
    for key in obj:
        if not is_block_string(key):
            raise ProvenanceError(path, f"キーは印字できる ASCII 文字で 1〜{MAX_STRING_LENGTH} 文字にしてください。")
        if key not in fields:
            raise ProvenanceError(f"{path}.{key}", "定義されていないキーです。")

    result = {}
    for key, rule in fields.items():
        field = f"{path}.{key}"
        if key not in obj:
            if isinstance(rule, list) or rule in ("optional", "optional_hash"):
                continue
            raise ProvenanceError(field, "必須の欄がありません。")
        value = obj[key]
        if isinstance(rule, list):
            value = _validate_array(value, rule[0], field)
        elif isinstance(rule, dict):
            value = _validate_object(value, rule, field)
        elif rule == "schema":
            if type(value) is not int or value != 1:
                raise ProvenanceError(field, "整数の 1 を指定してください。")
        else:
            value = _validate_string(value, rule, field)
        if value:
            result[key] = value
    return result


def validate_block(block: object, path: str = "provenance") -> dict:
    """生成元の記録を検査し、空の任意欄を省いてエンジンの出力順に並べる。"""
    return _validate_object(block, _BLOCK_FIELDS, path)


@dataclass(frozen=True)
class ModelRule:
    """モデル名、ファイル名、配布ページ、ライセンス名に応じた注意事項。"""

    fields: tuple[str, ...]
    pattern: re.Pattern[str]
    flags: tuple[str, ...]
    training_data: tuple[dict, ...]
    description: str


def load_known_models(path: str | Path = Path(__file__).with_name("known_models.json")) -> list[ModelRule]:
    """注意事項の表を読み、照合に使う正規表現を準備する。"""
    rows = read_json(path)
    source = Path(path).as_posix()
    if not isinstance(rows, list) or not rows:
        raise ProvenanceError(source, "注意事項を 1 件以上含む配列を指定してください。")
    rules = []
    for i, row in enumerate(rows):
        location = f"{source}[{i}]"
        if not isinstance(row, dict):
            raise ProvenanceError(location, "オブジェクトを指定してください。")
        fields = row.get("fields")
        if not isinstance(fields, list) or not fields or any(
            field not in ("name", "file", "page", "license") for field in fields
        ):
            raise ProvenanceError(f"{location}.fields", "照合する欄を name、file、page、license から選んでください。")
        flags = row.get("flags")
        if not isinstance(flags, list) or any(not isinstance(flag, str) or flag not in FLAGS for flag in flags):
            raise ProvenanceError(f"{location}.flags", "定義済みの旗の符号を配列で指定してください。")
        for key in ("pattern", "description"):
            if not isinstance(row.get(key), str) or not row[key]:
                raise ProvenanceError(f"{location}.{key}", "空でない文字列を指定してください。")
        try:
            pattern = re.compile(row["pattern"], re.IGNORECASE | re.ASCII)
        except re.error as error:
            raise ProvenanceError(f"{location}.pattern", "正規表現が正しくありません。") from error
        training = _validate_array(row.get("training_data", []), _TRAINING_FIELDS, f"{location}.training_data")
        rules.append(ModelRule(tuple(fields), pattern, tuple(flags), tuple(training), row["description"]))
    return rules


def match_known_models(rules: list[ModelRule], *, name: str = "", file: str = "",
                       page: str = "", license: str = "") -> list[ModelRule]:
    """同じ規則は一度だけ返し、複数の規則が当てはまるときはすべて残す。"""
    values = {"name": name, "file": ntpath.basename(file), "page": unquote(page), "license": license}
    return [rule for rule in rules if any(rule.pattern.search(values[key]) for key in rule.fields)]
