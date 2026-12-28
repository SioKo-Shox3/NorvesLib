# dav1d 1.5.5

## 出所とライセンス

AV1 映像の復号に [VideoLAN の dav1d 1.5.5](https://download.videolan.org/pub/videolan/dav1d/1.5.5/) を使う。
タグ `1.5.5` は commit [`6c7bee685677fd997a431302be4fea8ea4017606`](https://code.videolan.org/videolan/dav1d/-/commit/6c7bee685677fd997a431302be4fea8ea4017606) に対応する。
配布物の URL と SHA-256、取り込んだ各ファイルのパス、サイズ、SHA-256 は
[`Library/ThirdParty/dav1d/UPSTREAM.json`](../../Library/ThirdParty/dav1d/UPSTREAM.json) に記録している。

ライセンスは BSD-2-Clause で、許諾文は [`COPYING`](../../Library/ThirdParty/dav1d/COPYING) にある。
[`src/ext/x86/x86inc.asm`](../../Library/ThirdParty/dav1d/upstream/src/ext/x86/x86inc.asm) だけは ISC で、ファイル冒頭に x264 project の著作権表示と許諾文がある。

AV1 の特許には別途 [Alliance for Open Media（AOM）Patent License 1.0](https://aomedia.org/license/patent-license/) がある。
ソースコードで配布するときは、実装を含むソースの直下に許諾文を置く（第 1.2.1 項 a）。
バイナリで配布するときは、付属の文書や法的通知などに許諾文を含める（第 1.2.1 項 b）。

## 1.5.5 を選んだ理由

取り込み時に公式配布サイトの [`last/`](https://download.videolan.org/pub/videolan/dav1d/last/) が指していたのは 1.5.5 だった。
1.5.5 には MSVC 用の `stdatomic.h` が付属するため、実験的なコンパイルオプション `/experimental:c11atomics` を使わずにビルドできる。
1.6.0 では並列処理の仕組みを作り直したばかりだったため、1.5.5 を採用した。

## 既知の問題

**利用側は `dav1d_default_settings` の呼び出し後、`dav1d_open` の前に `max_frame_delay = 1` を設定する。**
1.5.5 では `Dav1dSettings::max_frame_delay` が 1 以外で複数のフレームを並列に復号しているとき、復号エラーが起きると待ちが終わらなくなることがある。
上流では [commit `2a0775c`](https://code.videolan.org/videolan/dav1d/-/commit/2a0775ca5ea055450bdfbfe81758a3c9e001f58a) で修正し、1.6.0 に取り込んだ。
同梱した 1.5.5 は原本のままなので、フレーム間の並列処理を無効にしてこの問題を避ける。
フレーム内の並列処理には `n_threads` で複数のスレッドを指定できる。

## 取り込んだ範囲

`Library/ThirdParty/dav1d/` 直下に `COPYING` と [`PATENTS`](../../Library/ThirdParty/dav1d/PATENTS) を置いた。
`PATENTS` は配布物の `doc/PATENTS` にある AOM の特許許諾文をそのまま写したもの。
次のファイルは配布物と同じ階層で `upstream/` に収めた。

- `include/` の `vcs_version.h.in`、`common/` と `dav1d/` のヘッダ、`compat/msvc/stdatomic.h`
- `src/` 直下の C ソースとヘッダ、Windows のスレッド処理を実装する `src/win32/thread.c`
- `src/x86/` の `cpu.c`、ヘッダ、アセンブリと、これらのアセンブリが読み込む `src/ext/x86/x86inc.asm`

ほかの CPU 向けの実装、Meson のビルド定義、ツール、試験、サンプルは含めない。

## ビルド設定

Windows x86-64 向けに CMake で静的ライブラリ `NorvesThirdParty_Dav1d` を作る。
共通の C ソースは 1 回、画素の格納幅に依存するソースは `BITDEPTH=8` と `BITDEPTH=16` でそれぞれ 1 回、C11 でコンパイルする。
全構成で `CONFIG_LOG=0` としてログを無効にし、`TRIM_DSP_FUNCTIONS=0` として C の処理を残す。

利用側に公開するヘッダの検索先は `upstream/include` だけで、`#include <dav1d/dav1d.h>` で API を使える。
CMake がビルド先に生成する `config.h` と `vcs_version.h` はライブラリ内部だけで使う。
MSVC は同梱の `include/compat/msvc/stdatomic.h`、clang-cl は Clang の `stdatomic.h` を使う。
どちらも第三者コードの警告を `/w` で抑える。

### x86-64 アセンブリ

`NORVES_DAV1D_ENABLE_ASM` の既定値は `OFF` で、NASM を探さず C だけでビルドする。
アセンブリを使うには NASM 2.14 以上を用意し、リポジトリのルートで次のコマンドを実行する。

```sh
cmake -S . -B build -DNORVES_DAV1D_ENABLE_ASM=ON
cmake --build build --config RelWithDebInfo --target NorvesThirdParty_Dav1d
```

NASM が PATH にない場合は、最初のコマンドに `-DNORVES_DAV1D_NASM_EXECUTABLE=C:/Tools/nasm/nasm.exe` のように実行ファイルの場所を指定する。
NASM が見つからないか、バージョンが不明または 2.14 未満のときは、CMake が警告を出して C だけでビルドを続ける。
NASM 2.14 以上が見つかると `HAVE_ASM=1` とし、`nasm -f win64` で生成した 47 個のオブジェクトを同じ静的ライブラリに収める。

## 更新手順

1. [公式配布サイト](https://download.videolan.org/pub/videolan/dav1d/) から更新先の `.tar.xz` と `.sha256` を取得し、SHA-256 を照合してから展開する。
2. 配布物の `COPYING` と `doc/PATENTS` を `Library/ThirdParty/dav1d/` 直下に `COPYING` と `PATENTS` の名前で写す。`src/meson.build` と上記の範囲を照らし合わせ、対象ファイルを `upstream/` に写す。どのファイルも改行を含めて原本のままにする。
3. `CMakeLists.txt` の `VCS_TAG` とソース一覧、`config.h.in` と `config.asm.in` の設定を更新する。
4. `UPSTREAM.json` の `version`、`tag`、`commit`、`commitDate`、配布物の URL と SHA-256 を更新し、`COPYING`、`PATENTS`、`upstream/` 全件の `path`、`size`、`sha256` を記録し直す。
