# 確認ビューアで資産を撮り、-OutDir（必須）に PNG とログを保存する。
# metrics.json の asset_viewer に資産の数量、クリップ名、読み込み時間、制約違反、GPU 資源数と再読み込みの結果を記録する。
# -Model と -Skeletal には論理パスを配列で渡す。-Clip は再生するクリップ名、-Configuration は撮影する構成（既定は Debug）。
# 撮影と再読み込みの記録には --allow-loose-skeletal を付け、開発用ビルドで未登録の骨格つき資産を読み込めるようにする。
# 既定のマニフェストがないときだけ、-OutDir の下の empty-cooked に空のマニフェストを作り、--texture-asset-root で指定する。
# Release は資産のログが出ないため、集計に失敗する。
# CaptureScene は撮影後に Game が終了するので、-ReloadCount が正のときは記録用に Game を別に起動する。
# 最初の -Model（なければ最初の -Skeletal）の ASSET_VIEWER_WATCH_READY を待ち、元のファイルを指定回数書き換える。
# 毎回 .gltf の末尾に空白を 1 バイト、.glb の JSON チャンクの末尾に空白を 4 バイト足す。
# 書き換えと終了時の復元は、ファイルが台本の直前の書き込み内容（初回は開始時の内容）と一致するときだけ行う。
# -TimeoutSeconds は初回の配置と監視の準備、再読み込み 1 回ごとの待ち時間の上限（既定は 300 秒）。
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
    $extension = [IO.Path]::GetExtension($target.path)
    if ($extension -notin '.gltf', '.glb')
    {
        Write-Host '再読み込みには .gltf または .glb を指定してください。'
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

# CaptureScene が値の中のカンマを引数の区切りとみなさないよう、空の部分も含めて各部分を引用符で囲む。
# Start-Process が引数を空白で連結しても、引用符の直前と各部分の末尾にある逆斜線を保つ。
function Format-ViewerArgument([string]$Name, [string]$Value)
{
    if ($Value -match '[\s",]')
    {
        $quotedParts = foreach ($part in ($Value -split ','))
        {
            '"' + ($part -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
        }
        $Value = $quotedParts -join ','
    }
    return "$Name=$Value"
}

function ConvertFrom-ViewerLine([string]$Line)
{
    # 拒否の行だけはパスが符号化されていない。空白や % をそのまま残す。
    if ($Line -cmatch '\bASSET_PREVIEW_LIMIT_REJECTED path=(.+) limit=(joints|influences|submeshes|material_slots) max=([0-9]+)\s*$')
    {
        $fields = [ordered]@{ path = $Matches[1]; limit = $Matches[2]; max = [uint64]$Matches[3] }
        return [pscustomobject]@{ Name = 'LIMIT_REJECTED'; Fields = $fields }
    }
    if ($Line -cnotmatch '\bASSET_VIEWER_(ASSET|RESOURCES|WATCH_READY|RELOAD|RELOAD_FAILED|RELOAD_DISABLED) (.+)$') { return }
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

function Add-ViewerRejection($Row)
{
    if (-not $rejected.Add($Row.path)) { return }
    $viewer.assets += [ordered]@{
        kind = 'skeletal'
        path = $Row.path
        version = 0
        violations = @([ordered]@{ limit = $Row.limit; max = $Row.max })
    }
    $failures.Add("$($Row.path) は読み込みで拒否されました（$($Row.limit) の上限 $($Row.max) を超えています）。")
}

function New-ViewerSourceBytes([byte[]]$Bytes)
{
    if ($extension -eq '.gltf')
    {
        $next = [byte[]]::new($Bytes.Length + 1)
        $Bytes.CopyTo($next, 0)
        $next[-1] = 0x20
        return ,$next
    }

    # GLB のヘッダ 12 バイトと先頭チャンクのヘッダ 8 バイトをリトルエンディアンで読む。
    if ($Bytes.Length -lt 20 -or [BitConverter]::ToUInt32($Bytes, 0) -ne 0x46546C67 -or
        [BitConverter]::ToUInt32($Bytes, 4) -ne 2 -or [BitConverter]::ToUInt32($Bytes, 8) -ne $Bytes.Length -or
        $Bytes.Length % 4 -ne 0)
    {
        throw "$sourcePath の GLB ヘッダまたはファイルの長さが不正です。"
    }
    $jsonLength = [BitConverter]::ToUInt32($Bytes, 12)
    if ([BitConverter]::ToUInt32($Bytes, 16) -ne 0x4E4F534A -or $jsonLength -eq 0 -or
        $jsonLength % 4 -ne 0 -or $jsonLength -gt ($Bytes.Length - 20))
    {
        throw "$sourcePath の先頭の JSON チャンクが不正です。"
    }

    # JSON の直後に空白を挿入し、後続のチャンクはヘッダごと 4 バイトずらす。
    $end = 20 + [int]$jsonLength
    $next = [byte[]]::new($Bytes.Length + 4)
    [Buffer]::BlockCopy($Bytes, 0, $next, 0, $end)
    [Text.Encoding]::ASCII.GetBytes('    ').CopyTo($next, $end)
    [Buffer]::BlockCopy($Bytes, $end, $next, ($end + 4), ($Bytes.Length - $end))
    [BitConverter]::GetBytes([uint32]$next.Length).CopyTo($next, 8)
    [BitConverter]::GetBytes([uint32]($jsonLength + 4)).CopyTo($next, 12)
    return ,$next
}

function Set-ViewerSourceIfUnchanged([byte[]]$Expected, [byte[]]$Replacement)
{
    # Game がハッシュを計算している間は書き込めないため、開く操作だけを繰り返す。
    for ($attempt = 1; $attempt -le 50; ++$attempt)
    {
        try
        {
            $file = [IO.File]::Open($sourcePath, 'Open', 'ReadWrite', 'None')
            break
        }
        catch [IO.FileNotFoundException], [IO.DirectoryNotFoundException] { return $false }
        catch [IO.IOException]
        {
            if ($attempt -eq 50) { throw }
            Start-Sleep -Milliseconds 100
        }
    }

    # 比較から書き込みまで同じファイルを排他的に開き、途中で別の編集が入るのを防ぐ。
    try
    {
        if ($file.Length -ne $Expected.Length) { return $false }
        $current = [IO.BinaryReader]::new($file).ReadBytes($Expected.Length)
        if (-not [Linq.Enumerable]::SequenceEqual($current, $Expected)) { return $false }

        if ($extension -eq '.gltf')
        {
            # 読み終えた位置に 1 バイト追記する。復元時は追記した分だけ切り詰める。
            if ($Replacement.Length -gt $Expected.Length) { $file.WriteByte($Replacement[-1]) }
            else { $file.SetLength($Replacement.Length) }
        }
        else
        {
            $file.Position = 0
            $file.Write($Replacement, 0, $Replacement.Length)
            $file.SetLength($Replacement.Length)
        }
        return $true
    }
    finally { $file.Dispose() }
}

function Invoke-ViewerReload
{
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
    $lastWritten = $original
    $externalChange = $false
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
                    if ($record.Name -eq 'LIMIT_REJECTED')
                    {
                        Add-ViewerRejection $row
                        if ($target.kind -eq 'skeletal' -and $row.path -ceq $target.path) { return }
                        continue
                    }
                    if ($record.Name -eq 'WATCH_READY')
                    {
                        if ($version -eq 0 -and $row.path -ceq $target.path)
                        {
                            if ([IO.Path]::GetFullPath($row.source) -ne $sourcePath)
                            {
                                throw "Game が監視しているファイル（$($row.source)）が書き換え先（$sourcePath）と異なります。"
                            }
                            $readyForWrite = $true
                        }
                        continue
                    }
                    if ($version -eq 0)
                    {
                        if ($record.Name -eq 'ASSET' -and $row.version -eq 0 -and $row.kind -eq $target.kind -and $row.path -ceq $target.path) { $placed = $true }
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
                # 直前の版に空白を足すので、どちらの形式でも毎回ファイルの長さが変わる。
                $next = New-ViewerSourceBytes $lastWritten
                if (-not (Set-ViewerSourceIfUnchanged $lastWritten $next))
                {
                    $externalChange = $true
                    $failures.Add("記録の途中で $sourcePath が台本の外から変更されたため、書き換えを止めました。")
                    return
                }
                $lastWritten = $next
                ++$version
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
            $warning = $null
            try
            {
                if ($version -gt 0 -and ($externalChange -or -not (Set-ViewerSourceIfUnchanged $lastWritten $original)))
                {
                    $warning = "$sourcePath が台本の外から変更されたため、元の内容には戻しませんでした。"
                }
            }
            catch
            {
                $warning = "$sourcePath を元の内容に戻せませんでした（$($_.Exception.Message)）。"
            }
            if ($null -ne $warning)
            {
                if (-not $viewer.Contains('warnings')) { $viewer['warnings'] = @() }
                $viewer['warnings'] += $warning
                Write-Warning $warning -WarningAction Continue
            }
        }
    }
}

# Game は実行ファイルの隣を優先し、配布用でないビルドでは次に開発用の置き場を探す。
$gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
$manifest = Join-Path ([IO.Path]::GetDirectoryName($gamePath)) 'Assets\manifest.json'
if (-not [IO.File]::Exists($manifest))
{
    $cache = Join-Path $repoRoot 'build\CMakeCache.txt'
    $distribution = [IO.File]::Exists($cache) -and
        (Select-String -LiteralPath $cache -Quiet -Pattern '^NORVES_DISTRIBUTION_BUILD:BOOL=(ON|1|YES|TRUE|Y)$')
    if (-not $distribution) { $manifest = Join-Path $repoRoot 'build\CookedAssets\manifest.json' }
}
$gameArgs = @(
    'allow-loose-skeletal'
    if (-not [IO.File]::Exists($manifest))
    {
        $emptyRoot = Join-Path $outRoot 'empty-cooked'
        [void][IO.Directory]::CreateDirectory($emptyRoot)
        [IO.File]::WriteAllText((Join-Path $emptyRoot 'manifest.json'), '{"version":1,"assets":[]}', [Text.UTF8Encoding]::new($false))
        Format-ViewerArgument 'texture-asset-root' $emptyRoot
    }
    foreach ($asset in $requested) { Format-ViewerArgument "asset-preview-$($asset.kind)" $asset.path }
    if ($Clip -ne '') { Format-ViewerArgument 'asset-preview-clip' $Clip }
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
$failures = [Collections.Generic.List[string]]::new()
foreach ($failure in $metrics.failures) { $failures.Add($failure) }
if ($captureExitCode -ne 0 -and $failures.Count -eq 0) { $failures.Add("撮影に失敗しました（終了コード $captureExitCode）。") }

# 同じ起動のログを複数の視点で共有する。PNG が無い場合も今回のログから失敗の理由を拾う。
$logs = @($metrics.views | ForEach-Object { $_.game_log } | Where-Object { $_ } | Select-Object -Unique)
if ($logs.Count -eq 0)
{
    $logs = if ($metrics.capture_mode -eq 'multi_view') { 'views.Game.log' } else { 'default.Game.log' }
}
$seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$rejected = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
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
        if ($record.Name -eq 'LIMIT_REJECTED') { Add-ViewerRejection $row; continue }
        if ($record.Name -eq 'RELOAD_DISABLED') { $disabled = $row.reason }
        if ($record.Name -eq 'RESOURCES' -and $row.trigger -eq 'initial') { $viewer.resources += $row }
        if ($record.Name -ne 'ASSET' -or $row.version -ne 0) { continue }
        $key = "$($row.kind)=$($row.path)"
        if (-not $seen.Add($key)) { continue }
        $viewer.assets += $row
        if ($row.violations.Count -gt 0) { $failures.Add("$($row.path) に制約違反があります（$($row.violations -join '、')）。") }
    }
}
foreach ($asset in $requested)
{
    if ($asset.kind -eq 'skeletal' -and $rejected.Contains($asset.path)) { continue }
    if (-not $seen.Contains("$($asset.kind)=$($asset.path)"))
    {
        $failures.Add("$($asset.kind) の $($asset.path) に初回の ASSET_VIEWER_ASSET がありません。")
    }
}

if ($ReloadCount -gt 0)
{
    if ($null -ne $disabled) { $failures.Add("再読み込みが無効です（$disabled）。") }
    elseif ($captureExitCode -eq 0 -and $seen.Contains("$($target.kind)=$($target.path)"))
    {
        try { Invoke-ViewerReload }
        catch { $failures.Add("再読み込みを中止しました。$($_.Exception.Message)") }
    }
}

$metrics | Add-Member -NotePropertyName asset_viewer -NotePropertyValue $viewer
$metrics.failures = $failures.ToArray()
[IO.File]::WriteAllText($metricsPath, ($metrics | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
if ($failures.Count -gt 0)
{
    foreach ($failure in $failures) { Write-Host $failure }
    exit 1
}
exit 0
