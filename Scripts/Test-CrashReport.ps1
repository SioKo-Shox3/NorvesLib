# Game に故意に異常を起こし、終了コード、クラッシュ報告、次の起動での異常終了の通知を検査する。
# 使い方（リポジトリのルートから）
#   .\Scripts\Test-CrashReport.ps1
#   .\Scripts\Test-CrashReport.ps1 -Configuration Debug -Kinds av-game,throw-worker,unknown-exit -Frame 60
#   .\Scripts\Test-CrashReport.ps1 -Configuration Release -SmokeOnly
param(
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release')]
    [string]$Configuration = 'RelWithDebInfo',
    [string]$BuildDirectory = 'build',
    [ValidateRange(1, 3600)]
    [int]$TimeoutSeconds = 60,
    [string[]]$Kinds = @(
        'av-game', 'av-render', 'av-worker', 'throw-worker', 'abort', 'stack-overflow',
        'fatal-render', 'fatal-render-st', 'startup-fail', 'unknown-exit'
    ),
    [ValidateRange(1, 100000)]
    [int]$Frame = 30,
    [switch]$SmokeOnly
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$gameLog = Join-Path $repoRoot 'Game.log'
$unknownExitPattern = '^[0-9]{8}-[0-9]{6}-unknown-exit(?:-[2-9])?$'
$expected = @{
    'av-game'         = @{ Kind = 'Crash';          Thread = 'GameThread' }
    'av-render'       = @{ Kind = 'Crash';          Thread = 'RenderThread' }
    'av-worker'       = @{ Kind = 'Crash';          Thread = 'JobSystem Worker *' }
    'throw-worker'    = @{ Kind = 'Terminate';      Thread = 'JobSystem Worker *' }
    'abort'           = @{ Kind = 'Abort';          Thread = 'GameThread' }
    'stack-overflow'  = @{ Kind = 'Crash';          Thread = 'GameThread' }
    'fatal-render'    = @{ Kind = 'FatalRender';    Thread = 'RenderThread' }
    'fatal-render-st' = @{ Kind = 'FatalRender';    Thread = 'GameThread' }
    'startup-fail'    = @{ Kind = 'StartupFailure'; Thread = 'GameThread' }
}

function Read-Fields([string]$Path)
{
    if (-not [IO.File]::Exists($Path)) { throw "ファイルがありません。$Path" }
    $fields = [hashtable]::new([StringComparer]::Ordinal)
    foreach ($line in [IO.File]::ReadAllLines($Path))
    {
        # コマンドラインなど、値に含まれる等号は残す。
        $pair = $line -split '=', 2
        if ($pair.Count -eq 2) { $fields[$pair[0]] = $pair[1] }
    }
    return $fields
}

function Stop-RunningGame([Diagnostics.Process]$Process, [string]$SessionPath)
{
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $limit = $TimeoutSeconds * 1000
    while ($timer.ElapsedMilliseconds -lt $limit)
    {
        if ($Process.HasExited) { throw '強制終了の前に Game が終了しました。' }
        if ([IO.File]::Exists($SessionPath) -and (Read-Fields $SessionPath).state -ceq 'running')
        {
            # ログの書き込みを待つ時間も、この起動の制限時間に含める。
            if ($timer.ElapsedMilliseconds + 3000 -gt $limit)
            {
                throw "running を確認しましたが、制限時間の $TimeoutSeconds 秒までに 3 秒待つ余裕がありません。"
            }
            if ($Process.WaitForExit(3000)) { throw 'running を確認した後、強制終了の前に Game が終了しました。' }
            & taskkill.exe /F /PID $Process.Id 2>$null | Out-Null
            if ($LASTEXITCODE -ne 0 -or -not $Process.WaitForExit(5000))
            {
                throw 'taskkill で Game を強制終了できませんでした。'
            }
            return
        }
        Start-Sleep -Milliseconds 100
    }
    throw "$TimeoutSeconds 秒以内に .session が running になりませんでした。"
}

function Invoke-Game([string]$UserData, [string[]]$Options = @(), [switch]$ExpectCrash, [switch]$ForceExit)
{
    # Start-Process が引数を空白で連結しても、一時フォルダのパスを分割させない。
    $arguments = @('--no-dialog', ('"--user-data-dir={0}"' -f $UserData)) + $Options
    $process = Start-Process -FilePath $gamePath -ArgumentList $arguments -WorkingDirectory $repoRoot -PassThru
    try
    {
        [void]$process.Handle
        if ($ForceExit)
        {
            Stop-RunningGame $process (Join-Path $UserData 'Reports\.session')
            return
        }
        if (-not $process.WaitForExit($TimeoutSeconds * 1000))
        {
            throw "Game が $TimeoutSeconds 秒以内に終了しませんでした。"
        }
        $code = $process.ExitCode
        if ($null -eq $code) { throw 'Game の終了コードを取得できませんでした。' }
        if ($ExpectCrash -and $code -eq 0) { throw '異常終了を指定しましたが、終了コードは 0 でした。' }
        if (-not $ExpectCrash -and $code -ne 0) { throw "Game の終了コードは $code でした。正常終了の 0 を期待しています。" }
    }
    finally
    {
        try
        {
            # 時間切れや .session の読み取り失敗でも、子プロセスごと回収する。
            if (-not $process.HasExited)
            {
                & taskkill.exe /F /T /PID $process.Id 2>$null | Out-Null
                if (-not $process.WaitForExit(5000)) { throw "Game を停止できませんでした。PID=$($process.Id)" }
            }
        }
        finally
        {
            $process.Dispose()
        }
    }
}

function Test-CrashReport([string]$UserData, [string]$Kind)
{
    $Kind = $Kind.ToLowerInvariant()
    $rule = $expected[$Kind]
    if (-not $rule) { throw "指定できない種別です。$Kind" }
    $fireKind = $Kind
    $options = @()
    if ($Kind -eq 'fatal-render-st')
    {
        $fireKind = 'fatal-render'
        $options += '--render-thread=st'
    }
    $options += "--debug-crash=${fireKind}@frame=$Frame"
    Invoke-Game $UserData $options -ExpectCrash

    $reports = Join-Path $UserData 'Reports'
    $folders = @(Get-ChildItem -LiteralPath $reports -Directory -Force |
        Where-Object { $_.Name -cnotmatch $unknownExitPattern })
    if ($folders.Count -ne 1) { throw "unknown-exit を除く報告が $($folders.Count) 件あります。必要な件数は 1 件です。" }
    if ($folders[0].Name -cnotmatch '^[0-9]{8}-[0-9]{6}-[A-Za-z0-9._+-]+$')
    {
        throw "報告フォルダの名前が「日時-ビルドID」の形式と違います。$($folders[0].Name)"
    }

    $directory = $folders[0].FullName
    $report = Read-Fields (Join-Path $directory 'report.txt')
    if ($report.kind -cne $rule.Kind) { throw "kind は「$($report.kind)」です。期待値は「$($rule.Kind)」です。" }
    if ($report.thread_name -cnotlike $rule.Thread)
    {
        throw "thread_name は「$($report.thread_name)」です。期待値は「$($rule.Thread)」です。"
    }
    if ($Kind -eq 'throw-worker' -and $report.what -cnotlike '*debug-crash throw-worker*')
    {
        throw 'what に「debug-crash throw-worker」がありません。'
    }
    if ($Kind -eq 'startup-fail')
    {
        foreach ($key in 'gpu_name', 'gpu_vulkan_version')
        {
            if ([string]::IsNullOrWhiteSpace($report[$key])) { throw "report.txt の $key が空か、欄がありません。" }
        }
    }

    # CrashReporter.cpp の WriteFatalReport は全種別で報告本文の後に WriteLogTail と WriteDump を呼ぶ。
    $tail = Join-Path $directory 'log_tail.txt'
    if (-not [IO.File]::Exists($tail)) { throw 'log_tail.txt がありません。' }
    if (-not [IO.File]::Exists((Join-Path $directory 'crash.dmp'))) { throw 'crash.dmp がありません。' }
    $lines = @([IO.File]::ReadAllLines($tail) | Where-Object { $_ -cmatch '\S' })
    $marker = "DEBUG_CRASH_FIRE kind=$fireKind"
    $pattern = [regex]::Escape($marker) + '(?:\s|$)'
    if (-not ($lines -cmatch $pattern)) { throw "log_tail.txt に「$marker」がありません。" }
    if ($Kind -in 'av-game', 'av-render', 'av-worker', 'throw-worker', 'abort', 'stack-overflow')
    {
        if ($lines[-1] -cnotmatch $pattern) { throw "log_tail.txt の最後の空でない行に「$marker」がありません。" }
    }
    if ((Read-Fields (Join-Path $reports '.session')).state -cne 'reported')
    {
        throw '.session の状態が reported ではありません。'
    }
    return "kind=$($report.kind)、thread_name=$($report.thread_name) で報告されました。"
}

function Test-UnknownExit([string]$UserData)
{
    $reports = Join-Path $UserData 'Reports'
    $notice = '\bPREVIOUS_SESSION_UNKNOWN_EXIT\b'
    [IO.File]::Delete($gameLog)
    Invoke-Game $UserData -ForceExit

    # 2 回目の起動時に Game が前回の Game.log をコピーしてからログを開き直す。
    Invoke-Game $UserData -Options '--exit-after-frames=120'
    if (-not [IO.File]::Exists($gameLog)) { throw '2 回目の Game.log がありません。' }
    if ([IO.File]::ReadAllText($gameLog) -cnotmatch $notice)
    {
        throw '強制終了後の Game.log に PREVIOUS_SESSION_UNKNOWN_EXIT がありません。'
    }
    $folders = @(Get-ChildItem -LiteralPath $reports -Directory -Force |
        Where-Object { $_.Name -cmatch $unknownExitPattern })
    if ($folders.Count -ne 1) { throw "強制終了後の unknown-exit の報告が $($folders.Count) 件です。必要な件数は 1 件です。" }
    $directory = $folders[0].FullName
    if ((Read-Fields (Join-Path $directory 'session.txt')).state -cne 'running')
    {
        throw '前回の .session の写しに state=running がありません。'
    }
    if (-not [IO.File]::Exists((Join-Path $directory 'Game.log'))) { throw '前回の Game.log の写しがありません。' }

    # 3 回目のログが作られなかった場合に、2 回目の通知を再度数えないようにする。
    [IO.File]::Move($gameLog, (Join-Path $UserData 'second-Game.log'))
    Invoke-Game $UserData -Options '--exit-after-frames=120'
    if (-not [IO.File]::Exists($gameLog)) { throw '3 回目の Game.log がありません。' }
    $log = [IO.File]::ReadAllText($gameLog)
    if ([string]::IsNullOrWhiteSpace($log)) { throw '3 回目の Game.log が空です。' }
    if ($log -cmatch $notice) { throw '3 回目の Game.log にも PREVIOUS_SESSION_UNKNOWN_EXIT があります。' }
    if ((Read-Fields (Join-Path $reports '.session')).state -cne 'clean')
    {
        throw '3 回目の終了後の .session が clean ではありません。'
    }
    return '強制終了の記録とログが保存され、次の起動でだけ通知されました。'
}

if ($Configuration -eq 'Release' -and -not $SmokeOnly)
{
    Write-Output '失敗　Release では --debug-crash を使えません。-SmokeOnly を指定してください。'
    exit 1
}
if (-not [IO.Path]::IsPathRooted($BuildDirectory))
{
    $BuildDirectory = Join-Path $repoRoot $BuildDirectory
}
$gamePath = Join-Path $BuildDirectory "Game\$Configuration\Game.exe"
if ($SmokeOnly) { $Kinds = @('smoke') }
if (-not $Kinds)
{
    Write-Output '失敗　-Kinds には種別を 1 つ以上指定してください。'
    exit 1
}

$result = 0
foreach ($kind in $Kinds)
{
    $userData = $null
    try
    {
        if (-not [IO.File]::Exists($gamePath)) { throw "実行ファイルが見つかりません。$gamePath" }
        $userData = Join-Path ([IO.Path]::GetTempPath()) ("NorvesCrash-" + [guid]::NewGuid().ToString('N'))
        [void][IO.Directory]::CreateDirectory($userData)
        if ($SmokeOnly)
        {
            Invoke-Game $userData -Options '--exit-after-frames=120'
            $reports = Join-Path $userData 'Reports'
            if ([IO.Directory]::Exists($reports))
            {
                foreach ($entry in Get-ChildItem -LiteralPath $reports -Force)
                {
                    if ($entry.PSIsContainer -or $entry.Name -cne '.session')
                    {
                        throw "正常終了後の Reports に「$($entry.Name)」が残っています。"
                    }
                }
            }
            $reason = '終了コードは 0 で、報告フォルダはありません。'
        }
        elseif ($kind -eq 'unknown-exit')
        {
            $reason = Test-UnknownExit $userData
        }
        else
        {
            $reason = Test-CrashReport $userData $kind
        }
        Remove-Item -LiteralPath $userData -Recurse -Force
        Write-Output "合格 [$kind] $reason"
    }
    catch
    {
        $result = 1
        $reason = $_.Exception.Message -replace '[\r\n]+', ' '
        if ($userData) { $reason += " 一時フォルダは $userData です。" }
        Write-Output "失敗 [$kind] $reason"
    }
}
exit $result
