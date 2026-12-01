# 撮影した PNG（CaptureStartupScene.ps1 / CaptureScene.ps1 の出力）・生成画像・コンセプト絵の明度の帯と彩度の分布を
# OKLab で数え、外から渡す規則の JSON で判定する。計算は ColorMetrics/color_math.py、規則は ColorMetrics/color_rules.py。
#
# 使い方: python Scripts/ColorMetrics.py [画像 ...] [--metrics-json <metrics.json>]... [--rules <規則.json>] [--enforce]
#         [--reference <画像>] [--roi-mask <PNG> [--roi-mode include|exclude]] [--records-dir <dir>] [--out <path>]
#   画像 …                画像のパス（0 個以上）。--metrics-json と合わせて 1 つ以上要る
#   --metrics-json        CaptureStartupScene.ps1 / CaptureScene.ps1 の metrics.json（繰り返し可）。views[].png を読む
#   --rules               規則の JSON（書式は ColorMetrics/color_rules.py の冒頭。見本は ColorMetrics/color_rules.example.json）。
#                         省けば判定しない（result=pass）
#   --enforce             規則が adopted で範囲外の画像があれば終了コード 1 にする
#   --reference           参照画像。各画像の L・C の分布と参照の分布の 1 次元 Wasserstein 距離を足す
#   --roi-mask            領域のマスク（アルファが無ければグレー、あればアルファが 128 以上の画素が対象）。
#                         --roi-mode include はマスクの中だけ、exclude はマスクの外だけを測る
#   --records-dir         生成画像ごとの記録の JSON（<画像の stem>.json か、画像のファイル名を値に持つ JSON）に
#                         color_metrics の鍵だけを足す（ほかの鍵と順・BOM・改行は保つ）
#                         この道具の出力（tool が ColorMetrics）は記録に数えない
#   --out                 color_metrics.json の書き出し先（ディレクトリならその中）。省けば最初の --metrics-json か最初の画像の横
#                         この道具の出力でないファイルが既にあるか、記録の JSON と同じパスなら書き込まずに終了コード 2 にする
#                         --out で別のパスを指定する
# 出力: 画像ごとに 1 行 COLOR_METRICS image=… L_p50=… C_p99=… result=pass|warn|fail、
#       最後に COLOR_METRICS_JSON <書いたパス>。警告は標準エラーに COLOR_METRICS_WARNING で始まる行。
# 規則の status: proposal の間は範囲外でも warn で終了コード 0。adopted は範囲外で fail になり、--enforce を付けたときだけ終了コード 1。
# 拡張子が .jpg・.jpeg、または実際の形式が JPEG・MPO の画像は、非可逆圧縮で色が変わるので測るだけで warn にする。
# 終了コード: 0 = 判定を通った（または proposal・--enforce なし）、1 = adopted と --enforce で範囲外、
#             2 = 使い方・入力・規則の誤り、書き出し先と記録またはこの道具の出力でないファイルとの衝突、numpy か Pillow が無い
#                 （入れ方: python -m pip install --user numpy pillow）。
import argparse
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "ColorMetrics"))

import color_rules  # noqa: E402  標準ライブラリだけなので先に読む

JPEG_EXTENSIONS = (".jpg", ".jpeg")
OUTPUT_NAME = "color_metrics.json"
TOOL_NAME = "ColorMetrics"


class InputError(Exception):
    """入力の誤り（画像が無い・開けない・マスクの寸法違いなど）。終了コード 2 にする。"""


def warn(message):
    sys.stderr.write("COLOR_METRICS_WARNING %s\n" % message)
    sys.stderr.flush()


def as_list(value):
    # 1 件だと PowerShell の JSON がオブジェクトになりうるので、リストに揃える（CheckCaptureMetrics.py と同じ）
    if isinstance(value, dict):
        return [value]
    return [entry for entry in (value or []) if isinstance(entry, dict)]


def import_color_math():
    try:
        import color_math
    except ImportError as error:
        sys.stderr.write("ColorMetrics: numpy か Pillow が無いので計測できない（%s）。\n"
                         "入れ方: python -m pip install --user numpy pillow\n" % error)
        sys.exit(2)
    return color_math


def read_json(path):
    with open(path, encoding="utf-8-sig") as stream:
        return json.load(stream)


def is_tool_output(path):
    try:
        data = read_json(path)
    except (OSError, ValueError):
        return False
    return isinstance(data, dict) and data.get("tool") == TOOL_NAME


def collect_inputs(args):
    # (画像のパス, view の名前か None) の列
    inputs = [(path, None) for path in args.images]
    for metrics_path in args.metrics_json:
        try:
            data = read_json(metrics_path)
        except (OSError, ValueError) as error:
            raise InputError("metrics.json を読めない: %s: %s" % (metrics_path, error))
        if not isinstance(data, dict):
            raise InputError("metrics.json の最上位がオブジェクトでない: %s" % metrics_path)
        base = os.path.dirname(os.path.abspath(metrics_path))
        for view in as_list(data.get("views")):
            name = view.get("view")
            png = view.get("png")
            if not isinstance(png, str) or not png:
                warn("metrics_json=%s view=%s png が無いので飛ばす" % (metrics_path, name))
                continue
            inputs.append((os.path.join(base, png), name if isinstance(name, str) else None))
    return inputs


def default_output_path(args, inputs):
    if args.out:
        if os.path.isdir(args.out):
            return os.path.join(args.out, OUTPUT_NAME)
        return args.out
    if args.metrics_json:
        return os.path.join(os.path.dirname(os.path.abspath(args.metrics_json[0])), OUTPUT_NAME)
    return os.path.join(os.path.dirname(os.path.abspath(inputs[0][0])), OUTPUT_NAME)


def write_text_atomic(path, data):
    # 一時ファイルに書いてから置き換える（途中で止まっても壊れた JSON を残さない）
    directory = os.path.dirname(os.path.abspath(path))
    os.makedirs(directory, exist_ok=True)
    handle, temp_path = tempfile.mkstemp(prefix=".color_metrics.", suffix=".tmp", dir=directory)
    try:
        with os.fdopen(handle, "wb") as stream:
            stream.write(data)
        os.replace(temp_path, path)
    except BaseException:
        if os.path.exists(temp_path):
            os.remove(temp_path)
        raise


def _basename(text):
    return text.replace("\\", "/").rsplit("/", 1)[-1].lower()


def _top_level_strings(record):
    for value in record.values():
        if isinstance(value, str):
            yield value
        elif isinstance(value, list):
            for entry in value:
                if isinstance(entry, str):
                    yield entry


def find_record(records_dir, image_path, cache):
    """画像に対応する記録の JSON を探す。見つからない・2 つ以上なら警告して None。"""
    stem = os.path.splitext(os.path.basename(image_path))[0]
    direct = os.path.join(records_dir, stem + ".json")
    if os.path.isfile(direct) and not is_tool_output(direct):
        return direct
    if "scan" not in cache:
        scanned = []
        for name in sorted(os.listdir(records_dir)):
            candidate = os.path.join(records_dir, name)
            if not name.lower().endswith(".json") or not os.path.isfile(candidate):
                continue
            try:
                data = read_json(candidate)
            except (OSError, ValueError):
                continue
            if isinstance(data, dict) and data.get("tool") != TOOL_NAME:
                scanned.append((candidate, {_basename(text) for text in _top_level_strings(data)}))
        cache["scan"] = scanned
    image_name = _basename(image_path)
    matches = [candidate for candidate, names in cache["scan"] if image_name in names]
    if len(matches) == 1:
        return matches[0]
    if not matches:
        warn("record image=%s 記録の JSON が見つからないので飛ばす（%s）" % (image_path, records_dir))
    else:
        warn("record image=%s 記録の JSON が 2 つ以上あるので飛ばす（%s）" % (image_path, ", ".join(matches)))
    return None


def append_to_record(record_path, item):
    """記録の JSON に color_metrics の鍵だけを足す。ほかの鍵と順・BOM・改行は保つ。"""
    with open(record_path, "rb") as stream:
        raw = stream.read()
    has_bom = raw.startswith(b"\xef\xbb\xbf")
    uses_crlf = b"\r\n" in raw
    try:
        record = json.loads(raw.decode("utf-8-sig"))
    except ValueError as error:
        warn("record path=%s JSON を読めないので飛ばす: %s" % (record_path, error))
        return False
    if not isinstance(record, dict):
        warn("record path=%s 最上位がオブジェクトでないので飛ばす" % record_path)
        return False
    record["color_metrics"] = item
    text = json.dumps(record, ensure_ascii=False, indent=2)
    if raw.rstrip(b" \t").endswith(b"\n"):
        text += "\n"
    if uses_crlf:
        text = text.replace("\n", "\r\n")
    data = text.encode("utf-8")
    if has_bom:
        data = b"\xef\xbb\xbf" + data
    write_text_atomic(record_path, data)
    return True


def main():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="backslashreplace")

    parser = argparse.ArgumentParser(
        description="画像の明度の帯と彩度の分布を OKLab で数え、規則の JSON で判定する。")
    parser.add_argument("images", nargs="*", help="画像のパス")
    parser.add_argument("--metrics-json", action="append", default=[],
                        help="CaptureStartupScene.ps1 / CaptureScene.ps1 の metrics.json（繰り返し可）")
    parser.add_argument("--rules", help="規則の JSON（省けば判定しない）")
    parser.add_argument("--enforce", action="store_true", help="adopted の規則で範囲外なら終了コード 1")
    parser.add_argument("--reference", help="L・C の分布の Wasserstein 距離を測る参照画像")
    parser.add_argument("--roi-mask", help="領域のマスクの PNG（アルファが無ければグレー、あればアルファが 128 以上の画素が対象）")
    parser.add_argument("--roi-mode", choices=("include", "exclude"), default="include",
                        help="include はマスクの中だけ、exclude はマスクの外だけを測る（既定 include）")
    parser.add_argument("--records-dir",
                        help="color_metrics の鍵を足す記録の JSON のディレクトリ。"
                             "この道具の出力（tool が ColorMetrics）は記録に数えない")
    parser.add_argument("--out",
                        help="color_metrics.json の書き出し先（ディレクトリならその中）。"
                             "この道具の出力でないファイルが既にあれば書き込まずに終了コード 2 にする")
    args = parser.parse_args()

    if args.records_dir and not os.path.isdir(args.records_dir):
        parser.error("--records-dir のディレクトリが無い: %s" % args.records_dir)

    try:
        inputs = collect_inputs(args)
    except InputError as error:
        sys.stderr.write("ColorMetrics: %s\n" % error)
        return 2
    if not inputs:
        parser.error("測る画像が無い（画像のパスか、png を持つ view のある --metrics-json を渡す）")

    output_path = default_output_path(args, inputs)
    if os.path.lexists(output_path) and not is_tool_output(output_path):
        sys.stderr.write("ColorMetrics: 書き出し先 %s はこの道具の出力でないので書き込まない。"
                         "--out で別のパスを指定してください。\n" % output_path)
        return 2

    color_math = import_color_math()

    rules = None
    if args.rules:
        try:
            rules = color_rules.load_rules(args.rules)
        except color_rules.RulesError as error:
            sys.stderr.write("ColorMetrics: %s\n" % error)
            return 2
    params = color_rules.measurement_params(rules)

    try:
        items = measure_all(color_math, args, inputs, rules, params)
    except InputError as error:
        sys.stderr.write("ColorMetrics: %s\n" % error)
        return 2

    evaluations = [item["rules"] for item in items]
    records = []
    if args.records_dir:
        cache = {}
        records = [(find_record(args.records_dir, item["image"], cache), item) for item in items]
        normalized_output = os.path.normcase(os.path.realpath(output_path))
        if any(os.path.normcase(os.path.realpath(path)) == normalized_output
               for path, _ in records if path is not None):
            sys.stderr.write("ColorMetrics: 書き出し先 %s が記録の JSON と同じなので書き込まない。"
                             "--out で別のパスを指定してください。\n" % output_path)
            return 2

    document = {
        "tool": TOOL_NAME,
        "version": 1,
        "rules": None if rules is None else {"path": rules["path"], "status": rules["status"]},
        "enforce": bool(args.enforce),
        "result": color_rules.overall_result(evaluations),
        "images": items,
    }
    write_text_atomic(output_path, (json.dumps(document, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
    print("COLOR_METRICS_JSON %s" % output_path, flush=True)

    for record_path, item in records:
        if record_path is not None and append_to_record(record_path, item):
            print("COLOR_METRICS_RECORD %s" % record_path, flush=True)

    return color_rules.exit_code(evaluations, rules, args.enforce)


def measure_all(color_math, args, inputs, rules, params):
    reference = None
    if args.reference:
        try:
            reference_l, reference_c = color_math.lc_arrays(color_math.load_rgb8(args.reference))
        except (OSError, ValueError) as error:
            raise InputError("参照画像を読めない: %s: %s" % (args.reference, error))
        reference = (reference_l, reference_c)

    masks = {}
    items = []
    for image_path, view in inputs:
        try:
            rgb = color_math.load_rgb8(image_path)
            is_jpeg = (os.path.splitext(image_path)[1].lower() in JPEG_EXTENSIONS
                       or color_math.image_format(image_path) in ("JPEG", "MPO"))
        except (OSError, ValueError) as error:
            raise InputError("画像を開けない: %s: %s" % (image_path, error))
        if is_jpeg:
            warn("image=%s JPG は非可逆の圧縮で色が変わるので判定に使わない" % image_path)

        mask = None
        if args.roi_mask:
            key = rgb.shape[:2]
            if key not in masks:
                try:
                    masks[key] = color_math.load_mask(args.roi_mask, key[0], key[1])
                except (OSError, ValueError) as error:
                    raise InputError("マスクを使えない（画像 %s）: %s" % (image_path, error))
            mask = masks[key] if args.roi_mode == "include" else ~masks[key]

        try:
            metrics = color_math.measure(rgb, mask, band=params["band"],
                                         hue_chroma_threshold=params["hue_chroma_threshold"],
                                         hue_rules=params["hue_rules"], digits=None)
        except ValueError as error:
            raise InputError("測れない: %s: %s" % (image_path, error))

        reference_entry = None
        if reference is not None:
            image_l, image_c = color_math.lc_arrays(rgb, mask)
            reference_entry = {
                "image": args.reference,
                "L_wasserstein": round(color_math.wasserstein_1d(image_l, reference[0]), 6),
                "C_wasserstein": round(color_math.wasserstein_1d(image_c, reference[1]), 6),
            }

        # ごく小さい超過も判定に使い、違反した割合が上限と同じ値に見えないよう丸めずに記録する。
        evaluation = color_rules.evaluate(metrics, rules, skip_reason="jpeg" if is_jpeg else None)
        for violation in evaluation["violations"]:
            if "chroma_max" in violation:
                violation["chroma_max"] = color_math.round_floats(violation["chroma_max"])
        rounded_metrics = color_math.round_floats(metrics)
        item = {"image": image_path, "view": view}
        item.update(rounded_metrics)
        item["roi"] = None if not args.roi_mask else {"mask": args.roi_mask, "mode": args.roi_mode}
        item["reference"] = reference_entry
        item["rules"] = evaluation
        items.append(item)
        print("COLOR_METRICS image=%s L_p50=%.4f C_p99=%.4f result=%s"
              % (image_path, rounded_metrics["L"]["p50"], rounded_metrics["C"]["p99"], evaluation["result"]),
              flush=True)
    return items


if __name__ == "__main__":
    sys.exit(main())
