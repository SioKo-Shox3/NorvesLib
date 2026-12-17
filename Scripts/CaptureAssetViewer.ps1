# 確認ビューアで資産を撮り、-OutDir（必須）に PNG とログを保存する。
# metrics.json の asset_viewer に資産の数量、クリップ名、読み込み時間、制約違反、GPU 資源数と再読み込みの結果を記録する。
# -Model と -Skeletal には論理パスを配列で渡す。-Clip は再生するクリップ名、-Configuration は撮影する構成（既定は Debug）。
# Release は資産のログが出ないため、集計に失敗する。
# CaptureScene は撮影後に Game が終了するので、-ReloadCount が正のときは記録用に Game を別に起動する。
# 起動中に最初の -Model（なければ最初の -Skeletal）の元の .gltf を指定回数書き換え、最後に元のバイト列に戻す。
# -TimeoutSeconds は初回の配置と再読み込み 1 回ごとの待ち時間の上限（既定は 300 秒）。
param(
    [string[]]$Model = @(),
    [string[]]$Skeletal = @(),
    [string]$Clip = '',
    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string]$OutDir,
    [ValidateRange(0, 2147483647)]
    [int]$ReloadCount = 0,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Configuration = 'Debug',
    [ValidateRange(1, 2147483647)]
    [int]$TimeoutSeconds = 300
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($Model.Count -eq 0 -and $Skeletal.Count -eq 0)
{
    Write-Host '使い方　CaptureAssetViewer.ps1 -OutDir <出力先> [-Model <論理パス,...>] [-Skeletal <論理パス,...>] [-Clip <名前>] [-ReloadCount <回数>]'
    Write-Host '-Model と -Skeletal の少なくとも一方を指定してください。'
    exit 2
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$outRoot = if ([IO.Path]::IsPathRooted($OutDir)) { [IO.Path]::GetFullPath($OutDir) } else { [IO.Path]::GetFullPath((Join-Path $repoRoot $OutDir)) }
$requested = @(
    foreach ($path in $Model) { [pscustomobject]@{ kind = 'model'; path = $path } }
    foreach ($path in $Skeletal) { [pscustomobject]@{ kind = 'skeletal'; path = $path } }
)
$target = $requested[0]
if ($ReloadCount -gt 0)
{
    if ([IO.Path]::GetExtension($target.path) -ne '.gltf')
    {
        Write-Host '再読み込みは .gltf だけ対応しています。'
        exit 2
    }
    # Game の ResolveAssetPath と同じく、先頭の Assets/ は二重に付けない。
    $relative = $target.path -creplace '^Assets[\\/]', ''
    if ([IO.Path]::IsPathRooted($relative) -or $relative -match ':|(^|[\\/])\.\.([\\/]|$)')
    {
        Write-Host '再読み込みには Assets 内の論理パスを指定してください。'
        exit 2
    }
    $assetRoot = Join-Path $repoRoot 'Assets'
    $sourcePath = [IO.Path]::GetFullPath((Join-Path $assetRoot $relative))
}

# Start-Process は引数を空白で連結する。値に含まれる引用符とその直前の逆斜線を保つ。
function Format-ViewerArgument([string]$Name, [string]$Value)
{
    if ($Value -match '[\s",]')
    {
        $Value = '"' + ($Value -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
    }
    return "asset-preview-$Name=$Value"
}

function ConvertFrom-ViewerLine([string]$Line)
{
    if ($Line -cnotmatch '\bASSET_VIEWER_(ASSET|RESOURCES|RELOAD|RELOAD_FAILED|RELOAD_DISABLED) (.+)$') { return }
    $eventName = $Matches[1]
    $fields = [ordered]@{}
    foreach ($pair in ($Matches[2] -split ' '))
    {
        $key, $value = $pair -split '=', 2
        switch ($key)
        {
            { $_ -in 'clips', 'violations' }
            {
                # 名前の中の %7C や %3B を区切りと取り違えないよう、分けてから復号する。
                $separator = if ($key -eq 'clips') { '\|' } else { ';' }
                $fields[$key] = @(if ($value -cne 'none')
                {
                    foreach ($item in ($value -split $separator)) { [Uri]::UnescapeDataString($item) }
                })
            }
            { $_ -in 'load_ms', 'cook_ms' }
            {
                $fields[$key] = if ($value -eq 'none') { $null } else { [double]$value }
            }
            { $_ -in 'version', 'triangles', 'vertices', 'joints', 'textures', 'buffers', 'texture_bytes', 'buffer_bytes', 'materials', 'meshes', 'models' }
            {
                $fields[$key] = if ($value -eq 'unknown') { $null } else { [long]$value }
            }
            default { $fields[$key] = [Uri]::UnescapeDataString($value) }
        }
    }
    return [pscustomobject]@{ Name = $eventName; Fields = $fields }
}

function Invoke-ViewerReload
{
    $gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
    $gameLog = Join-Path $repoRoot 'Game.log'
    $arguments = @('--scene=asset-preview', '--window-background') + @($gameArgs | ForEach-Object { "--$_" })
    # ジャンクションやシンボリックリンクをたどって Assets の外を書き換えない。
    $item = $sourcePath
    while ($item -ne $repoRoot)
    {
        if (-not $item -or ([IO.File]::GetAttributes($item) -band [IO.FileAttributes]::ReparsePoint))
        {
            throw "Assets 内の通常のファイルを指定してください（$sourcePath）。"
        }
        $item = [IO.Path]::GetDirectoryName($item)
    }
    $original = [IO.File]::ReadAllBytes($sourcePath)
    $process = $null
    $reader = $null
    $version = 0
    $placed = $false
    $readyForWrite = $false
    $pending = $null
    $partial = ''
    try
    {
        # 撮影のログは出力先にコピー済み。前の起動の行で書き換えを始めない。
        [IO.File]::Delete($gameLog)
        $process = Start-Process -FilePath $gamePath -ArgumentList $arguments -WorkingDirectory $repoRoot -PassThru
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while ($true)
        {
            if ($null -eq $reader -and [IO.File]::Exists($gameLog))
            {
                $stream = [IO.File]::Open($gameLog, 'Open', 'Read', 'ReadWrite')
                $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::UTF8)
            }
            if ($null -ne $reader)
            {
                # 追記中の行は改行が届いてから読む。
                $lines = ($partial + $reader.ReadToEnd()) -split "\r?\n"
                $partial = $lines[-1]
                for ($index = 0; $index -lt $lines.Count - 1; ++$index)
                {
                    $record = ConvertFrom-ViewerLine $lines[$index]
                    if ($null -eq $record) { continue }
                    $row = $record.Fields
                    if ($record.Name -eq 'RELOAD_DISABLED') { throw "再読み込みが無効です（$($row.reason)）。" }
                    if ($version -eq 0)
                    {
                        if ($record.Name -eq 'ASSET' -and $row.version -eq 0 -and $row.kind -eq $target.kind -and $row.path -ceq $target.path) { $placed = $true }
                        if ($record.Name -eq 'RESOURCES' -and $row.trigger -eq 'initial') { $readyForWrite = $true }
                        continue
                    }
                    if ($row.path -cne $target.path -or $row.version -ne $version) { continue }
                    switch ($record.Name)
                    {
                        'RELOAD_FAILED'
                        {
                            $row['line'] = $lines[$index]
                            $viewer.reloads += $row
                            throw "$($row.path) の再読み込みに失敗しました（第 $version 版、$($row.reason)）。"
                        }
                        'RELOAD'
                        {
                            $pending = $row
                            $pending['line'] = $lines[$index]
                            $viewer.reloads += $pending
                        }
                        'RESOURCES'
                        {
                            if ($null -ne $pending -and $row.trigger -eq 'reload')
                            {
                                $pending['resources'] = $row
                                $pending = $null
                                if ($version -eq $ReloadCount) { return }
                                $readyForWrite = $true
                            }
                        }
                    }
                }
            }
            if ($process.HasExited) { throw "再読み込みの記録中に Game が終了しました（終了コード $($process.ExitCode)）。" }
            if ($timer.Elapsed.TotalSeconds -ge $TimeoutSeconds)
            {
                throw "$($target.path) の第 $version 版の記録を $TimeoutSeconds 秒待ちましたが、必要なログが揃いませんでした。"
            }
            if ($placed -and $readyForWrite)
            {
                $readyForWrite = $false
                ++$version
                # 1 回につき 1 バイト追記し、第 i 版の末尾には元の内容に加えて空白が i 個並ぶ。
                [IO.File]::AppendAllText($sourcePath, ' ', [Text.UTF8Encoding]::new($false))
                $timer.Restart()
            }
            Start-Sleep -Milliseconds 200
        }
    }
    finally
    {
        try
        {
            if ($null -ne $reader) { $reader.Dispose() }
            if ($null -ne $process -and -not $process.HasExited)
            {
                [void]$process.CloseMainWindow()
                if (-not $process.WaitForExit(5000))
                {
                    & taskkill.exe /PID $process.Id /T /F 2>&1 | Out-Null
                    if (-not $process.WaitForExit(5000)) { throw '再読み込み用に起動した Game を終了できませんでした。' }
                }
            }
        }
        finally
        {
            if ($version -gt 0) { [IO.File]::WriteAllBytes($sourcePath, $original) }
        }
    }
}

$gameArgs = @(
    foreach ($asset in $requested) { Format-ViewerArgument $asset.kind $asset.path }
    if ($Clip -ne '') { Format-ViewerArgument 'clip' $Clip }
)
# -File では GameArgs をカンマ区切りの 1 引数で渡し、CaptureScene が各項目に -- を付ける。
$joined = $gameArgs -join ','
if ($joined.Contains('"') -and ($PSVersionTable.PSVersion -lt [version]'7.3' -or $PSNativeCommandArgumentPassing -eq 'Legacy'))
{
    # Windows PowerShell から powershell.exe を経由しても Game 用の引用符を残す。
    $joined = '"' + ($joined -replace '(\\*)"', '$1$1\"') + '"'
}
$captureScript = Join-Path $PSScriptRoot 'CaptureScene.ps1'
$captureArguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $captureScript,
    '-Scene', 'asset-preview', '-OutDir', $outRoot, '-Configuration', $Configuration, '-GameArgs', $joined)
$metricsPath = Join-Path $outRoot 'metrics.json'
$started = [DateTime]::UtcNow
& powershell.exe @captureArguments
$captureExitCode = $LASTEXITCODE
if (-not [IO.File]::Exists($metricsPath) -or [IO.File]::GetLastWriteTimeUtc($metricsPath) -lt $started)
{
    Write-Host "撮影の metrics.json がありません（終了コード $captureExitCode）。"
    exit 1
}

$metrics = Get-Content -LiteralPath $metricsPath -Raw -Encoding UTF8 | ConvertFrom-Json
$viewer = [ordered]@{ assets = @(); resources = @(); reloads = @() }
$failures = @($metrics.failures)
if ($captureExitCode -ne 0 -and $failures.Count -eq 0) { $failures += "撮影に失敗しました（終了コード $captureExitCode）。" }

# 同じ起動のログを複数の視点で共有する。PNG が無い場合も今回のログから失敗の理由を拾う。
$logs = @($metrics.views | ForEach-Object { $_.game_log } | Where-Object { $_ } | Select-Object -Unique)
if ($logs.Count -eq 0)
{
    $logs = if ($metrics.capture_mode -eq 'multi_view') { 'views.Game.log' } else { 'default.Game.log' }
}
$seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$disabled = $null
foreach ($name in $logs)
{
    $logPath = Join-Path $outRoot $name
    if (-not [IO.File]::Exists($logPath) -or [IO.File]::GetLastWriteTimeUtc($logPath) -lt $started) { continue }
    foreach ($line in [IO.File]::ReadLines($logPath, [Text.Encoding]::UTF8))
    {
        $record = ConvertFrom-ViewerLine $line
        if ($null -eq $record) { continue }
        $row = $record.Fields
        if ($record.Name -eq 'RELOAD_DISABLED') { $disabled = $row.reason }
        if ($record.Name -eq 'RESOURCES' -and $row.trigger -eq 'initial') { $viewer.resources += $row }
        if ($record.Name -ne 'ASSET' -or $row.version -ne 0) { continue }
        $key = "$($row.kind)=$($row.path)"
        if (-not $seen.Add($key)) { continue }
        $viewer.assets += $row
        if ($row.violations.Count -gt 0) { $failures += "$($row.path) に制約違反があります（$($row.violations -join '、')）。" }
    }
}
foreach ($asset in $requested)
{
    if (-not $seen.Contains("$($asset.kind)=$($asset.path)"))
    {
        $failures += "$($asset.kind) の $($asset.path) に初回の ASSET_VIEWER_ASSET がありません。"
    }
}

if ($ReloadCount -gt 0)
{
    if ($null -ne $disabled) { $failures += "再読み込みが無効です（$disabled）。" }
    elseif ($captureExitCode -eq 0 -and $seen.Contains("$($target.kind)=$($target.path)"))
    {
        try { Invoke-ViewerReload }
        catch { $failures += "再読み込みを中止しました。$($_.Exception.Message)" }
    }
}

$metrics | Add-Member -NotePropertyName asset_viewer -NotePropertyValue $viewer
$metrics.failures = $failures
[IO.File]::WriteAllText($metricsPath, ($metrics | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
if ($failures.Count -gt 0)
{
    foreach ($failure in $failures) { Write-Host $failure }
    exit 1
}
exit 0
