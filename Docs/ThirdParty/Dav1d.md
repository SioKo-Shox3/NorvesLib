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

## エンジンでの使い方

動画モジュール `NorvesModule_Video` は `VideoModuleOptions::CreateDecoder` が未指定のときに dav1d を使う。
デコーダを直接使う場合は `NorvesVideoDecoder_Dav1d` をリンクし、
[`Video/Dav1dVideoDecoder.h`](../../Library/Modules/Video/Public/Video/Dav1dVideoDecoder.h) の `CreateDav1dVideoDecoder` を呼ぶ。

対応する映像は AV1 の 10 ビット、YUV 4:2:0（I420）。幅と高さはそれぞれ 1～8192 画素で、
復号後の画像と表示領域の寸法がどちらも NVVID のヘッダと一致する必要がある。
フィルムグレインを指定した映像では、粒状の効果を適用した後の画素を返す。

動画モジュールを使う場合は `VideoModuleOptions` の `Decoder.ThreadCount` で復号スレッド数を指定する。
デコーダを直接使う場合は `VideoDecoderOptions::ThreadCount` で指定する。
既定値の `0` では論理コア数を 2 で割って小数点以下を切り捨て、1～256 の範囲に収める。
明示する場合は 1～256 を指定する。257 以上では `Open` が失敗する。

## AssetCook による復号の検査

`--kind video` と `--asset-set` の `video` は IVF から作った NVVID を読み直し、再生と同じデコーダで全フレームを復号する。
出力形式は `nvvid.v0.av1.yuv420p10`。幅と高さは IVF のヘッダから引き継ぐ。
復号スレッド数は既定の設定を使い、入力のハッシュには含めない。

各フレームの表示時刻（PTS）を NVVID の索引と順に照合し、入力終了後に取り出した分も含めて枚数を確かめる。
復号に失敗した場合や、表示順や枚数が索引と一致しない場合は、書き出す前に処理を中止する。
デコーダが入力を受け取らず、1 回再送しても受理も出力もない場合も同様に中止する。
その際、AssetCook は 0 から数えたコマ番号を表示し、終了コード 1 を返す。

### 比較用のハッシュ（golden）

動画の NVPKG には NVVID 本体を `Vid0` の 1 件だけ、無圧縮で格納する。
マニフェストの `cooked_hash` はヘッダと索引を含む NVVID 全体の FNV-1a64 を示す。

マニフェストでは動画ごとに `metadata` の中に `"frame_hashes":["<Y>:<U>:<V>", ...]` を記録する。
1 コマごとに Y・U・V 各面の FNV-1a64 を小文字の 16 進数で 16 桁ずつ書き、コロンで区切る。
配列には表示順に `frame_count` 個の文字列が並ぶ。別の資産を cook して同じマニフェストに統合しても、動画のハッシュは残る。

AssetCook `--asset-set` は動画を cook するときに `frame_hashes` の要約値を管理用の状態ファイルの `video.frame_hashes_digest` に記録する。
要約値は全コマのハッシュを表示順に並べたバイト列の FNV-1a64 である。各コマでは Y・U・V の順に、それぞれ 8 バイトを下位バイトから並べる。

再実行時にマニフェストから求めた要約値が記録と違う場合、spec に載っている動画ならその動画を焼き直す。
`frame_hashes` がない場合や書式が不正な場合も同様に焼き直す。
状態ファイルに要約値がない動画は次に spec に含めて実行したときに 1 回だけ焼き直し、要約値を記録する。

spec に載っていない動画を残す場合も、状態ファイルに要約値があれば照合する。
記録と違う場合やマニフェストから要約値を求められない場合は、動画の論理パスを表示し、package・マニフェスト・状態ファイルを何も公開せずに失敗する。

マニフェストは 1 コマあたり約 52 バイト増える（引用符を含む文字列が 52 バイト、要素間のカンマが 1 バイト）。
`--asset-set` ではこの増加分もマニフェスト全体の上限 16 MiB に含まれる。

各面の上の行から順に、有効な画素だけを左から右へ読む。行末の余白は含めない。
各標本は下位 10 ビットに値を入れ、上位 6 ビットを 0 にした 16 ビット値として下位バイトから処理する。
FNV-1a64 は面ごとに初期値 `14695981039346656037` から始める。
1 バイトずつ現在の値と排他的論理和を取り、`1099511628211` を掛けて下位 64 ビットを残す。

## AOM の公開ストリーム

先頭の 3 本で復号結果を照合できる。モノクロと 8 ビットの映像は、対応範囲外の入力を確認するために使える。
表の SHA-256 は IVF ファイル全体の値。IVF と付属の `.md5` は AOM の配布先から取得し、リポジトリには含めない。

| IVF ファイル | SHA-256 | 付属のハッシュ一覧 |
| --- | --- | --- |
| [av1-1-b10-00-quantizer-00.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b10-00-quantizer-00.ivf) | `fe6053ce4ee20a1c0ec6f7fe35db097e92ad25d8a3505598bd89162c74d7944f` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b10-00-quantizer-00.ivf.md5) |
| [av1-1-b10-00-quantizer-63.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b10-00-quantizer-63.ivf) | `39759ab77483e1d11049dc38b5f5262158fd9c3cbc9d1f82a02462fc5df30e0c` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b10-00-quantizer-63.ivf.md5) |
| [av1-1-b10-23-film_grain-50.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b10-23-film_grain-50.ivf) | `c36cf5ab6a2e9e27c212c06863759b60791e3fa681a0800b5d57fd4192ef29cb` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b10-23-film_grain-50.ivf.md5) |
| [av1-1-b10-24-monochrome.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b10-24-monochrome.ivf) | `6a1b0729305a167f10737a5375f0570139f055bcd7916df260b653ab2210adc1` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b10-24-monochrome.ivf.md5) |
| [av1-1-b8-01-size-16x16.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b8-01-size-16x16.ivf) | `8bb6d2c4bfdddca26815e4545c829c8d25ed11341a8d2858ada792e50e4f1ee9` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b8-01-size-16x16.ivf.md5) |
| [av1-1-b8-01-size-66x66.ivf](https://storage.googleapis.com/aom-test-data/av1-1-b8-01-size-66x66.ivf) | `5f9285cbc417b0457c806df9154a1898f0f9ca09066abfdfd828cb3b2ba0371b` | [.md5](https://storage.googleapis.com/aom-test-data/av1-1-b8-01-size-66x66.ivf.md5) |

付属の `.md5` は各フレームの Y・U・V をこの順につなげたバイト列に対する MD5 を 1 行ずつ記録している。
10 ビット映像では各標本を 16 ビットのリトルエンディアンで格納する。
復号したフレーム全体の MD5 を確認してから、同じバイト列を面ごとに分けて FNV-1a64 を計算し、`metadata.frame_hashes` と照合する。

libaom のライセンスは [BSD-2-Clause](https://aomedia.googlesource.com/aom/+/refs/heads/main/LICENSE) で、
特許については [AOM Patent License 1.0](https://aomedia.googlesource.com/aom/+/refs/heads/main/PATENTS) がある。

## 更新手順

1. [公式配布サイト](https://download.videolan.org/pub/videolan/dav1d/) から更新先の `.tar.xz` と `.sha256` を取得し、SHA-256 を照合してから展開する。
2. 配布物の `COPYING` と `doc/PATENTS` を `Library/ThirdParty/dav1d/` 直下に `COPYING` と `PATENTS` の名前で写す。`src/meson.build` と上記の範囲を照らし合わせ、対象ファイルを `upstream/` に写す。どのファイルも改行を含めて原本のままにする。
3. `CMakeLists.txt` の `VCS_TAG` とソース一覧、`config.h.in` と `config.asm.in` の設定を更新する。
4. `UPSTREAM.json` の `version`、`tag`、`commit`、`commitDate`、配布物の URL と SHA-256 を更新し、`COPYING`、`PATENTS`、`upstream/` 全件の `path`、`size`、`sha256` を記録し直す。
