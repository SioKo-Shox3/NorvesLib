"""生成 AI の使用申告を、申告書で使う範囲の JSON Schema draft-07 に照らして検査する。"""

import json
from pathlib import Path
import re

import provenance_common
from provenance_common import ProvenanceError


_KEYWORDS = {
    "$schema", "title", "description", "definitions", "$ref", "type", "const", "enum",
    "required", "properties", "additionalProperties", "items", "minItems", "uniqueItems",
    "minLength", "minimum",
}
_TYPES = {
    "object": (dict, "オブジェクト"),
    "array": (list, "配列"),
    "string": (str, "文字列"),
    "integer": (int, "整数"),
    "boolean": (bool, "真偽値"),
    "null": (type(None), "null"),
}


def _types(value: object) -> list:
    return value if isinstance(value, list) else [value]


def _resolve(rule: dict, definitions: dict, path: str) -> dict:
    if "$ref" not in rule:
        return rule
    seen = set()
    while "$ref" in rule:
        ref = rule["$ref"]
        if len(rule) != 1:
            raise ProvenanceError(path, "$ref とほかのキーは併記できません。")
        if not isinstance(ref, str) or not re.fullmatch(r"#/definitions/[^/~%#]+", ref):
            raise ProvenanceError(path, "$ref は #/definitions/名前 の形で指定してください。")
        if ref in seen:
            raise ProvenanceError(path, f"参照が循環しています（{ref}）。")
        seen.add(ref)
        rule = definitions.get(ref.rsplit("/", 1)[1])
        if not isinstance(rule, dict):
            raise ProvenanceError(path, f"参照先の定義が見つかりません（{ref}）。")
    return rule


def _check_schema(rule: dict, definitions: dict, path: str) -> None:
    if not isinstance(rule, dict):
        raise ProvenanceError(path, "スキーマはオブジェクトで指定してください。")
    for key, value in rule.items():
        field = f"{path}.{key}"
        if key not in _KEYWORDS:
            raise ProvenanceError(field, "対応していないキーワードです。")
        if key in ("properties", "definitions"):
            if not isinstance(value, dict):
                raise ProvenanceError(field, "名前と定義をオブジェクトで指定してください。")
            for name, child in value.items():
                _check_schema(child, definitions, f"{field}.{name}")
        elif key == "items":
            _check_schema(value, definitions, field)
        elif key == "$ref":
            _resolve(rule, definitions, field)
        elif key == "type":
            types = _types(value)
            if not types or any(not isinstance(name, str) or name not in _TYPES for name in types):
                raise ProvenanceError(field, "対応していない型です。")
        elif key == "additionalProperties" and value is not False:
            raise ProvenanceError(field, "false だけを指定できます。")
        elif key == "required":
            if not isinstance(value, list) or not all(isinstance(k, str) for k in value):
                raise ProvenanceError(field, "必須のキーを文字列の配列で指定してください。")
        elif key == "enum" and (not isinstance(value, list) or not value):
            raise ProvenanceError(field, "候補を 1 件以上含む配列を指定してください。")
        elif key in ("minItems", "minLength") and (type(value) is not int or value < 0):
            raise ProvenanceError(field, "0 以上の整数を指定してください。")
        elif key == "minimum" and type(value) not in (int, float):
            raise ProvenanceError(field, "数値を指定してください。")
        elif key == "uniqueItems" and not isinstance(value, bool):
            raise ProvenanceError(field, "真偽値を指定してください。")
        elif key == "$schema" and value != "http://json-schema.org/draft-07/schema#":
            raise ProvenanceError(field, "JSON Schema draft-07 を指定してください。")
        elif key in ("title", "description") and not isinstance(value, str):
            raise ProvenanceError(field, "文字列を指定してください。")


def load_schema(path: str | Path) -> dict:
    """申告のスキーマを読み込み、検査できない指定があれば位置と理由を知らせる。"""
    schema = provenance_common.read_json(path)
    definitions = schema.get("definitions", {}) if isinstance(schema, dict) else {}
    if not isinstance(definitions, dict):
        raise ProvenanceError(f"{path}.definitions", "定義はオブジェクトで指定してください。")
    _check_schema(schema, definitions, Path(path).as_posix())
    return schema


def _matches_type(value: object, name: str) -> bool:
    # draft-07 では小数部が 0 の数も整数に含める。真偽値は整数と区別する。
    if name == "integer" and isinstance(value, float):
        return value.is_integer()
    return type(value) is _TYPES[name][0]


def _json_key(value: object):
    """配列やオブジェクトの中でも真偽値と数値を区別して比較する。"""
    if isinstance(value, bool):
        return (bool, value)
    if isinstance(value, list):
        return tuple(_json_key(item) for item in value)
    if isinstance(value, dict):
        return frozenset((key, _json_key(item)) for key, item in value.items())
    return value


def validate(value: object, schema: dict) -> list[str]:
    """申告がスキーマに合わない箇所を、位置と理由の一覧で返す。"""
    errors = []
    definitions = schema.get("definitions", {})

    def visit(item: object, rule: dict, path: str) -> None:
        rule = _resolve(rule, definitions, path)
        if "type" in rule:
            types = _types(rule["type"])
            if not any(_matches_type(item, name) for name in types):
                expected = "または".join(_TYPES[name][1] for name in types)
                errors.append(f"{path}: {expected}を指定してください。")
        if "const" in rule and _json_key(item) != _json_key(rule["const"]):
            expected = json.dumps(rule["const"], ensure_ascii=False)
            errors.append(f"{path}: {expected} を指定してください。")
        if "enum" in rule and _json_key(item) not in map(_json_key, rule["enum"]):
            choices = json.dumps(rule["enum"], ensure_ascii=False)
            errors.append(f"{path}: {choices} のいずれかを指定してください。")

        if isinstance(item, dict):
            prefix = "" if path == "$" else path + "."
            fields = rule.get("properties", {})
            for key in rule.get("required", []):
                if key not in item:
                    errors.append(f"{prefix}{key}: 必須の欄がありません。")
            if rule.get("additionalProperties") is False:
                for key in sorted(item.keys() - fields.keys()):
                    errors.append(f"{prefix}{key}: 定義されていないキーです。")
            for key, child in fields.items():
                if key in item:
                    visit(item[key], child, prefix + key)
        elif isinstance(item, list):
            if len(item) < rule.get("minItems", 0):
                errors.append(f"{path}: 要素を {rule['minItems']} 件以上指定してください。")
            seen = set()
            for index, child in enumerate(item):
                position = f"{path}[{index}]"
                if rule.get("uniqueItems"):
                    key = _json_key(child)
                    if key in seen:
                        errors.append(f"{position}: 配列の要素が重複しています。")
                    seen.add(key)
                if "items" in rule:
                    visit(child, rule["items"], position)
        elif isinstance(item, str) and len(item) < rule.get("minLength", 0):
            errors.append(f"{path}: {rule['minLength']} 文字以上で指定してください。")
        elif type(item) in (int, float) and "minimum" in rule and item < rule["minimum"]:
            errors.append(f"{path}: {rule['minimum']} 以上の値を指定してください。")

    visit(value, schema, "$")
    return errors
