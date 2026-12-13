# AngelScript 2.38.0

NorvesLib vendors the AngelScript 2.38.0 core as an offline static dependency.

- Primary archive: `https://www.angelcode.com/angelscript/sdk/files/angelscript_2.38.0.zip`
- Archive size: `2060096` bytes
- Archive SHA-256: `B33B5DBCDA10317EF67D628353D83246984CE6FCAC102D4DC2AED121EBA52E6F`
- Upstream cross-reference: tag `v2.38.0`, commit `0601da029d846a658bf23f2888e953a45a94450a`
- Commit archive SHA-256: `0c2ed8bfa0bb3ace32efa842ac96ed605d6ad96bb35d8952a4e4c3acae8004bc`
- License: zlib; the original license text is retained in `Library/ThirdParty/angelscript/LICENSE`.

`Library/ThirdParty/angelscript/upstream/` には AngelScript core のヘッダとソースを収録する。`add_on/` には同じ公式 zip の `sdk/add_on/` から `scriptstdstring`、`scriptarray`、`scriptdictionary`、`scriptmath`、`scripthelper` の 5 つだけを無改変で収録し、`NorvesThirdParty_AngelScript` に含めてビルドする。`scripthelper` が参照するヘッダ `autowrapper/aswrappedcall.h` も、同じ zip から無改変で収録する。`autowrapper` の生成器は収録しない。`UPSTREAM.json` は `upstream/` と `add_on/` の各ファイルのサイズと SHA-256 を記録する。

The Norves wrapper target is `NorvesThirdParty_AngelScript`. It builds statically and enables MASM for the official x64 MSVC call-function assembly source. Normal CMake configure and build never fetch AngelScript from the network.
