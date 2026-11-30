# カットシーンの確認用シーンを起動し、ログに出た段の順序を照合する。
[CmdletBinding()]
param(
    [ValidateSet("Debug", "RelWithDebInfo", "Release")]
    [string]$Configuration = "Debug",
    [string]$BuildDirectory = "build",
    [string]$Scene = "basic",
    [string[]]$GameArgs = @(),
    [string[]]$ExpectStages = @("ready", "cutscene_push", "cutscene_end", "resumed", "camera_returned"),
    [string]$CapturePng,
    [ValidateRange(1, 600)]
    [int]$TimeoutSeconds = 180,
    [int]$ExitAfterRenderedFrames = 900
)

$ErrorActionPreference = "Stop"

function Assert-CinematicShowcase([bool]$Condition, [string]$Message)
{
    if (-not $Condition)
    {
        throw "カットシーンの確認に失敗しました。$Message"
    }
}

function Quote-ProcessArgument([string]$Value)
{
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]')
    {
        return $Value
    }

    # Start-Process に渡す引数列を、空白や引用符を含む値でも Game が元の引数に分けられる形にする。
    return '"' + ($Value -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

function Stop-CinematicShowcaseProcessTree([System.Diagnostics.Process]$Process)
{
    # taskkill の標準エラーも取り込み、停止結果とログの末尾をまとめて報告する。
    $ErrorActionPreference = "Continue"
    $taskKillOutput = & taskkill.exe /PID $Process.Id /T /F 2>&1
    $taskKillExitCode = $LASTEXITCODE
    $processExited = $Process.WaitForExit(5000)
    return "taskkill.exe の終了コードは $taskKillExitCode、Game の終了確認は $processExited です。$($taskKillOutput -join ' ')"
}

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not [IO.Path]::IsPathRooted($BuildDirectory))
{
    $BuildDirectory = Join-Path $repoRoot $BuildDirectory
}
$gamePath = Join-Path $BuildDirectory "Game\$Configuration\Game.exe"
Assert-CinematicShowcase ([IO.File]::Exists($gamePath)) "実行ファイルが見つかりません。$gamePath"

$arguments = @("--cinematic-showcase=$Scene", "--window-background")
if ($ExitAfterRenderedFrames -ne 0 -and -not ($GameArgs -cmatch '^--exit-after-rendered-frames(?:=|$)'))
{
    $arguments += "--exit-after-rendered-frames=$ExitAfterRenderedFrames"
}
if ($CapturePng)
{
    $CapturePng = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CapturePng)
    # 以前の画像だけが残った場合を検出するため、起動前の更新日時を控える。
    $previousCaptureWriteTime = if ([IO.File]::Exists($CapturePng))
    {
        [IO.File]::GetLastWriteTimeUtc($CapturePng)
    }
    $arguments += "--capture-png=$CapturePng"
}
$arguments += $GameArgs
$argumentLine = ($arguments | ForEach-Object { Quote-ProcessArgument $_ }) -join ' '

# 起動ごとの作業ディレクトリに Game.log と標準出力・標準エラーを保存する。
$runDirectory = Join-Path ([IO.Path]::GetTempPath()) "NorvesLibCinematicShowcase-$([guid]::NewGuid().ToString('N'))"
[void][IO.Directory]::CreateDirectory($runDirectory)
$logPath = Join-Path $runDirectory "Game.log"
$stdoutPath = Join-Path $runDirectory "stdout.txt"
$stderrPath = Join-Path $runDirectory "stderr.txt"
$process = Start-Process -FilePath $gamePath -ArgumentList $argumentLine -WorkingDirectory $runDirectory -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
try
{
    [void]$process.Handle
    if (-not $process.WaitForExit($TimeoutSeconds * 1000))
    {
        $termination = Stop-CinematicShowcaseProcessTree $process
        $logTails = foreach ($path in @($logPath, $stdoutPath, $stderrPath))
        {
            if ([IO.File]::Exists($path))
            {
                $tail = Get-Content -LiteralPath $path -Encoding UTF8 -Tail 30 -ErrorAction SilentlyContinue
                "[$([IO.Path]::GetFileName($path))]$([Environment]::NewLine)$($tail -join [Environment]::NewLine)"
            }
        }
        Assert-CinematicShowcase $false "$TimeoutSeconds 秒で Game が終了しませんでした。$termination ログの保存先は $runDirectory です。$([Environment]::NewLine)$($logTails -join [Environment]::NewLine)"
    }
    $exitCode = $process.ExitCode
}
finally
{
    $process.Dispose()
}

# 出力先ごとの重複や並び替えを避けるため、段は Game.log に記録された順に読む。
$markerPattern = '\bCINEMATIC_SHOWCASE scene=' + [regex]::Escape($Scene) + ' stage=(\S+)'
$markers = @(if ([IO.File]::Exists($logPath))
{
    Select-String -LiteralPath $logPath -Encoding UTF8 -CaseSensitive -Pattern $markerPattern
})
$stages = @(foreach ($marker in $markers)
{
    $marker.Matches[0].Groups[1].Value
})
$failedLines = @(foreach ($marker in $markers)
{
    if ($marker.Matches[0].Groups[1].Value -ceq "failed")
    {
        $marker.Line
    }
})
Assert-CinematicShowcase ($failedLines.Count -eq 0) "Game が失敗を記録しました。終了コードは $exitCode です。ログの保存先は $runDirectory です。$([Environment]::NewLine)$($failedLines -join [Environment]::NewLine)"
Assert-CinematicShowcase ($exitCode -eq 0) "Game の終了コードは $exitCode です。ログの保存先は $runDirectory です。"

$nextStage = 0
foreach ($stage in $stages)
{
    if ($nextStage -lt $ExpectStages.Count -and $stage -ceq $ExpectStages[$nextStage])
    {
        ++$nextStage
    }
}
if ($nextStage -lt $ExpectStages.Count)
{
    $missingStages = $ExpectStages | Select-Object -Skip $nextStage
    Assert-CinematicShowcase $false "見つかった段は [$($stages -join ',')] です。期待した順序で続く段 [$($missingStages -join ',')] がありません。ログの保存先は $runDirectory です。"
}

if ($CapturePng)
{
    Assert-CinematicShowcase ([IO.File]::Exists($CapturePng)) "PNG が見つかりません。$CapturePng"
    $capture = Get-Item -LiteralPath $CapturePng
    Assert-CinematicShowcase ($capture.Length -gt 0) "PNG は 0 バイトです。$CapturePng"
    Assert-CinematicShowcase ($null -eq $previousCaptureWriteTime -or $capture.LastWriteTimeUtc -ne $previousCaptureWriteTime) "PNG の更新日時が起動前と同じです。$CapturePng"
}

Write-Output "CINEMATIC_SHOWCASE_CHECK result=pass scene=$Scene stages=$($stages -join ',')"
