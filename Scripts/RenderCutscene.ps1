# カットシーンの EXR 連番を作る。再実行すると、欠番と空のファイルだけを連続した範囲ごとに描き直す。
# --render-thread=st で描画を単一スレッドに固定する。撮影条件を変えるときは別の出力先を指定する。
# 旧 R8 のポッピング検査用 exe は試験とともに削除されたため、ここでは呼び出さない。
# -Cutscene は尺とフレームレートを読む JSON の名前。Game に渡す場面名は -Scene で指定する。
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[\w-]+$')]
    [string]$Scene,
    [ValidateRange(1, 2147483647)]
    [int]$Frames,
    [ValidatePattern('^[\w-]+$')]
    [string]$Cutscene = "showcase_$Scene",
    [ValidateRange(64, 7680)]
    [int]$Width = 1280,
    [ValidateRange(64, 4320)]
    [int]$Height = 720,
    [ValidateRange(1, 2147483647)]
    [int]$Spp = 1024,
    [ValidateRange(1, 1024)]
    [int]$SamplesPerFrame = 64,
    [ValidateRange(0, 255)]
    [int]$Seed = 0,
    [string]$Shutter,
    [string]$Aperture,
    [string]$FocusDistance,
    [ValidateRange(1, 2147483647)]
    [int]$ChunkFrames = 24,
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'RelWithDebInfo',
    [ValidateNotNullOrEmpty()]
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
if ($Spp % $SamplesPerFrame -ne 0) {
    throw "Spp（$Spp）は SamplesPerFrame（$SamplesPerFrame）の倍数にしてください。"
}

$repository = Split-Path -Parent $PSScriptRoot
$gamePath = Join-Path $repository "build/Game/$Configuration/Game.exe"
if (-not (Test-Path -LiteralPath $gamePath -PathType Leaf)) {
    throw "Game.exe がありません（$gamePath）。リポジトリのルートで cmake --build build --config $Configuration --target Game を実行してください。"
}

$jsonPath = Join-Path $repository "Assets/Cutscenes/$Cutscene.cutscene.json"
$timeline = Get-Content -LiteralPath $jsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
$fps = [int]$timeline.frameRate
if ($fps -le 0 -or $fps -ne $timeline.frameRate -or 48000 % $fps -ne 0) {
    throw "$jsonPath の frameRate には 48000 を割り切れる正の整数が必要です。"
}
if (-not $PSBoundParameters.ContainsKey('Frames')) {
    $Frames = [Math]::Ceiling($timeline.duration / (48000 / $fps))
    if ($Frames -lt 1) {
        throw "$jsonPath の duration からフレーム数を求められません。"
    }
}
if (-not $PSBoundParameters.ContainsKey('Shutter')) {
    $Shutter = "1/$($fps * 2)"
}

# Game が受け取る小数と分数をそのまま渡す。分母と絞り値には 0 を使えない。
foreach ($name in 'Shutter', 'Aperture', 'FocusDistance') {
    if ($PSBoundParameters.ContainsKey($name)) {
        $value = $PSBoundParameters[$name]
        if ($value -notmatch '^[0-9]+(?:\.[0-9]+)?(?:/[0-9]+(?:\.[0-9]+)?)?$' -or
            $value -match '/0+(?:\.0+)?$' -or ($name -eq 'Aperture' -and $value -match '^0+(?:\.0+)?(/|$)')) {
            throw "$name の値（$value）が不正です。整数、小数、分数で指定してください。絞り値と分母は正、ほかの値は 0 以上です。"
        }
    }
}

# 相対パスはリポジトリのルートを基準にし、Game にも同じ絶対パスを渡す。
if (-not $OutputDirectory) {
    $OutputDirectory = "build/CutsceneSequences/$Scene"
}
if (-not [IO.Path]::IsPathRooted($OutputDirectory)) {
    $OutputDirectory = Join-Path $repository $OutputDirectory
}
$OutputDirectory = [IO.Directory]::CreateDirectory($OutputDirectory).FullName
$runDirectory = Join-Path $repository ('.harness/runs/{0}-cutscene-sequences' -f (Get-Date -Format 'yyyyMMdd'))
[void][IO.Directory]::CreateDirectory($runDirectory)

function Get-FrameLength([int]$Frame) {
    $name = '{0}_seed{1:x8}_spp{2:d6}_frame{3:d6}.exr' -f $Scene, $Seed, $Spp, $Frame
    $file = [IO.FileInfo]::new((Join-Path $OutputDirectory $name))
    if ($file.Exists) {
        return $file.Length
    }
    return 0
}

$expected = [ordered]@{
    scene = $Scene
    cutscene = $Cutscene
    width = $Width
    height = $Height
    spp = $Spp
    samples_per_frame = $SamplesPerFrame
    seed = $Seed
    frame_rate = $fps
    frame_duration = "1/$fps"
    shutter = $Shutter
    aperture = if ($PSBoundParameters.ContainsKey('Aperture')) { $Aperture } else { 'camera' }
    focus_distance = if ($PSBoundParameters.ContainsKey('FocusDistance')) { $FocusDistance } else { 'camera' }
    ticks_per_frame = [int](48000 / $fps)
}

function Get-SequenceManifest {
    $filter = '{0}_manifest_frames*.txt' -f $Scene
    foreach ($file in Get-ChildItem -LiteralPath $OutputDirectory -File -Force -Filter $filter) {
        $fields = [hashtable]::new([StringComparer]::Ordinal)
        foreach ($line in Get-Content -LiteralPath $file.FullName -Encoding UTF8) {
            $parts = $line -split '=', 2
            if ($parts.Count -eq 2) {
                $fields[$parts[0]] = $parts[1]
            }
        }
        $mismatches = [Collections.Generic.List[string]]::new()
        foreach ($key in $expected.Keys) {
            if (-not $fields.ContainsKey($key)) {
                $mismatches.Add("$($file.Name) に $key の記録がありません。")
            }
            elseif ($fields[$key] -cne [string]$expected[$key]) {
                $mismatches.Add("$($file.Name) の $key が指定と一致しません（記録値 $($fields[$key])、期待値 $($expected[$key])）。")
            }
        }
        [pscustomobject]@{ Name = $file.Name; Fields = $fields; Mismatches = $mismatches }
    }
}

# manifest の名前には試料数や seed が入らず、同じ範囲を描くと上書きされる。
foreach ($manifest in Get-SequenceManifest) {
    if ($manifest.Mismatches.Count -gt 0) {
        throw "$($manifest.Mismatches -join ' ') 別の出力先を指定してください。"
    }
}

$missing = [Collections.Generic.List[int]]::new()
for ($frame = 0; $frame -lt $Frames; ++$frame) {
    if ((Get-FrameLength $frame) -eq 0) {
        $missing.Add($frame)
    }
}
Write-Host "場面 $Scene の全 $Frames 枚のうち $($missing.Count) 枚を描画します（$($Width)x$Height、$Spp spp）。"

# Start-Process は引数を空白で連結するため、出力先を含む引数は全体を引用符で囲む。
$commonArguments = @(
    "--render-cutscene=$Scene"
    "--render-cutscene-spp=$Spp"
    ('"--render-cutscene-out={0}"' -f ($OutputDirectory -replace '\\', '/'))
    '--renderer=path-tracing'
    '--render-thread=st'
    "--fixed-frame-dt=1/$fps"
    "--path-tracing-frame-duration=1/$fps"
    "--path-tracing-samples-per-frame=$SamplesPerFrame"
    "--path-tracing-sample-batch=$Seed"
    "--path-tracing-shutter=$Shutter"
    "--window-size=$($Width)x$Height"
    '--window-background'
)
if ($PSBoundParameters.ContainsKey('Aperture')) {
    $commonArguments += "--path-tracing-aperture=$Aperture"
}
if ($PSBoundParameters.ContainsKey('FocusDistance')) {
    $commonArguments += "--path-tracing-focus-distance=$FocusDistance"
}

$stopwatch = [Diagnostics.Stopwatch]::StartNew()
$renderedFrames = 0
$checkExit = 0
$index = 0
while ($index -lt $missing.Count) {
    # 範囲の両端を含めて最大 ChunkFrames 枚。描画済みの番号をまたがない。
    $first = $missing[$index]
    $last = $first
    ++$index
    while ($index -lt $missing.Count -and $missing[$index] -eq $last + 1 -and
        $last - $first + 1 -lt $ChunkFrames) {
        $last = $missing[$index]
        ++$index
    }

    $tag = '{0}-frames{1:d6}-{2:d6}' -f $Scene, $first, $last
    $standardOutput = Join-Path $runDirectory "$tag.out.txt"
    $standardError = Join-Path $runDirectory "$tag.err.txt"
    $arguments = $commonArguments + "--render-cutscene-frames=$first-$last"
    Write-Host "フレーム $first から $last までを描画します。"
    $process = Start-Process -FilePath $gamePath -ArgumentList $arguments -WorkingDirectory $repository `
        -RedirectStandardOutput $standardOutput -RedirectStandardError $standardError -NoNewWindow -PassThru
    [void]$process.Handle
    try {
        $process.PriorityClass = [Diagnostics.ProcessPriorityClass]::BelowNormal
    }
    catch {
        Write-Warning "描画プロセスの優先度を下げられませんでした。$($_.Exception.Message)"
    }
    $process.WaitForExit()
    $exitCode = $process.ExitCode
    $process.Dispose()
    if ($exitCode -ne 0) {
        Write-Warning "フレーム $first から $last までの描画に失敗しました（終了コード $exitCode）。"
        foreach ($logPath in $standardOutput, $standardError) {
            Write-Host "ログの末尾（$logPath）"
            Get-Content -LiteralPath $logPath -Tail 20 -ErrorAction SilentlyContinue | Write-Host
        }
        $checkExit = 1
        break
    }
    $renderedFrames += $last - $first + 1
}
$stopwatch.Stop()

# 対象の連番だけを数える。別の設定で書いたファイルや範囲外の番号は含めない。
$exrFiles = 0
$exrBytes = 0L
for ($frame = 0; $frame -lt $Frames; ++$frame) {
    $length = Get-FrameLength $frame
    if ($length -gt 0) {
        ++$exrFiles
        $exrBytes += $length
    }
}
$missingAfter = $Frames - $exrFiles
if ($missingAfter -gt 0) {
    Write-Warning "EXR が見つからないか、ファイルが空のフレームが $missingAfter 枚あります。"
    $checkExit = 1
}

$manifests = @(Get-SequenceManifest)
if ($manifests.Count -eq 0) {
    Write-Warning "場面 $Scene の manifest が $OutputDirectory にありません。"
    $checkExit = 1
}
$manifestPattern = '^' + [regex]::Escape($Scene) + '_manifest_frames([0-9]{6})-([0-9]{6})\.txt$'
$covered = [Collections.BitArray]::new($Frames)
$cutFrames = [Collections.Generic.SortedSet[long]]::new()
# 最初にカットの有無を記録した manifest の名前を残す。未確認のフレームは名前が空のまま。
$cutSources = [string[]]::new($Frames)
$isCut = [bool[]]::new($Frames)
$cutMismatchFrames = [Collections.Generic.HashSet[int]]::new()
foreach ($manifest in $manifests) {
    $fields = $manifest.Fields
    foreach ($message in $manifest.Mismatches) {
        Write-Warning $message
        $checkExit = 1
    }
    if ($manifest.Name -cnotmatch $manifestPattern) {
        Write-Warning "$($manifest.Name) のファイル名が不正です。開始番号と終了番号はそれぞれ6桁です。"
        $checkExit = 1
        continue
    }
    $first = 0
    $count = 0
    if (-not [int]::TryParse($fields['first_frame'], [ref]$first) -or
        -not [int]::TryParse($fields['frame_count'], [ref]$count) -or $count -lt 1 -or
        $first -ne [int]$Matches[1] -or $first + $count - 1 -ne [int]$Matches[2]) {
        Write-Warning "$($manifest.Name) の first_frame と frame_count が不正か、ファイル名の範囲と一致しません。"
        $checkExit = 1
        continue
    }
    $last = $first + $count - 1
    if ($first -lt 0 -or $last -ge $Frames) {
        Write-Warning "$($manifest.Name) の範囲は指定した連番（0〜$($Frames - 1)）を超えています。"
        $checkExit = 1
        continue
    }
    # 欠番を描き直すと、元の範囲と新しい範囲が重なることがある。
    for ($frame = $first; $frame -le $last; ++$frame) {
        $covered[$frame] = $true
    }

    # 番号が一つでも不正なら、この manifest のカットは比較にも集計にも使わない。
    $manifestCuts = [Collections.Generic.HashSet[int]]::new()
    if ($fields['cut_frames'] -ne '') {
        if ($fields['cut_frames'] -notmatch '^[0-9]+(,[0-9]+)*$') {
            Write-Warning "$($manifest.Name) の cut_frames が不正です。"
            $checkExit = 1
            continue
        }
        $validCuts = $true
        foreach ($number in $fields['cut_frames'] -split ',') {
            $cut = 0
            if (-not [int]::TryParse($number, [ref]$cut) -or $cut -lt $first -or $cut -gt $last) {
                Write-Warning "$($manifest.Name) の cut_frames に範囲外の番号 $number があります（範囲 $first〜$last）。"
                $checkExit = 1
                $validCuts = $false
                continue
            }
            [void]$manifestCuts.Add($cut)
        }
        if (-not $validCuts) {
            continue
        }
    }

    # 空の一覧も「全フレームにカットなし」として照合し、食い違いは同じフレームで一度だけ数える。
    for ($frame = $first; $frame -le $last; ++$frame) {
        $hasCut = $manifestCuts.Contains($frame)
        if ($hasCut) {
            [void]$cutFrames.Add($frame)
        }
        if ($null -eq $cutSources[$frame]) {
            $cutSources[$frame] = $manifest.Name
            $isCut[$frame] = $hasCut
        }
        elseif ($isCut[$frame] -ne $hasCut -and $cutMismatchFrames.Add($frame)) {
            if ($cutMismatchFrames.Count -le 5) {
                Write-Warning "フレーム $frame のカットの有無が $($cutSources[$frame]) と $($manifest.Name) で食い違います。"
            }
            $checkExit = 1
        }
    }
}

$uncoveredFrames = 0
$uncoveredExamples = [Collections.Generic.List[int]]::new()
for ($frame = 0; $frame -lt $Frames; ++$frame) {
    if (-not $covered[$frame]) {
        ++$uncoveredFrames
        if ($uncoveredExamples.Count -lt 5) {
            $uncoveredExamples.Add($frame)
        }
    }
}
if ($uncoveredFrames -gt 0) {
    Write-Warning "どの manifest の範囲にも入らないフレームが $uncoveredFrames 枚あります（先頭から $($uncoveredExamples -join ', ')）。"
    $checkExit = 1
}

$summary = @(
    "time=$(Get-Date -Format 'yyyy-MM-ddTHH:mm:ssK')"
    "scene=$Scene"
    "cutscene=$Cutscene"
    "frames=$Frames"
    "size=$($Width)x$Height"
    "spp=$Spp"
    "samples_per_frame=$SamplesPerFrame"
    "seed=$Seed"
    "shutter=$($expected.shutter)"
    "aperture=$($expected.aperture)"
    "focus_distance=$($expected.focus_distance)"
    "configuration=$Configuration"
    "rendered_this_run=$renderedFrames"
    ("render_seconds_this_run={0:F1}" -f $stopwatch.Elapsed.TotalSeconds)
    "exr_files=$exrFiles"
    "exr_bytes=$exrBytes"
    "missing_after=$missingAfter"
    "uncovered_frames=$uncoveredFrames"
    "cut_frames=$($cutFrames -join ',')"
    "cut_mismatch_frames=$($cutMismatchFrames.Count)"
    "check_exit=$checkExit"
    ''
)
Add-Content -LiteralPath (Join-Path $runDirectory "$Scene-summary.txt") -Value $summary -Encoding UTF8
$summary | Write-Host
exit $checkExit
