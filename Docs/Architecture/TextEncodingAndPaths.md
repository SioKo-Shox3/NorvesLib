# 文字コードとファイルパス

## 内部の文字列と Win32 境界

NorvesLib 内の文字列とファイルパスは UTF-8 の `Container::String` で扱う。`UNICODE` は定義せず、Win32 の境界では `PlatformString.h` の
`Platform::Utf8ToWide` で UTF-16 に変換して W 版の API に渡す。Win32 から受け取った UTF-16 は `Platform::WideToUtf8` で UTF-8 に戻す。
UTF-8 の変換は `MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS)`、逆変換は `WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS)`
を使う。不正な入力は変換エラーとして扱う。

新規コードではファイル操作に `PlatformFile.h` の関数または `FileStream` を使う。`std::filesystem` と narrow のファイル API は
新たに使わない。既存の `std::filesystem::path` に UTF-8 のパスを渡す必要がある場合は、変換後の wide 文字列から組み立てる。

- ファイルを開くときは `OpenFileUtf8` または `FileStream::Open` を使う。全体の読み込みには `ReadFileBytes`、原子的な書き込みには
  `WriteFileAtomic` を使う。
- ファイルやディレクトリの存在確認には `FileExists` と `DirectoryExists`、ディレクトリの作成には `CreateDirectories`、既存ファイルを
  置き換える移動には `MoveFileReplace` を使う。
- 資産の読み込み、ログのローテーション、描画データとシェーダー、スクリプト、glTF、統計トレース、Game の起動処理でも、OS に渡すパスは
  Platform の関数や UTF-8 から変換した wide のパスを経由する。

## UTF-8 のパス操作

呼び出し側で UTF-8 のパスを扱うときは、`std::filesystem` を使わずに `PlatformFile.h` の関数で組み立てる。

- `GetAbsolutePath` は UTF-8 の絶対パスを返す。入力にデバイスの前置きがあれば保つ。
- `IsAbsolutePath` はパスが絶対パスかを判定する。
- `GetParentPath` は根の表記を保ち、末尾の要素を取り除く。
- `JoinPath` は基準パスと子パスをつなぐ。子が区切り文字やドライブ指定で始まる場合は子を返す。
- `NormalizePathLexically` は区切り文字と `.`、`..` を字面で整理する。
- `PathExists` はファイルまたはディレクトリの存在を調べる。

## 実行ファイルのマニフェスト

Game と AssetCook は `Library/Core/Resources/NorvesApp.manifest` を 1 ファイルで共有して埋め込む。マニフェストは
`activeCodePage` = `UTF-8`、`longPathAware` = `true`、Windows 10・11 の `supportedOS`、`requestedExecutionLevel` = `asInvoker` を持つ。
プロセスの ANSI コードページが UTF-8 になり、`main` の `argv` と narrow の CRT・Win32 API が UTF-8 で動く。

DPI の要素(`dpiAware`・`dpiAwareness`)は書かない。Per-Monitor V2 は `WindowsEntryPoint` が実行の最初に
`SetProcessDpiAwarenessContext` で決めており、マニフェストにも書くとその呼び出しが失敗する。

埋め込みは根の `CMakeLists.txt` の `norves_apply_app_manifest(<target>)` で行う。MSVC のときだけマニフェストをターゲットのソースに加え、
リンカーが作る UAC の断片は `/MANIFESTUAC:NO` で止めて、実行の権限をマニフェストの `trustInfo` の 1 か所で決める。
呼び出しは Game と AssetCook にあり、ImpostorBaker と ThirdParty には付けない。ターゲットの属性 `NORVES_SKIP_APP_MANIFEST` を
関数の呼び出しより前に真にすると、そのターゲットは飛ばす。

対象の OS は Windows 10 1903 以降(`activeCodePage` が効く版)とする。それより前の版では `activeCodePage` が無視されるが、
Core と Game は Win32 の境界で wide へ変える規則(この文書の前半)で非 ASCII のパスでも動く。narrow のファイル API を残す
AssetCook(`Scripts/NarrowFileApiAllowlist.txt` の AssetCook の区分)はマニフェストに頼るので、その版では非 ASCII のパスを扱えない。

## 長いパスとプロセス

`Platform::ToNativePath` は UTF-8 のパスを wide に変換する。UTF-16 で `MAX_PATH` 未満の入力は区切り文字をそろえ、
`GetFullPathNameW` に渡して絶対化する。`MAX_PATH` 以上の通常の入力は字面で絶対化する。相対パスは現在のディレクトリと
結合し、ドライブ相対パスなら指定ドライブの現在のディレクトリを基準にする。区切り文字、`.`、`..` を整理し、末尾の
`.` と空白は Win32 の規則に従って処理する。長い入力はそのまま `GetFullPathNameW` に渡さず、`NUL` などの予約デバイス名を
写像しない。

通常の絶対パスには `\\?\`、UNC パスには `\\?\UNC\` を付ける。長いパスに正規のデバイスの前置きが付いていればそのまま使う。
この形式を受け付ける API では、マニフェストが無くても `MAX_PATH` を超えるファイルパスを開ける。

`PlatformProcess.h` の `GetExecutablePath` は `GetModuleFileNameW` で終端を除いて最大 32767 UTF-16 コード単位のパスを取得し、
UTF-8 で返す。`SetWorkingDirectory` は UTF-8 から変換したパスを `SetCurrentDirectoryW` に渡す。長さの制限で設定できない場合は
`GetShortPathNameW` で 8.3 形式の短いパスを取得して設定し直す。マニフェストの `longPathAware` が効いていない場合
(マニフェストを付けない実行ファイルや、OS 側で長いパスが無効のとき)に、ボリュームに短い名前がなくて長さの制限に
収まらなければ `ERROR_FILENAME_EXCED_RANGE` で失敗する。
`AppLauncher` は設定に失敗すると Win32 のエラーコードとパスをログに残して起動を止める。

## ログファイル

ファイル出力の初期化時に `GetAbsolutePath` でログのパスを絶対化し、成功したパスを以後の出力に使う。
ローテーションのバックアップは元のログと同じディレクトリに置く。現在のログをバックアップへ移せなかった場合は、
元のログを切り詰めず追記モードで開き直す。

## glTF の native path

glTF の既存の native path 層は `Tools/AssetCook` と共有し、Windows では wide を保持する `std::filesystem::path` でパスを組み立てる。
UTF-8 の `Container::String` との相互変換は、`Resource/GltfNativePath.h` の `MakeNativeSourcePath` と
`NativeSourcePathToUtf8` に集約する。外部バッファとインポート設定のファイルは `FileStream` で開く。

## 資産の論理パス

資産の論理パスは ASCII に限る。非 ASCII が現れるのはインストール先、利用者の名前、`TEMP` など実行環境のファイルパスだけとする。
AssetCook は `--logical` の値に 0x80 以上のバイトがあれば、引数の解析で理由を出して拒否する。`--input`・`--out`・`--manifest` などの
実行環境のファイルパスは非 ASCII を受け付ける。

MSVC の `/utf-8` は `Library/Core/CMakeLists.txt` で Core に PUBLIC で付ける 1 か所だけとし、Core をリンクする NorvesLib の
全ターゲット(Modules・Game・Tools)に届ける。ThirdParty は Core をリンクしないので付かない。

## narrow ファイル API の検査

リポジトリの根で次を実行する。`-ListCounts` を付けると検出箇所のあるファイルと種類ごとの件数も表示する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CheckNarrowFileApis.ps1
```

`Library/Core`、`Library/Modules`、`Game`、`Tools` の C/C++ ソースを調べる。`ThirdParty`、`build`、`out` の配下と
コメント、`#include` 行を除く。TinyEXR など `ThirdParty` 内のコードは走査対象外となる。

- `fstream` は型名を数えるため、wide のパスで開くストリームも含まれる。
- `fopen` は `fopen`、`freopen`、`_open` などの narrow CRT を数える。
- `filesystem-path` は `std::filesystem::path` または `fs::path` の非空の直接初期化を数える。wide リテラルや `wide` / `Wide` を
  含む識別子、関数宣言の一部の形を除く。
- `filesystem-path-copy` は同じ型の `=` によるコピー初期化を数える。対象は通常または `u8` の文字列リテラル、
  大文字・数字・アンダースコアだけのマクロ名、末尾が `.c_str()`、`.data()`、`.string()` の識別子を起点とするメンバー呼び出し。
  `wide` / `Wide` を含む右辺の識別子は除く。
- `filesystem-narrow-arg` はそれ以外の `std::filesystem` / `fs` 関数で、最初の引数が narrow 文字列リテラルか
  `.c_str()` を呼ぶ識別子の場合を数える。`wide` / `Wide` を含む識別子は除く。
- `win32-narrow` は対象となる Win32 ファイル・プロセス API の A 版と接尾辞なしの呼び出しを数える。

`Scripts/NarrowFileApiAllowlist.txt` は 1 行に `<相対パス> <許す件数> <理由>` を書く。パスの区切りは `/` とし、空行と
`#` で始まる行は読み飛ばす。Platform と FileStream の共通実装、wide のパスで開く既存のストリーム、AssetCook の既存コード、
移行範囲外の既存コードの順に区分を設け、理由と現在の件数を記録する。表に無いファイルの上限は 0 件。
上限内なら終了コードは 0 になる。上限を超えるファイルがあれば該当行がすべて表示され、終了コードは 1 になる。
重複など表の読み込みに問題がある場合は終了コード 2 になる。
移行に合わせて許可件数を下げ、0 件になった項目は削除する。許可件数は増やさない。

検査は字句の形で判定する。引数の型や別名を解決しないため、変数を直接代入する形や関数の戻り値などの narrow な式は取りこぼし得る。
コメント記号を含む文字列やマクロの展開も判定に影響することがある。
