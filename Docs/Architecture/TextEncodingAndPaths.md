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

## 長いパスとプロセス

`Platform::ToNativePath` は UTF-8 のパスを wide に変換し、区切り文字をそろえて `GetFullPathNameW` で絶対パスにする。
通常の絶対パスに `\\?\`、UNC パスに `\\?\UNC\` を付ける。このパスを受け付ける API では、マニフェストが無くても 260 文字を
超えるファイルパスを開ける。

`PlatformProcess.h` の `GetExecutablePath` は `GetModuleFileNameW` で終端を除いて最大 32767 UTF-16 コード単位のパスを取得し、
UTF-8 で返す。`SetWorkingDirectory` は UTF-8 から変換したパスを `SetCurrentDirectoryW` に渡す。Windows の作業ディレクトリには
別の制限があり、マニフェストに `longPathAware` が無い場合は `MAX_PATH` 未満に限られる。

## 資産の論理パス

資産の論理パスは ASCII に限る。非 ASCII が現れるのはインストール先、利用者の名前、`TEMP` など実行環境のファイルパスだけとする。
AssetCook の `--logical` で非 ASCII を拒否する処理は G19-GR123-UTF8-MANIFEST で導入する。

ここで定めるのはファイルパスを扱う L2 の規則である。プロセスの ANSI コードページを UTF-8 にするマニフェストの `activeCodePage` と、
コンパイラの `/utf-8` の設定は G19-GR123-UTF8-MANIFEST で導入する。

## narrow ファイル API の検査

リポジトリの根で次を実行する。`-ListCounts` を付けると検出箇所のあるファイルと種類ごとの件数も表示する。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CheckNarrowFileApis.ps1
```

`Library/Core`、`Library/Modules`、`Game`、`Tools` の C/C++ ソースを調べる。`ThirdParty`、`build`、`out` の配下と
コメント、`#include` 行を除く。TinyEXR など `ThirdParty` 内のコードは走査対象外となる。

- `fstream` は型名を数えるため、wide のパスで開くストリームも含まれる。
- `fopen` は `fopen`、`freopen`、`_open` などの narrow CRT を数える。
- `filesystem-path` は `std::filesystem::path` または `fs::path` の非空の構築を数える。wide リテラルや `wide` / `Wide` を
  含む識別子、関数宣言の一部の形を除く。
- `filesystem-narrow-arg` はそれ以外の `std::filesystem` / `fs` 関数で、最初の引数が narrow 文字列リテラルか
  `.c_str()` を呼ぶ識別子の場合を数える。`wide` / `Wide` を含む識別子は除く。
- `win32-narrow` は対象となる Win32 ファイル・プロセス API の A 版と接尾辞なしの呼び出しを数える。

`Scripts/NarrowFileApiAllowlist.txt` は 1 行に `<相対パス> <許す件数> <理由>` を書く。パスの区切りは `/` とし、空行と
`#` で始まる行は読み飛ばす。Platform や FileStream の共通実装、wide の `std::filesystem::path` を使う既存経路、UTF-8
マニフェストを前提とする既存 AssetCook、移行範囲外に残る既存コードについて、理由と現在の件数を記録する。表に無いファイルの上限は 0 件。
上限を超えるファイルがあれば該当行がすべて表示され、終了コードは 1 になる。重複など表の形式に問題がある場合は終了コード 2 になる。
移行に合わせて許可件数を下げ、0 件になった項目は削除する。許可件数は増やさない。

検査は字句の形で判定する。引数の型や別名は解決せず、コメント記号を含む文字列やマクロの展開は判定に影響することがある。
