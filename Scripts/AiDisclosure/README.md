# 生成 AI の使用申告とクレジット

`ExportAiDisclosure.py` は、AssetCook が作ったマニフェストから申告のたたき台とクレジットを手元で作る。`AiDisclosure.json` に集計結果を、`AiDisclosure.md` に日本語と英語の説明と一覧を書き出す。

Steam などのストアに申告するときは作者が頒布先のフォームを確認する。項目に合わせて内容を並べ替え、文面を決めて提出する。BOOTH、itch.io、直接配布では、同梱する README やクレジットに `AiDisclosure.md` を使える。

## 書き出しと検査

Python 3.10 以上でリポジトリのルートから実行する。マニフェストは複数指定できる。次の例は上から順に、書き出しのみ、検査のみ、検査に通った場合の書き出し。

```powershell
python -B Scripts/ExportAiDisclosure.py Cooked/manifest.json --out-dir Disclosure
python -B Scripts/ExportAiDisclosure.py Cooked/manifest.json --check
python -B Scripts/ExportAiDisclosure.py Cooked/manifest.json --check --out-dir Disclosure
```

| 終了コード | 意味 |
|---|---|
| 0 | 検査に通ったか、`--check` を付けずに書き出せた。`--check` を省くと記録の不足などは標準エラーに一覧で表示し、書き出しを続ける。 |
| 1 | `--check` で問題が見つかった、出力がスキーマに合わない、入力の形式が正しくない、またはファイルを読み書きできない。 |
| 2 | 引数に誤りがある。マニフェストを 1 つ以上指定し、`--check` と `--out-dir` の一方か両方を付ける。 |

## 検査で止まったとき

`--check` で問題が見つかると書き出しを中止し、前の出力はそのまま残す。標準エラーの `logical` で資産を、`field` で直す欄を確認する。生成元の記録を直したら、もう一度 cook する。モデルの公式ページがない場合は警告だけで処理を続ける。

| コード | 条件 | 直し方 |
|---|---|---|
| `AI_DISCLOSURE_RECORD_MISSING` | 資産に生成元の記録がないか、AI 由来の資産に元の記録への参照がない。 | 人が作った資産には `origin` が `human_made` の記録を付ける。AI 由来なら `records` に記録のパスとハッシュを入れる。 |
| `AI_DISCLOSURE_FIELD_MISSING` | モデル、対応する生成工程、道具の名前、または seed が欠けている。 | `tools` に名前と役割を、`postprocess` に対応する道具と引数を記録する。 |
| `AI_DISCLOSURE_LINEAGE_BROKEN` | 入出力のハッシュをたどれない、または後の工程にも出荷する資産にもつながらない出力がある。 | 元の素材や間引きなどの加工を記録し、各工程の入出力と資産の `output_hash` を確認する。 |
| `AI_DISCLOSURE_LICENSE_NOT_ALLOWED` | 資産か道具のライセンスが未記入か許可の一覧にない、または資産の `commercial` が `yes` 以外。 | 利用条件を確認し、記録と許可の一覧を見直す。 |
| `AI_DISCLOSURE_SCHEMA_MISMATCH` | 出力が [申告の形式](AiDisclosure.schema.json) に合わない。`--check` がなくても書き出せない。 | 表示された欄の値をスキーマの定義と照らし合わせ、出力の形式を直す。 |

生成時の乱数を決める seed は `postprocess[].args` に `seed=17` のように書く。seed を使わない工程は `seed=none`、入力を使わない工程は `input=none` と書く。両方なら `"args": "seed=none input=none"` とする。

人が作った素材を生成 AI で加工した場合は `origin` を `mixed` にする。次は [生成元の記録](../../Docs/Architecture/AssetProvenance.md) の抜粋。最初の行には入力を付けず、人が作った素材を出力として記録する。そのハッシュを次の行の入力にする。

```json
{
  "origin": "mixed",
  "postprocess": [
    {"tool": "Manual", "output_hash": "1111111111111111"},
    {"tool": "MotionModel", "args": "seed=none", "input_hash": "1111111111111111", "output_hash": "2222222222222222"}
  ],
  "output_hash": "2222222222222222"
}
```

## ライセンスと描画用の重み

許可するライセンスは作者が決める。[license_allowlist.json](license_allowlist.json) の `licenses` に許可する名前を並べる。別の一覧は `--allowlist <json>` で指定できる。AI 由来の資産の `license.id` と各道具の `tools[].license` をこの一覧と照合する。資産は商用利用の許可も必要。許可を確認したら `provenance.py chain` に `--license-id <ライセンス名> --commercial yes` を付ける。

[rendering_weights.json](rendering_weights.json) の `weights` に名前（`name`）、論理パスのパターン（`path`、例 `*.ns.bin`）、任意の公式ページ（`page`）を書く。大文字と小文字を区別せず、最初に一致した行に資産を載せる。描画用の重みは件数から除き、作者が申告での扱いを確認する。ただし `ai_generated` と `mixed` の資産はパスが一致しても検査と集計の対象になる。

## 別に確認すること

- 記録ファイルや素材の実物は読まないため、記録の内容が正しいかどうかは作者が確認する。マニフェストを通さずに同梱したファイルも対象外。
- 画像生成に使った入力画像の記録漏れは検出できない。`normalize` の「欠けた欄」を確認する。
- AI 由来でない資産のライセンスは [provenance_report.py](../Provenance/provenance_report.py) で確認する。
