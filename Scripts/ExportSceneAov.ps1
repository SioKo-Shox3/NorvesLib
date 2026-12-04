# 指定のシーンの撮影セッションを Game.exe で実行し、manifest の各項目と画像の名前・寸法を検査する。
# 出力先の連番 PNG・EXR をすべて検査し、EXR のチャンネルは集合として照合する。
# -OutDir を指定するとセッションの output を差し替える。相対の出力先はリポジトリの根を基準に解決し、Game には絶対パスで渡す。
# -GameArgs は先頭の -- を省き、カンマ区切りか配列で渡す。値の中のカンマは次が引数名の形のときだけ区切る。
# -SkipLaunch は既存の出力を検査する。合格したときは manifest に現在のコミットを記録する。

param(
    [Parameter(Mandatory = $true)]
    [string]$Scene,
    [Parameter(Mandatory = $true)]
    [string]$Session,
    [string]$OutDir,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Configuration = 'Debug',
    [string[]]$GameArgs = @(),
    [ValidateRange(1, 2147483)]
    [int]$TimeoutSeconds = 600,
    [switch]$SkipLaunch
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$exportName = '^\d{4,}\.(?:(?:color|depth|depth16|depth8|normal|normal8|pt_distance|pt_normal)\.(?:png|exr)|object_id\.png)$'
$failures = [Collections.Generic.List[string]]::new()
$utf8 = [Text.UTF8Encoding]::new($false, $true)

function Read-JsonObject([string]$Json)
{
    $value = ConvertFrom-Json -InputObject $Json
    if ($Json -notmatch '^\s*\{' -or $value -isnot [pscustomobject])
    {
        throw 'JSON の先頭にオブジェクトが必要です。'
    }
    return $value
}

function Test-JsonInteger($Value)
{
    return ($Value -is [int] -or $Value -is [long])
}

function Get-ExportFiles([string]$Root, [switch]$IncludeUnexpected)
{
    if ([IO.Directory]::Exists($Root))
    {
        Get-ChildItem -LiteralPath $Root -File -Force | Where-Object {
            if ($IncludeUnexpected)
            {
                $_.Name -cmatch '^\d+\.' -and ($_.Extension -ieq '.png' -or $_.Extension -ieq '.exr')
            }
            else
            {
                $_.Name -cmatch $exportName
            }
        }
    }
}

function New-ExpectedExport([string]$Pass, [string]$Suffix, [string]$Channel = '', [string[]]$ExrChannels = @())
{
    if ($Channel -cne '') { $ExrChannels += $Channel }
    return [pscustomobject]@{ Pass = $Pass; Suffix = $Suffix; Channel = $Channel; ExrChannels = $ExrChannels }
}

function Invoke-Capture([string]$GamePath, [string[]]$Arguments, [string]$OutputRoot)
{
    # Start-Process は引数を空白で連結する。引用符の前と引数末尾の \ を Windows の引数規則に合わせる。
    $quotedArguments = foreach ($argument in $Arguments)
    {
        '"' + ($argument -creplace '(\\*)"', '$1$1\"' -creplace '(\\+)$', '$1$1') + '"'
    }
    $stdoutPath = [IO.Path]::GetTempFileName()
    $stderrPath = $null
    $process = $null
    try
    {
        $stderrPath = [IO.Path]::GetTempFileName()
        $launchTime = [DateTime]::UtcNow
        $process = Start-Process -FilePath $GamePath -ArgumentList ($quotedArguments -join ' ') -WorkingDirectory $repoRoot -PassThru -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
        [void]$process.Handle
        if ($process.WaitForExit($TimeoutSeconds * 1000))
        {
            $process.WaitForExit()
            if ($process.ExitCode -ne 0)
            {
                $failures.Add("Game の終了コードが $($process.ExitCode) でした。")
            }
        }
        else
        {
            $failures.Add("Game が $TimeoutSeconds 秒以内に終了しませんでした。")
            Stop-Process -InputObject $process -Force
            $process.WaitForExit()
        }

        # 今回の Game.log を写し、標準出力と標準エラーも同じファイルに残す。
        $logInputs = @($stdoutPath, $stderrPath)
        $gameLog = Get-Item -LiteralPath (Join-Path $repoRoot 'Game.log') -ErrorAction SilentlyContinue
        if ($null -ne $gameLog -and $gameLog.LastWriteTimeUtc -ge $launchTime)
        {
            $logInputs = @($gameLog.FullName) + $logInputs
        }
        $logPath = Join-Path $OutputRoot 'session.Game.log'
        $log = [IO.File]::Create($logPath)
        try
        {
            foreach ($path in $logInputs)
            {
                $inputStream = [IO.File]::OpenRead($path)
                try
                {
                    if ($inputStream.Length -gt 0)
                    {
                        if ($log.Position -gt 0) { $log.WriteByte(10) }
                        $inputStream.CopyTo($log)
                    }
                }
                finally
                {
                    $inputStream.Dispose()
                }
            }
        }
        finally
        {
            $log.Dispose()
        }
    }
    finally
    {
        if ($null -ne $process) { $process.Dispose() }
        [IO.File]::Delete($stdoutPath)
        if ($stderrPath) { [IO.File]::Delete($stderrPath) }
    }
}

function Read-ExrName([IO.BinaryReader]$Reader, [long]$Limit)
{
    $bytes = [Collections.Generic.List[byte]]::new()
    while ($Reader.BaseStream.Position -lt $Limit)
    {
        $byte = $Reader.ReadByte()
        if ($byte -eq 0) { return [Text.Encoding]::ASCII.GetString($bytes.ToArray()) }
        if ($bytes.Count -eq 255) { break }
        $bytes.Add($byte)
    }
    throw 'EXR の名前が終端されていません。'
}

function Read-ImageHeader([string]$Path)
{
    $stream = [IO.File]::OpenRead($Path)
    $reader = [IO.BinaryReader]::new($stream)
    try
    {
        if ([IO.Path]::GetExtension($Path) -ieq '.png')
        {
            $header = $reader.ReadBytes(24)
            if ($header.Length -ne 24 -or [BitConverter]::ToString($header, 0, 16) -cne '89-50-4E-47-0D-0A-1A-0A-00-00-00-0D-49-48-44-52')
            {
                throw 'PNG の署名または IHDR が不正です。'
            }
            # IHDR の寸法はビッグエンディアン。
            [Array]::Reverse($header, 16, 4)
            [Array]::Reverse($header, 20, 4)
            return [pscustomobject]@{
                Width = [BitConverter]::ToUInt32($header, 16)
                Height = [BitConverter]::ToUInt32($header, 20)
            }
        }

        if ([BitConverter]::ToString($reader.ReadBytes(4)) -cne '76-2F-31-01')
        {
            throw 'EXR のマジックが不正です。'
        }
        [void]$reader.ReadInt32()
        $width = $null
        $height = $null
        $channels = $null
        while ($name = Read-ExrName $reader $stream.Length)
        {
            $type = Read-ExrName $reader $stream.Length
            $size = $reader.ReadInt32()
            $end = $stream.Position + $size
            if ($size -lt 0 -or $end -gt $stream.Length)
            {
                throw "EXR の属性 $name の大きさが不正です。"
            }
            if ($name -ceq 'dataWindow')
            {
                if ($type -cne 'box2i' -or $size -ne 16) { throw 'EXR の dataWindow が不正です。' }
                $xMin = $reader.ReadInt32()
                $yMin = $reader.ReadInt32()
                $width = [long]$reader.ReadInt32() - $xMin + 1
                $height = [long]$reader.ReadInt32() - $yMin + 1
            }
            elseif ($name -ceq 'channels')
            {
                if ($type -cne 'chlist') { throw 'EXR の channels が不正です。' }
                $channels = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
                while ($channel = Read-ExrName $reader $end)
                {
                    # 名前の後には画素型・pLinear・予約バイト・X と Y のサンプリング間隔が入る。
                    if ($end - $stream.Position -lt 16) { throw 'EXR のチャンネル情報が途中で終わっています。' }
                    [void]$channels.Add($channel)
                    $stream.Position += 16
                }
                if ($stream.Position -ne $end) { throw 'EXR の chlist の大きさが不正です。' }
            }
            $stream.Position = $end
        }
        return [pscustomobject]@{ Width = $width; Height = $height; Channels = $channels }
    }
    finally
    {
        $reader.Dispose()
    }
}

function Set-ManifestCommit([string]$Json, [string]$Commit)
{
    # JSON 自体は保存したまま、文字列と区切りだけを辿ってルートの commit の値を探す。
    $tokens = [regex]'"(?:[^"\\]|\\.)*"|[{}\[\],:]'
    $depth = 0
    $start = -1
    for ($token = $tokens.Match($Json); $token.Success; $token = $token.NextMatch())
    {
        $value = $token.Value
        if ($depth -eq 1 -and $start -ge 0 -and $value -in @(',', '}'))
        {
            $end = $token.Index
            while ([char]::IsWhiteSpace($Json[$end - 1])) { $end-- }
            return $Json.Substring(0, $start) + '"' + $Commit + '"' + $Json.Substring($end)
        }
        if ($depth -eq 1 -and $start -lt 0 -and $value.StartsWith('"'))
        {
            $next = $token.NextMatch()
            if ($next.Value -eq ':' -and [regex]::Unescape($value) -ceq '"commit"')
            {
                $start = $next.Index + 1
                while ([char]::IsWhiteSpace($Json[$start])) { $start++ }
            }
        }
        if ($value -in @('{', '[')) { $depth++ }
        if ($value -in @('}', ']')) { $depth-- }
    }
    return $Json.Insert($Json.IndexOf('{') + 1, ('"commit": "' + $Commit + '",'))
}

try
{
    $sessionPath = (Resolve-Path -LiteralPath $Session).ProviderPath
    $definition = Read-JsonObject ([IO.File]::ReadAllText($sessionPath, $utf8))
    $outputOverride = $PSBoundParameters.ContainsKey('OutDir')
    $output = if ($outputOverride) { $OutDir } else { $definition.output }
    if ($output -isnot [string] -or [string]::IsNullOrWhiteSpace($output))
    {
        throw 'セッションの output または -OutDir に出力先を指定してください。'
    }
    $outRoot = if ([IO.Path]::IsPathRooted($output)) { [IO.Path]::GetFullPath($output) } else { [IO.Path]::GetFullPath((Join-Path $repoRoot $output)) }
    $manifestPath = Join-Path $outRoot 'manifest.json'
    if ($sessionPath -ieq $manifestPath -or
        (-not $SkipLaunch -and [IO.Path]::GetDirectoryName($sessionPath) -ieq [IO.Path]::GetDirectoryName($manifestPath) -and
            ([IO.Path]::GetFileName($sessionPath) -cmatch $exportName -or [IO.Path]::GetFileName($sessionPath) -ieq 'session.Game.log')))
    {
        throw 'セッションの JSON は書き出し先のファイルと別のパスに置いてください。'
    }

    $width = $definition.resolution.width
    $height = $definition.resolution.height
    $hasResolution = (Test-JsonInteger $width) -and (Test-JsonInteger $height) -and $width -gt 0 -and $height -gt 0
    if (-not $hasResolution) { $failures.Add('セッションの resolution に正の整数の width と height が必要です。') }

    $cameraPath = $definition.camera.camera_path
    $expectedFrameCount = 0
    $firstFrame = $null
    if ($null -ne $cameraPath)
    {
        $keys = $cameraPath.frames
        $previousFrame = -1
        if ($keys -is [array] -and $keys.Count -gt 0)
        {
            foreach ($key in $keys)
            {
                if (-not (Test-JsonInteger $key.frame) -or $key.frame -le $previousFrame -or $key.frame -gt [uint32]::MaxValue)
                {
                    $failures.Add('セッションの camera_path.frames の frame は昇順の非負整数にしてください。')
                    $firstFrame = $null
                    break
                }
                if ($null -eq $firstFrame) { $firstFrame = [long]$key.frame }
                $previousFrame = $key.frame
            }
            if ($null -ne $firstFrame)
            {
                $expectedFrameCount = [long]$previousFrame - $firstFrame + 1
                # Game が読み込める camera_path のフレーム数を上限にする。
                if ($expectedFrameCount -gt 100000) { throw 'セッションの camera_path は 100000 フレーム以内にしてください。' }
            }
        }
    }
    elseif ($definition.camera -is [array])
    {
        $expectedFrameCount = $definition.camera.Count
        foreach ($view in $definition.camera)
        {
            if ($view -isnot [string] -or $view.Length -eq 0)
            {
                $failures.Add('セッションの camera の視点名は空でない文字列にしてください。')
            }
        }
    }
    if ($expectedFrameCount -eq 0) { $failures.Add('セッションの camera に視点名の列か camera_path.frames が必要です。') }

    $arguments = @("--scene=$Scene", "--capture-session=$sessionPath", '--window-background', "--capture-session-output=$outRoot")
    foreach ($gameArgument in $GameArgs)
    {
        foreach ($part in ($gameArgument -split ',(?=[A-Za-z][A-Za-z0-9-]*(?:=|,|$))'))
        {
            $trimmed = $part.Trim().TrimStart('-')
            if ($trimmed -ne '') { $arguments += "--$trimmed" }
        }
    }
    $expectedRenderer = 'raster'
    $expectedDebugOutput = ''
    foreach ($argument in $arguments)
    {
        if ($argument -cmatch '^--renderer=(path-tracing|raster)\z')
        {
            $expectedRenderer = $Matches[1]
        }
        elseif ($argument -cmatch '^--path-tracing-debug-output=(.*)\z')
        {
            $debugValue = $Matches[1]
            if ($debugValue -cin @('hit-distance', 'shading-normal'))
            {
                $expectedDebugOutput = $debugValue
            }
            elseif ($debugValue -cin @('none', 'albedo', 'metallic-roughness', 'sun-visibility'))
            {
                $expectedDebugOutput = ''
            }
        }
    }
    if ($expectedRenderer -cne 'path-tracing') { $expectedDebugOutput = '' }

    if ($definition.passes -isnot [array] -or $definition.passes.Count -eq 0)
    {
        $failures.Add('セッションの passes に書き出すパスが必要です。')
    }
    $expectObjectTable = 'object_id' -cin $definition.passes
    $expectedEntries = @(
        foreach ($pass in $definition.passes)
        {
            switch -CaseSensitive ($pass)
            {
                'color' { New-ExpectedExport 'color' 'color.png' }
                'depth_z'
                {
                    New-ExpectedExport 'depth_z' 'depth.exr' 'Z'
                    New-ExpectedExport 'depth_z' 'depth16.png'
                    New-ExpectedExport 'depth_z' 'depth8.png'
                }
                'depth_dist' { New-ExpectedExport 'depth_dist' 'depth.exr' 'distance' }
                'mask' { New-ExpectedExport 'mask' 'depth.exr' 'mask' }
                'normal_view'
                {
                    New-ExpectedExport 'normal_view' 'normal.exr' -ExrChannels @('R', 'G', 'B')
                    New-ExpectedExport 'normal_view' 'normal8.png'
                }
                'object_id' { New-ExpectedExport 'object_id' 'object_id.png' }
                default { $failures.Add("セッションのパス '$pass' は未対応です。") }
            }
        }
        if ($expectedRenderer -ceq 'path-tracing')
        {
            switch -CaseSensitive ($expectedDebugOutput)
            {
                'hit-distance' { New-ExpectedExport 'pt_distance' 'pt_distance.exr' 'distance' }
                'shading-normal' { New-ExpectedExport 'pt_normal' 'pt_normal.exr' -ExrChannels @('R', 'G', 'B') }
            }
        }
    )

    if (-not $SkipLaunch -and $failures.Count -eq 0)
    {
        $gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
        if (-not [IO.File]::Exists($gamePath)) { throw "Game.exe がありません（$gamePath）。" }
        [void][IO.Directory]::CreateDirectory($outRoot)
        foreach ($oldFile in (Get-ExportFiles $outRoot))
        {
            Remove-Item -LiteralPath $oldFile.FullName -Force
        }
        if ([IO.File]::Exists($manifestPath)) { Remove-Item -LiteralPath $manifestPath -Force }

        Invoke-Capture $gamePath $arguments $outRoot
    }

    $manifest = $null
    try
    {
        $manifestJson = [IO.File]::ReadAllText($manifestPath, $utf8)
        $manifest = Read-JsonObject $manifestJson
    }
    catch
    {
        $failures.Add("manifest.json を読み取れません（$($_.Exception.Message)）。")
    }

    $frames = @()
    $frameNumbers = [Collections.Generic.HashSet[long]]::new()
    if ($null -ne $manifest)
    {
        if ($manifest.renderer -isnot [string] -or $manifest.renderer -cne $expectedRenderer)
        {
            $failures.Add("manifest の renderer が一致しません（'$($manifest.renderer)'、期待 '$expectedRenderer'）。")
        }
        $debugProperty = if ($null -ne $manifest.pathTracing) { $manifest.pathTracing.PSObject.Properties['debugOutput'] }
        $debugOutput = $debugProperty.Value
        if (($null -ne $debugProperty -and $debugOutput -isnot [string]) -or [string]$debugOutput -cne $expectedDebugOutput)
        {
            $failures.Add("manifest の pathTracing.debugOutput が一致しません（'$debugOutput'、期待 '$expectedDebugOutput'）。")
        }
        if ($manifest.frames -is [array])
        {
            $frames = $manifest.frames
        }
        else
        {
            $failures.Add('manifest の frames が配列ではありません。')
        }
        if (-not (Test-JsonInteger $manifest.frameCount) -or $manifest.frameCount -ne $frames.Count -or $manifest.frameCount -ne $expectedFrameCount)
        {
            $failures.Add("フレーム数が一致しません（manifest.frameCount=$($manifest.frameCount)、frames の要素数=$($frames.Count)、セッション=$expectedFrameCount）。")
        }
        if ($hasResolution -and (-not (Test-JsonInteger $manifest.resolution.width) -or -not (Test-JsonInteger $manifest.resolution.height) -or
            $manifest.resolution.width -ne $width -or $manifest.resolution.height -ne $height))
        {
            $failures.Add("manifest の resolution が一致しません（$($manifest.resolution.width)×$($manifest.resolution.height)、期待 $($width)×$height）。")
        }
    }

    for ($index = 0; $index -lt $frames.Count; $index++)
    {
        $frame = $frames[$index]
        $label = "frames[$index]"
        $expectedFrameEntries = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::Ordinal)
        if (-not (Test-JsonInteger $frame.frame) -or $frame.frame -lt 0 -or $frame.frame -gt [uint32]::MaxValue)
        {
            $failures.Add("$label の frame が非負整数ではありません。")
        }
        else
        {
            $number = [long]$frame.frame
            $stem = '{0:D4}' -f $number
            if (-not $frameNumbers.Add($number)) { $failures.Add("$label の frame $number が重複しています。") }
            if ($frame.stem -isnot [string] -or $frame.stem -cne $stem)
            {
                $failures.Add("$label の stem が一致しません（$($frame.stem)、期待 $stem）。")
            }
            if ($null -ne $firstFrame -and ($number -ne ($firstFrame + $index) -or $index -ge $expectedFrameCount))
            {
                $failures.Add("$label の frame $number が camera_path のフレーム列に一致しません。")
            }
            if ($null -eq $cameraPath -and $number -ge $expectedFrameCount)
            {
                $failures.Add("$label の frame $number がセッションの視点番号の範囲外です。")
            }
            foreach ($entry in $expectedEntries)
            {
                $expectedFrameEntries["$stem.$($entry.Suffix)|$($entry.Pass)"] = $entry
            }
        }
        if ($hasResolution -and (-not (Test-JsonInteger $frame.width) -or -not (Test-JsonInteger $frame.height) -or
            $frame.width -ne $width -or $frame.height -ne $height))
        {
            $failures.Add("$label の寸法が一致しません（$($frame.width)×$($frame.height)、期待 $($width)×$height）。")
        }
        if ($expectObjectTable)
        {
            if ($frame.objects -isnot [array])
            {
                $failures.Add("$label の objects が配列ではありません。")
            }
            else
            {
                for ($objectIndex = 0; $objectIndex -lt $frame.objects.Count; $objectIndex++)
                {
                    $object = $frame.objects[$objectIndex]
                    $objectLabel = "$label.objects[$objectIndex]"
                    if ($object -isnot [pscustomobject])
                    {
                        $failures.Add("$objectLabel がオブジェクトではありません。")
                        continue
                    }
                    $expectedId = $objectIndex + 1
                    if (-not (Test-JsonInteger $object.id) -or $object.id -ne $expectedId)
                    {
                        $failures.Add("$objectLabel の id は整数 $expectedId である必要があります。")
                    }
                    if (-not (Test-JsonInteger $object.object_id) -or $object.object_id -lt 0)
                    {
                        $failures.Add("$objectLabel の object_id が非負整数ではありません。")
                    }
                }
            }
        }
        if ($frame.files -isnot [array])
        {
            $failures.Add("$label の files が配列ではありません。")
            continue
        }
        $seenEntries = [Collections.Generic.HashSet[Tuple[string, string, bool, string]]]::new()
        $seenPairs = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($entry in $frame.files)
        {
            if ($entry -isnot [pscustomobject])
            {
                $failures.Add("$label の files にオブジェクト以外の項目があります。")
                continue
            }
            $file = $entry.file
            $pass = $entry.pass
            if ($entry.PSObject.Properties['file'].Name -cne 'file' -or $file -isnot [string] -or [string]::IsNullOrWhiteSpace($file) -or
                $file.IndexOfAny([IO.Path]::GetInvalidFileNameChars()) -ge 0 -or $file -in @('.', '..'))
            {
                $failures.Add("$label の files に不正なファイル名 '$file' があります。")
                continue
            }
            if ($entry.PSObject.Properties['pass'].Name -cne 'pass' -or $pass -isnot [string] -or [string]::IsNullOrWhiteSpace($pass))
            {
                $failures.Add("$label の files に不正なパス名 '$pass' があります（$file）。")
                continue
            }

            $key = "$file|$pass"
            $channelProperty = $entry.PSObject.Properties['channel']
            $actualChannel = $channelProperty.Value
            $channelLabel = if ($null -eq $channelProperty) { 'キーなし' } else { "'$actualChannel'" }
            $tuple = [Tuple[string, string, bool, string]]::new($pass, $file, ($null -ne $channelProperty), [string]$actualChannel)
            if (($null -eq $channelProperty -or $actualChannel -is [string]) -and -not $seenEntries.Add($tuple))
            {
                $failures.Add("$label の files に重複した項目があります（pass=$pass、file=$file、channel=$channelLabel）。")
                continue
            }
            if (-not $expectedFrameEntries.ContainsKey($key))
            {
                $failures.Add("$label の files に余分な項目があります（pass=$pass、file=$file、channel=$channelLabel）。")
                continue
            }
            [void]$seenPairs.Add($key)
            $expectedChannel = $expectedFrameEntries[$key].Channel
            if ($expectedChannel -ceq '')
            {
                if ($null -ne $channelProperty)
                {
                    $failures.Add("$label の files の channel が一致しません（pass=$pass、file=$file、実際 $channelLabel、期待 キーなし）。")
                }
            }
            elseif ($channelProperty.Name -cne 'channel' -or $actualChannel -isnot [string] -or $actualChannel -cne $expectedChannel)
            {
                $failures.Add("$label の files の channel が一致しません（pass=$pass、file=$file、実際 $channelLabel、期待 '$expectedChannel'）。")
            }
        }
        foreach ($key in $expectedFrameEntries.Keys)
        {
            if (-not $seenPairs.Contains($key))
            {
                $expectedFile, $expectedPass = $key.Split('|')
                $failures.Add("$label の files に必要な項目がありません（pass=$expectedPass、file=$expectedFile）。")
            }
        }
    }

    # 同じ EXR に書くパスが要求するチャンネルをファイルごとに集合へまとめる。
    $suffixChannels = @{}
    foreach ($entry in $expectedEntries)
    {
        if (-not $suffixChannels.ContainsKey($entry.Suffix))
        {
            $suffixChannels[$entry.Suffix] = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        }
        $suffixChannels[$entry.Suffix].UnionWith($entry.ExrChannels)
    }
    $expectedFiles = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::Ordinal)
    for ($index = 0; $index -lt $expectedFrameCount; $index++)
    {
        $stem = '{0:D4}' -f ([long]$firstFrame + $index)
        foreach ($suffix in $suffixChannels.Keys)
        {
            $expectedFiles["$stem.$suffix"] = $suffixChannels[$suffix]
        }
    }

    $exportFiles = @(Get-ExportFiles $outRoot -IncludeUnexpected)
    $exportedNames = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($file in $exportFiles)
    {
        [void]$exportedNames.Add($file.Name)
        if (-not $expectedFiles.ContainsKey($file.Name))
        {
            $failures.Add("余分な書き出しファイルがあります（$($file.Name)）。")
        }
    }
    foreach ($file in $expectedFiles.Keys)
    {
        if (-not $exportedNames.Contains($file))
        {
            $failures.Add("書き出しファイルがありません（$file）。")
            continue
        }
        $path = Join-Path $outRoot $file
        try
        {
            $header = Read-ImageHeader $path
            if ($null -eq $header.Width)
            {
                $failures.Add("$file に dataWindow がありません。")
            }
            elseif ($hasResolution -and ($header.Width -ne $width -or $header.Height -ne $height))
            {
                $failures.Add("$file の寸法が一致しません（$($header.Width)×$($header.Height)、期待 $($width)×$height）。")
            }
            if ([IO.Path]::GetExtension($file) -ieq '.exr')
            {
                if ($null -eq $header.Channels)
                {
                    $failures.Add("$file に channels がありません。")
                }
                $expectedChannels = $expectedFiles[$file]
                foreach ($channel in $expectedChannels)
                {
                    if ($null -eq $header.Channels -or -not $header.Channels.Contains($channel))
                    {
                        $failures.Add("$file にチャンネル '$channel' がありません。")
                    }
                }
                foreach ($channel in $header.Channels)
                {
                    if (-not $expectedChannels.Contains($channel))
                    {
                        $failures.Add("$file に余分なチャンネル '$channel' があります。")
                    }
                }
            }
        }
        catch
        {
            $failures.Add("$file のヘッダーを読み取れません（$($_.Exception.Message)）。")
        }
    }

    if ($failures.Count -eq 0)
    {
        $commit = & git -C $repoRoot rev-parse HEAD
        if ($LASTEXITCODE -ne 0 -or $commit -isnot [string] -or $commit -cnotmatch '^[0-9a-f]{40}$')
        {
            throw 'git rev-parse HEAD で 40 桁のコミットを取得できませんでした。'
        }
        $updatedJson = Set-ManifestCommit $manifestJson $commit
        $tempPath = Join-Path $outRoot ([IO.Path]::GetRandomFileName())
        try
        {
            [IO.File]::WriteAllText($tempPath, $updatedJson, $utf8)
            [IO.File]::Replace($tempPath, $manifestPath, [NullString]::Value)
        }
        finally
        {
            [IO.File]::Delete($tempPath)
        }
    }
}
catch
{
    $failures.Add($_.Exception.Message)
}

foreach ($failure in $failures)
{
    Write-Output "EXPORT_SCENE_AOV failure=$failure"
}
$result = if ($failures.Count -eq 0) { 'pass' } else { 'fail' }
$frameTotal = if ($null -ne $frames) { $frames.Count } else { 0 }
$fileTotal = if ($null -ne $exportFiles) { $exportFiles.Count } else { 0 }
Write-Output "EXPORT_SCENE_AOV result=$result frames=$frameTotal files=$fileTotal output=$outRoot"
if ($failures.Count -gt 0) { exit 1 }
exit 0
