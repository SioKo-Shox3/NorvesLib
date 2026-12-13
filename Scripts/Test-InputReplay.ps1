# sandbox で同じ入力を 2 回再生し、先頭から -Frames フレーム分の位置と回転を CSV の行ごとに比べる。
# 合格には、2 回とも比較範囲の最後まで再生し、範囲内の全行で対象の Entity が見つかることが必要。
# -Entities にはカンマ区切りで名前を指定する。@active-camera は現在の主カメラを指す。
# 各回の CSV と Game.log は -OutDir に保存する。sandbox と再生開始ログを使える開発ビルドで実行する。
# リポジトリのルートからの実行例
#   .\Scripts\Test-InputReplay.ps1
#   .\Scripts\Test-InputReplay.ps1 -Configuration RelWithDebInfo -Frames 300 -Entities '@active-camera'
param(
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release')]
    [string]$Configuration = 'Debug',
    [string]$Replay = (Join-Path $PSScriptRoot 'InputReplays\sandbox-walk.nvinput'),
    [int]$Frames = 600,
    [string]$Entities = '@active-camera',
    [int]$TimeoutSeconds = 300,
    [string]$OutDir = (Join-Path $PSScriptRoot '..\build\input-replay')
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
$gameLog = Join-Path $repoRoot 'Game.log'

function Invoke-ReplayRun([int]$Run)
{
    $csvPath = Join-Path $outputDir "run$Run.csv"
    $logPath = Join-Path $outputDir "run$Run.Game.log"
    # 前回の記録が残っていても今回の結果として読まない。
    foreach ($path in $csvPath, $logPath, $gameLog) { [IO.File]::Delete($path) }
    $arguments = @(
        '--scene=sandbox'
        '--fixed-frame-dt=1/60'
        "--input-replay=`"$replayPath`""
        "--state-trace=`"$csvPath`""
        "--state-trace-entities=`"$Entities`""
        '--wait-for-asset-settle'
        "--exit-after-rendered-frames=$([long]$Frames + 60)"
        '--window-background'
    )
    $process = Start-Process -FilePath $gamePath -ArgumentList $arguments -WorkingDirectory $repoRoot -PassThru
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
        if ([IO.File]::Exists($gameLog)) { [IO.File]::Copy($gameLog, $logPath) }
    }

    if (-not $finished) { throw "timeout run=$Run（$TimeoutSeconds 秒で終了しませんでした）" }
    if ($exitCode -ne 0) { throw "game_exit run=$Run exit_code=$exitCode（Game が異常終了しました）" }
    if (-not [IO.File]::Exists($logPath) -or
        -not (Select-String -LiteralPath $logPath -Pattern '\bINPUT_REPLAY_START\b' -CaseSensitive -Quiet -Encoding UTF8))
    {
        throw "missing_replay_start run=$Run（今回の Game.log に INPUT_REPLAY_START がありません）"
    }
    $endPattern = '\bINPUT_REPLAY_END played=(?<played>[0-9]+) frames=[0-9]+ reason=(?<reason>\S+)'
    $replayEnd = Select-String -LiteralPath $logPath -Pattern $endPattern -CaseSensitive -Encoding UTF8 |
        Select-Object -Last 1
    if ($null -eq $replayEnd)
    {
        throw "missing_replay_end run=$Run（今回の Game.log に INPUT_REPLAY_END がありません）"
    }
    $played = [long]$replayEnd.Matches[0].Groups['played'].Value
    if ($played -lt $Frames)
    {
        $reason = $replayEnd.Matches[0].Groups['reason'].Value
        throw "replay_short run=$Run played=$played expected=$Frames reason=$reason（再生したフレーム数が比べるフレーム数に足りません）"
    }
    if (-not [IO.File]::Exists($csvPath)) { throw "missing_csv run=$Run（$csvPath がありません）" }
    return $csvPath
}

function Read-ReplayTrace([string]$Path, [int]$Run)
{
    # 数値の丸めや並べ替えを避け、見出しと対象フレームの行を元の順で残す。
    $rows = [Collections.Generic.List[string]]::new()
    $counts = [int[]]::new($Frames)
    foreach ($line in [IO.File]::ReadLines($Path))
    {
        if ($rows.Count -eq 0) { $rows.Add($line); continue }
        if ($line -cnotmatch '^([0-9]+),') { throw "invalid_frame run=$Run（フレーム番号を読めません。$line）" }
        $frame = [long]$Matches[1]
        if ($frame -ge $Frames) { continue }
        $columns = $line.Split(',')
        if ($columns[2] -cne '1')
        {
            throw "entity_missing run=$Run frame=$frame entity=$($columns[1])（対象の Entity の状態を取れませんでした）"
        }
        ++$counts[$frame]
        $rows.Add($line)
    }
    if ($rows.Count -eq 0) { throw "empty_csv run=$Run（CSV が空です）" }
    for ($frame = 0; $frame -lt $Frames; ++$frame)
    {
        if ($counts[$frame] -ne $entityCount)
        {
            throw "row_count run=$Run frame=$frame expected=$entityCount actual=$($counts[$frame])（選択した数と行数が一致しません）"
        }
    }
    return ,$rows
}

try
{
    if ($Frames -lt 1) { throw 'invalid_frames（-Frames は 1 以上にしてください）' }
    if ($TimeoutSeconds -lt 1 -or $TimeoutSeconds -gt 2147483)
    {
        throw 'invalid_timeout（-TimeoutSeconds は 1〜2147483 の範囲で指定してください）'
    }
    $names = @($Entities.Split(',') | ForEach-Object { $_.Trim() })
    if ($names -contains '') { throw 'invalid_entities（-Entities に空の名前があります）' }
    $entityCount = $names.Count
    $Entities = $names -join ','
    if (-not [IO.File]::Exists($gamePath)) { throw "game_missing（実行ファイルがありません。$gamePath）" }
    if (-not (Test-Path -LiteralPath $Replay -PathType Leaf)) { throw "replay_missing（入力記録がありません。$Replay）" }
    $replayPath = (Resolve-Path -LiteralPath $Replay).ProviderPath
    $outputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
    [void][IO.Directory]::CreateDirectory($outputDir)

    $firstPath = Invoke-ReplayRun 1
    $secondPath = Invoke-ReplayRun 2
    $first = Read-ReplayTrace $firstPath 1
    $second = Read-ReplayTrace $secondPath 2
    for ($i = 0; $i -lt $first.Count; ++$i)
    {
        if (-not [string]::Equals($first[$i], $second[$i], [StringComparison]::Ordinal))
        {
            $frame = if ($i -eq 0) { 'header' } else { $first[$i].Split(',')[0] }
            Write-Output "最初の相違は frame=$frame です。"
            Write-Output "1 回目 $($first[$i])"
            Write-Output "2 回目 $($second[$i])"
            throw "mismatch frame=$frame"
        }
        if ($i -eq 0 -and $first[0] -cne 'frame,entity,found,px,py,pz,qx,qy,qz,qw')
        {
            throw "invalid_header（CSV の見出しが違います。$($first[0])）"
        }
    }
    Write-Output "INPUT_REPLAY_TEST result=pass frames=$Frames rows=$($first.Count - 1)"
    exit 0
}
catch
{
    Write-Output "INPUT_REPLAY_TEST result=fail reason=$($_.Exception.Message)"
    exit 1
}
