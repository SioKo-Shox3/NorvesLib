# Assets/AssetSets/ の一覧（"cook_assets": true のもの）から、テクスチャを用途別に NVTEX（BC7・BC5・BC4・R16・RGBA8）へ、
# モデル（glTF）を NVMESH（既定は LOD の階層を持つ v1）へ焼いて build/CookedAssets/ へ書く。CMake の対象 CookAssets から呼ぶ。
# -IncludeEnvironment を付けると、一覧の後で起動画面の環境マップも焼く。全体を焼くときに省けば、環境の行はマニフェストに載らない。
# -OnlyLogicalPath で対象を絞るときは、登録済みの環境マップも一覧の項目と同じように扱う。
# 一覧の "textures"（必須）の各項目には cook_usage（albedo|normal|orm|single|height16）か format のどちらか一方を指定する。
# CPU で画素を読む画像には "format": "nvtex.v0.rgba8.linear" を指定し、source_path の 1 枚を非圧縮で焼く。
# このときは -Quality を指定しても AssetCook に --usage・--quality・--flip-normal-y を渡さない。
# normal は "flip_normal_y": true で入力の法線の Y を反転する（OpenGL の向きの入力を DirectX の向きへ）。
# orm は orm_ao・orm_roughness・orm_metallic の別々の元画像か、
# source_path の詰め済みの1枚（glTF の ARM。R=AO・G=粗さ・B=メタリック）のどちらか。
# 一覧の "models"（省略可）の各項目は logical_path・source_path・package_name・entry_name・format（省略時は NVMESH v1）と、
# 変更の検出に含める "extra_sources"（glTF が読む .bin など。省略可）と、フォールバックの段の三角形数の目標の下限
# "fallback_min_triangles"（省略可。小さなメッシュで根の段までの粗さが影・RT の形を崩すときに上げる）と、
# 根のクラスタ数の上限 "dag_root_max_clusters"（省略可。1 以上なら、根がこの数以下のクラスタになるまで簡略化を続ける）と、
# glTF を読まずにメッシュを作らせる "generate"（省略可。displaced-sphere は source_path の高さマップで変位した
# 起動画面の大きな球。仕様は Library/Core/Public/Rendering/MegaGeometry/StartupBigSphereSpec.h。terrain-tile:<x>,<z> は
# 荒野の手続きの地形の区画、terrain-tile:dem:<x>,<z> は DEM の格子の区画で、source_path が格子の記述（height.json）、
# extra_sources が格子のファイルと区画の割り方のヘッダ。一覧の DEM の項目は Scripts/Terrain/WriteTerrainAssetSet.py が書く。
# terrain-tile:nvtrn:<x>,<z>・terrain-tile:nvtrn:outer:<x>,<z> は近景・外周の区画、
# terrain-tile:nvtrn:hole-lid:<id> は指定した穴を塞ぐ蓋のメッシュを焼く。<id> は 1〜4294967295 の 10 進整数。
# 区画と蓋は source_path に地形スペックか .nvtrn を指定し、extra_sources に高さ入力と高さ場のヘッダを入れる）を持つ。
# 一覧の "worlds"（省略可）の各項目は logical_path・source_path・package_name・entry_name と、
# format（省略時は nvtrn.v0.height16）・variant（省略時は一覧の default_variant）を持つ。
# nvtrn.v0.height16 は地形を NVTRN へ焼き、地形のスペックと height_source.path の高さ入力を変更の検出に含める。
# 地形に保護領域があるときは、マニフェストの地形の行に続けて保護領域の一覧（<論理パス>.protection.json）を 1 行載せる。
# nvgfld.v0 は草の配置を NVGFLD へ焼き、配置・種別表と、地形スペック・高さ入力か配置用の PNG 群を変更の検出に含める。
# nvsct.v0.inst16 は散布を NVSCT へ焼き、散布・地形のスペックと高さ入力を変更の検出に含める。
# 地形・草の場・散布が地形スペックを読むときは、ペイントと穴の PNG も変更の検出に含める。
# recipe.paint[].path の後に holes.items[] で shape が png の項目の path をそれぞれの配列順に加え、ファイルが無ければ止める。
# 地形スペックから草の場・散布を焼くときはクッカー内で NVTRN を作るため、worlds の項目の並び順に依存しない。
#
# 差分クック: 元のファイル・一覧の項目・共通設定・品質の内容から印を求め、変わらないものは前回の結果を使う。
# 主な入力の隣に生成元の記録 <ソース>.prov.json があれば、その内容も印に含める。generate のあるモデルも同じ。
# orm に別々の元画像を使う場合は、ao・roughness・metallic・occlusion の順で最初に指定のある画像を主な入力とする。
# generate のないモデルでは、ソースの隣に取り込み設定 <ソース>.import.json があれば、その内容も印に含める。
# 地形（モデルの generate が terrain-tile: で始まる項目）の印は exe を含まず、崖の細部の版と地形の経路のソースの内容を含む。
# NVTRN の区画と蓋の印には、高さ入力や NVTRN の生成と読み取りに使うソースに加え、
# TerrainLayers 直下の .cpp と .h をすべて含める。TerrainMasks.cpp と TerrainMasks.h もそれぞれ存在すれば加える。
# これらのファイルを追加・変更・削除すると印が変わる。
# それ以外の印は AssetCook の exe の内容を含む。一覧外のソースやビルド設定・コンパイラの変更による出力差は
# ReferenceCheck.py --cook-coverage の代表区画の焼き比べで検出する。
# <RuntimeRoot>/.cookstate/ の stamp は今の exe による旧形式の印で、旧スクリプトとの互換用に残す。
# 地形だけに持つ terrain_stamp が地形用の印。これが無く stamp が一致するときは、焼かずに terrain_stamp を追加して移行する。
# terrain_stamp があるのに不一致なら焼き直す。移行した実行は COOK_ASSETS terrain_stamp_migrated=<件数> を出す。
# 地形を実際に焼く前に、exe が地形のソース一覧のどのファイルよりも古くないことを求める。
# 古ければ AssetCook のビルドし直しを求めて止める（飛ばし・移行・-CheckStamps には適用しない）。
# 元画像が無い項目は飛ばし、"COOK_ASSETS missing=<path>" を出す（クックの失敗にはしない）。
#
# 対象を絞る: -OnlyLogicalPath（ワイルドカード可。論理パスと -like で照合）に合う項目を焼く（印が同じなら飛ばす。-Force で焼き直す）。
# 状態ファイルの前回の項目と出力パッケージ・論理パス・種類・変種を照合し、違いがあれば印が同じでも焼き直す。
# 対象外の項目が既存の manifest.json にあれば、その項目の行と、そこから作った埋め込み画像・衝突形状・拡散照度・鏡面のプリフィルタの行を引き継ぐ。
# パッケージにも状態にも触れない。
# 既存のマニフェストに無い対象外の項目は COOK_ASSETS cooked_missing_untargeted=<論理パス> を出し、対象と同じ手順で処理して加える。
# 未登録の対象外項目を焼けなければ COOK_ASSETS failed_missing_untargeted=<論理パス> を出し、missing_entries に数えて、マニフェストに載せずに続ける。
# manifest.json 自体が無ければ失敗する（先に全体をクックする）。
#
# 印だけ照らす: -CheckStamps は焼かず、-OnlyLogicalPath に合う項目ごとに今の入力から印を求めて状態の印と比べ、
# "COOK_STAMP logical=<論理パス> package=<パッケージ> status=<match|stale|state_missing|state_invalid|package_missing>" を出す
# （マニフェストもパッケージも状態も書かない。-OnlyLogicalPath が要る）。
# 地形は terrain_stamp があればそれと比較し、無ければ stamp と比較する（match なら移行可能。確認だけでは移行しない）。
# 対象に地形があれば印の元を 1 回だけ COOK_STAMP_TERRAIN cliff_detail_version=<版> sources_sha256=<一覧の印> sources=<数> と、
# ファイルごとの COOK_STAMP_TERRAIN_SOURCE path=<リポジトリ相対パス> sha256=<印> で出す。
#
# 出力: <RuntimeRoot>/manifest.json（全項目を集めたマニフェスト）と、一覧の package_root 以下の .nvpkg。
# 標準出力の最後の行: COOK_ASSETS cooked=<焼いた数> skipped=<前回のまま使った数>
# 終了コード: クックまで通れば0、一覧の誤り・AssetCook の失敗は1。
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$AssetCookExe,

    # 一覧（*.json）を探すディレクトリ
    [string]$SpecDir = "Assets/AssetSets",

    # 焼いた NVTEX とマニフェストの出力先
    [string]$RuntimeRoot = "build/CookedAssets",

    # BC7 の品質（fast|normal|best）。環境マップにも --quality として渡す。空なら AssetCook の既定
    [string]$Quality = "",

    # 焼く項目の論理パス（"Assets/" を除いた形。ワイルドカード可）。空なら全項目
    [string[]]$OnlyLogicalPath = @(),

    # 印が同じでも対象の項目を焼き直す（-OnlyLogicalPath と併せて使う）
    [switch]$Force,

    # 焼かずに、対象の項目の印を今の入力と照らして出す（-OnlyLogicalPath と併せて使う）
    [switch]$CheckStamps,

    # 付けたときは DEM の区画を焼いても接地用の高さ格子を書かない（作業者ごとの置き場で並列に焼き、後で共有の置き場で 1 回書くとき）
    [switch]$SkipPlacementGround,

    # 起動画面の環境マップを焼いてマニフェストに加える（既定では一覧の項目だけを焼く）
    [switch]$IncludeEnvironment
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$ValidUsages = @("albedo", "normal", "orm", "single", "height16")
$ValidTextureFormats = @("nvtex.v0.rgba8.linear")
# orm_occlusion は A に詰める照明用の遮蔽（省略可。R の AO を地形の層の混ぜの高さに使う材質が、遮蔽だけを別の値にする）
$OrmSourceKeys = @("orm_ao", "orm_roughness", "orm_metallic", "orm_occlusion")
$OrmArguments = @{ orm_ao = "--orm-ao"; orm_roughness = "--orm-roughness"; orm_metallic = "--orm-metallic";
    orm_occlusion = "--orm-occlusion" }

# 地形生成・崖・DEM・DAG/簡略化・クラスタ化・NVMESH/パッケージ/マニフェストの値と形式、入力の読み取りを含む。
# SingleAssetCook は崖の切り替えと要求の既定値も含める。meshoptimizer は呼び出し先の取り漏れを避け、上流のソース全体を名前順で固定する。
# Main の引数の配線・検査、CookOutputPackage の検証、glTF/リグ/VFX/音/テクスチャ専用の処理、ビルド設定は含めない。
# 一覧外やコンパイラの変更は ReferenceCheck.py --cook-coverage の代表区画の焼き比べで検出する。
$TerrainStampSourcePaths = @(
    "Tools/AssetCook/SingleAssetCook.cpp",
    "Tools/AssetCook/SingleAssetCook.h",
    "Tools/AssetCook/AssetCookLegacyOptions.h",
    "Tools/AssetCook/MeshCooker.cpp",
    "Tools/AssetCook/MeshCooker.h",
    "Tools/AssetCook/TerrainCliffDetail.cpp",
    "Tools/AssetCook/TerrainCliffDetail.h",
    "Tools/AssetCook/TerrainCliffCarveBattleship.h",
    "Tools/AssetCook/TerrainCliffShelfBattleship.h",
    "Tools/AssetCook/CookMeshDag.cpp",
    "Tools/AssetCook/CookMeshDag.h",
    "Tools/AssetCook/CookMeshOptimizer.cpp",
    "Tools/AssetCook/CookMeshOptimizer.h",
    "Tools/AssetCook/Sha256Digest.cpp",
    "Tools/AssetCook/Sha256Digest.h",
    "Tools/AssetCook/AssetCookOutput.cpp",
    "Tools/AssetCook/AssetCookOutput.h",
    "Library/Core/Public/Rendering/Terrain/TerrainHeightField.h",
    "Library/Core/Private/Rendering/Terrain/TerrainHeightField.cpp",
    "Library/Core/Public/Rendering/MegaGeometry/MeshClusterizer.h",
    "Library/Core/Private/Rendering/MegaGeometry/MeshClusterizer.cpp",
    "Library/Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h",
    "Library/Core/Public/Asset/CookedMeshFormat.h",
    "Library/Core/Public/Asset/CookedMeshWireFormat.h",
    "Library/Core/Public/Asset/CookedMaterialFormat.h",
    "Library/Core/Private/Asset/CookedMeshLoader.cpp",
    "Library/Core/Private/Asset/CookedMeshWireValidation.cpp",
    "Library/Core/Private/Asset/CookedMeshWireValidation.h",
    "Library/Core/Public/Asset/AssetPackageFormat.h",
    "Library/Core/Public/FileStream/Package.h",
    "Library/Core/Private/FileStream/Package.cpp",
    "Library/Core/Public/Asset/AssetFileReader.h",
    "Library/Core/Private/Asset/AssetFileReader.cpp",
    "Library/Core/Public/Asset/AssetReadRequest.h",
    "Library/Core/Public/Asset/AssetPath.h",
    "Library/Core/Private/Asset/AssetPath.cpp",
    "Library/Core/Public/Asset/AssetBlob.h",
    "Library/Core/Private/Asset/AssetBlob.cpp",
    "Library/Core/Public/FileStream/FileStream.h",
    "Library/Core/Private/FileStream/FileStream.cpp",
    "Library/Core/Public/FileStream/IFileStream.h",
    "Library/Core/Public/Text/JsonDocument.h",
    "Library/Core/Private/Text/JsonDocument.cpp",
    "Library/Core/Private/Text/JsonUnicodeScalar.h",
    "Library/Core/Private/Text/UnicodeText.h",
    "Library/ThirdParty/meshoptimizer/upstream/allocator.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/clusterizer.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/indexanalyzer.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/indexcodec.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/indexgenerator.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/meshletcodec.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/meshletutils.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/meshoptimizer.h",
    "Library/ThirdParty/meshoptimizer/upstream/opacitymap.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/overdrawoptimizer.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/partition.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/quantization.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/rasterizer.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/remesher.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/simplifier.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/spatialorder.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/stripifier.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/tangentspace.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/vcacheoptimizer.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/vertexcodec.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/vertexfilter.cpp",
    "Library/ThirdParty/meshoptimizer/upstream/vfetchoptimizer.cpp"
)
# NVTRN の区画と蓋だけに加える。地形スペックの高さ入力から NVTRN を作り、高さ場へ戻す経路を変更検出に含める。
# 以下のファイルは必須。EXR の読み取りと地形の層に使うソース、存在する TerrainMasks.cpp と TerrainMasks.h は実行時に追加する。
$NvtrnTerrainStampSourcePaths = @(
    "Tools/AssetCook/HeightfieldImport.cpp",
    "Tools/AssetCook/HeightfieldImport.h",
    "Tools/AssetCook/TerrainCooker.cpp",
    "Tools/AssetCook/TerrainCooker.h",
    "Tools/AssetCook/TerrainSpec.cpp",
    "Tools/AssetCook/TerrainSpec.h",
    "Tools/AssetCook/TextureCooker.cpp",
    "Tools/AssetCook/TextureCooker.h",
    "Library/Core/Public/Asset/CookedTerrainFormat.h",
    "Library/Core/Private/Asset/CookedTerrainLoader.cpp",
    "Library/Core/Private/Asset/CookedTerrainWriter.cpp",
    "Library/Core/Public/Asset/CookedTextureFormat.h",
    "Library/Core/Private/Asset/CookedTextureLoader.cpp",
    "Library/ThirdParty/stb/stb_image.h",
    "Library/ThirdParty/stb/stb_image_impl.cpp",
    "Library/ThirdParty/tinyexr/include/exr.h",
    "Library/ThirdParty/tinyexr/deps/zstd/tinyexr_zstd.c",
    "Library/ThirdParty/tinyexr/deps/zstd/tinyexr_zstd.h"
)
$NvtrnTerrainSourcesInitialized = $false
$TerrainStampInputs = $null
$TerrainCookExecutableChecked = $false
$NvtrnTerrainCookExecutableChecked = $false

function Resolve-RepoPath {
    param([string]$Path)

    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }

    return [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $Path))
}

# NVTRN の区画か蓋の印を初めて求めるときに、EXR と TerrainLayers のソースをフォルダごとに名前順で追加する。
# 続いて TerrainMasks のファイルを .cpp、.h の順に確認する。
function Initialize-NvtrnTerrainStampSources {
    if ($script:NvtrnTerrainSourcesInitialized) {
        return
    }

    $relativeDir = "Library/ThirdParty/tinyexr/src"
    $sourceFiles = @(Get-ChildItem -LiteralPath (Resolve-RepoPath $relativeDir) -File |
        Where-Object { $_.Extension -in @(".c", ".h", ".inc") } | Sort-Object -Property Name)
    if ($sourceFiles.Count -eq 0) {
        throw "NVTRN の変更の検出に使う EXR のソースが見つかりません: $relativeDir"
    }
    foreach ($sourceFile in $sourceFiles) {
        $script:NvtrnTerrainStampSourcePaths += "$relativeDir/$($sourceFile.Name)"
    }

    $relativeDir = "Tools/AssetCook/TerrainLayers"
    $layerDir = Resolve-RepoPath $relativeDir
    if (-not (Test-Path -LiteralPath $layerDir -PathType Container)) {
        throw "地形の層のソースを収めたフォルダ $relativeDir が見つかりません。"
    }
    $sourceFiles = @(Get-ChildItem -LiteralPath $layerDir -File |
        Where-Object { $_.Extension -in @(".cpp", ".h") } | Sort-Object -Property Name)
    if ($sourceFiles.Count -eq 0) {
        throw "$relativeDir 直下に地形の層のソース（.cpp または .h）が見つかりません。"
    }
    foreach ($sourceFile in $sourceFiles) {
        $script:NvtrnTerrainStampSourcePaths += "$relativeDir/$($sourceFile.Name)"
    }

    # 削除も印の変化として検出するため、存在しないファイルは一覧に加えない。
    foreach ($maskPath in @("Tools/AssetCook/TerrainMasks.cpp", "Tools/AssetCook/TerrainMasks.h")) {
        if (Test-Path -LiteralPath (Resolve-RepoPath $maskPath) -PathType Leaf) {
            $script:NvtrnTerrainStampSourcePaths += $maskPath
        }
    }
    $script:NvtrnTerrainSourcesInitialized = $true
}

function Test-PropertyExists {
    param([object]$Object, [string]$Name)

    return ($null -ne $Object) -and ($Object.PSObject.Properties.Name -contains $Name)
}

function Get-StringField {
    param([object]$Object, [string]$Name, [string]$Context)

    if (-not (Test-PropertyExists -Object $Object -Name $Name)) {
        throw "$Context に必須の項目がありません: $Name"
    }

    $value = $Object.PSObject.Properties[$Name].Value
    if (($value -isnot [string]) -or [string]::IsNullOrWhiteSpace($value)) {
        throw "$Context の $Name は空でない文字列にしてください"
    }

    return $value
}

# 変更の検出に使う PNG のパスを、ペイント、穴の順に、それぞれの配列に書かれた順で返す。
function Get-TerrainImageStampTexts
{
    param([object]$TerrainSpec, [string]$TerrainSpecPath, [string]$Context)

    # Tools/AssetCook/TerrainLayers/TerrainSpecInput.cpp の ReadSpecPath と同じく、
    # 相対パスは地形スペックがあるフォルダを基準に解決する。
    # 印にはリポジトリからの相対パスを使い、別のドライブなどで相対化できないときは絶対パスを使う。
    $specDirectory = Split-Path -Parent $TerrainSpecPath
    $repoUri = [System.Uri]::new($RepoRoot + [System.IO.Path]::DirectorySeparatorChar)
    $resolveImagePath =
    {
        param([object]$Item, [string]$ItemContext)

        if (($null -eq $Item) -or ($null -eq $Item.PSObject.Properties["path"]))
        {
            throw "$ItemContext に必須の項目がありません: path"
        }
        $pathText = Get-StringField -Object $Item -Name "path" -Context $ItemContext
        $bFullyQualified = ($pathText -match '^[A-Za-z]:[\\/]') -or ($pathText -match '^[\\/]{2}[^\\/]+[\\/]')
        if ((-not $bFullyQualified) -and (($pathText -match '^[A-Za-z]:') -or ($pathText -match '^[\\/]')))
        {
            throw "$ItemContext の path は完全な絶対パスか、スペックの親からの相対パスにしてください: $pathText"
        }
        try
        {
            if ($bFullyQualified)
            {
                $imagePath = [System.IO.Path]::GetFullPath($pathText)
            }
            else
            {
                $imagePath = [System.IO.Path]::GetFullPath([System.IO.Path]::Combine($specDirectory, $pathText))
            }
        }
        catch
        {
            throw "$ItemContext の path はファイルパスとして使える文字列にしてください: $pathText（$($_.Exception.Message)）"
        }
        if ($imagePath -match '^[\\/]{2}[?.][\\/]')
        {
            # \\?\ と \\.\ の形は接頭辞とルートを保ち、その後ろの . と .. を字句的に畳んで絶対パスのまま返す。
            $prefix = $imagePath.Substring(0, 4).Replace('/', '\')
            $segments = @($imagePath.Substring(4) -split '[\\/]')
            $isUnc = $segments[0] -eq 'UNC'
            if (($segments[0] -eq '') -or
                ($isUnc -and (($segments.Count -lt 3) -or ($segments[1] -eq '') -or ($segments[2] -eq ''))))
            {
                throw "$ItemContext の path は完全な絶対パスか、スペックの親からの相対パスにしてください: $pathText"
            }
            if ($isUnc)
            {
                $root = $prefix + 'UNC\' + $segments[1] + '\' + $segments[2] + '\'
                $firstSegment = 3
            }
            else
            {
                $root = $prefix + $segments[0] + '\'
                $firstSegment = 1
            }
            $normalizedSegments = [System.Collections.Generic.List[string]]::new()
            for ($segmentIndex = $firstSegment; $segmentIndex -lt $segments.Count; $segmentIndex++)
            {
                $segment = $segments[$segmentIndex]
                if ($segment -eq '..')
                {
                    if ($normalizedSegments.Count -gt 0)
                    {
                        $normalizedSegments.RemoveAt($normalizedSegments.Count - 1)
                    }
                }
                elseif (($segment -ne '') -and ($segment -ne '.'))
                {
                    $normalizedSegments.Add($segment)
                }
            }
            return $root + ($normalizedSegments -join '\')
        }
        # ファイルが無くても相対化できるよう URI で求め、空白などのエスケープを戻す。
        $relativeUri = $repoUri.MakeRelativeUri([System.Uri]::new($imagePath))
        if ($relativeUri.IsAbsoluteUri)
        {
            return $imagePath
        }
        return [System.Uri]::UnescapeDataString($relativeUri.ToString())
    }

    # 空のオブジェクトでも StrictMode で読めるように、項目を名前で引く。
    $recipeProperty = $TerrainSpec.PSObject.Properties["recipe"]
    if (($null -ne $recipeProperty) -and ($null -ne $recipeProperty.Value))
    {
        $paintProperty = $recipeProperty.Value.PSObject.Properties["paint"]
        if ($null -ne $paintProperty)
        {
            $paints = $paintProperty.Value
            if ($paints -isnot [System.Array])
            {
                throw "$Context の地形のスペックの recipe.paint はペイントの配列にしてください"
            }
            for ($index = 0; $index -lt $paints.Count; $index++)
            {
                & $resolveImagePath $paints[$index] "$Context の地形のスペックの recipe.paint[$index]"
            }
        }
    }

    $holesProperty = $TerrainSpec.PSObject.Properties["holes"]
    if ($null -eq $holesProperty)
    {
        return
    }
    if ($holesProperty.Value -isnot [System.Management.Automation.PSCustomObject])
    {
        throw "$Context の地形のスペックの holes はオブジェクトにしてください"
    }
    $itemsProperty = $holesProperty.Value.PSObject.Properties["items"]
    if (($null -eq $itemsProperty) -or ($itemsProperty.Value -isnot [System.Array]))
    {
        throw "$Context の地形のスペックの holes.items は穴の配列にしてください"
    }
    $items = $itemsProperty.Value
    for ($index = 0; $index -lt $items.Count; $index++)
    {
        $item = $items[$index]
        if (($null -ne $item) -and ($null -ne $item.PSObject.Properties["shape"]) -and ($item.shape -ceq "png"))
        {
            & $resolveImagePath $item "$Context の地形のスペックの holes.items[$index]"
        }
    }
}

# マニフェスト・パッケージ名に使う相対パスを "/" 区切りに正規化する（絶対パス・".." は拒否）
function ConvertTo-RelativeManifestPath {
    param([string]$Path, [string]$Name)

    $slashPath = $Path.Trim() -replace '\\', '/'
    if (($slashPath -match '^[A-Za-z]:') -or $slashPath.StartsWith('/')) {
        throw "$Name は相対パスにしてください: $Path"
    }

    $segments = @($slashPath -split '/')
    foreach ($segment in $segments) {
        if ([string]::IsNullOrWhiteSpace($segment) -or ($segment -eq '.') -or ($segment -eq '..')) {
            throw "$Name に空の区切りか . / .. があります: $Path"
        }
    }

    return $segments -join '/'
}

# 論理パス・エントリ名は先頭の "Assets/" を外した形で AssetCook へ渡す（CookTextureAssetSet.ps1 と同じ）
function ConvertTo-LogicalPath {
    param([string]$Path, [string]$Name)

    $normalized = ConvertTo-RelativeManifestPath -Path $Path -Name $Name
    if ($normalized.StartsWith("Assets/", [System.StringComparison]::Ordinal)) {
        $normalized = $normalized.Substring(7)
    }
    if ([string]::IsNullOrWhiteSpace($normalized)) {
        throw "$Name の論理パスが空です: $Path"
    }

    return $normalized
}

function Get-TextSha256 {
    param([string]$Text)

    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($Text)
        return ([System.BitConverter]::ToString($sha.ComputeHash($bytes))).Replace("-", "").ToLowerInvariant()
    }
    finally {
        $sha.Dispose()
    }
}

# 1 回の実行の中で同じファイルを何度も求めない（DEM の区画は全項目が同じ 86 MB の格子を変更の検出に含める）。
# 大きさと更新時刻が変われば求め直す
$FileSha256Cache = @{}

function Get-FileSha256 {
    param([string]$Path)

    $info = Get-Item -LiteralPath $Path
    $cacheKey = "$($info.FullName)|$($info.Length)|$($info.LastWriteTimeUtc.Ticks)"
    if ($script:FileSha256Cache.ContainsKey($cacheKey)) {
        return $script:FileSha256Cache[$cacheKey]
    }

    # MSBuild 経由の powershell では Get-FileHash のモジュールが読めないことがあるので .NET で求める
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $stream = [System.IO.File]::OpenRead($Path)
    try {
        $hash = ([System.BitConverter]::ToString($sha.ComputeHash($stream))).Replace("-", "").ToLowerInvariant()
    }
    finally {
        $stream.Dispose()
        $sha.Dispose()
    }
    $script:FileSha256Cache[$cacheKey] = $hash
    return $hash
}

function Write-TextUtf8 {
    param([string]$Path, [string]$Text)

    [System.IO.File]::WriteAllText($Path, $Text, [System.Text.UTF8Encoding]::new($false))
}

function Initialize-TerrainStampInputs {
    if ($null -ne $script:TerrainStampInputs) {
        return
    }

    $versionPath = Resolve-RepoPath "Tools/AssetCook/TerrainCliffDetail.h"
    $versionText = Get-Content -LiteralPath $versionPath -Raw -Encoding UTF8
    $versionMatch = [regex]::Match($versionText, 'kTerrainCliffDetailVersion\s*=\s*(\d+)u?;')
    if (-not $versionMatch.Success) {
        throw "地形の崖の細部の版を読めません: $versionPath"
    }

    $sourceText = New-Object System.Text.StringBuilder
    $sources = @(
        foreach ($path in $script:TerrainStampSourcePaths) {
            $resolved = Resolve-RepoPath $path
            if (-not (Test-Path -LiteralPath $resolved -PathType Leaf)) {
                throw "地形の変更の検出に使うソースが見つかりません: $path"
            }
            $hash = Get-FileSha256 $resolved
            [void]$sourceText.Append("src:$path=$hash;")
            [pscustomobject]@{ Path = $path; Hash = $hash }
        }
    )
    $version = $versionMatch.Groups[1].Value
    $script:TerrainStampInputs = "terrain-stamp-v1;cliff_detail_version=$version;" + $sourceText.ToString()
    if ($script:CheckStampsOnly) {
        $sourcesHash = Get-TextSha256 $sourceText.ToString()
        Write-Host "COOK_STAMP_TERRAIN cliff_detail_version=$version sources_sha256=$sourcesHash sources=$($sources.Count)"
        foreach ($source in $sources) {
            Write-Host "COOK_STAMP_TERRAIN_SOURCE path=$($source.Path) sha256=$($source.Hash)"
        }
    }
}

function Assert-TerrainCookExecutableCurrent {
    param([bool]$IsNvtrnTerrain)

    $sourcePaths = @()
    if (-not $script:TerrainCookExecutableChecked) {
        $sourcePaths += $script:TerrainStampSourcePaths
    }
    if ($IsNvtrnTerrain -and (-not $script:NvtrnTerrainCookExecutableChecked)) {
        $sourcePaths += $script:NvtrnTerrainStampSourcePaths
    }
    if ($sourcePaths.Count -eq 0) {
        return
    }

    $executableWriteTime = (Get-Item -LiteralPath $script:AssetCookPath).LastWriteTimeUtc
    # 崖の細部の版を持つ TerrainCliffDetail.h もソース一覧に含む。
    foreach ($path in $sourcePaths) {
        $sourceWriteTime = (Get-Item -LiteralPath (Resolve-RepoPath $path)).LastWriteTimeUtc
        if ($executableWriteTime -lt $sourceWriteTime) {
            throw "AssetCook が地形のソース $path より古い。先に AssetCook をビルドし直す"
        }
    }
    $script:TerrainCookExecutableChecked = $true
    if ($IsNvtrnTerrain) {
        $script:NvtrnTerrainCookExecutableChecked = $true
    }
}

# 項目 1 つ分: 印で前回の結果が使えるかを判定し、使えなければ AssetCook を実行する。
# 戻り値は、マニフェストへ載せる項目（前回のものか、今回焼いたもの）。元画像が無いときは $null（COOK_ASSETS missing=<path> を出す）。
function Test-OnlyTarget {
    param([string]$LogicalPath)

    foreach ($pattern in $script:OnlyPatterns) {
        if ($LogicalPath -like $pattern) {
            return $true
        }
    }
    return $false
}

# 文字列の一致はエンジンの照合に合わせて序数比較で判定する。
function Test-OrdinalEqual {
    param([object]$A, [object]$B)

    if (($A -isnot [string]) -or ($B -isnot [string])) {
        return $false
    }
    return [string]::Equals($A, $B, [System.StringComparison]::Ordinal)
}

function Test-CookStateAssetMatch {
    param(
        [object]$State,
        [string]$CookedPackage,
        [string]$LogicalPath,
        [string]$Kind,
        [string]$Variant
    )

    if (-not (Test-PropertyExists -Object $State -Name "asset")) {
        return $false
    }
    $asset = $State.asset
    if ($null -eq $asset) {
        return $false
    }

    # 保存された鍵の欄が欠けている場合も、焼き直しの対象にする。
    foreach ($name in @("cooked_package", "logical_path", "kind", "variant")) {
        $property = $asset.PSObject.Properties[$name]
        if (($null -eq $property) -or ($property.Value -isnot [string])) {
            return $false
        }
    }

    return ($asset.cooked_package -eq $CookedPackage) -and
        (Test-OrdinalEqual $asset.logical_path $LogicalPath) -and
        (Test-OrdinalEqual $asset.kind $Kind) -and
        (Test-OrdinalEqual $asset.variant $Variant)
}

function Test-ManifestParent {
    param([object]$Row, [string]$CookedPackage, [string]$LogicalPath, [string]$Kind, [string]$Variant)

    return ($Row.cooked_package -eq $CookedPackage) -and
        (Test-OrdinalEqual $Row.logical_path $LogicalPath) -and
        (Test-OrdinalEqual $Row.kind $Kind) -and
        (Test-OrdinalEqual $Row.variant $Variant)
}

function Test-CarriedPackage {
    param([string]$RowPackage, [string]$CookedPackage)

    if ($RowPackage -eq $CookedPackage) {
        return $true
    }
    return $RowPackage.StartsWith($CookedPackage, [System.StringComparison]::Ordinal) -and
        [regex]::IsMatch($RowPackage.Substring($CookedPackage.Length), '\A\.(?:collision|img[0-9]+)\.nvpkg\z')
}

function Invoke-CookEntry {
    param(
        [string]$SetName,
        [string]$PackageRootName,
        [string]$Variant,
        [string]$Kind,
        [string]$LogicalPath,
        [string]$CookedPackage,
        [string]$EntryName,
        [object]$Item,
        [string[]]$SourceTexts,
        [string[]]$StampTexts,
        [string[]]$CookArguments,
        [string]$SetStateDir,
        [bool]$IsTerrain = $false,
        [bool]$IsNvtrnTerrain = $false
    )

    # モデルから自動で作るパッケージと出力先が重なるのを防ぐ。
    if ([regex]::IsMatch($CookedPackage.TrimEnd([char[]]'. '), '\.(collision|img[0-9]+)\.nvpkg$',
            [System.Text.RegularExpressions.RegexOptions]::IgnoreCase -bor [System.Text.RegularExpressions.RegexOptions]::CultureInvariant)) {
        throw "論理パス「$LogicalPath」のパッケージ名「$CookedPackage」は一覧の package_name には使えません。この末尾はモデルから自動で作るパッケージに使います。"
    }

    $script:LastCookEntryMissingUntargeted = $false
    # 同じパッケージで、論理パス・種類・変種がエンジンと同じ序数比較で一致する親項目があれば、そこから作った行も引き継ぐ
    if (($script:OnlyPatterns.Count -gt 0) -and (-not (Test-OnlyTarget -LogicalPath $LogicalPath))) {
        $carried = @($script:PreviousAssets | Where-Object {
                Test-CarriedPackage $_.cooked_package $CookedPackage
            })
        $carriedParent = $carried | Where-Object {
            Test-ManifestParent $_ $CookedPackage $LogicalPath $Kind $Variant
        } | Select-Object -First 1
        if ($null -ne $carriedParent) {
            $script:untouchedCount++
            return $carried
        }
        if ($script:CheckStampsOnly) {
            return @()
        }
        $script:LastCookEntryMissingUntargeted = $true
        Write-Host "COOK_ASSETS cooked_missing_untargeted=$LogicalPath"
    }

    if ($IsNvtrnTerrain) {
        Initialize-NvtrnTerrainStampSources
        $StampTexts += $script:NvtrnTerrainStampSourcePaths
    }

    $missing = @($SourceTexts | Where-Object { -not (Test-Path -LiteralPath (Resolve-RepoPath $_) -PathType Leaf) })
    if ($missing.Count -gt 0) {
        foreach ($missingText in $missing) {
            # 関数の戻り値（項目）に混ざらないよう、成功ストリームではなくホストへ出す
            Write-Host "COOK_ASSETS missing=$missingText"
        }
        $script:missingEntryCount++
        return $null
    }

    # AssetCook が主な入力の隣から読み取る生成元の記録だけを変えたときも焼き直す。
    $provenanceText = $SourceTexts[0] + ".prov.json"
    if (Test-Path -LiteralPath (Resolve-RepoPath $provenanceText) -PathType Leaf) {
        $StampTexts += $provenanceText
    }

    $packagePath = [System.IO.Path]::GetFullPath((Join-Path $script:ResolvedRuntimeRoot ($CookedPackage -replace '/', '\')))
    # 状態ファイル名は出力先の相対パス全体のハッシュにする（"A/B" と "A__B" のような別パッケージが同じ名前にならない）
    $statePath = Join-Path $SetStateDir ((Get-TextSha256 $CookedPackage) + ".json")

    # 旧形式の印は互換用に維持し、地形用には exe を除いた共通の入力に地形のソースを足す。
    $stampSource = New-Object System.Text.StringBuilder
    [void]$stampSource.Append("set=$SetName;root=$PackageRootName;variant=$Variant;quality=$($script:Quality);")
    [void]$stampSource.Append("entry=" + ($Item | ConvertTo-Json -Compress -Depth 8) + ";")
    foreach ($stampText in $StampTexts) {
        $stampPath = Resolve-RepoPath $stampText
        if (-not (Test-Path -LiteralPath $stampPath -PathType Leaf)) {
            throw "変更の検出に使うファイルが見つかりません: $stampText"
        }
        [void]$stampSource.Append("src:$stampText=" + (Get-FileSha256 $stampPath) + ";")
    }
    $stamp = Get-TextSha256 ("assetcook=$($script:AssetCookHash);" + $stampSource.ToString())
    $terrainStamp = $null
    if ($IsTerrain) {
        Initialize-TerrainStampInputs
        $terrainStamp = Get-TextSha256 ($script:TerrainStampInputs + $stampSource.ToString())
    }

    if ($script:CheckStampsOnly) {
        $stampStatus = "match"
        if (-not (Test-Path -LiteralPath $packagePath -PathType Leaf)) {
            $stampStatus = "package_missing"
        }
        elseif (-not (Test-Path -LiteralPath $statePath -PathType Leaf)) {
            $stampStatus = "state_missing"
        }
        else {
            try {
                $state = Get-Content -LiteralPath $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
                $stampMatches = if (-not (Test-CookStateAssetMatch -State $state -CookedPackage $CookedPackage -LogicalPath $LogicalPath -Kind $Kind -Variant $Variant)) {
                    $false
                } elseif ($IsTerrain -and (Test-PropertyExists -Object $state -Name "terrain_stamp")) {
                    $state.terrain_stamp -eq $terrainStamp
                } else {
                    $state.stamp -eq $stamp
                }
                if (-not $stampMatches) {
                    $stampStatus = "stale"
                }
            }
            catch {
                $stampStatus = "state_invalid"
            }
        }
        Write-Host "COOK_STAMP logical=$LogicalPath package=$CookedPackage status=$stampStatus"
        $script:untouchedCount++
        return @($script:PreviousAssets | Where-Object {
                Test-CarriedPackage $_.cooked_package $CookedPackage
            })
    }

    if ((-not $script:ForceCook) -and (Test-Path -LiteralPath $statePath -PathType Leaf) -and (Test-Path -LiteralPath $packagePath -PathType Leaf)) {
        $state = $null
        try {
            $state = Get-Content -LiteralPath $statePath -Raw -Encoding UTF8 | ConvertFrom-Json
        }
        catch {
            # 状態ファイルが壊れていれば焼き直す
        }
        if (Test-CookStateAssetMatch -State $state -CookedPackage $CookedPackage -LogicalPath $LogicalPath -Kind $Kind -Variant $Variant) {
            $hasTerrainStamp = Test-PropertyExists -Object $state -Name "terrain_stamp"
            $stampMatches = if ($IsTerrain -and $hasTerrainStamp) {
                $state.terrain_stamp -eq $terrainStamp
            } else {
                (Test-PropertyExists -Object $state -Name "stamp") -and ($state.stamp -eq $stamp)
            }
            if ($stampMatches) {
                if ($IsTerrain -and (-not $hasTerrainStamp)) {
                    # 既存の欄を保ち、旧形式の印が今の exe と一致する状態だけを焼かずに移行する。
                    $state | Add-Member -MemberType NoteProperty -Name "terrain_stamp" -Value $terrainStamp
                    Write-TextUtf8 -Path $statePath -Text ($state | ConvertTo-Json -Depth 16)
                    $script:terrainStampMigratedCount++
                }
                $script:skippedCount++
                $previous = @($state.asset)
                if ((Test-PropertyExists -Object $state -Name "embedded_assets") -and ($null -ne $state.embedded_assets)) {
                    $previous += @($state.embedded_assets)
                }
                return $previous
            }
        }
    }

    if ($IsTerrain) {
        Assert-TerrainCookExecutableCurrent -IsNvtrnTerrain $IsNvtrnTerrain
    }
    New-Item -ItemType Directory -Path (Split-Path -Parent $packagePath) -Force | Out-Null
    Remove-Item -LiteralPath $script:TemporaryManifestPath -ErrorAction SilentlyContinue

    $arguments = @($CookArguments)
    $arguments += @(
        "--out", $packagePath,
        "--manifest", $script:TemporaryManifestPath,
        "--logical", $LogicalPath,
        "--kind", $Kind,
        "--entry", $EntryName,
        "--variant", $Variant
    )

    # AssetCook の標準出力が関数の戻り値（項目）に混ざらないよう、ホストへ流す
    & $script:AssetCookPath @arguments | Out-Host
    if ($LASTEXITCODE -ne 0) {
        if ($script:LastCookEntryMissingUntargeted) {
            Write-Host "COOK_ASSETS failed_missing_untargeted=$LogicalPath exit=$LASTEXITCODE"
            $script:missingEntryCount++
            Remove-Item -LiteralPath $script:TemporaryManifestPath -ErrorAction SilentlyContinue
            return $null
        }
        throw "AssetCook が失敗しました（exit code $LASTEXITCODE）: $LogicalPath"
    }

    $cookedManifest = Get-Content -LiteralPath $script:TemporaryManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $cookedAssets = @($cookedManifest.assets)
    if ($cookedAssets.Count -lt 1) {
        throw "AssetCook のマニフェストが空です: $LogicalPath"
    }
    $asset = $cookedAssets[0]
    if (($asset.logical_path -ne $LogicalPath) -or ($asset.cooked_package -ne $CookedPackage)) {
        throw "AssetCook のマニフェストが一覧と食い違います: $LogicalPath"
    }
    $embeddedAssets = @($cookedAssets | Select-Object -Skip 1)
    if ($Kind -eq "environment") {
        if (($cookedAssets.Count -ne 3) -or (-not (Test-OrdinalEqual $asset.logical_path $LogicalPath))) {
            throw "環境マップ「$LogicalPath」のマニフェストは原画を先頭に 3 行必要です。"
        }
        # 原画に続く 2 行は順不同で、同じ論理パスを 2 回は受け付けない。
        $remainingPaths = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
        [void]$remainingPaths.Add($LogicalPath)
        [void]$remainingPaths.Add("$LogicalPath.diffuse")
        [void]$remainingPaths.Add("$LogicalPath.prefilter")
        foreach ($row in $cookedAssets) {
            if ((-not (Test-OrdinalEqual $row.kind $Kind)) -or
                (-not (Test-OrdinalEqual $row.cooked_package $CookedPackage)) -or
                (-not (Test-OrdinalEqual $row.variant $Variant)) -or
                ($row.logical_path -isnot [string]) -or
                (-not $remainingPaths.Remove($row.logical_path))) {
                throw "環境マップ「$LogicalPath」のマニフェストに不正な行または重複した行があります。論理パスは「$($row.logical_path)」です。"
            }
        }
    }
    else {
        # モデルに続く行は論理パス順なので、衝突形状は埋め込み画像の前後どちらにも現れる。
        $seenCollision = $false
        foreach ($embedded in $embeddedAssets) {
            if (($embeddedAssets.Count -eq 1) -and (Test-OrdinalEqual $Kind "world") -and
                (Test-OrdinalEqual $asset.format "nvtrn.v0.height16") -and
                (Test-OrdinalEqual $embedded.kind "raw") -and
                (Test-OrdinalEqual $embedded.format "raw.v0") -and
                (Test-OrdinalEqual $embedded.logical_path "$LogicalPath.protection.json") -and
                (Test-OrdinalEqual $embedded.cooked_package $CookedPackage) -and
                (Test-OrdinalEqual $embedded.variant $Variant)) {
                continue
            }
            # 衝突形状のパスは画像の接頭辞にも一致するため、両方のパスが一致したら衝突形状としてだけ扱う。
            $hasCollisionPaths = (Test-OrdinalEqual $embedded.logical_path "$LogicalPath.collision") -and
                (Test-OrdinalEqual $embedded.cooked_package "$CookedPackage.collision.nvpkg")
            if ($hasCollisionPaths -and (-not $seenCollision) -and
                (Test-OrdinalEqual $Kind "model") -and (Test-OrdinalEqual $embedded.kind "collision")) {
                $seenCollision = $true
                continue
            }
            if ($hasCollisionPaths -or ($embedded.kind -ne "texture") -or (-not $embedded.logical_path.StartsWith("$LogicalPath.")) `
                    -or (-not $embedded.cooked_package.StartsWith("$CookedPackage."))) {
                throw "AssetCook のマニフェストに一覧に無い項目があります: $($embedded.logical_path)"
            }
        }
    }
    Remove-Item -LiteralPath $script:TemporaryManifestPath -ErrorAction SilentlyContinue

    $stateFields = [ordered]@{ stamp = $stamp; asset = $asset; embedded_assets = $embeddedAssets }
    if ($IsTerrain) {
        $stateFields["terrain_stamp"] = $terrainStamp
    }
    $stateJson = $stateFields | ConvertTo-Json -Depth 16
    Write-TextUtf8 -Path $statePath -Text $stateJson

    $script:cookedCount++
    return @($asset) + $embeddedAssets
}

$AssetCookPath = Resolve-RepoPath $AssetCookExe
if (-not (Test-Path -LiteralPath $AssetCookPath -PathType Leaf)) {
    throw "AssetCook が見つかりません: $AssetCookPath"
}
$ResolvedSpecDir = Resolve-RepoPath $SpecDir
if (-not (Test-Path -LiteralPath $ResolvedSpecDir -PathType Container)) {
    throw "一覧のディレクトリが見つかりません: $ResolvedSpecDir"
}
$ResolvedRuntimeRoot = Resolve-RepoPath $RuntimeRoot
$StateRoot = Join-Path $ResolvedRuntimeRoot ".cookstate"
# 対象を分けた複数の実行が同時に走っても、AssetCook の 1 項目ぶんのマニフェストを取り違えないようプロセスごとに分ける
$TemporaryManifestPath = Join-Path $ResolvedRuntimeRoot "manifest.cook.$PID.tmp.json"
$AggregateManifestPath = Join-Path $ResolvedRuntimeRoot "manifest.json"

if (-not $CheckStamps) {
    New-Item -ItemType Directory -Path $ResolvedRuntimeRoot -Force | Out-Null
}

$AssetCookHash = Get-FileSha256 $AssetCookPath
$cookedCount = 0
$skippedCount = 0
$terrainStampMigratedCount = 0
$untouchedCount = 0
$ForceCook = $Force.IsPresent
$CheckStampsOnly = $CheckStamps.IsPresent
$OnlyPatterns = @($OnlyLogicalPath | ForEach-Object { ConvertTo-LogicalPath -Path $_ -Name "OnlyLogicalPath" })
$PreviousAssets = @()
if ($CheckStampsOnly -and ($OnlyPatterns.Count -eq 0)) {
    throw "-CheckStamps には -OnlyLogicalPath が要ります"
}
if ($OnlyPatterns.Count -gt 0) {
    if (-not (Test-Path -LiteralPath $AggregateManifestPath -PathType Leaf)) {
        throw "対象を絞るには既存の manifest.json が要ります（先に全体をクックしてください）: $AggregateManifestPath"
    }
    $PreviousAssets = @((Get-Content -LiteralPath $AggregateManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json).assets)
}
$missingEntryCount = 0
$placementGroundSelected = $false
$aggregateAssets = @()
$seenKeys = @{}
$seenPackages = @{}

$specFiles = @(Get-ChildItem -LiteralPath $ResolvedSpecDir -Filter "*.json" -File | Sort-Object Name)
foreach ($specFile in $specFiles) {
    $spec = Get-Content -LiteralPath $specFile.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    # 検証用の別の一覧（Silver の v0 形式など）は cook_assets を持たないので対象外
    if (-not ((Test-PropertyExists -Object $spec -Name "cook_assets") -and ($spec.cook_assets -eq $true))) {
        continue
    }

    $specContext = "一覧 $($specFile.Name)"
    $setName = Get-StringField -Object $spec -Name "name" -Context $specContext
    $packageRoot = ConvertTo-RelativeManifestPath `
        -Path (Get-StringField -Object $spec -Name "package_root" -Context $specContext) `
        -Name "$specContext の package_root"
    $defaultVariant = Get-StringField -Object $spec -Name "default_variant" -Context $specContext
    if (-not (Test-PropertyExists -Object $spec -Name "textures") -or ($spec.textures -isnot [System.Array])) {
        throw "$specContext の textures は配列にしてください"
    }

    $setStateDir = Join-Path $StateRoot $setName
    if (-not $CheckStampsOnly) {
        New-Item -ItemType Directory -Path $setStateDir -Force | Out-Null
    }

    $index = 0
    foreach ($texture in @($spec.textures)) {
        $context = "$specContext textures[$index]"
        $index++

        $hasUsage = ($null -ne $texture) -and ($null -ne $texture.PSObject.Properties["cook_usage"])
        $hasFormat = ($null -ne $texture) -and ($null -ne $texture.PSObject.Properties["format"])
        if ($hasUsage -eq $hasFormat) {
            throw "$context には cook_usage か format のどちらか一方を指定してください"
        }

        if ($hasFormat) {
            $usage = $null
            $format = $texture.format
            if (($format -isnot [string]) -or ($ValidTextureFormats -cnotcontains $format)) {
                throw "$context の format に指定できるのは $($ValidTextureFormats -join '・') だけです"
            }
            if ($texture.PSObject.Properties.Name -like "orm_*") {
                throw "$context で format を指定するときは orm_* を使わず、source_path に元画像を 1 枚指定してください"
            }
        }
        else {
            $usage = Get-StringField -Object $texture -Name "cook_usage" -Context $context
            if ($ValidUsages -notcontains $usage) {
                throw "$context の cook_usage は $($ValidUsages -join '・') のどれかにしてください: $usage"
            }
        }

        $logicalPath = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $texture -Name "logical_path" -Context $context) `
            -Name "$context の logical_path"
        $entryName = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $texture -Name "entry_name" -Context $context) `
            -Name "$context の entry_name"
        $packageName = ConvertTo-RelativeManifestPath `
            -Path (Get-StringField -Object $texture -Name "package_name" -Context $context) `
            -Name "$context の package_name"
        $variant = $defaultVariant
        if (Test-PropertyExists -Object $texture -Name "variant") {
            $variant = Get-StringField -Object $texture -Name "variant" -Context $context
        }

        $key = "$logicalPath|texture|$variant"
        if ($seenKeys.ContainsKey($key)) {
            throw "$context の logical_path|kind|variant が重複しています: $key"
        }
        $seenKeys[$key] = $true
        $cookedPackage = "$packageRoot/$packageName"
        if ($seenPackages.ContainsKey($cookedPackage)) {
            throw "$context の出力パッケージが重複しています: $cookedPackage"
        }
        $seenPackages[$cookedPackage] = $true

        # 元画像: 通常は source_path 1 枚。orm は orm_ao・orm_roughness・orm_metallic のうち指定された枠か、
        # 詰め済みの1枚（source_path。glTF の ARM）のどちらか
        $sourceArguments = @()
        $sourceTexts = @()
        if ($usage -eq "orm") {
            foreach ($ormKey in $OrmSourceKeys) {
                if (Test-PropertyExists -Object $texture -Name $ormKey) {
                    $text = Get-StringField -Object $texture -Name $ormKey -Context $context
                    $sourceTexts += $text
                    $sourceArguments += @{ Argument = $OrmArguments[$ormKey]; Text = $text }
                }
            }
            if (Test-PropertyExists -Object $texture -Name "source_path") {
                if ($sourceTexts.Count -gt 0) {
                    throw "$context の orm は source_path（詰め済みの1枚）か orm_*（別々の元画像）のどちらか一方にしてください"
                }
                $text = Get-StringField -Object $texture -Name "source_path" -Context $context
                $sourceTexts += $text
                $sourceArguments += @{ Argument = "--input"; Text = $text }
            }
            if ($sourceTexts.Count -eq 0) {
                throw "$context の orm には source_path か orm_ao・orm_roughness・orm_metallic のどれか 1 つが要ります"
            }
        }
        else {
            $text = Get-StringField -Object $texture -Name "source_path" -Context $context
            $sourceTexts += $text
            $sourceArguments += @{ Argument = "--input"; Text = $text }
        }

        $bFlipNormalY = (Test-PropertyExists -Object $texture -Name "flip_normal_y") -and ($texture.flip_normal_y -eq $true)
        if ($bFlipNormalY -and ($usage -ne "normal")) {
            throw "$context の flip_normal_y は cook_usage が normal のときだけ指定できます"
        }

        $cookArguments = @()
        foreach ($source in $sourceArguments) {
            $cookArguments += $source.Argument
            $cookArguments += (Resolve-RepoPath $source.Text)
        }
        $cookArguments += @("--entry-type", "Tex0")
        if ($hasFormat) {
            $cookArguments += @("--format", $format)
        }
        else {
            $cookArguments += @("--usage", $usage)
            if ($bFlipNormalY) {
                $cookArguments += "--flip-normal-y"
            }
            if (-not [string]::IsNullOrWhiteSpace($Quality)) {
                $cookArguments += @("--quality", $Quality)
            }
        }

        $asset = Invoke-CookEntry -SetName $setName -PackageRootName $packageRoot -Variant $variant -Kind "texture" `
            -LogicalPath $logicalPath -CookedPackage $cookedPackage -EntryName $entryName -Item $texture `
            -SourceTexts $sourceTexts -StampTexts $sourceTexts -CookArguments $cookArguments -SetStateDir $setStateDir
        if ($null -ne $asset) {
            $aggregateAssets += $asset
        }
    }

    # モデル（glTF）。既定では LOD の階層を持つ NVMESH v1 へ焼く。
    # lodgraph の外部画像は textures で別に焼くので、--model-external-images=reference で参照を残す。
    $models = @()
    if (Test-PropertyExists -Object $spec -Name "models") {
        if ($spec.models -isnot [System.Array]) {
            throw "$specContext の models は配列にしてください"
        }
        $models = @($spec.models)
    }

    $modelIndex = 0
    foreach ($model in $models) {
        $context = "$specContext models[$modelIndex]"
        $modelIndex++

        $logicalPath = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $model -Name "logical_path" -Context $context) `
            -Name "$context の logical_path"
        $entryName = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $model -Name "entry_name" -Context $context) `
            -Name "$context の entry_name"
        $packageName = ConvertTo-RelativeManifestPath `
            -Path (Get-StringField -Object $model -Name "package_name" -Context $context) `
            -Name "$context の package_name"
        $sourceText = Get-StringField -Object $model -Name "source_path" -Context $context
        $format = "nvmesh.v1.mesh3d.pnt.u32.lodgraph"
        if (Test-PropertyExists -Object $model -Name "format") {
            $format = Get-StringField -Object $model -Name "format" -Context $context
        }
        $variant = $defaultVariant
        if (Test-PropertyExists -Object $model -Name "variant") {
            $variant = Get-StringField -Object $model -Name "variant" -Context $context
        }

        $key = "$logicalPath|model|$variant"
        if ($seenKeys.ContainsKey($key)) {
            throw "$context の logical_path|kind|variant が重複しています: $key"
        }
        $seenKeys[$key] = $true
        $cookedPackage = "$packageRoot/$packageName"
        if ($seenPackages.ContainsKey($cookedPackage)) {
            throw "$context の出力パッケージが重複しています: $cookedPackage"
        }
        $seenPackages[$cookedPackage] = $true

        # 変更の検出には glTF 本体と、それが読む外部の .bin など（extra_sources）を含める
        $stampTexts = @($sourceText)
        if (Test-PropertyExists -Object $model -Name "extra_sources") {
            if ($model.extra_sources -isnot [System.Array]) {
                throw "$context の extra_sources は配列にしてください"
            }
            $stampTexts += @($model.extra_sources)
        }
        # AssetCook が自動で読む取り込み設定だけを変えたときも焼き直す。
        if (-not (Test-PropertyExists -Object $model -Name "generate")) {
            $importSettingsText = "$sourceText.import.json"
            if (Test-Path -LiteralPath (Resolve-RepoPath $importSettingsText) -PathType Leaf) {
                $stampTexts += $importSettingsText
            }
        }

        $cookArguments = @(
            "--input", (Resolve-RepoPath $sourceText),
            "--entry-type", "Msh0",
            "--format", $format
        )
        if (Test-PropertyExists -Object $model -Name "fallback_min_triangles") {
            $fallbackMin = $model.fallback_min_triangles
            # pwsh 7.6 の ConvertFrom-Json は整数を Int64 で返す
            if ((($fallbackMin -isnot [int]) -and ($fallbackMin -isnot [long])) -or ($fallbackMin -lt 0)) {
                throw "$context の fallback_min_triangles は 0 以上の整数にしてください"
            }
            $cookArguments += @("--fallback-min-triangles", [string]$fallbackMin)
        }
        if (Test-PropertyExists -Object $model -Name "dag_root_max_clusters") {
            $dagRootMax = $model.dag_root_max_clusters
            if ((($dagRootMax -isnot [int]) -and ($dagRootMax -isnot [long])) -or ($dagRootMax -lt 0) -or ($dagRootMax -gt 1000)) {
                throw "$context の dag_root_max_clusters は 0〜1000 の整数にしてください"
            }
            $cookArguments += @("--dag-root-max-clusters", [string]$dagRootMax)
        }
        # "generate": "displaced-sphere" は、source_path の高さマップ（16 ビットのグレーの PNG）で変位した起動画面の大きな球を
        # AssetCook に作らせて焼く（glTF は読まない）。"terrain-tile:<x>,<z>" は荒野の地形の区画を高さ場の関数から作って焼く
        # （source_path は高さ場の仕様のヘッダで、変更の検出だけに使う）。"terrain-tile:dem:<x>,<z>" は DEM の格子の区画を焼く
        # （source_path は格子の記述で、AssetCook が高さ場の読む記述と同じか・格子のファイルの SHA-256 が記述と合うかを確かめる。
        # 格子のファイルと区画の割り方のヘッダは extra_sources に入れ、どれが変わっても焼き直す）。
        # "terrain-tile:dem-plain:<x>,<z>" は dem と同じ区画を崖の細部（TerrainCliffDetail.cpp）なしで焼く（撮り比べ用）。
        # "terrain-tile:nvtrn:<x>,<z>"・"terrain-tile:nvtrn:outer:<x>,<z>" は近景・外周の区画を焼く。
        # "terrain-tile:nvtrn:hole-lid:<id>" は穴の ID を 1 つ指定し、その穴を塞ぐ蓋を焼く。
        # 区画と蓋は地形スペックか .nvtrn を読み、スペックから焼くときは穴の PNG も extra_sources に指定する。
        $isPlacementTerrain = $false
        $isTerrain = $false
        $isNvtrnTerrain = $false
        if (Test-PropertyExists -Object $model -Name "generate")
        {
            $generate = Get-StringField -Object $model -Name "generate" -Context $context
            $isHoleLid = $generate -cmatch '^terrain-tile:nvtrn:hole-lid:([0-9]+)\z'
            if ($isHoleLid)
            {
                [uint32]$holeId = 0
                if ((-not [uint32]::TryParse($Matches[1], [ref]$holeId)) -or ($holeId -eq 0))
                {
                    throw "$context の generate の hole-lid の ID は 1〜4294967295 の 10 進整数にしてください"
                }
            }
            $isNvtrnTerrain = $isHoleLid -or ($generate -match '^terrain-tile:nvtrn:(outer:)?\d+,\d+$')
            if ((-not $isNvtrnTerrain) -and ($generate -ne "displaced-sphere") -and
                ($generate -notmatch '^terrain-tile:(dem:|dem-plain:)?\d+,\d+$'))
            {
                throw "$context の generate は displaced-sphere か terrain-tile:<x>,<z>・terrain-tile:dem:<x>,<z>・terrain-tile:dem-plain:<x>,<z>・terrain-tile:nvtrn:<x>,<z>・terrain-tile:nvtrn:outer:<x>,<z>・terrain-tile:nvtrn:hole-lid:<id> だけを指定できます"
            }
            $cookArguments += @("--generate", $generate)
            $isTerrain = $generate -match '^terrain-tile:'
            $isPlacementTerrain = ($generate -match '^terrain-tile:dem:\d+,\d+$') -and
                ($logicalPath -match '^Models/WastelandTerrain/WastelandDem_\d+_\d+\.generated$')
        }
        elseif ($format -eq "nvmesh.v1.mesh3d.pnt.u32.lodgraph") {
            $cookArguments += @("--model-external-images=reference")
        }
        $asset = Invoke-CookEntry -SetName $setName -PackageRootName $packageRoot -Variant $variant -Kind "model" `
            -LogicalPath $logicalPath -CookedPackage $cookedPackage -EntryName $entryName -Item $model `
            -SourceTexts @($sourceText) -StampTexts $stampTexts -CookArguments $cookArguments -SetStateDir $setStateDir `
            -IsTerrain $isTerrain -IsNvtrnTerrain $isNvtrnTerrain
        if ($null -ne $asset) {
            $aggregateAssets += $asset
            if ($isPlacementTerrain -and
                (($OnlyPatterns.Count -eq 0) -or (Test-OnlyTarget -LogicalPath $logicalPath) -or $script:LastCookEntryMissingUntargeted)) {
                $placementGroundSelected = $true
            }
        }
    }

    # worlds の形式に応じて地形・草の場・散布を焼く。参照する入力を印と欠落の検査に含める。
    $worlds = @()
    if (Test-PropertyExists -Object $spec -Name "worlds") {
        if ($spec.worlds -isnot [System.Array]) {
            throw "$specContext の worlds は配列にしてください"
        }
        $worlds = @($spec.worlds)
    }

    $worldIndex = 0
    foreach ($world in $worlds) {
        $context = "$specContext worlds[$worldIndex]"
        $worldIndex++

        $logicalPath = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $world -Name "logical_path" -Context $context) `
            -Name "$context の logical_path"
        $entryName = ConvertTo-LogicalPath `
            -Path (Get-StringField -Object $world -Name "entry_name" -Context $context) `
            -Name "$context の entry_name"
        $packageName = ConvertTo-RelativeManifestPath `
            -Path (Get-StringField -Object $world -Name "package_name" -Context $context) `
            -Name "$context の package_name"
        $sourceText = Get-StringField -Object $world -Name "source_path" -Context $context
        $format = "nvtrn.v0.height16"
        if (Test-PropertyExists -Object $world -Name "format") {
            $format = Get-StringField -Object $world -Name "format" -Context $context
        }
        $variant = $defaultVariant
        if (Test-PropertyExists -Object $world -Name "variant") {
            $variant = Get-StringField -Object $world -Name "variant" -Context $context
        }

        $key = "$logicalPath|world|$variant"
        if ($seenKeys.ContainsKey($key)) {
            throw "$context の logical_path|kind|variant が重複しています: $key"
        }
        $seenKeys[$key] = $true
        $cookedPackage = "$packageRoot/$packageName"
        if ($seenPackages.ContainsKey($cookedPackage)) {
            throw "$context の出力パッケージが重複しています: $cookedPackage"
        }
        $seenPackages[$cookedPackage] = $true

        $sourcePath = Resolve-RepoPath $sourceText
        $sourceTexts = @($sourceText)
        $terrainImageTexts = @()
        $editTexts = @()
        if ($format -eq "nvtrn.v0.height16") {
            $entryType = "Trn0"
            try {
                $terrainSpec = Get-Content -LiteralPath $sourcePath -Raw -Encoding UTF8 | ConvertFrom-Json
            }
            catch {
                throw "$context の地形のスペックを読めません: $sourceText（$($_.Exception.Message)）"
            }
            if (-not (Test-PropertyExists -Object $terrainSpec -Name "height_source")) {
                throw "$context の地形のスペックに height_source.path がありません: $sourceText"
            }
            $heightPath = Get-StringField -Object $terrainSpec.height_source -Name "path" `
                -Context "$context の地形のスペックの height_source"
            if (-not [System.IO.Path]::IsPathRooted($heightPath)) {
                $heightPath = Join-Path (Split-Path -Parent $sourcePath) $heightPath
            }
            $heightPath = [System.IO.Path]::GetFullPath($heightPath)
            # ファイルが無くても相対化できるよう URI で求め、空白などのエスケープを戻す。
            $repoUri = [System.Uri]::new($RepoRoot + [System.IO.Path]::DirectorySeparatorChar)
            $heightText = [System.Uri]::UnescapeDataString($repoUri.MakeRelativeUri([System.Uri]::new($heightPath)).ToString())
            $sourceTexts = @($sourceText, $heightText)
            if ((Test-PropertyExists -Object $terrainSpec -Name "outer_ring") -and
                (Test-PropertyExists -Object $terrainSpec.outer_ring -Name "height_source") -and
                (Test-PropertyExists -Object $terrainSpec.outer_ring.height_source -Name "path")) {
                $outerHeightPath = Get-StringField -Object $terrainSpec.outer_ring.height_source -Name "path" `
                    -Context "$context の地形のスペックの outer_ring.height_source"
                if (-not [System.IO.Path]::IsPathRooted($outerHeightPath)) {
                    $outerHeightPath = Join-Path (Split-Path -Parent $sourcePath) $outerHeightPath
                }
                $outerHeightPath = [System.IO.Path]::GetFullPath($outerHeightPath)
                $sourceTexts += [System.Uri]::UnescapeDataString($repoUri.MakeRelativeUri([System.Uri]::new($outerHeightPath)).ToString())
            }
            $terrainImageTexts = @(Get-TerrainImageStampTexts -TerrainSpec $terrainSpec -TerrainSpecPath $sourcePath -Context $context)
        }
        elseif ($format -eq "nvgfld.v0") {
            $entryType = "Gfd0"
            try {
                $fieldSpec = Get-Content -LiteralPath $sourcePath -Raw -Encoding UTF8 | ConvertFrom-Json
            }
            catch {
                throw "$context の草の配置を読めません: $sourceText（$($_.Exception.Message)）"
            }
            # 各入力の記述が置かれたディレクトリを基準に、欠落時もリポジトリ相対パスへ直す。
            $repoUri = [System.Uri]::new($RepoRoot + [System.IO.Path]::DirectorySeparatorChar)
            $resolveFieldSource = {
                param([string]$BasePath, [string]$PathText)
                if (-not [System.IO.Path]::IsPathRooted($PathText)) {
                    $PathText = Join-Path (Split-Path -Parent $BasePath) $PathText
                }
                $absolutePath = [System.IO.Path]::GetFullPath($PathText)
                [System.Uri]::UnescapeDataString($repoUri.MakeRelativeUri([System.Uri]::new($absolutePath)).ToString())
            }
            $speciesText = Get-StringField -Object $fieldSpec -Name "species_table" -Context "$context の草の配置"
            $sourceTexts += & $resolveFieldSource $sourcePath $speciesText
            if (-not (Test-PropertyExists -Object $fieldSpec -Name "source")) {
                throw "$context の草の配置に source がありません: $sourceText"
            }
            $sourceType = Get-StringField -Object $fieldSpec.source -Name "type" -Context "$context の草の配置の source"
            if ($sourceType -eq "terrain") {
                $terrainText = Get-StringField -Object $fieldSpec.source -Name "terrain" -Context "$context の草の配置の source"
                $terrainText = & $resolveFieldSource $sourcePath $terrainText
                $sourceTexts += $terrainText
                $terrainPath = Resolve-RepoPath $terrainText
                if ([System.IO.Path]::GetExtension($terrainPath) -ne ".nvtrn") {
                    try {
                        $terrainSpec = Get-Content -LiteralPath $terrainPath -Raw -Encoding UTF8 | ConvertFrom-Json
                    }
                    catch {
                        throw "$context の地形のスペックを読めません: $terrainText（$($_.Exception.Message)）"
                    }
                    if (-not (Test-PropertyExists -Object $terrainSpec -Name "height_source")) {
                        throw "$context の地形のスペックに height_source.path がありません: $terrainText"
                    }
                    $heightText = Get-StringField -Object $terrainSpec.height_source -Name "path" `
                        -Context "$context の地形のスペックの height_source"
                    $sourceTexts += & $resolveFieldSource $terrainPath $heightText
                    if ((Test-PropertyExists -Object $terrainSpec -Name "outer_ring") -and
                        (Test-PropertyExists -Object $terrainSpec.outer_ring -Name "height_source") -and
                        (Test-PropertyExists -Object $terrainSpec.outer_ring.height_source -Name "path")) {
                        $outerHeightText = Get-StringField -Object $terrainSpec.outer_ring.height_source -Name "path" `
                            -Context "$context の地形のスペックの outer_ring.height_source"
                        $sourceTexts += & $resolveFieldSource $terrainPath $outerHeightText
                    }
                    $terrainImageTexts = @(Get-TerrainImageStampTexts -TerrainSpec $terrainSpec -TerrainSpecPath $terrainPath -Context $context)
                }
            }
            elseif ($sourceType -eq "png") {
                foreach ($imageKey in @("density", "height", "moisture", "species", "tint")) {
                    $imageText = Get-StringField -Object $fieldSpec.source -Name $imageKey -Context "$context の草の配置の source"
                    $sourceTexts += & $resolveFieldSource $sourcePath $imageText
                }
            }
            else {
                throw "$context の草の配置の source.type は terrain または png にしてください: $sourceType"
            }
        }
        elseif ($format -eq "nvsct.v0.inst16") {
            $entryType = "Sct0"
            try {
                $scatterSpec = Get-Content -LiteralPath $sourcePath -Raw -Encoding UTF8 | ConvertFrom-Json
            }
            catch {
                throw "$context の散布のスペックを読めません: $sourceText（$($_.Exception.Message)）"
            }
            if (-not (Test-PropertyExists -Object $scatterSpec -Name "terrain")) {
                throw "$context の散布のスペックに terrain.path がありません: $sourceText"
            }
            # 参照元のスペックを基準に、欠落時もリポジトリ相対パスへ直す。
            $repoUri = [System.Uri]::new($RepoRoot + [System.IO.Path]::DirectorySeparatorChar)
            $resolveScatterSource = {
                param([string]$BasePath, [string]$PathText)
                if (-not [System.IO.Path]::IsPathRooted($PathText)) {
                    $PathText = Join-Path (Split-Path -Parent $BasePath) $PathText
                }
                $absolutePath = [System.IO.Path]::GetFullPath($PathText)
                [System.Uri]::UnescapeDataString($repoUri.MakeRelativeUri([System.Uri]::new($absolutePath)).ToString())
            }
            # 配置の一覧でも、隣に修正ファイルを置いたら再度焼いてエラーを知らせる。
            $isPlacement = (Test-PropertyExists -Object $scatterSpec -Name "kind") -and $scatterSpec.kind -ceq "placement"
            $suffix = if ($isPlacement) { '(\.placement)?\.json$' } else { '(\.scatter)?\.json$' }
            $editPath = ($sourcePath -creplace $suffix, '') + '.edits.json'
            if (Test-Path -LiteralPath $editPath -ErrorAction Stop) {
                $editTexts += & $resolveScatterSource $sourcePath $editPath
            }
            $terrainText = Get-StringField -Object $scatterSpec.terrain -Name "path" -Context "$context の散布の terrain"
            $terrainText = & $resolveScatterSource $sourcePath $terrainText
            $sourceTexts += $terrainText
            $terrainPath = Resolve-RepoPath $terrainText
            if ([System.IO.Path]::GetExtension($terrainPath) -ne ".nvtrn") {
                try {
                    $terrainSpec = Get-Content -LiteralPath $terrainPath -Raw -Encoding UTF8 | ConvertFrom-Json
                }
                catch {
                    throw "$context の地形のスペックを読めません: $terrainText（$($_.Exception.Message)）"
                }
                if (-not (Test-PropertyExists -Object $terrainSpec -Name "height_source")) {
                    throw "$context の地形のスペックに height_source.path がありません: $terrainText"
                }
                $heightText = Get-StringField -Object $terrainSpec.height_source -Name "path" `
                    -Context "$context の地形のスペックの height_source"
                $sourceTexts += & $resolveScatterSource $terrainPath $heightText
                if ((Test-PropertyExists -Object $terrainSpec -Name "outer_ring") -and
                    (Test-PropertyExists -Object $terrainSpec.outer_ring -Name "height_source") -and
                    (Test-PropertyExists -Object $terrainSpec.outer_ring.height_source -Name "path")) {
                    $outerHeightText = Get-StringField -Object $terrainSpec.outer_ring.height_source -Name "path" `
                        -Context "$context の地形のスペックの outer_ring.height_source"
                    $sourceTexts += & $resolveScatterSource $terrainPath $outerHeightText
                }
                $terrainImageTexts = @(Get-TerrainImageStampTexts -TerrainSpec $terrainSpec -TerrainSpecPath $terrainPath -Context $context)
            }
        }
        else {
            throw "$context の worlds の format は nvtrn.v0.height16、nvgfld.v0 または nvsct.v0.inst16 にしてください: $format"
        }
        # ペイントと穴の PNG、散布の修正は変更の検出にだけ使う。PNG が無ければ Invoke-CookEntry が止める。
        $stampTexts = @($sourceTexts) + $terrainImageTexts + $editTexts
        $cookArguments = @(
            "--input", $sourcePath,
            "--entry-type", $entryType,
            "--format", $format
        )
        $asset = Invoke-CookEntry -SetName $setName -PackageRootName $packageRoot -Variant $variant -Kind "world" `
            -LogicalPath $logicalPath -CookedPackage $cookedPackage -EntryName $entryName -Item $world `
            -SourceTexts $sourceTexts -StampTexts $stampTexts -CookArguments $cookArguments -SetStateDir $setStateDir
        if ($null -ne $asset) {
            $aggregateAssets += $asset
        }
    }
}

# 部分的に焼くときは、登録済みの環境マップを対象から外しても 3 行とも引き継ぐ。
$environment = [pscustomobject]@{
    logical_path = "Textures/Atmosphere/grasslands_sunset_4k.hdr"
    source_path = "Assets/Textures/Atmosphere/grasslands_sunset_4k.hdr"
    package_name = "grasslands_sunset_4k.nvpkg"
    entry_name = "grasslands_sunset_4k.nvtex"
    format = "nvenv.v0.equirect"
    variant = "default"
}
$packageRoot = "Environment"
$cookedPackage = "$packageRoot/$($environment.package_name)"
$logicalPath = $environment.logical_path
$variant = $environment.variant
$includeMap = $IncludeEnvironment.IsPresent
if ((-not $includeMap) -and ($OnlyPatterns.Count -gt 0)) {
    $parent = $PreviousAssets | Where-Object {
        Test-ManifestParent $_ $cookedPackage $logicalPath "environment" $variant
    } | Select-Object -First 1
    $includeMap = $null -ne $parent
}
if ($includeMap) {
    $key = "$logicalPath|environment|$variant"
    if ($seenKeys.ContainsKey($key)) {
        throw "環境マップの logical_path|kind|variant が重複しています。対象は「$key」です。"
    }
    $seenKeys[$key] = $true
    if ($seenPackages.ContainsKey($cookedPackage)) {
        throw "環境マップの出力パッケージ「$cookedPackage」が重複しています。"
    }
    $seenPackages[$cookedPackage] = $true

    $setName = "_StartupEnvironment"
    $setStateDir = Join-Path $StateRoot $setName
    if (-not $CheckStampsOnly) {
        New-Item -ItemType Directory -Path $setStateDir -Force | Out-Null
    }
    $cookArguments = @(
        "--input", (Resolve-RepoPath $environment.source_path),
        "--entry-type", "Tex0",
        "--format", $environment.format
    )
    if (-not [string]::IsNullOrWhiteSpace($Quality)) {
        $cookArguments += @("--quality", $Quality)
    }
    $asset = Invoke-CookEntry -SetName $setName -PackageRootName $packageRoot -Variant $variant -Kind "environment" `
        -LogicalPath $logicalPath -CookedPackage $cookedPackage -EntryName $environment.entry_name -Item $environment `
        -SourceTexts @($environment.source_path) -StampTexts @($environment.source_path) -CookArguments $cookArguments -SetStateDir $setStateDir
    if ($null -ne $asset) {
        $aggregateAssets += $asset
    }
}

if ($CheckStampsOnly) {
    Write-Output "COOK_ASSETS check_stamps=$untouchedCount"
    exit 0
}

$aggregateJson = [ordered]@{ version = 1; assets = @($aggregateAssets) } | ConvertTo-Json -Depth 16
$existingJson = $null
if (Test-Path -LiteralPath $AggregateManifestPath -PathType Leaf) {
    $existingJson = [System.IO.File]::ReadAllText($AggregateManifestPath)
}
if (-not (Test-OrdinalEqual $existingJson $aggregateJson)) {
    Write-TextUtf8 -Path $AggregateManifestPath -Text $aggregateJson
}

# 対象の DEM 区画か、未登録の対象外から処理した DEM 区画がマニフェストに載るとき、接地用の格子を更新する。
# 引き継いだ区画だけでは更新しない。印だけの確認と -SkipPlacementGround を付けた実行では書き出さない。
if ($placementGroundSelected -and -not $SkipPlacementGround) {
    $placementGroundPath = Join-Path $ResolvedRuntimeRoot "Terrain/WastelandPlacementGround.bin"
    $placementArguments = @(
        "--write-placement-ground",
        "--manifest", $AggregateManifestPath,
        "--out", $placementGroundPath,
        "--skip-if-current"
    )
    & $AssetCookPath @placementArguments | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "接地用の高さ格子の書き出しが失敗しました（exit code $LASTEXITCODE）"
    }
} elseif ($placementGroundSelected -and $SkipPlacementGround) {
    Write-Output "COOK_ASSETS placement_ground=skipped"
}

if ($missingEntryCount -gt 0) {
    Write-Output "COOK_ASSETS missing_entries=$missingEntryCount manifest_assets=$($aggregateAssets.Count)"
}
if ($OnlyPatterns.Count -gt 0) {
    Write-Output "COOK_ASSETS only=$($OnlyPatterns -join ',') untouched=$untouchedCount"
}
if ($terrainStampMigratedCount -gt 0) {
    Write-Output "COOK_ASSETS terrain_stamp_migrated=$terrainStampMigratedCount"
}
Write-Output "COOK_ASSETS cooked=$cookedCount skipped=$skippedCount"
exit 0
