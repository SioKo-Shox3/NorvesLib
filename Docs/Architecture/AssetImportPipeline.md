# G2取り込み基盤の契約

## 確定した選定

2026-10-03 UTCに作者承認。

- GR77のGLB解析は既存JsonDocumentとstbを活用し、コンテナ・バッファ・埋め込み画像の不足処理をCoreの共有部品へ追加する。新しい外部glTF parserは導入しない
- GR78の設定はソース隣の<ソース名>.import.jsonを一次の置き場にし、cookとloose直接読込で同じ変換を使う。欠如時は恒等で既存出力を維持する
- BVHの採否、形式のStage A/B、材質既定、制約緩和等は別の未決事項。FBXの直接入力は後述の契約で拒否する。今回の2選定から包括承認を推定しない

## GR77: コンテナ層

Resource/GltfContainer.hのParseContainerは、独自Spanだけを使う無割当・I/Oなしの構造解析である。入力をコピーせず、Json/Binを入力内のviewとして返す。使用中は入力の寿命・アドレス・内容を維持する。JsonDocumentや文字列所有型への変換は後続層が行う。

- SuccessはGLB v2のコンテナ構造が有効であることを表す
- NotGlbはmagicがGLBではない入力。UTF-8 BOMを先頭から除いた全入力をJsonへ返す。拡張子は使わない。空や不正なテキストもこの段階ではNotGlbで、JSON層が拒否する
- その他の失敗は出力viewを空に戻し、途中まで解析したJSON/BINを公開しない
- GLB headerのversionは2、宣言全長と実長を厳密一致させる。8byte chunk headerとpayloadを残長の減算で検証し、非整列アドレスにもバイト単位のlittle-endian読取りで対応する
- chunkLengthは4の倍数。JSONは1つで必ず第1、BINは0または1つで存在時は第2。未知chunkは構造を検証して無視する。JSON→未知→BINは拒否し、JSON→BIN→未知やJSON→未知は許可する
- HasBinでBINなしと長さ0のBINを区別する。JSON/BINの末尾paddingは保持する
- JSON文法/UTF-8/asset.version、JSON内のbuffersとBINの対応、byteLengthと0〜3byte paddingの照合、data URI/base64、画像形式はこの関数の責務ではない。構造上有効でも、不正JSONや空JSONを資産として受け入れたことにはならない

根拠：[Khronos glTF 2.0 §4.4 Binary glTF](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#binary-gltf-layout)、[§3.6.1.2 GLB-stored Buffer](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#glb-stored-buffer)。

## 検証範囲


この部品だけではcooker/loose/skeletalの既存入口は変わらず、3経路への配線、JSON/buffer/image解決、GLBからの実資産取り込みは含まない。Windows DebugではGltfContainerTestを含むCPU検証が合格した（2026-11-02、GR77: native受入れ）。Core全体や表示の受入れとは区別する。

## GR77: 厳密Base64

Text/Base64.hは独自Spanだけを使う無割当の下層部品。GetBase64DecodedSizeで全入力を検証し、DecodeBase64は容量と入出力spanの非交差も確認した後に書き込む。サイズと状態はBase64DecodeOutcomeの値で返し、サイズ参照と入出力bytesのaliasを作らない。失敗時は出力bytesを変更せずSize=0、成功時も必要長以後の出力領域を保持する。空入力は0byte成功とし、bufferの最小長は上位層で決める。

標準alphabet、4文字単位、最後だけの1〜2個のpaddingを受け入れ、空白・非alphabet・base64url・省略paddingを拒否する。末尾の未使用bitが非0の非canonical表現も拒否する。これは[RFC 4648 §3–5](https://www.rfc-editor.org/rfc/rfc4648.html)がdecoderに許している厳密な実装方針であり、RFCが全decoderに非canonical拒否を強制すると解釈しない。

data URIのscheme/media type/parameters、percent-decoding、JSONの文字列型はこのprimitiveに渡す前の上位層が扱う。2つの固定prefixだけの判定を汎用[RFC 2397](https://www.rfc-editor.org/rfc/rfc2397.html)準拠のURI parserと呼ばない。


## GR77: data URIとBINの意味境界

Resource/GltfBufferSource.hは、JSONやファイルI/Oへ依存しない意味検証を提供する。

- ParseDataUriはscheme/media typeの大小文字を区別せず、application/octet-stream・application/gltf-buffer・image/png・image/jpegを分類する。type/subtypeのpercent表記も扱う。MIME parametersは文法を検証して許可し、最後のliteral base64 flagを要求する。省略MIMEのtext/plain、対応外MIME、非base64はこのglTF用profileでは受け入れない
- parameterはASCII token属性と、tokenまたはpercent表記を使ったprintable ASCII値を扱う。raw文字はRFC2396のurlcharにも制限し、#や^等はpercent表記が必要。payloadのraw文字にも同じURI文字制限を適用する。未知のparameterを変換設定として解釈しない。汎用の全media type/全URI実装ではない
- 戻りviewはURIのpayloadを借用し、percent復号後の必要長を持つ。成功はURI header/escapeの検証だけ。呼出側がpercent復号→厳密Base64検証/復号を必ず行う。壊れたBase64をURI構造の成功だけで受理しない
- GetPercentDecodedSize/DecodePercentBytesは%HHをbyteへ戻すだけで、+を空白へ変換しない。空やNULを含むbyte値も機械的に扱う。文字コード、ファイルパス、NUL可否は利用層の責務であり、この成功を安全なパスとみなさない。容量・入出力span交差を検証し、失敗時出力非変更、サイズは値返却
- BindGlbBufferはuriのないbuffers[0]専用。GLB/BINの存在、index0、正の宣言長、BINの4byte整列長、宣言長との差0〜3、余剰byteが0であることを検証し、宣言範囲だけを借用viewで返す。失敗viewは空。JSONの型/uri未定義は呼出側が先に確認する
- BufferSetはapplication系、ImageSourceはimage系を採用する。generic URI分類で成功しただけでは、その用途で使えるMIMEと判断しない

この部品には実ファイルのbuffer所有や3消費経路への接続は含まない。

## GR77: BufferSetの所有と外部ファイル境界

BufferSetはJSONから独立したBufferRequest列を受け取り、外部ファイル/data URIは独自VariableArrayで所有、GLB BINは元ファイルへ借用する。所有配列自身を指すSpanをメンバに保存せず、取得のたびにviewを作る。copyは所有bytesを複製し、GLBだけは同じ入力へ借用する。copy代入は候補copy→noexcept swapとし、内側の確保例外で旧metadataとbytesが分離しない。move/copy/再解決後も、呼出側はGLBの寿命とアドレスを維持する。

- GetBytesはaccessor用の宣言byteLength範囲。GetSourceBytesは外部ファイルの余剰byteを含む全量、data URIは復号全量、BINは宣言範囲。旧.gltf hashではBOMを含む元source全体と各外部ファイル全量をJSON順で使い、宣言範囲だけでhashしない
- data URIはapplication/octet-streamかapplication/gltf-bufferに限定し、画像MIMEをbufferとして受け入れない。percent→厳密Base64の後、宣言長以上のbytesがあることを確認する
- 外部URIはpercent復号後の正規相対ASCII pathを使用する。NUL/control/non-ASCII、絶対path、backslash、colon、空/./../末尾dot・spaceのsegmentを拒否する。raw query/fragmentもファイル名とみなさない。ASCII範囲は既存cookerと同じ制約、末尾dot/spaceはWindowsの別名解釈を避けるための追加拒否
- reader callbackは同期・呼出中の借用。入力/request/container/outSetを変更せず、実filesystemのsource directory境界を守る責務を持つ。任意のcustom callbackが安全なファイルアクセスを自動的に保証されるわけではない
- 標準ReadBufferFileはSourceFileのparentと候補をweakly_canonicalし、path component単位で内側か確認する。文字列prefixだけで判断しない。通常ファイルだけを読み、directory/device/FIFO等を対象にしない。source directory外のsymlinkを拒否する
- filesystemが読込中に悪意をもって差し替えられない通常のローカル資産運用を前提とする。canonical確認とopenをOSレベルで不可分にしたsandboxではない
- 候補を組み立てた後にswapして公開する。失敗/例外は出力setを空にし、allocation/reader例外は再送出する。旧setから取得したviewはReset/再解決/破棄後に利用しない。読込元GLBを出力set自身の破棄対象storageへ置かない

実allocatorを含むLinux実行は当時未確認だった。Linuxの実allocator接続のcompile試行では既存MemoryOverrides.hのutility不足、MemorySystem.cppではWindows.h依存で停止した。WindowsのDebugではGltfBufferSetTestを実行し合格した（2026-11-02、GR77: native受入れ）。純predicateの成功は所有/ファイルI/Oの成功を意味しない。

JSONからのdescriptor構築とcooker/loose/skeletalへの接続は後続。looseの旧accessor計算にはunchecked加算/乗算があるため、共通bufferの宣言境界を導入する際に別途修正する。

## GR77: JSON buffer記述の接続

ResolveJsonBuffersは既存JsonDocumentのroot.buffersだけを読み、BufferSetへ渡す。rootはobject、buffersは非空array、各要素はobjectを要求し、buffers/byteLength/uriの既知field重複を拒否する。未知fieldやextrasを取り込み設定として解釈せず、この関数だけでglTF全体を検証したとは扱わない。

byteLengthはnumber型の有限・正の整数で、2^53−1とsize_t上限以内に限定する。型と範囲の確認後だけcastする。uriは未定義の場合だけBIN対象で、null/数値を未定義とみなさない。uri文字列は既存cookerと同じASCII profileを使い、percent復号とpath/data URIの判断はBufferSetへ渡す。

URIの所有配列とrequest配列を先に確保し、URIの確保後だけ借用Spanを作る。Resolve呼出しが終わるまでそのstorageを変更しない。JSON documentは解決後に破棄でき、残るsetは外部/data URI bytesを所有し、元GLBだけを借用する。失敗/例外ではsetを空にし、allocation/reader例外を伝播する。

ParseBufferByteLengthの実pure関数は通常/O2-NDEBUG/ASan・UBSanで確認した。WindowsのDebugではGltfBufferJsonTestを含む検証が合格した（2026-11-02、GR77: native受入れ）。LinuxではJsonDocumentのWindows.h依存によりcompile/実行は当時未確認だった。numeric helperの成功はJSON統合の合格を意味しない。

## GR77: 静的cookerのbuffer接続

CookGltfToNvmeshは共有containerでJSONとBINを分離し、JSON部分だけのNUL検査とJsonDocument解析を行う。ResolveJsonBuffers/BufferSetで外部・data URI・GLB BINを解決し、既存のaccessor範囲/整列検証とmesh抽出へ宣言長のviewを渡す。GLB BINはCook呼出の元sourceを借用し、複製しない。完成NVMESHは従来どおり自身のbytesを所有する。

- source hashは元source全量をBOM込み・LE64長prefix付きでhashし、外部bufferだけをJSON順に全実bytesと長prefixで追記する。外部bufferの宣言長を超える余剰も保持する。GLB/data URIは元sourceに既に含まれるため二重に加えない。GLBに追加の外部bufferがある場合はその外部bytesを追記する
- 頂点、クラスタ、材質の既定値と NVMESH の形式は変えない。外部画像を焼く条件は「モデルの材質画像」を参照。
- data URI bufferは対応application MIMEの正規Base64を受理する。重複field・非正整数・危険な外部pathなど共有resolverの拒否規則が適用される

Linuxでの実cookerと新試験のcompileは既存String.hのWindows.h依存で停止した。WindowsのVisual Studio構成ではDebugで静的glTF buffer・メッシュcook・GLB cookの検証を実行し合格した（2026-11-02、GR77: native受入れ）。GLB containerとbuffer意味helperの通常/O2-NDEBUG/ASan・UBSan（LeakSanitizer除外）/MEMBER回帰は実行成功。fixture JSON/既知binaryの文法・整合性照合と、skeletal/material/cluster部のsource不変確認は統合実行と区別する。

## メッシュ列と静的モデルの入力の違い

[メッシュ列の cook](AssetCookWorkflow.md#連番の-gltf-から形が変わるメッシュの列を焼く) では頂点属性に `POSITION` と `NORMAL` が必要で、UV や材質は要らない。
静的モデルで使う 16・32 ビットの頂点番号に加え、`UNSIGNED_BYTE` も受け付ける。`indices` を省いた場合は先頭から 3 頂点ずつを 1 枚の三角形として読む。
スキン・モーフ・アニメーションが残っていると拒否するため、各時刻の形を確定させて書き出す。

## GR77: 共有画像source

GltfImageSourceは画像記述の解決とbytesの所在を扱い、stbでの画像decodeやファイルI/Oは行わない。file URIはpercent後の相対ASCII pathを所有して返す。data URIはPNG/JPEGの正規Base64を復号して所有し、bufferViewはbuffer index/offset/lengthだけを保存する。GetBytesには解決時と同じ内容のBufferSetを渡し、その宣言範囲内のviewを得る。GLB BIN全体も画像領域もこの段階で複製しない。

- images/uri/bufferView/mimeTypeおよび参照するbufferViewsの既知field重複・型を検証する。uriとbufferViewはどちらか一方だけ。bufferViewにはPNG/JPEG mimeTypeが必須で、offset/lengthは安全な整数と減算式で範囲検査する。画像viewのbyteStride指定は値・型にかかわらず禁止する
- data URIはimage/pngまたはimage/jpegに限定し、宣言mimeTypeとの矛盾・空復号・壊れたpercent/Base64を拒否する。外部uriのmimeType省略はUnknownのまま後続の画像読込へ委ねる。file名だけからformatを保証せず、外部fileをこの部品で実読込しない
- MIMEやbytesの解決成功は画像内容のdecode成功ではない。PNG/JPEGとしての実内容・寸法は後続の画像decoderが検証する。WebP/KTX2等の宣言MIMEは受理しない
- 自己所有storageへのSpanを保持しない。data URI/file pathのcopyは独立所有、copy代入は候補copy→swap。bufferViewのcopyは所在だけを複写し、同じBufferSet内容とそのsource寿命を呼出側が維持する
- Resolve失敗/例外は出力を空にし、確保例外は伝播する。bufferViewのGetBytesも再度範囲確認し、BufferSetが空になっていた場合は空viewを返す

WindowsのDebugではGltfImageSourceTestを実行し合格した（2026-11-02、GR77: native受入れ）。Linuxの実JsonDocument/所有配列の統合実行はWindows.h依存で当時未検証だった。cooker/stagingへの画像接続やtexture package出力はこの部品には含まない。

## GR77: モデルの材質画像

どのモデル形式でも、AssetCook は既定で glTF の材質が参照する外部画像を読み込んで焼く。v0 と lodgraph で外部画像を読み込めないときは URI を示して処理を止める。

`--model-external-images=reference` を付けると、外部画像を焼かずに元の論理パスを材質に残す。埋め込み画像はこの指定でも焼く。
この指定は nvmesh v0（`nvmesh.v0.mesh3d.pnt.u32.clustered`）と、LOD の階層を持つ `nvmesh.v1.mesh3d.pnt.u32.lodgraph` で使える。v1 の clustered と骨格モデルでは拒否する。

nvmesh v0 では `--model-external-images=reference` と `--skip-if-unchanged` を併用できる。ただし、両方を付けると必ず焼き直す。
増分判定に使う指紋を計算するときも、外部画像の参照を残す指定に従って材質の画像を解決する。
参照を残す指定があるときだけ source hash に印を加え、指定がないときの値は変えない。
そのため、指定の有無を切り替えた後に `--skip-if-unchanged` を付けても、切り替え前の出力は使い回さない。

lodgraph では `--skip-if-unchanged` を付けると、`--model-external-images=reference` の有無にかかわらず引数の検査でエラーになる。

`Scripts/CookAssets.ps1` は外部画像を一覧の `textures` で別に焼くため、glTF を読む lodgraph の項目にこの指定を付ける。
`Scripts/RunCookedModelGameProfile.ps1` も外部画像を別に焼くため、Silver のモデル（nvmesh v0）にこの指定を付ける。

| 画像の用途 | 既定の形式 |
|---|---|
| 基本色・発光 | `nvtex.v0.2.bc7.srgb` |
| 法線 | `nvtex.v0.2.bc5.linear` |
| ORM（R に AO、G に粗さ、B に金属度を詰めた 1 枚） | `nvtex.v0.2.bc7.linear` |

静的モデルで `--model-textures=rgba8` を付けたときだけ、無圧縮の `nvtex.v0.rgba8.srgb`（基本色・発光）と `nvtex.v0.rgba8.linear`（法線・ORM）を使う。

v0 と lodgraph では AO と `metallicRoughness`（MR）が別の画像なら、1 枚の `<モデル>.orm<AO の番号>_<MR の番号>.rgba8` にまとめて焼く。外部画像の参照を残す指定でどちらかが外部画像なら、MR の参照だけを使う。

v0 と lodgraph で AO の画像だけがあるときは、R に AO、G に `roughnessFactor`、B に `metallicFactor`、A に 255 を入れる。係数は省略すると 1 になり、255 倍して四捨五入した値を使う。論理パスは `<モデル>.orm<AO の番号>_r<粗さ>_m<金属度>.rgba8`。この AO が外部画像で、`--model-external-images=reference` を指定した場合は画像も参照も出力しない。

v1 の clustered と骨格モデルでは既定で AO を取り込まない。取り込み設定の `material.arm.occlusion` を `texture` にすると、AO を ORM に含める。AO と金属度・粗さの画像の寸法が違うときは、幅と高さをそれぞれ大きい方に合わせる。出力の各画素の中心に最も近い画素を元画像から選び、1 枚に詰める。

骨格モデルで焼いた NVTEX の上限は 1 枚あたり 128 MiB、モデル全体で 512 MiB。展開した RGBA8 の画素は 1 枚あたり 64 MiB、派生画像を含むモデル全体で 1 GiB が上限となる。

v1 の clustered と骨格モデルで OPAQUE 材質の基本色を BC7 で焼くとき、アルファが 255 でない画素があれば、アルファをすべて 255 にした `<モデル>.img<番号>.opaque.rgba8` を焼く。
ただし、骨格モデルで基本色の RGB 係数が (1,1,1) でない材質には、係数を焼き込んだ `<モデル>.mat<N>.albedo.rgba8` を出力する。N は元の glTF の材質番号を表す。OPAQUE 材質ではアルファをすべて 255 にそろえ、この材質用の `.opaque.rgba8` は別に出力しない。
v1 の clustered に `--model-textures=rgba8` を付けると、元の画素のまま出力する。この場合、OPAQUE 材質の基本色にアルファが 255 でない画素があると、読み込み時に画像を拒否する（`opaque_albedo_alpha_requires_shader_support`）。
骨格モデルは `--model-textures=rgba8` を受け付けず、基本色を常に BC7 で焼く。
MASK 材質では元の画像のアルファを保つ。v0 と lodgraph では基本色の画素を変えない。

nvmesh v0、v1 の clustered、骨格モデルでは、1 層の BC7 Linear の ORM を分けずに 1 枚のまま材質の `ORMTexture` に入れる。glTF を直接読む場合も同じ扱いになる。
nvmesh v0 を読む場合と glTF を直接読む場合は、1 層の RGBA8 Linear の ORM を AO・粗さ・金属度の 3 枚の R8 に分ける。v1 の clustered と骨格モデルでは材質が使う成分だけを R8 に分ける。
法線が BC5 なら `bNormalTwoChannel` を立てる。

### 静的モデルの画像と論理パス

`MeshCookResult.EmbeddedImages` は焼く画像を画像番号順に返す。`<モデル>` は拡張子を含むモデルの論理パスを指す。元の画像には `<モデル>.img<番号>.png`（JPEG は `.jpg`）を使い、同じパスを材質に書く。同じ画像番号で形式が合うものは 1 件にまとめ、用途を `Roles` に記録する。

v0 と lodgraph は法線、基本色、ORM の順に処理する。同じ画像を別の形式で使うときは、拡張子の前に `.albedo` や `.orm` を付けて別に出力する。法線と ORM が同じ画像を使うときは、法線を BC5 linear、ORM を BC7 linear で焼く。無圧縮なら 1 件にまとまる。sRGB と linear も別々に出力する。v1 の clustered では sRGB と linear が競合するとエラーになる。

静的モデルでも骨格モデルでも、画像ごとに元の形式（`source`）と寸法（`source_size`）、焼いた画像の寸法（`size`）、形式、バイト数を 1 行で報告する。合成した ORM、不透明にした基本色、色の係数を焼いた基本色には、使った元画像の役割（`source_role`）も示す。ORM に AO と金属度・粗さの両方を使った場合は、各項目をこの順に `+` でつなぐ。同じ画像を兼用しても 2 件として示す。

元画像がなく、色の係数だけで単色を焼いた場合は `source=none source_size=0x0` と表示する。`size` は焼いた画像の寸法を示す。

```text
AssetCook model texture logical="model.gltf.orm0_1.rgba8" source=png+jpeg source_size=64x64+32x32 source_role=occlusion+metallicRoughness size=64x64 format=nvtex.v0.2.bc7.linear cooked_bytes=5872
```

- 元の GLB の BIN 内にある画像だけは `sourceBytes` を参照する。`EmbeddedImages` を使い終えるまで元の GLB の寿命とアドレスを保ち、入力を `outResult` 自身の記憶領域に置かない。外部ファイル、外部バッファ、data URI の画像は結果が画像データを所有する。
- `MeshEmbeddedImage` をコピーすると、所有するデータは複製し、借用するデータは同じ GLB を参照する。コピー代入では複製に成功してから入れ替える。`SetBytes` は空の入力、null、自身が所有する領域からの借用を拒む。メモリの確保に失敗しても元のデータを保つ。
- 元の画像のハッシュは画像データの FNV-1a64 で求める。v0 と lodgraph で合成する ORM のハッシュは合成方法のバージョンと両方の画像のハッシュから求める。MR がない場合は MR のハッシュの代わりに 8 ビットの粗さと金属度を使う。

Mainのmodel単独出力ガードは、後述のmodel+N texture一括出力へ置き換えた。WindowsのDebugで静的glTF buffer・GLB cookの検証を実行し合格した（2026-11-02、GR77: native受入れ）。Linuxの実cooker/新画像fixtureはWindows.h依存でcompile/実行未検証。実物の画像decodeとpackage出力はnative受入れ節に記す。

## GR77: modelとtextureの一括package出力

静的モデルと一緒に焼く画像がある場合、AssetCook は PNG・JPEG または合成済みの RGBA8 を `TextureCooker` に渡す。モデルと各画像をそれぞれ 1 件ずつ NVPKG に保存する。モデルの出力先は `--out`、画像は同じディレクトリの `<モデルのパッケージ名>.img<番号>.nvpkg` となる。材質は論理パスだけを持ち、`TextureAssetResolver` は画像の `default` バリアントを読む。モデルのバリアントごとに画像を変える場合は、モデルの論理パスを分ける。

- 変換が全て成功してからpackageをメモリ上で解析し、entry/type/hash/全payloadとParseCookedMesh/ParseCookedTextureを検証する。画像変換失敗ではpackage/manifestを書かない
- 元source/manifestと出力群のaliasをcanonical path、既存fileのequivalent、Windowsでは大文字小文字を区別しないordinal比較で拒否する。安定したローカルfilesystemを前提とし、競合するsymlink差替えに対するOS sandboxではない
- BuildMergedManifestJsonはincoming reference列を受け取り、logicalPath/kind/variantの重複を拒否する。同keyだけを更新し、それ以外のentryと既存の骨格metadataを保持する。audioも1件の列として同じ処理を使う。formatをkeyに加えない。保持する別keyが使うbacking packageと今回の出力pathが重なる場合は、同payloadの可能性があっても書込み前に拒否する
- package群を書き、候補manifestからAssetSystemでincoming全件をSuccessCookedとして解決し、bytes一致を確認した後、manifestを1回だけ書く。Core配列用のbinary/text writerはflush結果も確認する
- 複数fileのatomic transactionではない。途中のI/O失敗時には既に書かれたpackageが残り、既存packageが置換されている可能性もある。manifest書込み自体のI/O失敗もロールバックしない。この限界を「失敗時すべて無変更」とは表現しない

実GLB3fixtureは共有container/BIN/rangeとstbi_load_from_memoryへ直接通し、正常2件の1px RGBA値と異常1件のdecode拒否を確認した。LinuxでのMain/CMake/PowerShell/CLI smokeはWindows.h依存およびCMake・PowerShell不在により当時未検証だった。Windows PowerShell 5.1とVisual Studio構成のDebugではGLB cookの検証を実行し合格した（2026-11-02、GR77: native受入れ）。fixtureによる確認と実物GLBの受入れは区別する。

## GR77: 骨格の共有buffer接続

SkeletalGltfDecodeは元byte列の入口を持ち、共有containerでGLB/JSONを分離してJSON部分だけを検査する。既存のprimitive/skin/animation/accessor確認順を保った共通内部処理でResolveJsonBuffersを呼び、accessorはBufferSetの宣言範囲を参照する。128関節上限、単一clip、関節/mesh node変換、頂点重み・単位・NVSKEL形式は変えない。Armature親や複数clip等のGR82契約を先取りしない。

- CookGltfToNvskelは元bytes入口とBufferSetを用い、共有source hashでBOMを含む元sourceと外部buffer全量だけをhashする。GLB/data URIを二重に加えない
- AnalyzeSkeletalはprofiling付きReadBinaryFileから同じ入口へ渡す。decodedの頂点/関節/clipは自身の配列へ所有し、元GLBの破棄後も有効。hash用outSourceBuffersを求める場合だけ、そのBIN viewより元GLBを長く保持する
- 旧String入口も残す。旧outSourceBuffers配列が必要なときは、外部/data URIの全source bytesを独立所有コピーで返す。宣言長を超える外部file余剰も保持する。String入口はGLBコンテナを受けない
- 標準共有readerの相対ASCII URI/percent/canonical containmentを骨格にも適用する。以前の単純なdirectory結合では読めた入力directory外へのURIは受理しない
- 各入口は正常失敗でsource出力を空にする。元bytesをoutSourceBuffers自身に所有させない。旧StringとSpanのoverloadがあるため、空入力の型を明示する

WindowsのDebugでCookedSkeletalAssetTestをUTF-8 code pageで実行し合格した（2026-11-02、GR77: native受入れ）。Linuxの実骨格decoder/cooker/analyzerのnative実行はWindows.h依存で当時未検証だった。実物dog_riggedの拒否はnative受入れ節に記す。

## GR77: loose accessorの宣言範囲

GltfAccessorRangeはactual buffer長・宣言buffer長・bufferView offset/length・accessor offset/count/element/strideから、範囲が成立するときだけ開始位置と必要byte数を返す純粋なhelper。加算/乗算する前に減算/除算で境界を証明し、0 count・0 element・短いstrideも拒否する。形式ごとの整列/type/stride規則を統合するものではない。

GLTFAnalyzerは4つの使用accessorをこのhelperへ通し、実fileに余剰があっても宣言buffer/view外を読まない。安全性を確認した不変のmetadataだけで、その後のpointerとstrideを計算する。既存の頂点値・index winding・cluster・材質既定は変えない。private ModelStagingのCPU入口を追加し、既存の内部staging処理をGPU生成なしで呼べるようにする。この入口は候補を完成させてから出力へ移す。

コミット4ed75e302時点の記録では、GltfAccessorRangeTestのLinux通常/O2-NDEBUG/ASan・UBSan（LeakSanitizer除外）で各5,438,750件とコンパイルが成功した。追跡glTF 6ファイルのattribute/index 24 layoutも通過したが、うちfixtureの12件は宣言長をactual長としたmetadata確認であり、実I/O成功を意味しない。

失敗時は旧stagingを保持する。WindowsのDebugでGltfAccessorStagingTestを実行し合格した（2026-11-02、GR77: native受入れ）。LinuxのGLTFAnalyzerのnative実行はWindows.h依存で当時未検証だった。JSON数値getterや形式全体の厳格化・static parser統合まで済んだとは扱わない。

## GR77: 画像bytesのCPU staging

ModelStagingはfile読込とstbi_load_from_memoryを分離し、StageStandardTextureBytes/StageArmTextureBytesからPNG/JPEG bytesを所有CPU stagingへ変換できる。新bytes入口とAssetCookの埋込み画像は同じsignature probeを使う。probeは形式の候補を判定するだけで、切れたPNG/JPEGの完全性はdecoderが検証する。既存file入口の対応形式は狭めない。

- inputが空/nullまたはINT_MAXを超える場合はstbへ渡さない。正のdimensionとpixel byte数のsize_t範囲も確認する
- stbが返すpixelsは非copyのscope ownerで解放し、エンジン所有配列への確保/copyやログ中に例外があっても放置しない。返すPixelDataは独立所有で、stb pointerや入力の借用ではない
- 標準textureは従来どおりRGBA8_UNORM。ARMはR/G/BをAO/Roughness/MetallicのR8_UNORM3枚へ分ける。既定色空間やチャンネル写像を変えない
- bytes入口は成功した候補だけを出力へ移し、falseでは旧出力を保持する。ARMの3出力が同じobjectをaliasする呼出しは拒否する。GPU resource生成やアップロードは行わない

WindowsのDebugでImageBytesStagingTestを実行し合格した（2026-11-02、GR77: native受入れ）。Linuxの実ModelStagingのnative実行はWindows.h依存で当時未検証だった。signatureや単独stbの確認とは区別する。

## 必須glTF拡張の共通判定（GR77）

静的cooker・loose静的staging・骨格decoderはGltfDocumentProfileの同じ判定を使う。
現在対応する必須拡張の許可リストは空。extensionsRequired省略/空配列は許可し、
重複field・配列以外・文字列以外の要素と非空配列は拒否する。Draco、meshopt、
mesh_quantization、texture_transformも未対応なので、必須指定を黙って無視しない。
optionalなextensionsUsedの宣言だけでは拒否しない。これは全glTF schema検証ではない。

静的cookerの通常診断を保持し、骨格は既存InvalidDocumentへ写像する。
判定はbuffer読込やgeometry抽出より前に行う。
Linux環境では実JsonDocument/consumerがWindows.hへ依存するため、当時のnative実行は未確認だった。WindowsのDebugでGltfDocumentProfileTest・GltfAccessorStagingTestを実行し合格した（2026-11-02、GR77: native受入れ）。

### loose頂点indexの境界（GR77）

accessorのbyte範囲が正しくても、復号したindex値が頂点数以上なら不正である。
loose静的ロードは全index値を検査してからwinding変換・MeshClusterizerへ渡す。
空/nullのindex列と頂点数0も拒否し、CPU stagingの候補が失敗した場合は既存出力を保持する。
純粋検査は通常・最適化・ASan/UBSan（LeakSanitizer除外）で確認した。
実stagingのindex=3/65535回帰はWindowsのDebugでGltfAccessorStagingTestを実行し合格した（2026-11-02、GR77: native受入れ）。Linuxのnative実行はWindows.h依存により当時未確認だった。

## loose静的モデルのGLB・埋込み画像接続（GR77）

GLTFAnalyzerのstatic stagingは元fileを保持して共有Container/ResolveJsonBuffersを使う。
JSONだけを文字列化し、GLBのBINは元fileから借用する。旧独立buffer parser/loaderは削除した。
geometryのaccessor/view解析、時計回りへの変換、最初のmesh/primitive、材質既定は維持する。
buffer URIは共有resolverの相対ASCII/canonical境界に従う。

参照された画像だけImageSourceで解決する。bufferView/data URI画像はPNG/JPEGを検査して
CPU stagingがpixelsを所有し、BuildModelStagingを抜けた後は元file/bufferに依存しない。
Albedo/Normalは既存loose経路同様RGBA8_UNORM、ARMはRGBをAO/Roughness/MetallicのR8に分離する。
元画像3枚ならstagingは5枚となる。埋込みのRequestPathは空に保ち、finalizerのmanifest検索へ回さない。
外部画像の論理RequestPathと解決済みfallbackは従来同様で、相対requestの画像はfinalizeまで遅延する。
参照された不正image/不正PNG/JPEGは失敗し、黙って既定画像へ置換しない。
既存の材質欠如/材質index範囲外時のfallbackは維持する。

コミット24d0bab3d時点の記録では、1200byte fixtureのContainer/range/stbを通常・最適化・ASan/UBSanで確認した。
WindowsのDebugでGltfLooseSourceTestを実行し合格した（2026-11-02、GR77: native受入れ）。Linuxの実JsonDocument/GLTFAnalyzer/stagingのnative実行はWindows.h依存でcompile停止し、当時未実行だった。
実物GLBのcooked受入れはnative受入れ節に記す。loose経路の実物GLB読込とGPU描画は未実行。

### 埋込み画像のMIMEとsignature一致（GR77）

MeshCookerの結果生成前とloose画像解決はMatchesEmbeddedImageMimeの同じ判定を通す。
PNG/JPEGの宣言と実signatureが逆の場合は拒否し、拡張子だけ誤った画像資産を作らない。
未知signatureのCLI診断は従来値を維持し、宣言とsignatureの矛盾は別の明示エラーにする。
loose で glTF を直接読むときは外部画像の参照を保ち、画像デコーダーが対応する形式をそのまま使える。
signature一致は画像全体の完全性の証明ではなく、最後のdecode検証はstbが担当する。

コミットc364f4761時点の記録では、純粋判定を通常・最適化・ASan/UBSan（LeakSanitizer除外）で実行し、コンパイルも確認した。
cookerとlooseの不一致・出力保持はWindowsのDebugで静的glTF buffer・loose source・GLB cookの検証を実行し合格した（2026-11-02、GR77: native受入れ）。Linuxのnative実行はWindows.h依存で未確認。

## GR77: mesh node の変換の焼き込み

静的モデルの cook と loose は `GltfNodeTransform`（`Library/Core/Private/Resource/GltfNodeTransform.h/.cpp`）を共有し、mesh 0 を参照する node と祖先の変換を頂点へ焼き込む。単一 primitive は NVMESH v0・v1・lodgraph が対象で、複数 primitive は `nvmesh.v1.mesh3d.pnt.u32.clustered` が結合した全頂点・添字に適用する。現実装の lodgraph は複数 primitive を受け入れない。loose は `GLTFAnalyzer` の静的経路が対象で、最初の mesh の最初の primitive を扱う。

処理の順序は `ExtractMesh`（cook）または `ExtractMeshData`（loose）による頂点の取り出し → node の変換の焼き込み → GR78 の `.import.json` による `AssetImport::ApplyImportTransform` の変換である。複数 primitive は抽出・結合の後に焼き込む。`--inspect` は node の焼き込みと取り込み設定の変換を適用せず、mesh の局所の位置を `position_space=mesh_local_before_import` として出す。

### 既定の scene と対象 node

既定の scene は `scene` が指定する `scenes` の要素、未指定なら `scenes[0]` を使う。`scene` と `scenes` のどちらも無ければ、親の無い node 全部を根にする。空または不正な `scenes`、範囲外の `scene` は `node_invalid` となる。

根から子をたどり、mesh 0 を参照する node を 1 つ求める。到達しない node は参照数に数えない。該当 node が無い場合は恒等として扱い、複数なら拒否する。親子構造の検証は到達しない node も対象で、不正な子の参照、複数の親、親の鎖の循環を拒否する。scene の根に親がある場合も拒否する。

### 変換の積と頂点属性

各 node の局所変換は列優先の `matrix`、または T×R×S で求める。`matrix` と TRS の同時指定は拒否する。TRS の既定値は平行移動 0、回転の quaternion `(0,0,0,1)`、拡大率 1 で、指定された quaternion は正規化する。根から mesh node へ順に、親を左に掛ける積を `double` で求める。

位置はこの積で変換する。法線は左上 3×3 の逆転置で変換して正規化し、長さ 0 の法線は 0 のまま保つ。左上 3×3 が恒等、すなわち平行移動だけなら法線の値を触らない。行列式が負なら各三角形の 2 番目と 3 番目の添字を交換し、巡回を反転して外向きを保つ。静的の頂点属性は位置・法線・UV だけで接線を持たず、UV は触らない。

### 拒否の理由

`NodeTransformResultName` は成功時に `success`、拒否時に次の名前を返す。

| 名前 | 拒否の理由 |
|---|---|
| `mesh_node_multiple` | 既定の scene から到達できる mesh 0 の参照 node が複数。instancing は G12 の配置で扱う |
| `mesh_node_skinned` | 対象の mesh node に `skin` がある |
| `node_transform_non_finite` | 変換の値・積の計算途中・行列式が非有限 |
| `node_transform_singular` | 左上 3×3 の行列式が 0、または逆転置が非有限 |
| `node_invalid` | node・scene・変換の形式や参照が不正。親子構造の不正や長さ 0 の quaternion も含む |
| `baked_vertex_non_finite` | 焼き込み後の位置を有限な `float` で表せない、入力法線が非有限、または変換後の非零法線を正規化できない |
| `vertex_layout_invalid` | 頂点の配置・領域または三角形の添字が不正 |

cook の error は `glTF node transform rejected: <名前>` で、loose もログに同じ形を出して拒否する。焼き込みは全頂点の結果を検証してから書き換え、失敗時には頂点・添字を変更しない。

NVMESH v0 に複数 primitive が来た場合は、次の形で材質名を並べて拒否する。

```text
NVMESH v0 requires exactly one glTF primitive: materials="<material0>","<material1>"（材質の違う primitive は nvmesh.v1.mesh3d.pnt.u32.clustered で焼く）
```

材質名が無い場合は `#<materialIndex>`、材質の指定が無い場合は `(none)` を使う。

node が無い場合や既定の TRS など、積が恒等なら頂点・添字を書き換えない。同じ入力・取り込み設定・出力先で、node の焼き込み追加前と cooked の出力および manifest のバイト一致を保つ。node による非恒等の変換を持つ入力は出力が変わるため、model の cooker の版 `CookerRevisions::Model` は 4 とする。

### FBX の拒否

拡張子 `.fbx`（大文字小文字を問わない）、または先頭が `Kaydara FBX Binary` / `; FBX` の入力は、model・skeletal・animation の cook、`--inspect`、`--rig-split` で拒否する。拡張子の判定では、ファイル名そのものが `.fbx` の隠しファイルは除く。skeletal の cook は `model` の骨格形式としてこの判定を通る。

理由は `unsupported_source_format: fbx` で、診断全文は `unsupported_source_format: fbx（FBX は直接取り込まない。Blender で glTF/GLB に書き出してから渡す）` となる。FBX は Blender で glTF/GLB に書き出してから渡す。FBX の読み手は `Library/ThirdParty` に入れない。

## GR77: native受入れ

### 2026-11-02のCPU検証記録

2026-11-02、Windows PowerShell 5.1.22621・CMake Visual Studio構成。DebugのCPU検証用コードとAssetCookのビルドはEXIT=0。CPU検証はcode page 65001で19/19 Passed、既定932では18/19。骨格資産の検証だけが警告文のUTF-8/cp932照合で失敗する既存のGR77範囲外の問題で、未修正。メッシュcookは24.4 s、GLB cookは2.1 s、骨格資産の検証は12.4 s、ほかは各0.1 s未満。この19件はfixtureを含むCPUの検証であり、実物GLBやGPU表示の受入れとは区別する。

### cooked

2026-11-02、実物GLBをAssetCookのCLIでcookした。各manifestは新しい空directoryから開始した。

| 入力 | 規模 | 構成 | 終了コード | 壁時計 | ピーク作業セット |
|---|---|---|---|---|---|
| wooden_shack.glb | 66,800,548 bytes・423,360頂点・596,648面・画像3枚 | RelWithDebInfo | 0 | 9.394 s | 720,613,376 bytes（687.23 MiB） |
| dog_trellis2_60k.glb | 33,033,908 bytes・71,473頂点・59,941面・画像3枚 | Debug | 0 / 0 | 25.337 / 16.200 s | 635,424,768 / 636,207,104 bytes |

ピーク作業セットはSystem.Diagnostics.Process.PeakWorkingSet64を100 msごとと終了時に読み、観測最大値を記録した。dogの時間はDebugでの受入れ記録であり、性能評価ではない。

wooden_shackはmodel 1件・texture 3件を出力し、成功出力に`textures=3 vertices=423360 indices=1789944`を確認した。SingleAssetCook.cppの全incoming entryの実package解決・payload照合を通過してから出る成功出力であり、CLIの自己検証が合格した。manifestの全cooked_packageが実在し、entry名/type、package内PayloadHash、payloadから独立に計算したFNV-1a64がmanifestのcooked_hashと一致した。

dogは代替入力を使わず、別directoryで2回cookした。manifestと全4 packageはバイト単位で一致した。両出力に共通のSHA-256は次のとおり。

| file | SHA-256（両出力一致） |
|---|---|
| manifest.json | `70f8fcac80b9095987ef8abaca5db1fbdcd515114a7043e4e26c0744ef3d4e42` |
| Cooked/model.nvpkg | `128ee0f65c687282a2096afdbee27a8898869141e5da33c8ee10c27a229477d2` |
| Cooked/model.nvpkg.img0.nvpkg | `1f9ffdea6d8488c45d36ff75f3545b6c013ff4368fff853992fca0febcbe2f9d` |
| Cooked/model.nvpkg.img1.nvpkg | `dfb2472f183df14c3d4bd03948d2c2a13ce7c8c4fabba0f7294eb8d1347ea236` |
| Cooked/model.nvpkg.img2.nvpkg | `a17c7c00d6e1397f49c48d06beb58360a164840690724efde5b3ae3c759d38cb` |

同じdogをJSON chunk・BIN chunk・bufferViewから無変換で切り出した画像3枚に分割し、buffers[0].uriとimagesのuriを書き換えた.gltfをDebugでcookした（終了コード0、1.301 s）。NVMESH entry payloadはGLB由来3,081,964 bytes、分割由来3,081,908 bytesで不一致。最初の差はpayload先頭からoffset 40（0x28、0xec / 0xb4）で、CookedMeshWireFormat.hのCookedMeshFormatV0::HeaderOffset::FileSizeに当たる。CookedMeshLoader.cppのParseCookedMeshV0（266行）がこの値を読む。

差の原因は材質の画像pathで、`Models/Generated/dog_trellis2_60k/dog_trellis2_60k.glb.img<N>.png`が外部画像の`Models/Generated/dog_trellis2_60k/image<N>.png`になる。文字列領域が189→132 bytes、8byte整列後の全長が56 bytes変わり、材質の文字列参照・FileSize・StringTableSize・頂点/index offset・PayloadHash・StringByteCountに反映される。submesh・cluster・頂点・indexの各領域はバイト単位で一致した。SourceHashはNVMESH v0に格納されず、manifestでは元sourceの構成変更により`25844229d9fac020`→`9a31bb23d0f0af6c`となる。

外部画像の.gltfはmodelだけを出力するため、切り出した3画像を同じformat・entry名で個別にtexture cookした（Debug、すべて終了コード0）。GLBの一括出力とtexture package全bytes・NVTEX payloadが3件とも一致し、SHA-256も上表のimg0/1/2と一致した。実測値・両出力のSHA-256・CLI全文は`build/GR77Accept/results.md`に記録した。

### 骨格

dog_rigged.glb（34,533,828 bytes・72,754頂点・skin 1・skin.skeleton欠落・animation 0）をDebugのnvskel形式でcookし、終了コード1となった。診断全文は次のとおり。

```text
import_report={"version":1,"kind":"skeletal","outcome":"failed","source_hash":null,"decode_status":8,"skin":{"policy":"strict","warn_dropped_weight":0.01,"fail_dropped_weight":0.25,"influence_scan":null}}
AssetCook error: skeletal glTF decode failed: status=8
```

decode_status/status=8はSkeletalGltfData.hのUnsupportedClipCount。SkeletalGltfDecode.cppの2773〜2780行で、JSON解析後のanimation 0を拒否している。ParseContainerは3097行、ResolveJsonBuffersは2818行にあり、今回の拒否はGLBコンテナ・buffer・BINの失敗ではなく、buffer解決前の既存のclip契約によるもの。skin.skeleton必須の検査は1651〜1655行にあるが、今回はそこまで到達しない。既存の契約による正しい拒否であり、この入力を通すのはG2-GR82-B4-STATIC-ROOT-FRAME128の範囲とする。

### 表示

mega-bananasを`-RequireAssets`で1枚撮り、GLB由来のバナナがテクスチャ付きで描かれるかの確認は未実行。今回の受入れではアプリを起動しないため、表示は後で確かめる。

### 未実行

- loose経路で実物GLBを読む受入れは、エンジンに実物をlooseで読む入口が無いため未実行。
- mega-bananasの撮影とGPU表示は未実行。2026-11-02のCPU検証・実packageの成功から表示の合格は推定しない。
