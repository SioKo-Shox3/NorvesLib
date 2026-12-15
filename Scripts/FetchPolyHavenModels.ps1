# 起動画面（Rendering3DTest）の地面の外周に並べる高ポリのスキャン資産（Poly Haven、CC0 のモデル）を
# Assets/Models/PolyHaven/<id>/ へ落とす。保存先は git の管理外（.gitignore）で、ファイルが無い資産は
# 起動画面に置かない（Game が警告して飛ばす）。
#
# 各資産の glTF（4K 版）と、それが読む .bin・テクスチャ（色 diff・法線 nor_gl・AO/粗さ/金属 arm の 4K JPG）を取る。
# URL・大きさ・MD5 は Poly Haven の API（https://api.polyhaven.com/files/<id>）から引き、既にあって MD5 が
# 一致するファイルは落とし直さない。資産の並びは Game/GameModes/Rendering3DTest/Rendering3DTestRoutine.cpp の
# kStartupScanProps と Assets/AssetSets/Rendering3DTestStartupScanProps.json と同じにする。
#
# -Set wasteland を付けると、荒野のシーン（wasteland・night-village）が置く乾燥地の岩・崖・枯れ木
# （Poly Haven の Namaqualand コレクション、CC0）と、近くの主役の崖の面に使う堆積岩の崖のスキャンと崖錐の岩塊（CC0）を
# 落とす。-Set を省くと起動画面の組（既定）を落とす。
# 荒野の組のクックの一覧は Assets/AssetSets/WastelandModels.json。
#
# -Set grassland を付けると、草原のシーン（grassland）の散布（Assets/Scatter/grassland.scatter.json）が置く
# スキャンの岩と倒木（CC0）を落とす。岩は荒野と同じ boulder_01 を使う。クックの一覧は
# Assets/AssetSets/WastelandModels.json に既にあるので、草原の一覧には重ねない。
# Poly Haven のモデルのうち地面に横たわる丸太・倒れた幹は dead_tree_trunk と dead_tree_trunk_02 の 2 つ。
# 倒木に使う dead_tree_trunk_02 は長さ約 4 m・太さ約 1 m の横たわった枯れ幹（メッシュ名 fallen_log_5m_PROXY）。
# 日に晒されて灰色に抜けた木肌に茶の樹皮が斑に残り、苔でなく地衣が付く乾いた環境の撮影なので、温帯の乾いた草地に合う。
# dead_tree_trunk は細い（約 0.28 m）暗褐色の丸太で緑の苔の斑があり、湿った森の床向きなので採らない。
# 倒木のクックの一覧は Assets/AssetSets/GrasslandModels.json。
#
# 終了コード: すべてそろえば0、どれかを落とせない・MD5が合わなければ1。
[CmdletBinding()]
param(
    # 既にあるファイルも落とし直す
    [switch]$Force,

    # 落とす組。startup = 起動画面の地面の外周（既定）、wasteland = 荒野のシーン、grassland = 草原の散布
    [ValidateSet('startup', 'wasteland', 'grassland')]
    [string]$Set = 'startup'
)

$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 の Invoke-WebRequest は進捗の表示で大きなファイルの転送が極端に遅くなるので、表示を切る。
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$repoRoot = Split-Path -Parent $PSScriptRoot
$destinationRoot = Join-Path $repoRoot 'Assets\Models\PolyHaven'

# 起動画面に並べるスキャン資産（Poly Haven の資産ID）
$startupAssetIds = @(
    'coast_rocks_05',
    'sand_rocks_small_01',
    'coast_land_rocks_03'
)
# 荒野のシーンに置く資産。色が乾いた茶・黄土で、形が乾燥地の岩・崖・枯れ木のもの
$wastelandAssetIds = @(
    'namaqualand_boulder_02',
    'namaqualand_boulder_03',
    'namaqualand_boulder_05',
    'namaqualand_boulder_04',
    'namaqualand_cliff_01',
    'namaqualand_cliff_02',
    'dead_quiver_trunk',
    # 近くの主役の崖の面に使うスキャン（SCN-WL-CLIFF-SCAN-SELECT）。水平の地層の段・張り出した棚・板状の剥離を持つ
    # 堆積岩の崖の面 2 種と、崖錐の角張った岩塊 1 種。選んだ理由は Docs/RenderingValidation/WastelandReference.md
    'rock_face_01',
    'rock_face_02',
    'boulder_01',
    # 崖の足元の落石（SCN-WL-CLIFF-ASSETS）の薄い板状の岩。角張った岩塊は上の boulder_01 を使う
    'rock_09'
)
$grasslandAssetIds = @(
    # 散布の岩の種（rock）
    'boulder_01',
    # 散布の倒木の種（fallen_log）
    'dead_tree_trunk_02'
)
$assetIds = switch ($Set)
{
    'wasteland' { $wastelandAssetIds }
    'grassland' { $grasslandAssetIds }
    default { $startupAssetIds }
}
$resolution = '4k'

function Get-FileMd5([string]$Path)
{
    # 実行の仕方によっては Get-FileHash のモジュールが読めないため、.NET で求める
    $md5 = [System.Security.Cryptography.MD5]::Create()
    $stream = [System.IO.File]::OpenRead($Path)
    try
    {
        return ([System.BitConverter]::ToString($md5.ComputeHash($stream))).Replace('-', '').ToLowerInvariant()
    }
    finally
    {
        $stream.Dispose()
        $md5.Dispose()
    }
}

$failures = New-Object System.Collections.Generic.List[string]
$downloadedBytes = 0L
$skippedCount = 0
$downloadedCount = 0

# 1 ファイルを取る。既にあって MD5 が合えば飛ばす。落とせない・MD5 が合わないときは失敗へ積む。
function Save-ModelFile([string]$AssetId, [string]$RelativePath, [string]$Url, [string]$ExpectedMd5, [string]$AssetDirectory)
{
    $destination = Join-Path $AssetDirectory ($RelativePath -replace '/', '\')
    if (-not $Force -and (Test-Path -LiteralPath $destination) -and (Get-FileMd5 $destination) -eq $ExpectedMd5)
    {
        $script:skippedCount++
        return
    }

    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
    $temporary = "$destination.download"
    try
    {
        Invoke-WebRequest -Uri $Url -OutFile $temporary -UseBasicParsing
    }
    catch
    {
        Remove-Item -LiteralPath $temporary -ErrorAction SilentlyContinue
        $script:failures.Add("${AssetId}: $RelativePath を落とせない（$($_.Exception.Message)）")
        return
    }

    $actualMd5 = Get-FileMd5 $temporary
    if ($actualMd5 -ne $ExpectedMd5)
    {
        Remove-Item -LiteralPath $temporary -ErrorAction SilentlyContinue
        $script:failures.Add("${AssetId}: $RelativePath の MD5 が合わない（期待 $ExpectedMd5、実際 $actualMd5）")
        return
    }

    Move-Item -LiteralPath $temporary -Destination $destination -Force
    $length = (Get-Item -LiteralPath $destination).Length
    $script:downloadedBytes += $length
    $script:downloadedCount++
    Write-Output "FETCH_POLYHAVEN_MODEL downloaded=$AssetId/$RelativePath bytes=$length"
}

foreach ($assetId in $assetIds)
{
    try
    {
        $files = Invoke-RestMethod -Uri "https://api.polyhaven.com/files/$assetId" -UseBasicParsing
    }
    catch
    {
        $failures.Add("${assetId}: API の取得に失敗（$($_.Exception.Message)）")
        continue
    }

    $entry = $files.gltf.$resolution.gltf
    if ($null -eq $entry)
    {
        $failures.Add("${assetId}: gltf の $resolution が API に無い")
        continue
    }

    $gltfName = Split-Path -Leaf ([Uri]$entry.url).AbsolutePath
    $expectedGltfName = "${assetId}_${resolution}.gltf"
    if ($gltfName -ne $expectedGltfName)
    {
        $failures.Add("${assetId}: glTF のファイル名が想定と違う（期待 $expectedGltfName、実際 $gltfName）。別の資産に替える")
        continue
    }

    $assetDirectory = Join-Path $destinationRoot $assetId
    Save-ModelFile $assetId $gltfName $entry.url $entry.md5 $assetDirectory
    foreach ($include in $entry.include.PSObject.Properties)
    {
        Save-ModelFile $assetId $include.Name $include.Value.url $include.Value.md5 $assetDirectory
    }
}

foreach ($failure in $failures)
{
    Write-Output "FETCH_POLYHAVEN_MODEL failure: $failure"
}
$result = if ($failures.Count -eq 0) { 'pass' } else { 'fail' }
Write-Output ("FETCH_POLYHAVEN_MODEL result={0} downloaded={1} skipped={2} downloaded_mb={3:N1} destination={4}" -f
    $result, $downloadedCount, $skippedCount, ($downloadedBytes / 1MB), $destinationRoot)
if ($failures.Count -ne 0)
{
    exit 1
}
Write-Output 'FETCH_POLYHAVEN_MODEL next: 落としたモデルを NVMESH v1・BC・VT に焼くには `cmake --build build --config RelWithDebInfo --target CookAssets` を実行する（build/CookedAssets/ へ差分クックする）'
exit 0
