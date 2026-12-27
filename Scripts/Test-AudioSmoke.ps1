<#
目的: Windows で Game.exe の音声を再生し、Game.log から再生と終了の成否を確認する。
引数: -Mode は basic（既定、雨と足音 100 回）、spatial（定位・距離・ダッキング・残響）、
      stream（3 本の連続再生）、ambience（雨量に応じた環境音と地表別の足音）から選ぶ。
      -Configuration は Debug（既定）または RelWithDebInfo。-BuildDirectory の既定は build。
      -TimeoutSeconds は Game の待ち時間の上限。既定の 0 なら basic と spatial は 180 秒、
      stream は再生時間に 180 秒、ambience は雨の時間に 120 秒を加えた長さにする。
      -EvidenceDir を指定するとログと result.json を保存する。相対パスはリポジトリのルートから指定する。
      stream 専用の -Minutes は再生時間（既定 10 分、0 分を超え 1440 分以下）。
      -HitchAtSeconds は再生開始から処理を止めるまでの秒数（省略時は再生時間の半分）。
      -HitchMs は停止する長さ（既定 300 ミリ秒、0〜10000 の整数）。0 なら止めない。
      -StreamOgg に Vorbis の .ogg を 1〜3 本指定する。3 本に満たないときは順に繰り返す。
      省略時は libvorbis を含む外部の ffmpeg.exe を -FfmpegPath か PATH から探し、
      雨と風の WAV を変換する。
      -AllowUnderruns を付けると音声バッファが空になっても、その回数を合否の判定に使わない。
      ambience 専用の -RainSeconds は雨が強まり、やむまでの秒数（既定 40、範囲 5〜3600）。
出力: 合格した主な AUDIO_SMOKE の行と、最後に AUDIO_SMOKE result=pass を出力する。
終了コード: 成功は 0。準備・起動・時間切れ・ログの検査で失敗した場合は例外で 1。
使い方の例
    .\Scripts\Test-AudioSmoke.ps1
    .\Scripts\Test-AudioSmoke.ps1 -Mode spatial -Configuration RelWithDebInfo
    .\Scripts\Test-AudioSmoke.ps1 -Mode stream -Minutes 2 -HitchAtSeconds 30 -EvidenceDir .\logs\audio
    .\Scripts\Test-AudioSmoke.ps1 -Mode stream -StreamOgg .\a.ogg,.\b.ogg -HitchMs 0
    .\Scripts\Test-AudioSmoke.ps1 -Mode ambience -RainSeconds 40
#>
[CmdletBinding()]
param(
    [ValidateSet('basic', 'spatial', 'stream', 'ambience')]
    [string]$Mode = 'basic',
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'Debug',
    [string]$BuildDirectory = 'build',
    # WaitForExit に渡すミリ秒が符号付き 32 ビット整数に収まる範囲。
    [ValidateRange(0, 2147483)]
    [int]$TimeoutSeconds = 0,
    [string]$EvidenceDir,
    [double]$Minutes = 10,
    [double]$HitchAtSeconds,
    [double]$HitchMs = 300,
    [ValidateNotNullOrEmpty()]
    [ValidateCount(1, 3)]
    [string[]]$StreamOgg,
    [string]$FfmpegPath,
    [switch]$AllowUnderruns,
    [double]$RainSeconds = 40
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$assetRoot = Join-Path $repoRoot 'Assets'
$invariant = [Globalization.CultureInfo]::InvariantCulture
$utf8 = [Text.UTF8Encoding]::new($false)

function Get-AudioPath([string]$Path)
{
    return [IO.Path]::GetFullPath([IO.Path]::Combine($repoRoot, $Path))
}

function Assert-AudioSmoke([bool]$Condition, [string]$Message)
{
    if (-not $Condition)
    {
        throw $Message
    }
}

function Get-AudioOwnedDescendantProcessIds([int]$RootProcessId)
{
    $processTable = @(Get-CimInstance Win32_Process -ErrorAction Stop | Select-Object ProcessId, ParentProcessId)
    $pending = [Collections.Generic.Queue[int]]::new()
    $descendants = [Collections.Generic.List[int]]::new()
    $pending.Enqueue($RootProcessId)
    while ($pending.Count -gt 0)
    {
        $parentId = $pending.Dequeue()
        foreach ($candidate in $processTable)
        {
            if ([int]$candidate.ParentProcessId -eq $parentId)
            {
                $childId = [int]$candidate.ProcessId
                if (-not $descendants.Contains($childId))
                {
                    $descendants.Add($childId)
                    $pending.Enqueue($childId)
                }
            }
        }
    }
    return $descendants.ToArray()
}

function ConvertTo-AudioProcessArgument([string]$Argument)
{
    # Start-Process が連結する引数でも、空白・引用符・末尾の区切りを保持する。
    $quoted = [regex]::Replace($Argument, '(\\*)"', '$1$1\"')
    $quoted = [regex]::Replace($quoted, '(\\+)$', '$1$1')
    return '"' + $quoted + '"'
}

function Invoke-AudioOwnedProcess([string]$Exe, [string[]]$Arguments, [string]$RunDirectory, [double]$LimitSeconds)
{
    [void][IO.Directory]::CreateDirectory($RunDirectory)
    $stdout = Join-Path $RunDirectory "stdout.txt"
    $stderr = Join-Path $RunDirectory "stderr.txt"
    $argumentLine = ($Arguments | ForEach-Object { ConvertTo-AudioProcessArgument $_ }) -join ' '
    $process = Start-Process -FilePath $Exe -ArgumentList $argumentLine -WorkingDirectory $RunDirectory -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $rootProcessId = [int]$process.Id
    try
    {
        [void]$process.Handle
        $limitMs = [int][Math]::Ceiling($LimitSeconds * 1000)
        if (-not $process.WaitForExit($limitMs))
        {
            # 親が終了する前に子孫を控え、ツリー停止後も残ったプロセスを確かめる。
            $ownedProcessIds = @($rootProcessId) + @(Get-AudioOwnedDescendantProcessIds $rootProcessId)
            $taskkillOutput = & taskkill.exe /PID $rootProcessId /T /F 2>&1
            $taskkillExitCode = $LASTEXITCODE
            $rootStopped = $process.WaitForExit(5000)
            $process.Refresh()
            $remaining = @($ownedProcessIds | Where-Object { $null -ne (Get-Process -Id $_ -ErrorAction SilentlyContinue) })
            Assert-AudioSmoke ($taskkillExitCode -eq 0 -and $rootStopped -and $process.HasExited -and $remaining.Count -eq 0) "所有プロセスの停止に失敗しました。pid=$rootProcessId taskkill_exit=$taskkillExitCode remaining=$($remaining -join ',') output=$($taskkillOutput -join ' ')"
            throw "プロセスが時間切れになりました。pid=$rootProcessId timeout_seconds=$LimitSeconds"
        }
        $process.Refresh()
        $remaining = @(Get-AudioOwnedDescendantProcessIds $rootProcessId | Where-Object { $null -ne (Get-Process -Id $_ -ErrorAction SilentlyContinue) })
        if ($remaining.Count -ne 0)
        {
            foreach ($childId in $remaining)
            {
                & taskkill.exe /PID $childId /T /F 2>&1 | Out-Null
            }
            throw "親の終了後に子孫が残りました。pid=$rootProcessId children=$($remaining -join ',')"
        }
        return [int]$process.ExitCode
    }
    finally
    {
        $process.Refresh()
        if (-not $process.HasExited)
        {
            & taskkill.exe /PID $rootProcessId /T /F 2>&1 | Out-Null
            [void]$process.WaitForExit(5000)
        }
        $process.Dispose()
    }
}

function Invoke-AudioCook([string]$Source, [string]$Logical, [string]$EntryType, [string]$Format)
{
    Assert-AudioSmoke ([IO.File]::Exists($Source)) "入力ファイルがありません。$Source"
    $name = $Logical.Replace('/', '_')
    $relativePackage = "Cooked/$name.nvpkg"
    $package = Join-Path $runtimeRoot $relativePackage
    $itemManifest = Join-Path $runtimeRoot "manifest-$($script:aggregateAssets.Count).json"
    $toolDirectory = Join-Path $runRoot "assetcook-$name"
    $kind = 'audio'
    $entry = "$name.nvaud"
    if ($EntryType -eq 'Raw')
    {
        $kind = 'raw'
        $entry = '__raw__'
    }
    $arguments = @(
        '--input', $Source, '--out', $package, '--manifest', $itemManifest,
        '--logical', $Logical, '--kind', $kind, '--entry', $entry,
        '--entry-type', $EntryType, '--format', $Format, '--variant', 'default'
    )
    $toolExit = Invoke-AudioOwnedProcess $assetCookPath $arguments $toolDirectory 120
    Assert-AudioSmoke ($toolExit -eq 0) "AssetCook が失敗しました。logical=$Logical exit=$toolExit"

    $cookedManifest = [IO.File]::ReadAllText($itemManifest) | ConvertFrom-Json
    $assets = $cookedManifest.assets
    Assert-AudioSmoke ($assets -is [array] -and $assets.Count -eq 1) "AssetCook の目録に素材が 1 件だけ含まれている必要があります。logical=$Logical"
    $asset = $assets[0]
    Assert-AudioSmoke ($asset.logical_path -ceq $Logical) "目録の論理パスが違います。expected=$Logical actual=$($asset.logical_path)"
    Assert-AudioSmoke ($asset.cooked_package -ceq $relativePackage) "目録のパッケージのパスが違います。expected=$relativePackage actual=$($asset.cooked_package)"
    [void]$script:aggregateAssets.Add($asset)
}

function New-AudioStreamBank
{
    $sources = @()
    if ($null -ne $StreamOgg -and $StreamOgg.Count -gt 0)
    {
        foreach ($file in $StreamOgg)
        {
            $path = Get-AudioPath $file
            Assert-AudioSmoke ([IO.Path]::GetExtension($path) -eq '.ogg' -and [IO.File]::Exists($path)) "指定した .ogg が見つかりません。$path"
            $sources += $path
        }
    }
    else
    {
        $encoder = if ($FfmpegPath)
        {
            Get-AudioPath $FfmpegPath
        }
        else
        {
            (Get-Command ffmpeg.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
        }
        Assert-AudioSmoke ([IO.File]::Exists($encoder)) '-StreamOgg で Vorbis の .ogg を指定してください。WAV から変換する場合は libvorbis を含む ffmpeg.exe を -FfmpegPath で指定するか、PATH に追加してください。'
        foreach ($name in 'rain_light_loop', 'rain_heavy_loop', 'wind_loop')
        {
            $wav = Join-Path $assetRoot "Audio\Provisional\$name.wav"
            $ogg = Join-Path $runtimeRoot "$name.ogg"
            $arguments = @('-nostdin', '-hide_banner', '-loglevel', 'error', '-i', $wav, '-c:a', 'libvorbis', $ogg)
            $toolExit = Invoke-AudioOwnedProcess $encoder $arguments (Join-Path $runRoot "ffmpeg-$name") 120
            Assert-AudioSmoke ($toolExit -eq 0) "WAV を変換できません。入力と ffmpeg の libvorbis 対応を確認してください。input=$wav exit=$toolExit"
            $sources += $ogg
        }
    }

    $sounds = @()
    for ($number = 1; $number -le 3; ++$number)
    {
        $logical = "Audio/Smoke/stream_$number.ogg"
        $source = $sources[($number - 1) % $sources.Count]
        Invoke-AudioCook $source $logical 'Aud1' 'nvaud.v1.vorbis'
        $sounds += @{
            id = "AudioSmoke.Stream$number"
            clips = @($logical)
            stream = $true
            loop = $true
            bus = 'music'
            spatial = '2d'
            max_instances = 1
            volume_db = -6
        }
    }
    $bankLogical = 'Audio/Banks/audio_smoke_stream.soundbank.json'
    $bankPath = Join-Path $runtimeRoot $bankLogical
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($bankPath))
    $json = @{
        version = 1
        sounds = $sounds
    } | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText($bankPath, $json, $utf8)
    Invoke-AudioCook $bankPath $bankLogical 'Raw' 'raw.v0'
}

# Game.log のうち、今回の起動で出た行だけを古い順に読む。標準出力には同じ行が出る。
function Read-AudioLog([string]$GameDirectory, $Rows)
{
    $logPath = Join-Path $GameDirectory 'Game.log'
    Assert-AudioSmoke ([IO.File]::Exists($logPath)) 'Game.log がありません。'
    # 容量の上限で Game.log が分割されると、直前の部分は Game.1.log に移る。
    $paths = @($logPath)
    for ($index = 1; ; ++$index)
    {
        $backup = Join-Path $GameDirectory "Game.$index.log"
        if (-not [IO.File]::Exists($backup))
        {
            break
        }
        $paths = @($backup) + $paths
    }
    foreach ($path in $paths)
    {
        foreach ($line in [IO.File]::ReadLines($path))
        {
            $offset = $line.IndexOf('AUDIO_SMOKE stage=', [StringComparison]::Ordinal)
            if ($offset -lt 0)
            {
                continue
            }
            $message = $line.Substring($offset).TrimEnd()
            if ($message -cmatch '^AUDIO_SMOKE stage=failure\b')
            {
                throw "Game が音声の失敗を報告しました。$message"
            }
            $Rows.Enqueue($message)
        }
    }
}

function Get-NextAudioStage($Rows)
{
    if ($Rows.Count -gt 0)
    {
        return $Rows.Peek().Substring('AUDIO_SMOKE stage='.Length).Split(' ')[0]
    }
}

# 先頭の 1 行を取り出して全体を照合し、段の重複や順序の違いも検出する。
function Read-AudioMarker($Rows, [string]$Pattern)
{
    $stage = $Pattern.Split(' ')[0]
    Assert-AudioSmoke ($Rows.Count -gt 0) "Game.log に stage=$stage がありません。"
    $line = $Rows.Dequeue()
    $marker = [regex]::Match($line, '^AUDIO_SMOKE stage=' + $Pattern + '$')
    Assert-AudioSmoke $marker.Success "stage=$stage の位置に予期しない行があります。$line"
    return $marker
}

function Assert-AudioSpatial($Rows)
{
    (Read-AudioMarker $Rows 'spatial_started listener=(?:camera|origin) radius=5\.0 period=8\.0 laps=2').Value
    $count = 0
    $seenRight = $false
    $seenLeft = $false
    while ((Get-NextAudioStage $Rows) -ceq 'spatial')
    {
        $row = Read-AudioMarker $Rows 'spatial azimuth=(\d+\.\d) gainL=(\d+\.\d{4}) gainR=(\d+\.\d{4}) dist=(\d+\.\d{3})'
        $angle = [double]$row.Groups[1].Value
        $left = [double]$row.Groups[2].Value
        $right = [double]$row.Groups[3].Value
        $distance = [double]$row.Groups[4].Value
        Assert-AudioSmoke ($distance -ge 4.8 -and $distance -le 5.2) "周回の距離が 5.0 ± 0.2 m の範囲外です。$($row.Value)"
        if ($angle -ge 30 -and $angle -le 150)
        {
            Assert-AudioSmoke ($right -gt $left) "右側で右の音が左より大きくありません。$($row.Value)"
            $seenRight = $true
        }
        elseif ($angle -ge 210 -and $angle -le 330)
        {
            Assert-AudioSmoke ($left -gt $right) "左側で左の音が右より大きくありません。$($row.Value)"
            $seenLeft = $true
        }
        ++$count
    }
    Assert-AudioSmoke ($count -ge 30 -and $seenRight -and $seenLeft) "周回の記録が 30 行未満か、左右の記録がそろっていません。count=$count"
    (Read-AudioMarker $Rows 'spatial_done laps=2').Value

    $seenVirtual = $false
    while ((Get-NextAudioStage $Rows) -ceq 'distance')
    {
        $row = Read-AudioMarker $Rows 'distance dist=\d+\.\d{3} gainL=\d+\.\d{4} gainR=\d+\.\d{4} virtual=([01])'
        if ($row.Groups[1].Value -eq '1')
        {
            $seenVirtual = $true
        }
    }
    $row = Read-AudioMarker $Rows 'distance_done virtualize=(\d+) devirtualize=(\d+)'
    Assert-AudioSmoke ($seenVirtual -and [uint64]$row.Groups[1].Value -gt 0 -and $row.Groups[1].Value -eq $row.Groups[2].Value) "休眠と復帰を確認できません。$($row.Value)"
    $row.Value

    do
    {
        [void](Read-AudioMarker $Rows 'duck gain=\d+\.\d{4}')
    }
    while ((Get-NextAudioStage $Rows) -ceq 'duck')
    $row = Read-AudioMarker $Rows 'duck_done triggers=3 min_gain=(\d+\.\d{4}) end_gain=(\d+\.\d{4})'
    Assert-AudioSmoke ([double]$row.Groups[1].Value -lt 0.5 -and [double]$row.Groups[2].Value -ge 0.9) "ダッキングの減衰または復帰が不十分です。$($row.Value)"
    $row.Value

    $previous = $null
    while ((Get-NextAudioStage $Rows) -ceq 'reverb')
    {
        $row = Read-AudioMarker $Rows 'reverb enclosure=(\d+\.\d{3}) decay=\d+\.\d{3} room_hf=-?\d+\.\d'
        $enclosure = [double]$row.Groups[1].Value
        if ($null -eq $previous)
        {
            Assert-AudioSmoke ($enclosure -lt 0.1) "最初の閉鎖度が 0.1 以上です。$($row.Value)"
        }
        else
        {
            Assert-AudioSmoke ($enclosure -ge $previous) "閉鎖度が下がりました。previous=$previous $($row.Value)"
        }
        $previous = $enclosure
    }
    Assert-AudioSmoke ($previous -eq 1.0) '閉鎖度が 1.000 に達していません。'
    (Read-AudioMarker $Rows 'reverb_done enclosure=1\.000 decay=\d+\.\d{3} room_hf=-?\d+\.\d').Value
}

function Assert-AudioStream($Rows)
{
    $row = Read-AudioMarker $Rows 'stream_started streams=3 minutes=\d+\.\d{2} hitch_at=\d+\.\d hitch_ms=(\d+) fill_ms=\d+\.\d{3}'
    Assert-AudioSmoke ([int]$row.Groups[1].Value -eq $HitchMs) "指定した停止時間と違います。$($row.Value)"
    $row.Value
    $expected = [int]($HitchMs -gt 0)
    $hitches = 0
    while ((Get-NextAudioStage $Rows) -cin 'stream_hitch', 'stream_progress')
    {
        if ((Get-NextAudioStage $Rows) -ceq 'stream_hitch')
        {
            $row = Read-AudioMarker $Rows 'stream_hitch at=\d+\.\d{3} requested_ms=(\d+) slept_ms=\d+\.\d'
            ++$hitches
            Assert-AudioSmoke ($hitches -eq $expected -and [int]$row.Groups[1].Value -eq $HitchMs) "指定と異なる停止です。$($row.Value)"
            $row.Value
        }
        else
        {
            [void](Read-AudioMarker $Rows 'stream_progress elapsed=\d+\.\d underruns=\d+ decode_ms_avg=\d+\.\d{3} decode_ms_max=\d+\.\d{3}')
        }
    }
    $row = Read-AudioMarker $Rows 'stream_done streams=3 elapsed=\d+\.\d hitches=(\d+) underruns=(\d+) frames=\d+ decode_frames=\d+ decode_ms_avg=\d+\.\d{3} decode_ms_max=\d+\.\d{3}'
    Assert-AudioSmoke ($hitches -eq $expected -and [int]$row.Groups[1].Value -eq $expected) "停止回数が違います。expected=$expected $($row.Value)"
    Assert-AudioSmoke ($AllowUnderruns -or $row.Groups[2].Value -eq '0') "音声バッファが空になりました。$($row.Value)"
    $row.Value
}

function Assert-AudioAmbience($Rows, $Footsteps)
{
    (Read-AudioMarker $Rows 'ambience_started rain_seconds=\d+\.\d layers=\d+ surfaces=3 surface_source=synthetic').Value
    $entries = @($Footsteps.entries.PSObject.Properties.Name)
    $surfaces = @{}
    $finished = $false
    $seenLayer = $false
    $seenAmbience = $false
    while ((Get-NextAudioStage $Rows) -cin 'ambience', 'ambience_layer', 'footstep', 'footsteps_done')
    {
        switch (Get-NextAudioStage $Rows)
        {
            'ambience'
            {
                [void](Read-AudioMarker $Rows 'ambience elapsed=\d+\.\d rain=\d+\.\d{3} active=\d+ dormant=\d+')
                $seenAmbience = $true
            }
            'ambience_layer'
            {
                [void](Read-AudioMarker $Rows 'ambience_layer id=\S+ gain=\d+\.\d{4} dormant=[01]')
                $seenLayer = $true
            }
            'footstep'
            {
                $row = Read-AudioMarker $Rows 'footstep key=(\S+) resolved=(\S+) foot=\d+ gait=(\d+) surface=(Grass|Dirt|Rock) wetness=\d+\.\d{2} result=(played|failed)'
                Assert-AudioSmoke (-not $finished) "足音の集計後に接地がありました。$($row.Value)"
                $gaitIndex = [int]$row.Groups[3].Value
                Assert-AudioSmoke ($gaitIndex -lt $Footsteps.gait_names.Count) "歩様が未定義です。$($row.Value)"
                $gait = $Footsteps.gait_names[$gaitIndex].ToLowerInvariant()
                $surface = $row.Groups[4].Value.ToLowerInvariant()
                $key = "footstep.$gait.$surface"
                $resolved = 'none'
                foreach ($candidate in $key, "footstep.$gait.default", "footstep.default.$surface", 'footstep.default.default')
                {
                    if ($entries -ccontains $candidate)
                    {
                        $resolved = $candidate
                        break
                    }
                }
                Assert-AudioSmoke ($row.Groups[1].Value -ceq $key -and $row.Groups[2].Value -ceq $resolved) "足音のキーが違います。expected_key=$key expected_resolved=$resolved $($row.Value)"
                Assert-AudioSmoke ($resolved -ne 'none' -and $row.Groups[5].Value -eq 'played') "足音を再生できませんでした。$($row.Value)"
                if (-not $surfaces.ContainsKey($surface))
                {
                    $surfaces[$surface] = $true
                    $row.Value
                }
            }
            'footsteps_done'
            {
                Assert-AudioSmoke (-not $finished) '足音の集計が重複しています。'
                Assert-AudioSmoke ($surfaces.Count -eq 3) 'Grass、Dirt、Rock の接地がそろっていません。'
                (Read-AudioMarker $Rows 'footsteps_done submitted=\d+ played=\d+ unresolved=0 play_failed=0').Value
                # 足音の集計後も、すべての層が休眠するまで環境音の記録が続く。
                $finished = $true
            }
        }
    }
    Assert-AudioSmoke ($finished -and $seenAmbience -and $seenLayer) '足音の集計、環境音または層の記録がありません。'
    $row = Read-AudioMarker $Rows 'ambience_done sleep=(\d+) wake=(\d+) play_failed=0'
    Assert-AudioSmoke ([uint64]$row.Groups[1].Value -gt 0 -and [uint64]$row.Groups[2].Value -gt 0) "環境音の休眠と復帰を確認できません。$($row.Value)"
    $row.Value
}

$Mode = $Mode.ToLowerInvariant()
$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$runRoot = Join-Path $tempRoot "NorvesLibAudioSmoke-$([guid]::NewGuid().ToString('N'))"
$success = $false
$errorText = ''
$gameExitCode = $null

try
{
    try
    {
        foreach ($option in 'Minutes', 'HitchAtSeconds', 'HitchMs', 'StreamOgg', 'FfmpegPath', 'AllowUnderruns')
        {
            if ($Mode -ne 'stream' -and $PSBoundParameters.ContainsKey($option))
            {
                throw "-$option は -Mode stream でのみ指定できます。"
            }
        }
        if ($Mode -ne 'ambience' -and $PSBoundParameters.ContainsKey('RainSeconds'))
        {
            throw '-RainSeconds は -Mode ambience でのみ指定できます。'
        }

        $gameTimeout = 180
        $gameArguments = @('--audio-smoke')
        if ($Mode -ne 'basic')
        {
            $gameArguments = @("--audio-smoke=$Mode")
        }
        switch ($Mode)
        {
            'stream'
            {
                Assert-AudioSmoke ($Minutes -gt 0 -and $Minutes -le 1440) '-Minutes は 0 分を超え 1440 分以下にしてください。'
                Assert-AudioSmoke ($HitchMs -ge 0 -and $HitchMs -le 10000 -and $HitchMs -eq [Math]::Truncate($HitchMs)) '-HitchMs は 0〜10000 の整数で指定してください。'
                $gameTimeout = $Minutes * 60 + 180
                $gameArguments += "--audio-smoke-minutes=$($Minutes.ToString('R', $invariant))"
                $gameArguments += "--audio-smoke-hitch-ms=$($HitchMs.ToString('0', $invariant))"
                if ($PSBoundParameters.ContainsKey('HitchAtSeconds'))
                {
                    Assert-AudioSmoke ($HitchAtSeconds -ge 0 -and $HitchAtSeconds -lt $Minutes * 60) '-HitchAtSeconds は 0 秒以上、再生時間未満にしてください。'
                    $gameArguments += "--audio-smoke-hitch-at=$($HitchAtSeconds.ToString('R', $invariant))"
                }
            }
            'ambience'
            {
                Assert-AudioSmoke ($RainSeconds -ge 5 -and $RainSeconds -le 3600) '-RainSeconds は 5〜3600 秒で指定してください。'
                $gameTimeout = $RainSeconds + 120
                $gameArguments += "--audio-smoke-rain-seconds=$($RainSeconds.ToString('R', $invariant))"
            }
        }
        if ($TimeoutSeconds -gt 0)
        {
            $gameTimeout = $TimeoutSeconds
        }

        $resolvedBuild = Get-AudioPath $BuildDirectory
        $gamePath = Join-Path $resolvedBuild "Game\$Configuration\Game.exe"
        $assetCookPath = Join-Path $resolvedBuild "Tools\AssetCook\$Configuration\AssetCook.exe"
        Assert-AudioSmoke ([IO.File]::Exists($gamePath)) "Game がありません。$gamePath"
        Assert-AudioSmoke ([IO.File]::Exists($assetCookPath)) "AssetCook がありません。$assetCookPath"
        $runtimeRoot = Join-Path $runRoot 'RuntimeRoot'
        $gameDirectory = Join-Path $runRoot 'game'
        [void][IO.Directory]::CreateDirectory((Join-Path $runtimeRoot 'Cooked'))
        $manifest = Join-Path $runtimeRoot 'manifest.json'
        $script:aggregateAssets = [Collections.Generic.List[object]]::new()

        if ($Mode -eq 'stream')
        {
            New-AudioStreamBank
        }
        $bankLogical = 'Audio/Banks/default.soundbank.json'
        $footstepsLogical = 'Audio/Footsteps.json'
        $bank = [IO.File]::ReadAllText((Join-Path $assetRoot $bankLogical)) | ConvertFrom-Json
        $footsteps = [IO.File]::ReadAllText((Join-Path $assetRoot $footstepsLogical)) | ConvertFrom-Json
        $clips = foreach ($sound in $bank.sounds)
        {
            $sound.clips
        }
        foreach ($clip in ($clips | Sort-Object -Unique))
        {
            Invoke-AudioCook (Join-Path $assetRoot $clip) $clip 'Aud0' 'nvaud.v0.pcm16'
        }
        foreach ($logical in $bankLogical, 'Audio/Mixer.json', $footstepsLogical, 'Audio/Ambience/Default.ambience.json')
        {
            Invoke-AudioCook (Join-Path $assetRoot $logical) $logical 'Raw' 'raw.v0'
        }

        $aggregateJson = [ordered]@{
            version = 1
            assets = $script:aggregateAssets.ToArray()
        } | ConvertTo-Json -Depth 16
        [IO.File]::WriteAllText($manifest, $aggregateJson, $utf8)

        $gameArguments += @('--texture-asset-root', $runtimeRoot, '--texture-asset-manifest', $manifest,
                            '--window-background', '--render-thread=st')
        $gameExitCode = Invoke-AudioOwnedProcess $gamePath $gameArguments $gameDirectory $gameTimeout
        $rows = [Collections.Generic.Queue[string]]::new()
        Read-AudioLog $gameDirectory $rows
        Assert-AudioSmoke ($gameExitCode -eq 0) "Game が異常終了しました。exit=$gameExitCode"
        (Read-AudioMarker $rows 'registered').Value
        $loaded = Read-AudioMarker $rows 'bank_loaded sounds=(\d+)'
        Assert-AudioSmoke ([int]$loaded.Groups[1].Value -eq $bank.sounds.Count) "音の定義数が違います。expected=$($bank.sounds.Count) $($loaded.Value)"
        $loaded.Value
        switch ($Mode)
        {
            'basic'
            {
                (Read-AudioMarker $rows 'rain_started fade_in_ms=3000').Value
                (Read-AudioMarker $rows 'footsteps played=100 failed=0').Value
            }
            'spatial'
            {
                Assert-AudioSpatial $rows
            }
            'stream'
            {
                Assert-AudioStream $rows
            }
            'ambience'
            {
                Assert-AudioAmbience $rows $footsteps
            }
        }
        (Read-AudioMarker $rows 'shutdown voices=0 callbacks=0 shutdown_complete=1').Value
        Assert-AudioSmoke ($rows.Count -eq 0) '終了後にも AUDIO_SMOKE の行があります。'
        $success = $true
    }
    catch
    {
        $errorText = $_.Exception.Message
        throw
    }
    finally
    {
        try
        {
            if (-not [string]::IsNullOrWhiteSpace($EvidenceDir))
            {
                $evidence = Get-AudioPath $EvidenceDir
                Assert-AudioSmoke (-not ($evidence.Equals($runRoot, [StringComparison]::OrdinalIgnoreCase) -or $evidence.StartsWith($runRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase))) "証跡の保存先は一時ディレクトリの外へ指定してください"
                New-Item -ItemType Directory -Path $evidence -Force | Out-Null
                if (Test-Path -LiteralPath $runRoot)
                {
                    foreach ($directory in (Get-ChildItem -LiteralPath $runRoot -Directory))
                    {
                        if ($directory.Name -ne 'RuntimeRoot')
                        {
                            Copy-Item -LiteralPath $directory.FullName -Destination $evidence -Recurse -Force
                        }
                    }
                }
                $result = 'fail'
                if ($success)
                {
                    $result = 'pass'
                }
                [pscustomobject]@{
                    result = $result
                    mode = $Mode
                    configuration = $Configuration
                    game_exit_code = $gameExitCode
                    error = $errorText
                } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $evidence 'result.json') -Encoding utf8
            }
        }
        finally
        {
            # GUID で作成した直下の一時領域だけを削除する。
            Assert-AudioSmoke ([IO.Path]::GetDirectoryName($runRoot).Equals($tempRoot.TrimEnd('\', '/'), [StringComparison]::OrdinalIgnoreCase) -and [IO.Path]::GetFileName($runRoot) -match '^NorvesLibAudioSmoke-[0-9a-f]{32}$') "一時ディレクトリの削除先が不正です"
            if (Test-Path -LiteralPath $runRoot)
            {
                Remove-Item -LiteralPath $runRoot -Recurse -Force
            }
        }
    }
    Write-Output "AUDIO_SMOKE result=pass"
}
catch
{
    throw "AUDIO_SMOKE result=fail reason=$($_.Exception.Message)"
}
