# 色と明度の計測（color_math.measure の結果）を、外から渡す規則の JSON で判定する。標準ライブラリだけを使う。
# 規則の値はゲームや作品ごとに違うので、規則の JSON は使う側に置き、Scripts/ColorMetrics.py の --rules で渡す。
# 汎用の見本は同じディレクトリの color_rules.example.json。
#
# 規則の JSON の書式:
#   {
#     "version": 1,
#     "status": "proposal",                     … 必須。proposal（案。範囲外でも warn）か adopted（採用。範囲外は fail）
#     "note": "任意の説明",                      … 知らない鍵は読み飛ばす
#     "lightness": {"band": [0.25, 0.95],        … 任意。OKLab の L の帯 [lo, hi]（0 <= lo < hi <= 1。省けば 0.25〜0.95）
#                   "max_below_ratio": 0.01,     … 帯の下にはみ出す画素の割合の上限（[0, 1]。省けば 0.01）
#                   "max_above_ratio": 0.01},    … 帯の上にはみ出す画素の割合の上限（[0, 1]。省けば 0.01）
#     "hue_chroma_threshold": 0.03,              … 任意（> 0。省けば 0.03）。色相の 12 区間のヒストグラムに数える C の閾値
#     "hue_rules": [                             … 任意。色相の範囲ごとの規則
#       {"name": "accent-blue",                  … 必須。重複は不可
#        "hue_range": [200, 260],                … 必須。度（0〜360）。from != to。from > to は一周を跨ぐ
#        "chroma_threshold": 0.03,               … 面積の上限: C がこれを超える範囲内の画素の割合が
#        "max_area_ratio": 0.02,                 …   max_area_ratio（[0, 1]）を超えたら違反。2 つは組で書く
#        "max_chroma": 0.12,                     … C の上限: 範囲内で C が max_chroma（> 0）を超える画素の割合が
#        "max_chroma_exceed_ratio": 0.0001}      …   max_chroma_exceed_ratio（[0, 1]。省けば 0.0001）を超えたら違反
#     ]
#   }
# 色相の規則には、面積の上限と C の上限の少なくとも一方が要る。数値は int でも float でもよい（bool は受けない）。
import json
import math

DEFAULT_BAND = (0.25, 0.95)
DEFAULT_HUE_CHROMA_THRESHOLD = 0.03
DEFAULT_MAX_OUTSIDE_RATIO = 0.01
DEFAULT_MAX_CHROMA_EXCEED_RATIO = 0.0001

STATUSES = ("proposal", "adopted")
_RESULT_ORDER = {"pass": 0, "warn": 1, "fail": 2}
_MATCH_TOLERANCE = 1e-6


class RulesError(ValueError):
    """規則の JSON の不備。文言にファイルのパスと鍵の位置を入れる。"""


def _fail(path, where, message):
    raise RulesError("規則 %s の %s: %s" % (path, where, message))


def _number(path, where, value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        _fail(path, where, "数値でない（%r）" % (value,))
    value = float(value)
    if not math.isfinite(value):
        _fail(path, where, "有限の数値でない（%r）" % (value,))
    return value


def _ratio(path, where, value):
    value = _number(path, where, value)
    if not 0.0 <= value <= 1.0:
        _fail(path, where, "割合は 0〜1 でなければならない（%g）" % value)
    return value


def _positive(path, where, value):
    value = _number(path, where, value)
    if value <= 0.0:
        _fail(path, where, "正の数でなければならない（%g）" % value)
    return value


def _load_lightness(path, data):
    if "lightness" not in data or data["lightness"] is None:
        return None
    lightness = data["lightness"]
    if not isinstance(lightness, dict):
        _fail(path, "lightness", "オブジェクトでない")
    band = list(DEFAULT_BAND)
    if "band" in lightness:
        raw = lightness["band"]
        if not isinstance(raw, list) or len(raw) != 2:
            _fail(path, "lightness.band", "[lo, hi] の 2 要素の列でない")
        band = [_number(path, "lightness.band[%d]" % i, raw[i]) for i in range(2)]
        if not 0.0 <= band[0] < band[1] <= 1.0:
            _fail(path, "lightness.band", "0 <= lo < hi <= 1 でない（[%g, %g]）" % (band[0], band[1]))
    result = {"band": band}
    for key in ("max_below_ratio", "max_above_ratio"):
        if key in lightness:
            result[key] = _ratio(path, "lightness." + key, lightness[key])
        else:
            result[key] = DEFAULT_MAX_OUTSIDE_RATIO
    return result


def _load_hue_rule(path, index, rule, names):
    where = "hue_rules[%d]" % index
    if not isinstance(rule, dict):
        _fail(path, where, "オブジェクトでない")
    name = rule.get("name")
    if not isinstance(name, str) or not name:
        _fail(path, where + ".name", "空でない文字列でない")
    if name in names:
        _fail(path, where + ".name", "名前 %s が重複している" % name)
    names.add(name)

    raw = rule.get("hue_range")
    if not isinstance(raw, list) or len(raw) != 2:
        _fail(path, where + ".hue_range", "[from, to] の 2 要素の列でない")
    hue_range = [_number(path, "%s.hue_range[%d]" % (where, i), raw[i]) for i in range(2)]
    for i, value in enumerate(hue_range):
        if not 0.0 <= value <= 360.0:
            _fail(path, "%s.hue_range[%d]" % (where, i), "色相は 0〜360 でなければならない（%g）" % value)
    if hue_range[0] == hue_range[1]:
        _fail(path, where + ".hue_range", "始めと終わりが同じ（%g）" % hue_range[0])

    has_threshold = "chroma_threshold" in rule and rule["chroma_threshold"] is not None
    has_area = "max_area_ratio" in rule and rule["max_area_ratio"] is not None
    if has_threshold != has_area:
        _fail(path, where, "chroma_threshold と max_area_ratio は組で書く（片方だけは不可）")
    chroma_threshold = _positive(path, where + ".chroma_threshold", rule["chroma_threshold"]) if has_threshold else None
    max_area_ratio = _ratio(path, where + ".max_area_ratio", rule["max_area_ratio"]) if has_area else None

    has_max_chroma = "max_chroma" in rule and rule["max_chroma"] is not None
    has_exceed = "max_chroma_exceed_ratio" in rule and rule["max_chroma_exceed_ratio"] is not None
    if has_exceed and not has_max_chroma:
        _fail(path, where, "max_chroma_exceed_ratio は max_chroma と一緒に書く")
    max_chroma = _positive(path, where + ".max_chroma", rule["max_chroma"]) if has_max_chroma else None
    if has_exceed:
        max_chroma_exceed_ratio = _ratio(path, where + ".max_chroma_exceed_ratio", rule["max_chroma_exceed_ratio"])
    else:
        max_chroma_exceed_ratio = DEFAULT_MAX_CHROMA_EXCEED_RATIO

    if not has_area and not has_max_chroma:
        _fail(path, where, "面積の上限（chroma_threshold と max_area_ratio）と C の上限（max_chroma）のどちらも無い")
    return {
        "name": name,
        "hue_range": hue_range,
        "chroma_threshold": chroma_threshold,
        "max_area_ratio": max_area_ratio,
        "max_chroma": max_chroma,
        "max_chroma_exceed_ratio": max_chroma_exceed_ratio,
    }


def load_rules(path):
    """規則の JSON を読み、検査し、省いた値を既定で埋めた dict を返す。不備は RulesError。

    戻り値: {"path", "version", "status", "lightness": {"band", "max_below_ratio", "max_above_ratio"} か None,
             "hue_chroma_threshold", "hue_rules": [{"name", "hue_range", "chroma_threshold", "max_area_ratio",
             "max_chroma", "max_chroma_exceed_ratio"}]}
    """
    path = str(path)
    try:
        with open(path, encoding="utf-8-sig") as stream:
            text = stream.read()
    except FileNotFoundError:
        raise RulesError("規則のファイルが無い: %s" % path) from None
    except (OSError, UnicodeDecodeError) as error:
        raise RulesError("規則のファイルを読めない: %s: %s" % (path, error)) from None
    try:
        data = json.loads(text)
    except json.JSONDecodeError as error:
        raise RulesError("規則の JSON が壊れている: %s: %s" % (path, error)) from None
    if not isinstance(data, dict):
        raise RulesError("規則 %s の最上位がオブジェクトでない" % path)

    status = data.get("status")
    if status not in STATUSES:
        _fail(path, "status", "proposal か adopted でなければならない（%r）" % (status,))

    hue_chroma_threshold = DEFAULT_HUE_CHROMA_THRESHOLD
    if "hue_chroma_threshold" in data and data["hue_chroma_threshold"] is not None:
        hue_chroma_threshold = _positive(path, "hue_chroma_threshold", data["hue_chroma_threshold"])

    raw_rules = data.get("hue_rules")
    if raw_rules is None:
        raw_rules = []
    if not isinstance(raw_rules, list):
        _fail(path, "hue_rules", "列でない")
    names = set()
    hue_rules = [_load_hue_rule(path, index, rule, names) for index, rule in enumerate(raw_rules)]

    return {
        "path": path,
        "version": data.get("version"),
        "status": status,
        "lightness": _load_lightness(path, data),
        "hue_chroma_threshold": hue_chroma_threshold,
        "hue_rules": hue_rules,
    }


def measurement_params(rules):
    """color_math.measure に渡す引数（band・hue_chroma_threshold・hue_rules）を返す。rules は None でもよい。"""
    if rules is None:
        return {"band": DEFAULT_BAND, "hue_chroma_threshold": DEFAULT_HUE_CHROMA_THRESHOLD, "hue_rules": []}
    lightness = rules.get("lightness")
    band = tuple(lightness["band"]) if lightness else DEFAULT_BAND
    hue_rules = [{"name": rule["name"], "hue_range": list(rule["hue_range"]),
                  "chroma_threshold": rule["chroma_threshold"], "max_chroma": rule["max_chroma"]}
                 for rule in rules["hue_rules"]]
    return {"band": band, "hue_chroma_threshold": rules["hue_chroma_threshold"], "hue_rules": hue_rules}


def _same(a, b):
    if a is None or b is None:
        return a is None and b is None
    return abs(float(a) - float(b)) <= _MATCH_TOLERANCE


def evaluate(metrics, rules, skip_reason=None):
    """color_math.measure の結果を規則で判定する。

    戻り値: {"result": "pass"|"warn"|"fail", "status", "judged", "skip_reason", "violations": [...]}
    skip_reason（JPG など）があれば判定せず warn。rules が None なら判定せず pass。
    違反が無ければ pass、あれば proposal は warn、adopted は fail。
    測り方（帯・色相の規則）が規則と食い違うときは呼び出し側の誤りとして ValueError。
    """
    status = rules["status"] if rules is not None else None
    if skip_reason is not None:
        return {"result": "warn", "status": status, "judged": False, "skip_reason": skip_reason, "violations": []}
    if rules is None:
        return {"result": "pass", "status": None, "judged": False, "skip_reason": None, "violations": []}

    violations = []
    lightness = rules.get("lightness")
    if lightness is not None:
        measured_band = metrics["L"]["band"]
        if not (_same(measured_band["lo"], lightness["band"][0]) and _same(measured_band["hi"], lightness["band"][1])):
            raise ValueError("計測の明度の帯 [%g, %g] が規則の帯 [%g, %g] と違う"
                             % (measured_band["lo"], measured_band["hi"], lightness["band"][0], lightness["band"][1]))
        for side in ("below", "above"):
            value = measured_band[side + "_ratio"]
            limit = lightness["max_%s_ratio" % side]
            if value > limit:
                violations.append({"rule": "lightness_" + side, "value": value, "limit": limit})

    measured_rules = {entry["name"]: entry for entry in metrics.get("hue_rules", [])}
    for rule in rules["hue_rules"]:
        name = rule["name"]
        measured = measured_rules.get(name)
        if measured is None:
            raise ValueError("計測に色相の規則 %s の結果が無い" % name)
        if not (_same(measured["hue_range"][0], rule["hue_range"][0]) and _same(measured["hue_range"][1], rule["hue_range"][1])
                and _same(measured.get("chroma_threshold"), rule["chroma_threshold"])
                and _same(measured.get("max_chroma"), rule["max_chroma"])):
            raise ValueError("色相の規則 %s の測り方（範囲・閾値・C の上限）が規則と違う" % name)
        if rule["max_area_ratio"] is not None:
            value = measured["area_ratio"]
            if value > rule["max_area_ratio"]:
                violations.append({"rule": "hue_area", "name": name, "value": value, "limit": rule["max_area_ratio"]})
        if rule["max_chroma"] is not None:
            value = measured["chroma_exceed_ratio"]
            if value > rule["max_chroma_exceed_ratio"]:
                violations.append({"rule": "hue_chroma", "name": name, "value": value,
                                   "limit": rule["max_chroma_exceed_ratio"], "max_chroma": rule["max_chroma"],
                                   "chroma_max": measured["chroma_max"]})

    if not violations:
        result = "pass"
    else:
        result = "warn" if status == "proposal" else "fail"
    return {"result": result, "status": status, "judged": True, "skip_reason": None, "violations": violations}


def overall_result(results):
    """evaluate の戻り値の列のうち最も悪い結果（fail > warn > pass。空なら pass）。"""
    worst = "pass"
    for entry in results:
        if _RESULT_ORDER[entry["result"]] > _RESULT_ORDER[worst]:
            worst = entry["result"]
    return worst


def exit_code(results, rules, enforce):
    """enforce が真で、規則が adopted で、どれかの結果が fail なら 1。それ以外は 0。"""
    if enforce and rules is not None and rules["status"] == "adopted" and any(entry["result"] == "fail" for entry in results):
        return 1
    return 0
