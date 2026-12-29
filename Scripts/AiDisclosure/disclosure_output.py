"""生成 AI の使用申告を集計し、同じ内容を日本語と英語の表にする。"""

from collections import Counter, defaultdict
from fnmatch import fnmatchcase
from pathlib import PureWindowsPath

import provenance_report as report


CATEGORIES = ("image", "3d", "motion", "audio", "other")


def split_weights(entries: list[tuple[dict, dict]], weights: list[dict]) -> tuple[list, list]:
    """描画用の重みを集計から除く。AI 由来と明記された資産はパスが一致しても集計に含める。"""
    rendering = [{"name": w["name"], "page": w.get("page"), "review": "required", "assets": []}
                 for w in weights]
    remaining = []
    for asset, block in entries:
        if block.get("origin") in report.AI_ORIGINS:
            remaining.append((asset, block))
            continue
        logical = asset["logical_path"].casefold()
        for rule, row in zip(weights, rendering):
            if fnmatchcase(logical, rule["path"].casefold()):
                row["assets"].append({**asset, "license": block.get("license", {}).get("id")})
                break
        else:
            remaining.append((asset, block))
    return remaining, rendering


def model_name(name: str) -> str:
    """Windows と Unix の絶対パスから利用者名を含むフォルダの部分を除く。"""
    path = PureWindowsPath(name)
    return path.name if path.root else name


def _optional_text(value: str | None) -> str | None:
    return value if value and value.strip() else None


def build_disclosure(entries: list[tuple[dict, dict]], rendering: list[dict]) -> dict:
    assets = []
    unrecorded = []
    counts = dict.fromkeys(CATEGORIES, 0)
    model_categories = defaultdict(set)
    model_counts = Counter()
    for asset, block in entries:
        if not block:
            unrecorded.append(asset)
            continue
        if block["origin"] not in report.AI_ORIGINS:
            continue

        categories = set()
        models = {}
        for tool in block.get("tools", []):
            category = report.CATEGORIES[tool["role"]]
            if category == "art":
                category = "image"
            categories.add(category)
            name = model_name(tool["name"])
            key = name, _optional_text(tool.get("version")), tool.get("license"), _optional_text(tool.get("page"))
            model_categories[key].add(category)
            # 同じモデルが骨格と重み付けの両方を担当しても、資産数は 1 件だけ増やす。
            models[key] = name
        model_counts.update(models.keys())
        for category in categories:
            counts[category] += 1
        license_info = block["license"]
        assets.append({
            **asset, "origin": block["origin"],
            "categories": [c for c in CATEGORIES if c in categories],
            "license": {key: _optional_text(license_info.get(key)) for key in ("id", "commercial", "attribution")},
            "models": list(dict.fromkeys(models.values())),
        })

    def order(key):
        name, version, license_id, page = key
        return name.casefold(), version or "", license_id or "", page or "", name

    rows = []
    for key in sorted(model_categories, key=order):
        name, version, license_id, page = key
        rows.append({"name": name, "version": version, "license": license_id, "page": page,
                     "categories": [c for c in CATEGORIES if c in model_categories[key]],
                     "assets": model_counts[key]})
    return {
        "schema": 1,
        "generation": {"pre_generated": bool(assets), "runtime": False},
        "summary": {"ai_assets": len(assets), "by_category": counts, "unrecorded_assets": len(unrecorded)},
        "models": rows,
        "assets": assets,
        "unrecorded_assets": unrecorded,
        "rendering_weights": rendering,
    }


def _section(data: dict, english: bool) -> str:
    def text(ja, en):
        return en if english else ja

    labels = dict(zip(CATEGORIES, text(["画像", "3D", "モーション", "音", "その他"],
                                       ["Images", "3D", "Motion", "Audio", "Other"])))
    origins = {"ai_generated": text("生成 AI", "Generative AI"),
               "mixed": text("生成 AI とほかの素材", "Generative AI and other sources")}
    summary = data["summary"]
    count = summary["ai_assets"]
    missing = summary["unrecorded_assets"]
    lines = [text("## 生成 AI の使用について", "## Use of generative AI"), ""]
    if missing:
        warning = text(f"生成元の記録がない資産が {missing} 件あります。確認が済むまで、この文書を申告に使わないでください。",
                       f"Origin information is missing for {missing} {'asset' if missing == 1 else 'assets'}. "
                       "Do not use this document for disclosure until the review is complete.")
        lines.extend([f"**{warning}**", ""])
    if count:
        intro = text("この作品には、生成 AI で事前に作成した素材が含まれます。実行時の生成はありません。",
                     "This work includes content created in advance using generative AI.")
    elif missing:
        intro = text("生成 AI で作成したと記録されている素材はありません。実行時の生成はありません。",
                     "No content is recorded as having been created with generative AI.")
    else:
        intro = text("この作品には、生成 AI で作成した素材は含まれません。実行時の生成もありません。",
                     "This work contains no content created with generative AI.")
    lines.append(intro + text("", " No content is generated by AI at runtime."))

    def value(item):
        return report.cell(item if item not in (None, "", []) else text("記載なし", "Not recorded"))

    def table(title, headers, rows, description=""):
        lines.extend(["", f"### {title}", ""])
        if description:
            lines.extend([description, ""])
        if not rows:
            lines.append(text("該当なし", "None"))
            return
        lines.append("| " + " | ".join(headers) + " |")
        lines.append("|" + "---|" * len(headers))
        for row in rows:
            lines.append("| " + " | ".join(value(item) for item in row) + " |")

    table(text("素材の種別", "Content categories"), text(["種別", "件数"], ["Category", "Assets"]),
          [[labels[c], n] for c, n in summary["by_category"].items() if n or c not in ("audio", "other")],
          text(f"生成 AI を使った資産は {count} 件です。1 つの資産を複数の種別に数えることがあります。",
               f"Generative AI was used to create {count} {'asset' if count == 1 else 'assets'}. "
               "An asset may count toward more than one category."))

    def categories(row):
        return [labels[c] for c in row["categories"]]

    table(text("使用したモデル", "Models used"),
          text(["モデル", "版", "ライセンス", "公式ページ", "種別", "資産数"],
               ["Model", "Version", "License", "Official page", "Categories", "Assets"]),
          [[m["name"], m["version"], m["license"], m["page"], categories(m), m["assets"]]
           for m in data["models"]])

    def identity(asset):
        return [asset["logical_path"], asset["kind"], asset["variant"]]

    headers = text(["論理パス", "種類", "バリアント"], ["Logical path", "Kind", "Variant"])
    table(text("生成 AI を使った資産", "Assets created with generative AI"),
          headers + text(["生成元", "種別", "ライセンス", "権利者などの表示", "モデル"],
                         ["Origin", "Categories", "License", "Attribution", "Models"]),
          [[*identity(a), origins[a["origin"]], categories(a), a["license"]["id"],
            a["license"]["attribution"], a["models"]] for a in data["assets"]])
    if missing:
        table(text("生成元の記録がない資産", "Assets with no recorded origin"), headers,
              [identity(a) for a in data["unrecorded_assets"]])

    if data["rendering_weights"]:
        rows = []
        for weight in data["rendering_weights"]:
            for asset in weight["assets"] or [None]:
                if asset:
                    label = f"{asset['logical_path']} ({asset['kind']} / {asset['variant']})"
                else:
                    label = text("マニフェストに記載なし（別に同梱していないか確認してください）",
                                 "Not listed in the manifest (check whether it is bundled separately)")
                rows.append([weight["name"], weight["page"], label, asset and asset["license"],
                             text("要確認", "Needs review")])
        table(text("描画用の学習済みの重み（要確認）", "Trained weights for rendering (needs review)"),
              text(["名前", "公式ページ", "資産", "ライセンス", "確認"],
                   ["Name", "Official page", "Asset", "License", "Status"]), rows,
              text("描画の計算に使う学習済みのデータです。素材を生成する AI ではないため、上の件数に含めていません。"
                   "申告での扱いは作者が確認してください。",
                   "These trained weights are used for rendering. They do not generate content and are excluded "
                   "from the counts above. The creator should review how to disclose them."))
    return "\n".join(lines)


def markdown(data: dict) -> str:
    return _section(data, english=False) + "\n\n" + _section(data, english=True) + "\n"
