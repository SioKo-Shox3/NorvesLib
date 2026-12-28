# 地図の生成

`map_build.example.json` を地域に合わせてコピーし、撮影設定を用意して、リポジトリのルートから実行する。Python には NumPy と OpenCV（`cv2`）が必要。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/Map/BuildMap.ps1 -Config <設定のJSON>
```

1. 撮影では `Game.exe --scene=<scene_id> --map-capture=<capture_spec> --window-background` を起動し、終了コードが 0 であることと、`capture_dir` の `capture_manifest.json` およびタイルを確認する。撮影設定の出力先を `capture_dir` と一致させる。既存の目録とタイルを使う場合は `-SkipCapture` を付ける。
2. `terrain` の地形スペックを一時的に cook し、撮影タイルと撮影目録、`compose_options` を使って `compose_dir` に地図を合成する。`BuildMap.ps1` は設定の `region` を `compose_map.py` の `--region` に渡す。`terrain` には cook 済みの `.nvtrn` または `.nvpkg` も指定できる。
3. `asset_set` の `textures` と `raws` を cook し、`tile_textures` があれば目録に載ったタイルも cook する。`cook_dir` にパッケージと `manifest.json` を書く。一覧の `source_path` は `compose_dir` に合わせる。`cook_assets: false` の一覧は全体の cook には含まれない。

設定内の相対パスはリポジトリのルートから解決する。`-GameExe`、`-AssetCookExe`、`-Python` で実行ファイルを指定できる。撮影・合成・cook はそれぞれの入力内容の SHA-256 と出力を照合し、一致すれば飛ばす。各項目のソースの隣に生成元の記録 `<ソース>.prov.json` があれば、cook の入力に含める。この記録だけを変更しても cook をやり直す。撮影の印はシーン ID・撮影設定・Game の実行ファイルを含み、シーンの個々のアセットは含まない。アセットを変更したときは `-Force` を付ける。`-Force` は印が一致していても実行する。`-SkipCapture` と併用した場合、撮影は行わず合成と cook を実行する。

## 地図のタイルと目録

`compose_map.py` を直接実行するときは `--region` を省略できる。省略するとタイルと `map_tiles.json` を作成・更新・削除しない。前回の目録が残っていれば、新しい地図と合わない可能性があることを表示し、`compose_report.json` の `warnings` に記録する。

地域名を指定すると、原寸の地図を `z0` とし、幅と高さを半分ずつに縮めて次の段を作る。長辺が 2048 px を超える段だけを左上から正方形に区切り、`compose_dir` の下に `tiles/z{z}/{x}_{y}.png` として書く。`{z}` は段の番号、`{x}` は左からの列番号、`{y}` は上からの行番号で、いずれも 0 から数える。

書き直す前に削除するのは、前回の `map_tiles.json` にある段・列・行の番号に対応するタイルの PNG だけ。目録がない場合や、読み取れない場合、形式が正しくない場合は何も削除しない。

タイルの一辺は既定で 512 px。`compose_options` の `tile_size` に 4 以上の整数を指定すると変更できる。右端や下端で足りない部分は端の画素を複製して埋める。

合成時には各段のタイルの論理パスや表示範囲を `compose_dir/map_tiles.json` に書く。原寸の長辺が 2048 px 以下ならタイルは作らず、目録の `levels` は空の配列になる。この場合は `map_2048.png` だけで地図全体を表示できる。

## タイルと目録の cook

`Assets/AssetSets/GrasslandMap.json` では、`textures` と同じ階層にタイルの雛形を置く。別の地域で使うときは、`manifest_source_path` と `source_path` を `compose_dir` に合わせ、`logical_path` と `entry_name` の地域名を `region` に合わせる。

```json
{
  "tile_textures": {
    "manifest_source_path": "build/Map/Grassland/compose/map_tiles.json",
    "source_path": "build/Map/Grassland/compose/tiles/z{z}/{x}_{y}.png",
    "logical_path": "Assets/Maps/Grassland/z{z}/{x}_{y}.png",
    "cook_usage": "albedo",
    "package_name": "z{z}/{x}_{y}.nvpkg",
    "entry_name": "Assets/Maps/Grassland/z{z}/{x}_{y}.nvtex"
  }
}
```

`BuildMap.ps1` は目録の順に `{z}`、`{x}`、`{y}` を置き換える。置き換えた `logical_path` が目録と違う場合は処理を止める。タイルの `cook_usage` には `albedo` だけを指定できる。各タイルを BC7 sRGB で cook し、`package_root` の下に 1 枚ずつ別のパッケージとして書く。

`raws` に `map_tiles.json` の項目を加え、`entry_name` を `__raw__` にする。タイルが 0 枚でも `map_tiles.json` を Raw で cook し、`map_tiles.nvpkg` に書く。
