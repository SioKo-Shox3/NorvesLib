# Texture asset-set v1 の入力境界（G2-S6 / GR96）

TextureAssetSetSpecはJSONの寿命から独立した値所有型。既存CookTextureAssetSet.ps1のname/package_root/default_variant/texturesと、各textureのlogical_path/source_path/format/package_name/entry_name/variantを保持する。未知fieldとusageは旧wrapperどおり無視し、variantは省略時だけdefaultを使う。

版は整数tokenの1だけを許す。JsonValue::IsIntegerLiteralは小数点・指数の有無だけを記録し、既存AsNumberの変換や範囲は変えない。1.0/1e0/true/stringはspecの版として拒否する。

manifestに出るlogical/package/entry/variant/formatは既存単体CLIのASCII範囲を守る。pathの前後空白を除去し、区切りを/に統一、logicalとentryは大文字小文字が完全一致するAssets/だけを除去する。重複logical+variantとpackageはASCII大文字小文字を無視して拒否。元のtexture順序を変えず、indexをsortするためO(N log N)。

安全のため、出力pathは絶対path・traversal・空segment・ADSのcolon・末尾dot/spaceのWindows別名を拒否する。これは旧wrapperの曖昧な出力名をそのまま通さない明示的な制限。source_pathはUTF8値を保持する。repository-relative/drive/UNC等の解決、source存在、出力とのalias、symlink、実出力の保護は実行層の責任であり、parserだけで完了扱いにしない。

既知fieldの重複、型違い、NUL、空の必須文字列、空texturesを拒否する。成功時だけ出力specを置換する。cookサービス・CLI --asset-set・旧manifest serializer・増分印は後続の接続で実装する。

空白だけの必須値とpath前後の空白は[.NET Char.IsWhiteSpace](https://learn.microsoft.com/en-us/dotnet/api/system.char.iswhitespace)の集合で判定する。単独Assetsは旧PowerShell比較どおり大文字小文字を無視して拒否する一方、Assets/ prefixの除去は完全一致時だけ行う。

2026-10-04実受入: f3100edb564182d82d03851be1c1afed8bb1ce1e / run37207785735のWindowsでCore/tools build、12CPU、既存7CLI/79byte一致を確認。TextureAssetSetSpecTestでは実2specの5+3row全所有fieldと入力破棄後の保持を確認した。当時のfixture構築は3区間appendで行い、汎用String::replaceの別件不具合への依存を避けた。

## spec v2 の assets[].settings

`AssetCook --asset-set` の spec v2 では、1 頂点に 5 本以上の関節が影響するときの扱いを資産ごとに `settings.skin` で指定できる。対象は `format` が `nvskel.` で始まる `skeletal`・`model` と、`animation` の 3 種類。次の例は `assets` に入れる資産 1 件を示す。

```json
{
  "kind": "skeletal",
  "logical_path": "Models/rig.glb",
  "source_path": "Source/rig.glb",
  "format": "nvskel.v0.skinned.pnujiw.u32",
  "package_name": "rig.nvpkg",
  "entry_name": "rig.nvskel",
  "settings": {
    "skin": {
      "influences": "reduce",
      "warn_dropped_weight": 0.01,
      "fail_dropped_weight": 0.25
    }
  }
}
```

`settings` と `skin` は任意のオブジェクトで、`settings` に書けるのは `skin` だけ。次の 3 欄はすべて省略できる。

| `skin` のキー | 型 | 既定値 | 意味 |
|---|---|---|---|
| `influences` | 文字列 | `"strict"` | `"strict"` は glTF の追加の関節と重みの組（`JOINTS_1`・`WEIGHTS_1` など）を拒否する。`"reduce"` は重みの大きい順に最大 4 本を残し、残した重みの合計を 1 にそろえる |
| `warn_dropped_weight` | 数値 | `0.01` | 失った重みの割合がこの値を超えた頂点を警告の対象にする |
| `fail_dropped_weight` | 数値 | `0.25` | 失った重みの割合がこの値を超えた頂点があれば、その資産の cook を拒否する |

割合は頂点ごとに、取り除いた重みの合計を元の重みの合計で割った値。割合の欄を書けるのは `influences` に `"reduce"` を指定したときだけで、既定値を書く場合も同じ。片方だけ書いた場合はもう片方に既定値を使う。どちらも 0 以上 1 以下の有限な数とし、警告の割合は拒否の割合以下にする。

`settings` を省略した資産の出力、増分判定の鍵、manifest の内容は従来と同じになる。対象の資産では `"settings": {}` と `"settings": {"skin": {}}` も省略と同じ扱いになる。`influences` または一方の割合だけでも値が変わると、その資産の鍵が変わり、次回はその資産を cook し直す。spec v1 では `settings` を未知の欄として無視する。

通常の `animation` の cook では設定値を検査する。クリップの読み込みでは頂点を読まないため、失った重みの割合による警告や拒否は起きない。

別の骨格に動きを移すリターゲットでは、移し元と移し先の glTF に同じ `skin` の設定を渡す。頂点を読むかどうかは各ファイルの[取り込み設定](ImportSettings.md)で決まる。`units.fit` を指定した場合や `origin.mode` が `keep`・`custom` 以外の場合は頂点も読み、縮約時に割合を検査する。元の動きが BVH の場合は移し先の glTF にだけ適用する。

拒否時の `TextureAssetSetResult.Field` とエラーは次のとおり。キーと `influences` の値は大文字と小文字を区別する。

| 拒否する場合 | `Field` | エラー |
|---|---|---|
| 対象外の資産に `settings` がある（空でも不可） | `settings` | `InvalidValue` |
| `settings` に未知のキーがある | `unsupported_settings_field` | `InvalidValue`。例えば 2 件目に `foo` と書くと、キー名を含めて `texture_asset_set: invalid spec field unsupported_settings_field settings.foo index=1` と表示する |
| `skin` に未知のキーがある | `unsupported_settings_skin_field` | `InvalidValue`。例えば 2 件目に `influence` と書くと、キー名を含めて `texture_asset_set: invalid spec field unsupported_settings_skin_field settings.skin.influence index=1` と表示する |
| `settings` または `skin` が重複、オブジェクト以外（`null` を含む） | `settings` または `settings.skin` | 順に `DuplicateField`、`InvalidType` |
| `influences` が重複、文字列以外（`null` を含む）、許可した 2 値以外 | `settings.skin.influences` | 順に `DuplicateField`、`InvalidType`、`InvalidValue` |
| 割合の欄が重複、数値以外（`null` を含む） | `settings.skin.warn_dropped_weight` または `settings.skin.fail_dropped_weight` | 順に `DuplicateField`、`InvalidType` |
| `"reduce"` の指定なしで割合を書いた、または割合が非有限か範囲外 | `settings.skin.warn_dropped_weight` または `settings.skin.fail_dropped_weight` | `InvalidValue` |
| 既定値を含めて警告の割合が拒否の割合を超える | `settings.skin` | `InvalidValue` |

`TextureIndex` は `assets` の 0 始まりの添字。例えば 2 件目で割合が逆転すると `texture_asset_set: invalid spec field settings.skin index=1` と表示する。`generators` の要素で失敗したときはその要素の添字を使う。`TextureIndex` が `SIZE_MAX` のときは `index` を付けない。

同じ資産の `settings` と `skin` に未知のキーが複数あるときは、最初に書いたキーを親の欄の名前と一緒に表示する。印字できる ASCII 文字はそのまま表示し、改行は `\u000A`、漢字の「日」は `\u65E5` のように表す。この表記でキー名が 128 バイトを超えるときは、文字の途中で切れないように末尾を省き、`...` を付ける。

割合に `1e999` や `1e-999` のような `double` で表せない数を書くと、欄の名前と資産の添字を表示して拒否する。例えば 2 件目の `fail_dropped_weight` が `1e999` なら `texture_asset_set: invalid spec field settings.skin.fail_dropped_weight index=1` と表示する。カンマの抜けなど、ほかにも JSON の構文に誤りがあるときは `texture_asset_set: invalid_spec_json` と表示する。

## spec v2 の provenance と provenance_ref

`assets` の各資産に生成元の記録を付けられる。次の例では、1 件目は `provenance` に記録を直接書き、2 件目は `provenance_ref` で記録ファイルを指定している。

```json
{
  "version": 2,
  "name": "Textures",
  "package_root": "Cooked/Textures",
  "default_variant": "default",
  "assets": [
    {
      "kind": "texture",
      "logical_path": "Textures/color.png",
      "source_path": "Source/color.png",
      "format": "nvtex.v0.rgba8.srgb",
      "package_name": "color.nvpkg",
      "entry_name": "color.nvtex",
      "provenance": {
        "schema": 1,
        "origin": "human_made",
        "license": {"id": "Custom", "commercial": "unknown"}
      }
    },
    {
      "kind": "texture",
      "logical_path": "Textures/mask.png",
      "source_path": "Source/mask.png",
      "format": "nvtex.v0.r8.linear",
      "package_name": "mask.nvpkg",
      "entry_name": "mask.nvtex",
      "provenance_ref": "records/mask.prov.json"
    }
  ]
}
```

`provenance_ref` は spec ファイルのあるフォルダからの相対パスで指定する。前後の空白を除き、区切りの `\` を `/` にそろえる。参照先はソースのルートフォルダ（`--source-root`、省略時は作業フォルダ）の中に置く。絶対パスや、途中にリンクやジャンクションがあるパスは使えない。

両方の欄を省くとソースの隣の `.prov.json` を探す。spec v1 ではどちらも未知の欄として無視し、隣のファイルを探す。[記録の書き方と優先順位](AssetProvenance.md#cook-の入力に記録を付ける)も参照。

| 拒否する場合 | `Field` | エラー |
|---|---|---|
| 同じ資産に両方の欄がある | `provenance_ref` | `InvalidValue` |
| 同じ資産で同じ欄を重複して指定した | 重複した `provenance` または `provenance_ref` | `DuplicateField` |
| `provenance` がオブジェクト以外（`null` を含む）、または記録の欄、型、値が不正 | `provenance` | `InvalidValue` |
| `provenance_ref` が文字列以外（`null` を含む） | `provenance_ref` | `InvalidType` |
| パスが空、空白だけ、または UTF-8 に変換できない | `provenance_ref` | `InvalidValue` |
| 絶対パス、`/` か `\` で始まるパス、制御文字かコロンを含むパス | `provenance_ref` | `UnsafePath` |
| パスを解決できない、参照先がソースのルート外にある、またはリンクやジャンクションを含む | `provenance_ref` | `InvalidValue` |
| 指定したファイルがない、読めない、上限を超える、JSON が壊れている、または記録が不正 | `provenance_ref` | `InvalidValue` |

例えば 2 件目に両方の欄を書くと、次のように表示する。`index` は 0 から数える。

```text
AssetCook error: texture_asset_set: invalid spec field provenance_ref index=1: provenance と provenance_ref は同時に指定できません
```

## spec v2 の generators

`AssetCook --asset-set` が受け付ける spec v2 では、トップレベルの任意欄 `generators` に cook 前の外部コマンドを宣言できる。省略または空配列は宣言なしを表す。spec v1 では `generators` は未知の欄として無視され、内容の検査も実行も行わない。

```json
"generators": [
  {
    "name": "make_texture",
    "command": ["Tools/TextureGenerator.exe", "--input", "Source/texture.src", "--output", "Generated/texture.ppm"],
    "inputs": ["Source/texture.src"],
    "outputs": ["Generated/texture.ppm"],
    "cwd": "."
  }
]
```

| キー | 必須・任意 | 値と上限 |
|---|---|---|
| `name` | 必須 | 前後に空白のない印字可能 ASCII の文字列、1〜128 byte。名前の重複は ASCII の大文字小文字を無視して拒否する |
| `command` | 必須 | 1〜256 個の文字列の配列。先頭はプログラム、以降は引数。各要素は UTF-8 で 1〜4096 byte、制御文字（0〜31、127）を拒否する。先頭は空白だけでも不可。引数の空白は保持する |
| `inputs` | 必須 | source root 相対の path の配列、0〜1024 個。実行時には各入力が通常ファイルであることを要する |
| `outputs` | 必須 | source root 相対の path の配列、1〜1024 個。全 generator の合計も1024個以下。ファイルまたはディレクトリを指定できる |
| `cwd` | 任意 | source root 相対のディレクトリ。省略または厳密に `"."` なら source root。明示した空文字列は不可 |

`generators` 自体は64要素以下。要素はオブジェクトで、上表以外のキーを拒否する。必須欄の欠落・既知欄の重複・型違いを拒否する。

`inputs`・`outputs`・通常の `cwd` は、前後の Unicode 空白を除き、`\` を `/` にそろえる。正規化後は印字可能 ASCII の相対 path に限り、絶対 path（先頭 `/`、drive・UNC を含む）、コロン、空の区間、`.`・`..` の区間、区間末尾の `.`・空白を拒否する。`Assets/` は取り除かない。`cwd` の `"."` の特例は空白除去より前に判定するため、`" . "` は拒否される。これらの path は `cwd` ではなく source root を基準にする。実際の path の解決と共有 validator による Windows 名等の検査、出力先の保護は実行層で行う。

拒否時の `TextureAssetSetResult.Field` は次のとおり。`TextureIndex` は通常 generator の0始まりの添字で、トップレベル・合計上限の失敗は `SIZE_MAX`、`generators.asset_source` は asset の添字を返す。

| 拒否する場合 | `Field` | エラー |
|---|---|---|
| `generators` の重複、配列以外、64要素超過、要素がオブジェクト以外 | `generators` | 順に `DuplicateField`、`InvalidType`、`InvalidValue`、`InvalidType` |
| 要素に未知のキーがある | `unsupported_generator_field` | `InvalidValue` |
| 名前の欠落・重複・型違い・空文字列、ASCII・長さ・前後空白の違反 | `generators.name` | `MissingField`・`DuplicateField`・`InvalidType`・`InvalidValue` |
| command の欠落・重複・型違い、空配列・個数超過、不正な引数 | `generators.command` | `MissingField`・`DuplicateField`・`InvalidType`・`InvalidValue` |
| inputs の欠落・重複・型違い、個数超過、不正な path | `generators.inputs` | `MissingField`・`DuplicateField`・`InvalidType`・`InvalidValue`・`UnsafePath` |
| outputs の欠落・重複・型違い、空配列・個数超過、不正な path | `generators.outputs` | `MissingField`・`DuplicateField`・`InvalidType`・`InvalidValue`・`UnsafePath` |
| cwd の重複・型違い、不正な path | `generators.cwd` | `DuplicateField`・`InvalidType`・`UnsafePath` |
| 名前が ASCII の大文字小文字を無視して重複する | `generators.duplicate_name` | `InvalidValue` |
| 全 generator の outputs の合計が1024個を超える | `generators.outputs` | `InvalidValue` |
| 同じ asset の source を2つ以上の generator の output が覆う | `generators.asset_source` | `InvalidValue` |
| 同じ generator 内または別 generator 間で outputs が同一または祖先・子孫になる | `generators.outputs_overlap` | `InvalidValue` |

JSON のメンバ名に NUL がある場合は、その欄を取得する際に `InvalidValue` となる。文字列は JSON から UTF-8 へ変換して検査する。outputs の一致・祖先判定は正規化した区間境界と ASCII の大文字小文字を無視した比較を使う。asset source を覆うかの判定は、`source_path` が上記の相対 path として正規化できる場合だけ行い、同一 path または output の子孫なら覆うと扱う。

検査の順は、spec の版・トップレベル欄・全 assets とその論理キー／package の重複、次に `generators` の配列と個数、宣言順の各要素（未知キー → name → command → inputs → outputs → cwd）、最後に全体の名前重複 → outputs 合計 → asset source の複数被覆 → outputs の重なりである。同じ入力が複数の条件に触れる場合は先の失敗を返す。したがって asset source の複数被覆は outputs の重なりより先に報告される。成功時だけ出力 spec を置換する。
