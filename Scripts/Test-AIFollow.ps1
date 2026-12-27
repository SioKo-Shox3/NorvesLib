# AI の追従スモークを起動し、Game.log の合格行と終了コードで合否を判定する。
# 使い方（リポジトリのルートから）
#   .\Scripts\Test-AIFollow.ps1
#   .\Scripts\Test-AIFollow.ps1 -Configuration RelWithDebInfo -TimeoutSeconds 200
param(
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'Debug',
    [ValidateRange(1, 2147483)]
    [int]$TimeoutSeconds = 200
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
$gameLog = Join-Path $repoRoot 'Game.log'

try
{
    if (-not [IO.File]::Exists($gamePath)) { throw "実行ファイルが見つかりません。$gamePath" }
    # 前回の合格行を読み取らないように、起動前にログを消す。
    [IO.File]::Delete($gameLog)
    $process = Start-Process -FilePath $gamePath -ArgumentList '--ai-follow-smoke' -WorkingDirectory $repoRoot -PassThru
    try
    {
        [void]$process.Handle
        $finished = $process.WaitForExit($TimeoutSeconds * 1000)
        if (-not $finished -and -not $process.HasExited) { $process.Kill() }
        $process.WaitForExit()
        $exitCode = $process.ExitCode
    }
    finally
    {
        $process.Dispose()
    }

    $lines = @(if ([IO.File]::Exists($gameLog)) { Get-Content -LiteralPath $gameLog -Encoding UTF8 })
    $followLines = $lines -cmatch '\bAI_SMOKE mode=follow\b'
    $followLines | Write-Output
    if (-not $finished) { throw "Game が $TimeoutSeconds 秒以内に終了しませんでした。" }
    if ($exitCode -ne 0) { throw "Game が終了コード $exitCode を返しました。" }
    if (-not $lines) { throw '今回の Game.log がないか空です。' }
    if (-not ($followLines -cmatch '\bAI_SMOKE mode=follow result=pass\b')) { throw '追従スモークの合格行がありません。' }

    Write-Output '追従スモークに合格しました。'
    exit 0
}
catch
{
    Write-Output "追従スモークに失敗しました。$($_.Exception.Message)"
    exit 1
}
