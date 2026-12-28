# 生成 AI の使用申告とクレジット

`ExportAiDisclosure.py` は、AssetCook が作ったマニフェストから申告のたたき台とクレジットを手元で作る。`AiDisclosure.json` に集計結果を、`AiDisclosure.md` に日本語と英語の説明と一覧を書き出す。

Steam などのストアに申告するときは作者が頒布先のフォームを確認する。項目に合わせて内容を並べ替え、文面を決めて提出する。BOOTH、itch.io、直接配布では、同梱する README やクレジットに `AiDisclosure.md` を使える。

## 書き出しと検査

Python 3.10 以上でリポジトリのルートから実行する。マニフェストは複数指定できる。どのマニフェストでも各資産に `format` と `source_hash` が必要になる。次の例は上から順に、書き出しのみ、検査のみ、検査に通った場合の書き出し。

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
| `AI_DISCLOSURE_RECORD_MISSING` | 資産に生成元の記録がない。または AI 由来の資産に元の記録への参照がないか、参照先のパスが空白だけになっている。 | 人が作った資産には `origin` が `human_made` の記録を付ける。AI 由来なら `records` に元の記録のパスとハッシュを入れる。 |
| `AI_DISCLOSURE_FIELD_MISSING` | 生成工程とモデルが対応していない。工程の道具の名前を `tools` の `name`、`file` のファイル名、`page` と照合する。親フォルダにだけ名前がある場合も止まる。モデルや道具の名前、seed の値、入力素材の種類やパスが欠けている。 | `tools` にモデルの名前、役割、ライセンスを記録する。`postprocess` の道具の名前を `tools` とそろえ、生成工程の `args` に seed を書く。`inputs` の `kind` と `path` を埋める。 |
| `AI_DISCLOSURE_LINEAGE_BROKEN` | 資産や工程の `output_hash`、または必要な `input_hash` が欠けている。生成元をたどれないか、工程の出力が出荷する資産までつながっていない。加工の工程に `input_hash` がなく、元の素材までたどれない場合も止まる。下の 10 形式で `source_hash` と記録の `output_hash` が異なる。 | 元の素材と加工を記録し、各工程の入出力と資産の `output_hash` を確認する。記録後にファイルが変わった場合は加工を記録し直してから cook し直す。 |
| `AI_DISCLOSURE_LICENSE_NOT_ALLOWED` | 資産か道具のライセンスが未記入か許可の一覧にない、または資産の `commercial` が `yes` 以外。 | 利用条件を確認し、記録と許可の一覧を見直す。 |
| `AI_DISCLOSURE_SCHEMA_MISMATCH` | 出力が [申告の形式](AiDisclosure.schema.json) に合わない。`--check` がなくても書き出せない。 | 表示された欄の値をスキーマの定義と照らし合わせ、出力の形式を直す。 |

AI 由来の資産で `source_hash` と `output_hash` を照合するのは次の 10 形式。

- `raw.v0`、`nvaud.v0.pcm16`
- `nvtex.v0.r8.linear`、`nvtex.v0.rg8.linear`
- `nvtex.v0.2.bc4.linear`、`nvtex.v0.2.r16.linear`、`nvtex.v0.2.rg16.linear`
- `nvtex.v0.2.bc6h.linear`、`nvtex.v0.2.rgba16f.linear`、`nvtex.v0.2.bc3.srgb`

空白だけの欄は未記入として扱う。モデルの公式ページと版、権利者などの表示が空白だけなら、申告の JSON では `null` になる。

生成時の乱数を決める seed は `postprocess[].args` に `seed=17` のように書く。seed を使わない生成工程は `seed=none`、入力を使わない生成工程は `input=none` と書く。両方なら `"args": "seed=none input=none"` とする。

`seed` を指定した行は入力の有無にかかわらず生成工程として調べる。`seed=`、`seed={}`、`seed=[]` は値が欠けているため検査で止まる。生成 AI 以外の道具で乱数を使うときは `random_seed=3` のように別の名前で書く。この指定は生成工程の判定に使わない。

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
- [既知のモデルの一覧](../Provenance/known_models.json)にないモデルを使った工程は、`tools` に手がかりがなく seed の記載もないと、通常の加工と見分けられない。
- `inputs` にある素材のうち、どの工程の `input_hash` にもないものは主入力以外の素材にあたる。記録だけではどの工程で使ったか分からない。
- 上の 10 形式以外では記録後のファイルの変更を検出できない。モデルから取り出した画像にはモデルの記録が付く。遮蔽・粗さ・金属度をまとめた画像（ORM）の `source_hash` は複数の画像から作る。こうした画像では正しい資産でもハッシュが異なることがあるため、照合しない。AssetCook に `--strict-provenance` を付けると、記録と入力ファイルが違う場合に cook が止まる。`--pack-spec` ではこの指定を使えないため、`PROVENANCE_STALE` の警告が出ていないか確認する。
- 画像生成に使った入力画像の記録漏れは検出できない。`normalize` の「欠けた欄」を確認する。
- AI 由来でない資産のライセンスは [provenance_report.py](../Provenance/provenance_report.py) で確認する。
