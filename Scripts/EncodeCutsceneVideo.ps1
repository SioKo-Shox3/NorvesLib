# カットシーンを EXR 連番に書き出し、表示用の色に変換して AV1 の動画とパッケージを作る。
# 中断後は同じ引数で再開できる。描画条件を変えるときは別の -OutDir を指定する。
# -Preview では、指定を省いた出力フォルダ名と論理パスの末尾にそれぞれ -preview を付ける。
# 相対パスはリポジトリのルートから指定する。ffmpeg は libsvtav1 を含む版を別途用意する。
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[a-zA-Z0-9_-]+$')]
    [string]$Shot,
    [ValidateSet('pt', 'raster')]
    [string]$Renderer = 'raster',
    [ValidateRange(64, 7680)]
    [int]$Width = 1920,
    [ValidateRange(64, 4320)]
    [int]$Height = 1080,
    [ValidateRange(1, 256)]
    [int]$Samples = 16,
    [ValidateRange(1, 65536)]
    [int]$Spp = 1024,
    [ValidateRange(1, 1024)]
    [int]$SamplesPerFrame = 64,
    [ValidateRange(0, 255)]
    [int]$Seed = 0,
    [string]$Shutter,
    [ValidateRange(1, 2147483647)]
    [int]$ChunkFrames = 24,
    [switch]$Preview,
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'RelWithDebInfo',
    [ValidateNotNullOrEmpty()]
    [string]$OutDir = "build/CutsceneVideo/$Shot",
    [string]$FfmpegPath,
    [ValidateRange(0, 63)]
    [int]$Crf = 18,
    [ValidateRange(0, 13)]
    [int]$Preset = 6,
    [ValidateRange(0, 50)]
    [int]$FilmGrain = 8,
    [string]$Logical = "Video/$Shot",
    [ValidateNotNullOrEmpty()]
    [string]$Manifest = 'build/CookedAssets/manifest.json',
    [string]$AudioLogical,
    [long]$AudioOffsetUs = 0,
    [switch]$SkipCook
)

$ErrorActionPreference = 'Stop'
$repository = Split-Path -Parent $PSScriptRoot
$utf8 = [Text.UTF8Encoding]::new($false)
$Renderer = $Renderer.ToLowerInvariant()
if ($Preview) {
    if (-not $PSBoundParameters.ContainsKey('OutDir')) { $OutDir = "build/CutsceneVideo/$Shot-preview" }
    if (-not $PSBoundParameters.ContainsKey('Logical')) { $Logical = "Video/$Shot-preview" }
    if (-not $PSBoundParameters.ContainsKey('Width')) { $Width = 640 }
    if (-not $PSBoundParameters.ContainsKey('Height')) { $Height = 360 }
    if (-not $PSBoundParameters.ContainsKey('Samples')) { $Samples = 4 }
    if (-not $PSBoundParameters.ContainsKey('Spp')) { $Spp = 16 }
    if (-not $PSBoundParameters.ContainsKey('SamplesPerFrame')) { $SamplesPerFrame = 8 }
}

function Get-AbsolutePath([string]$Path) {
    return [IO.Path]::GetFullPath([IO.Path]::Combine($repository, $Path))
}

function Get-FileLength([string]$Path) {
    $file = [IO.FileInfo]::new($Path)
    if ($file.Exists) { return $file.Length }
    return 0L
}

function Get-FramePath([int]$Number) {
    return [IO.Path]::Combine($OutDir, ('{0}_frame{1:d6}.exr' -f $Shot, $Number))
}

function Remove-TemporarySequenceFiles {
    # このショットの EXR と manifest の一時ファイルだけを対象にする。どちらも最初の括弧が書き手のプロセス番号。
    $prefix = '^' + [regex]::Escape($Shot)
    $exrPattern = $prefix + '_frame[0-9]{6,}\.exr\.([0-9]+)\.[0-9]+\.tmp\z'
    $manifestPattern = $prefix + '_manifest_frames[0-9]{6,}-[0-9]{6,}\.txt\.tmp-([0-9]+)-[0-9]+\z'
    foreach ($path in [IO.Directory]::EnumerateFiles($OutDir, '*.tmp*')) {
        $name = [IO.Path]::GetFileName($path)
        if ($name -cnotmatch $exrPattern -and $name -cnotmatch $manifestPattern) { continue }
        # プロセス番号を確認できないときや、同じ番号のプロセスが動いている間は残す。
        $writerId = 0
        if (-not [int]::TryParse($Matches[1], [ref]$writerId) -or
            (Get-Process -Id $writerId -ErrorAction SilentlyContinue)) { continue }
        [IO.File]::Delete($path)
    }
}

function Get-RasterSteps {
    if ($Shutter -notmatch '^([0-9]+)(?:/([0-9]+))?$') {
        throw 'ラスタ描画の -Shutter は秒数を正の整数か分数で指定してください。'
    }
    $numerator = [long]::Parse($Matches[1])
    $denominator = 1L
    if ($Matches[2]) { $denominator = [long]::Parse($Matches[2]) }

    # N = (2 × 試料数 × 分母) / (fps × 分子)。分子と分母を整数のまま扱い、割り切れるか調べる。
    $divisor = [decimal]$numerator * $fps
    $dividend = [decimal]$denominator * 2 * $Samples
    if ($divisor -le 0 -or $divisor -gt $denominator) {
        throw "ラスタ描画の -Shutter は 0 より大きく、1/$fps 秒以下にしてください。"
    }
    if ($dividend % $divisor -ne 0) {
        throw "1 フレームの刻み数が整数になりません。-Samples か -Shutter を変えてください。既定の秒数は 1/$($fps * 2) です。"
    }
    if ($dividend * $fps -gt $divisor * 1000000000) {
        throw '1 秒の刻み数が 10 億を超えます。-Samples を減らすか -Shutter を長くしてください。'
    }
    return [int]($dividend / $divisor)
}

function Confirm-DisplayLut {
    # ダウンロード前のポインタや、長さが足りない LUT を描画前に検出する。
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($lutPath))
    try {
        $magic = [Text.Encoding]::ASCII.GetString($reader.ReadBytes(8))
        if ($reader.BaseStream.Length -lt 32 -or $magic -cne 'NLUT3D01') {
            throw "表示用の LUT の見出しを読み取れません（$lutPath）。"
        }
        $side = $reader.ReadUInt32()
        if ($side -lt 2 -or $side -gt 256 -or $reader.BaseStream.Length -ne 32 + 8 * $side * $side * $side -or
            $reader.ReadUInt32() -ne 4 -or $reader.ReadUInt32() -ne 1 -or $reader.ReadUInt32() -ne 0 -or
            $reader.ReadSingle() -ne 0.00390625 -or $reader.ReadSingle() -ne 256) {
            throw "表示用の LUT の形式か長さが違います（$lutPath）。"
        }
    }
    finally {
        $reader.Dispose()
    }
}

# 窓を閉じるなどして PowerShell が finally を実行できないときも、起動した子だけを Windows に終了させる。
# 親の PowerShell はジョブに入れない。同じ窓で再実行するときは型だけを再利用する。
function New-VideoJob {
    if (-not ('CutsceneVideoJob' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class CutsceneVideoJob
{
    [StructLayout(LayoutKind.Sequential)]
    struct BasicLimits
    {
        public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass, SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct ExtendedLimits
    {
        public BasicLimits Basic;
        public ulong ReadOperations, WriteOperations, OtherOperations;
        public ulong ReadBytes, WriteBytes, OtherBytes;
        public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
    }

    const int JobObjectExtendedLimitInformation = 9;
    const uint JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x2000;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateJobObject(IntPtr attributes, string name);

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetInformationJobObject(SafeFileHandle job, int infoClass, ref ExtendedLimits info, uint size);

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool AssignProcessToJobObject(SafeFileHandle job, IntPtr process);

    public static SafeFileHandle Create()
    {
        var job = CreateJobObject(IntPtr.Zero, null);
        if (job.IsInvalid) throw new Win32Exception();
        var limits = new ExtendedLimits();
        limits.Basic.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, ref limits, (uint)Marshal.SizeOf(limits)))
        {
            var error = new Win32Exception();
            job.Dispose();
            throw error;
        }
        return job;
    }

    public static void Add(SafeFileHandle job, Process process)
    {
        if (!AssignProcessToJobObject(job, process.Handle))
        {
            var error = new Win32Exception();
            // 版の表示など、登録する前に終了した子はそのまま終了コードを読む。
            if (!process.HasExited) throw error;
        }
    }
}
'@
    }
    return [CutsceneVideoJob]::Create()
}

# Ctrl+C を受け取れるよう、プロセスも標準出力と標準エラーの読み取りも短く区切って待つ。
function Wait-ToolExit([Diagnostics.Process]$Process) {
    while (-not $Process.WaitForExit(200)) {}
}

function Receive-ToolText([Threading.Tasks.Task[string]]$Task) {
    while (-not $Task.Wait(200)) {}
    return $Task.Result
}

function Stop-ToolProcess([Diagnostics.Process]$Process, [bool]$Started, [string]$Tag) {
    if (-not $Started) { return }
    if (-not $Process.HasExited) {
        try { $Process.Kill() }
        catch {
            # 終了の確認と Kill の間に自分で終了した場合も、下で終了コードを記録する。
            if (-not $Process.HasExited) { throw }
        }
    }
    Wait-ToolExit $Process
    $report.exits[$Tag] = $Process.ExitCode
}

function New-ToolProcess([string]$Program, [string[]]$Arguments, [switch]$PipeInput) {
    # Windows の引数を一つずつ引用する。閉じる引用符の直前にある \ は二重にする。
    $quoted = foreach ($argument in $Arguments) {
        if ($argument.Contains('"')) { throw "引数に二重引用符は使えません（$argument）。" }
        '"' + ($argument -replace '(\\+)$', '$1$1') + '"'
    }
    $process = [Diagnostics.Process]::new()
    $info = $process.StartInfo
    $info.FileName = $Program
    $info.Arguments = $quoted -join ' '
    $info.WorkingDirectory = $repository
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $PipeInput.IsPresent
    $info.RedirectStandardOutput = -not $PipeInput
    $info.RedirectStandardError = $true
    $info.StandardErrorEncoding = $utf8
    return $process
}

function Show-LogTail([string]$Log) {
    if ($Log) { ($Log.TrimEnd() -split '[\r\n]+') | Select-Object -Last 20 | Write-Host }
}

function Invoke-Tool([string]$Tag, [string]$Program, [string[]]$Arguments) {
    $process = New-ToolProcess $Program $Arguments
    $started = $false
    try {
        $process.StartInfo.StandardOutputEncoding = $utf8
        $started = $process.Start()
        [CutsceneVideoJob]::Add($job, $process)
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        Wait-ToolExit $process
        $outputText = Receive-ToolText $stdout
        $errorText = Receive-ToolText $stderr
        if ($Tag -like 'game-*' -or $Tag -eq 'cook' -or $process.ExitCode -ne 0) {
            [IO.File]::WriteAllText("$logPrefix-$Tag.log", $outputText + [Environment]::NewLine + $errorText, $utf8)
        }
        if ($process.ExitCode -ne 0) {
            Show-LogTail $outputText
            Show-LogTail $errorText
            throw "$Program が終了コード $($process.ExitCode) で停止しました。"
        }
        return $outputText
    }
    finally {
        try {
            Stop-ToolProcess $process $started $Tag
        }
        finally {
            $process.Dispose()
        }
    }
}

function Get-SequenceState {
    # Game は最初の EXR を保存する直前に、予定範囲の描画条件を manifest に書く。
    # 保存が済んだ番号は、空でない EXR から判断する。
    $covered = [bool[]]::new($frames)
    $cuts = [bool[]]::new($frames)
    $otherDir = '別の -OutDir を指定してください。'
    $pattern = '^' + [regex]::Escape($Shot) + '_manifest_frames([0-9]{6,})-([0-9]{6,})\.txt$'
    foreach ($path in [IO.Directory]::EnumerateFiles($OutDir, '*_manifest_frames*.txt')) {
        $name = [IO.Path]::GetFileName($path)
        if ($name -cnotmatch $pattern) { throw "連番の記録名が違います（$name）。$otherDir" }
        $first = [int]$Matches[1]
        $last = [int]$Matches[2]
        $fields = [hashtable]::new([StringComparer]::Ordinal)
        foreach ($line in [IO.File]::ReadLines($path, $utf8)) {
            $pair = $line -split '=', 2
            if ($pair.Count -ne 2 -or $fields.ContainsKey($pair[0])) {
                throw "$name の記録を読み取れません。$otherDir"
            }
            $fields[$pair[0]] = $pair[1]
        }
        foreach ($key in $expected.Keys) {
            if ($fields[$key] -cne [string]$expected[$key]) {
                throw "$name の $key が指定と違います（記録 $($fields[$key])、指定 $($expected[$key])）。$otherDir"
            }
        }
        if ($last -lt $first -or $last -ge $frames -or $fields.first_frame -cne [string]$first -or
            $fields.frame_count -cne [string]($last - $first + 1) -or -not $fields.ContainsKey('cut_frames') -or
            $fields.cut_frames -notmatch '^([0-9]+(,[0-9]+)*)?$') {
            throw "$name の範囲かカットの番号が不正です。$otherDir"
        }
        $localCuts = [Collections.Generic.HashSet[int]]::new()
        if ($fields.cut_frames) {
            foreach ($value in $fields.cut_frames.Split(',')) {
                $cut = [int]$value
                if ($cut -lt $first -or $cut -gt $last) { throw "$name のカット $cut は範囲外です。$otherDir" }
                [void]$localCuts.Add($cut)
            }
        }
        for ($i = $first; $i -le $last; ++$i) {
            $isCut = $localCuts.Contains($i)
            if ($covered[$i] -and $cuts[$i] -ne $isCut) {
                throw "フレーム $i のカットの記録が食い違います。$otherDir"
            }
            $covered[$i] = $true
            $cuts[$i] = $isCut
        }
    }

    $present = [bool[]]::new($frames)
    $pattern = '^' + [regex]::Escape($Shot) + '_frame([0-9]{6,})\.exr$'
    foreach ($file in [IO.DirectoryInfo]::new($OutDir).EnumerateFiles('*.exr')) {
        if ($file.Name -cnotmatch $pattern -or [int]$Matches[1] -ge $frames -or
            -not $covered[[int]$Matches[1]] -or $file.FullName -ine (Get-FramePath $Matches[1])) {
            throw "$($file.Name) の描画条件を確認できません。$otherDir"
        }
        $present[[int]$Matches[1]] = $file.Length -gt 0
    }
    return [pscustomobject]@{ Present = $present; Cuts = $cuts }
}

function Get-RenderRanges($State) {
    $cut = 0
    $pending = $null
    for ($i = 0; $i -lt $frames; ++$i) {
        if ($State.Cuts[$i]) { $cut = $i }
        if ($State.Present[$i]) { continue }

        # ラスタはカットの先頭から最後の欠番まで再生する。間の保存済みフレームは撮影しない。
        $start = $i
        if ($Renderer -eq 'raster') { $start = $cut }
        if ($null -ne $pending -and ($start -gt $pending.Last + 1 -or
            ($Renderer -eq 'pt' -and $i - $pending.First -ge $ChunkFrames))) {
            $pending
            $pending = $null
        }
        if ($null -eq $pending) {
            $pending = [pscustomobject]@{ First = $start; Last = $i; Missing = 0 }
        }
        $pending.Last = $i
        $pending.Missing += 1
    }
    if ($null -ne $pending) { $pending }
}

function Test-CompleteIvf([string]$Path) {
    if ((Get-FileLength $Path) -lt 32) { return $false }
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ([Text.Encoding]::ASCII.GetString($reader.ReadBytes(4)) -cne 'DKIF' -or
            $reader.ReadUInt16() -ne 0 -or $reader.ReadUInt16() -ne 32 -or
            [Text.Encoding]::ASCII.GetString($reader.ReadBytes(4)) -cne 'AV01' -or
            $reader.ReadUInt16() -ne $Width -or $reader.ReadUInt16() -ne $Height) {
            return $false
        }
        $rate = $reader.ReadUInt32()
        $scale = $reader.ReadUInt32()
        $length = $reader.ReadUInt32()
        $stream = $reader.BaseStream
        $stream.Position = 32
        # 見出しだけが残った場合も検出する。表示時刻は 0 から等間隔で増える。
        $interval = 1L
        for ($i = 0; $i -lt $frames; ++$i) {
            if ($stream.Length - $stream.Position -lt 12) { return $false }
            $size = $reader.ReadUInt32()
            $pts = $reader.ReadUInt64()
            if ($i -eq 1) { $interval = $pts }
            if ($size -eq 0 -or $size -gt $stream.Length - $stream.Position -or
                $interval -eq 0 -or $pts -ne $interval * $i) { return $false }
            $stream.Position += $size
        }
        return ($stream.Position -eq $stream.Length -and $scale -gt 0 -and
            $rate -eq $interval * $scale * $fps -and ($length -eq $frames -or $length -eq $interval * $frames))
    }
    finally {
        $reader.Dispose()
    }
}

function Invoke-VideoEncoder([string]$TemporaryPath) {
    $encoder = New-ToolProcess $FfmpegPath ($encodeArgs + $TemporaryPath) -PipeInput
    $display = New-ToolProcess $displayPath $displayArgs
    $encoderStarted = $false
    $displayStarted = $false
    $finished = $false
    $inputClosed = $false
    $encoderError = $null
    $displayError = $null
    $clock = [Diagnostics.Stopwatch]::StartNew()
    try {
        # .NET Framework は起動時に Console.InputEncoding で標準入力の書き手を作る。
        # 先頭の画素の前に BOM が入らないようにして、起動直後に元へ戻す。
        $oldEncoding = [Console]::InputEncoding
        try {
            [Console]::InputEncoding = $utf8
            $encoderStarted = $encoder.Start()
            [CutsceneVideoJob]::Add($job, $encoder)
            $encoderError = $encoder.StandardError.ReadToEndAsync()
        }
        finally {
            [Console]::InputEncoding = $oldEncoding
        }
        $displayStarted = $display.Start()
        [CutsceneVideoJob]::Add($job, $display)
        $displayError = $display.StandardError.ReadToEndAsync()
        # 両方の標準エラーを読みながら、画素だけをバイト列のまま転送する。
        $copy = $display.StandardOutput.BaseStream.CopyToAsync($encoder.StandardInput.BaseStream)
        while (-not $copy.Wait(200)) {}
        # 最後の画素を渡したら入力を閉じ、ffmpeg が残りのフレームを書き終えるのを待つ。
        $encoder.StandardInput.BaseStream.Close()
        $inputClosed = $true
        Wait-ToolExit $display
        $report.display_seconds = $clock.Elapsed.TotalSeconds
        Wait-ToolExit $encoder
        $report.ffmpeg_seconds = $clock.Elapsed.TotalSeconds
        $finished = $true
    }
    finally {
        try {
            # 中断時は転送やログの完了を待つ前に両方を止める。一方の終了処理に失敗しても他方を残さない。
            try {
                Stop-ToolProcess $display $displayStarted 'display'
            }
            finally {
                Stop-ToolProcess $encoder $encoderStarted 'ffmpeg'
            }
            if (-not $finished) {
                if ($displayStarted -and $report.display_seconds -eq 0) { $report.display_seconds = $clock.Elapsed.TotalSeconds }
                if ($encoderStarted) { $report.ffmpeg_seconds = $clock.Elapsed.TotalSeconds }
            }
            foreach ($name in 'display', 'ffmpeg') {
                $task = if ($name -eq 'display') { $displayError } else { $encoderError }
                if ($null -eq $task) { continue }
                $log = Receive-ToolText $task
                [IO.File]::WriteAllText("$logPrefix-$name.log", $log, $utf8)
                if (-not $finished -or $report.exits.display -ne 0 -or $report.exits.ffmpeg -ne 0) {
                    Show-LogTail $log
                }
            }
        }
        finally {
            if ($encoderStarted -and -not $inputClosed) { $encoder.StandardInput.BaseStream.Close() }
            if ($displayStarted) { $display.StandardOutput.BaseStream.Close() }
            $display.Dispose()
            $encoder.Dispose()
        }
    }
    if ($report.exits.display -ne 0 -or $report.exits.ffmpeg -ne 0) {
        throw "動画を作れませんでした（ExrToDisplay の終了コード $($report.exits.display)、ffmpeg の終了コード $($report.exits.ffmpeg)）。"
    }
}

function Publish-File([string]$TemporaryPath, [string]$Destination) {
    if ([IO.File]::Exists($Destination)) {
        [IO.File]::Replace($TemporaryPath, $Destination, [Management.Automation.Language.NullString]::Value)
    }
    else {
        [IO.File]::Move($TemporaryPath, $Destination)
    }
}

function Save-Video {
    # 同じ大きさの画像に差し替えた場合も検出できるように、番号順に内容を照合する。
    $conditions = [ordered]@{
        render = $expected
        display = $displayArgs
        display_hash = (Get-FileHash -LiteralPath $displayPath).Hash
        lut_hash = (Get-FileHash -LiteralPath $lutPath).Hash
        ffmpeg_version = $report.ffmpeg_version
        ffmpeg_hash = (Get-FileHash -LiteralPath $FfmpegPath).Hash
        encode = $encodeArgs
        exr_hashes = @(for ($i = 0; $i -lt $frames; ++$i) {
            (Get-FileHash -LiteralPath (Get-FramePath $i)).Hash
        })
    }
    $record = "$ivfPath.json"
    if ([IO.File]::Exists($record) -and (Test-CompleteIvf $ivfPath)) {
        $conditions.ivf_hash = (Get-FileHash -LiteralPath $ivfPath).Hash
        if ([IO.File]::ReadAllText($record) -ceq ($conditions | ConvertTo-Json -Depth 6 -Compress)) {
            Write-Host "条件と連番が同じなので $ivfPath を使います。"
            $report.reused_ivf = $true
            return
        }
    }

    # 毎回違う名前を使う。IVF と記録の置き換えの間に止まっても、次回は動画のハッシュで区別できる。
    $temporary = "$ivfPath.$runId.tmp"
    try {
        Write-Host "EXR を表示用の色に変換し、$frames 枚を AV1 で符号化します。"
        Invoke-VideoEncoder $temporary
        if (-not (Test-CompleteIvf $temporary)) {
            throw 'IVF の形式、寸法、枚数、または表示時刻が指定と合いません。'
        }
        $conditions.ivf_hash = (Get-FileHash -LiteralPath $temporary).Hash
        [IO.File]::WriteAllText("$temporary.json", ($conditions | ConvertTo-Json -Depth 6 -Compress), $utf8)
        Publish-File $temporary $ivfPath
        Publish-File "$temporary.json" $record
    }
    finally {
        [IO.File]::Delete($temporary)
        [IO.File]::Delete("$temporary.json")
    }
}

$runId = [guid]::NewGuid().ToString('N')
$runDir = Join-Path $repository ('.harness/runs/{0}-cutscene-video' -f (Get-Date -Format 'yyyyMMdd'))
[void][IO.Directory]::CreateDirectory($runDir)
$logPrefix = Join-Path $runDir "$Shot-$runId"
$OutDir = Get-AbsolutePath $OutDir
$ivfPath = Join-Path $OutDir "$Shot.ivf"
$gamePath = Join-Path $repository "build/Game/$Configuration/Game.exe"
$displayPath = Join-Path $repository "build/Tools/ExrToDisplay/$Configuration/ExrToDisplay.exe"
$cookPath = Join-Path $repository "build/Tools/AssetCook/$Configuration/AssetCook.exe"
$lutPath = Join-Path $repository 'Assets/ColorManagement/Aces20SdrRec709.lut3d'
$package = $null
$job = $null
$frames = 0
$frameLog = $null
$tag = $null
$report = [ordered]@{
    time = (Get-Date -Format 'o')
    run = $runId
    shot = $Shot
    renderer = $Renderer
    configuration = $Configuration
    preview = $Preview.IsPresent
    out_dir = $OutDir
    width = $Width
    height = $Height
    crf = $Crf
    preset = $Preset
    film_grain = $FilmGrain
    skip_cook = $SkipCook.IsPresent
    ffmpeg_version = $null
    rendered_frames = 0
    replayed_frames = 0
    exr_files = 0
    exr_bytes = 0L
    ivf_bytes = 0L
    package_bytes = 0L
    reused_ivf = $false
    display_seconds = 0
    ffmpeg_seconds = 0
    exits = [ordered]@{}
    exit = 130
}
$preflightClock = [Diagnostics.Stopwatch]::StartNew()
$renderClock = [Diagnostics.Stopwatch]::new()
$encodeClock = [Diagnostics.Stopwatch]::new()
$cookClock = [Diagnostics.Stopwatch]::new()
try {
    $OutDir = [IO.Directory]::CreateDirectory($OutDir).FullName
    if ($Width % 2 -ne 0 -or $Height % 2 -ne 0) {
        throw '4:2:0 の動画を作るには幅と高さをどちらも偶数にしてください。'
    }
    $jsonPath = Join-Path $repository "Assets/Cutscenes/$Shot.cutscene.json"
    $timeline = [IO.File]::ReadAllText($jsonPath) | ConvertFrom-Json
    $fps = [int]$timeline.frameRate
    if ($fps -le 0 -or $fps -ne $timeline.frameRate -or 48000 % $fps -ne 0 -or
        $timeline.ticksPerSecond -ne 48000 -or $timeline.duration -le 0) {
        throw "$jsonPath の ticksPerSecond は 48000、frameRate は 48000 を割り切る正の整数、duration は正の値にしてください。"
    }
    $ticks = [int](48000 / $fps)
    $frames = [int][Math]::Ceiling($timeline.duration / $ticks)
    if (-not $PSBoundParameters.ContainsKey('Shutter')) { $Shutter = "1/$($fps * 2)" }
    $report.frames = $frames
    $expected = [ordered]@{
        scene = ($Shot -creplace '^showcase_', '')
        cutscene = $Shot
        renderer = $Renderer
        width = $Width
        height = $Height
        frame_rate = $fps
        frame_duration = "1/$fps"
        ticks_per_frame = $ticks
        shutter = $Shutter
    }
    $report.render = $expected
    $size = "$($Width)x$Height"
    $gameArgs = @(
        "--cutscene-export=$Shot", "--cutscene-export-renderer=$Renderer"
        "--cutscene-export-width=$Width", "--cutscene-export-height=$Height"
        "--cutscene-export-out=$($OutDir.Replace('\', '/'))"
        '--render-thread=st', "--window-size=$size", '--window-background'
    )
    if ($Renderer -eq 'raster') {
        $steps = Get-RasterSteps
        $expected.samples = $Samples
        $expected.steps_per_frame = $steps
        $gameArgs += @(
            '--renderer=raster', '--frames-in-flight=1', '--no-gpu-timing', '--taa-geometry-lod-scale=1'
            '--cutscene-export-existing=keep'
            "--cutscene-export-samples=$Samples", "--cutscene-export-shutter=$Shutter"
            "--fixed-frame-dt=1/$($fps * $steps)"
        )
    }
    else {
        if ($Spp % $SamplesPerFrame -ne 0) {
            throw "パストレーサーの -Spp は -SamplesPerFrame（$SamplesPerFrame）の倍数にしてください。"
        }
        if ($Shutter -notmatch '^[0-9]+(\.[0-9]+)?(/[0-9]+(\.[0-9]+)?)?$' -or $Shutter -match '/0+(\.0+)?$') {
            throw 'パストレーサーの -Shutter は 0 以上の秒数を整数、小数か分数で指定してください。分母は正の値にしてください。'
        }
        $report.chunk_frames = $ChunkFrames
        $expected.spp = $Spp
        $expected.samples_per_frame = $SamplesPerFrame
        $expected.seed = $Seed
        $expected.aperture = 'camera'
        $expected.focus_distance = 'camera'
        $gameArgs += @(
            '--renderer=path-tracing', "--cutscene-export-spp=$Spp", "--fixed-frame-dt=1/$fps"
            "--path-tracing-frame-duration=1/$fps", "--path-tracing-samples-per-frame=$SamplesPerFrame"
            "--path-tracing-sample-batch=$Seed", "--path-tracing-shutter=$Shutter"
        )
    }

    $required = @($gamePath, $displayPath, $lutPath)
    if (-not $SkipCook) {
        $required += $cookPath
        $Manifest = Get-AbsolutePath $Manifest
        if ($frames -gt 1048576) { throw '動画のパッケージには 1048576 枚まで保存できます。' }
        if ($Manifest -notmatch '^[A-Za-z]:[\\/][ -~]+$') {
            throw 'AssetCook の出力先にはローカルドライブ上の ASCII 文字のパスが必要です。-Manifest で指定してください。'
        }
        foreach ($path in $Logical, $AudioLogical) {
            if ($path -and $path -match '[^\x20-\x7e]|[\\:*?"<>|]|(^|/)\.{0,2}(/|$)') {
                throw "論理パスには / で区切った ASCII 文字の相対パスを指定してください（$path）。"
            }
        }
        if (-not $Logical) { throw '-Logical に映像の論理パスを指定してください。' }
        if ($AudioLogical.Length -gt 128 -or
            $AudioOffsetUs -lt -3600000000L -or $AudioOffsetUs -gt 3600000000L -or
            ($AudioOffsetUs -ne 0 -and -not $AudioLogical)) {
            throw '音声の論理パスは 128 文字以内、音声のずれは音声を指定した場合のみ前後 1 時間以内です。'
        }
        $package = Join-Path ([IO.Path]::GetDirectoryName($Manifest)) "$Logical.nvpkg"
        $entry = [IO.Path]::GetFileName($Logical) + '.nvvid'
        $cookArgs = @(
            '--input', $ivfPath, '--out', $package, '--manifest', $Manifest, '--logical', $Logical
            '--kind', 'video', '--entry', $entry, '--entry-type', 'Vid0'
            '--format', 'nvvid.v0.av1.yuv420p10', '--variant', 'default'
        )
        if ($AudioLogical) { $cookArgs += @('--audio-logical', $AudioLogical, '--audio-offset-us', "$AudioOffsetUs") }
        $report.cook = $cookArgs
    }

    if ($FfmpegPath) {
        $FfmpegPath = Get-AbsolutePath $FfmpegPath
    }
    else {
        $FfmpegPath = (Get-Command ffmpeg.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    }
    $missing = @($required | Where-Object { (Get-FileLength $_) -eq 0 })
    if (-not $FfmpegPath -or (Get-FileLength $FfmpegPath) -eq 0) {
        $missing += 'ffmpeg は配布物に含まれない外部ツールです。libsvtav1 を含む ffmpeg.exe を -FfmpegPath で指定するか、PATH に追加してください。'
    }
    if ($missing.Count -gt 0) { throw ("必要なファイルがないか空です。" + [Environment]::NewLine + ($missing -join [Environment]::NewLine)) }
    Confirm-DisplayLut
    $job = New-VideoJob
    $report.ffmpeg_path = $FfmpegPath
    $report.ffmpeg_version = ((Invoke-Tool version $FfmpegPath @('-version')) -split '[\r\n]')[0]
    $encoders = Invoke-Tool encoders $FfmpegPath @('-hide_banner', '-encoders')
    if ($encoders -notmatch '(?m)^\s*V\S*\s+libsvtav1\s') {
        throw 'この ffmpeg には libsvtav1 がありません。対応した版を -FfmpegPath で指定してください。'
    }
    $displayArgs = @(
        '--input-dir', $OutDir, '--name', $Shot, '--first', '0', '--count', "$frames"
        '--width', "$Width", '--height', "$Height", '--lut', $lutPath
    )
    # 入力にはすでに sRGB の伝達関数を適用している。色差は左列の画素と同じ水平位置で、縦は 2 行の中央で採る。
    $filter = 'scale=flags=bicubic+accurate_rnd+full_chroma_inp:in_range=full:out_range=limited:out_color_matrix=bt709:out_h_chr_pos=0:out_v_chr_pos=128,format=yuv420p10le'
    $encodeArgs = @(
        '-hide_banner', '-nostdin', '-f', 'rawvideo', '-pixel_format', 'rgb48le'
        '-video_size', $size, '-framerate', "$fps", '-i', 'pipe:0', '-an'
        '-vf', $filter, '-pix_fmt', 'yuv420p10le', '-c:v', 'libsvtav1', '-crf', "$Crf", '-preset', "$Preset"
        '-color_primaries', 'bt709', '-color_trc', 'iec61966-2-1', '-colorspace', 'bt709', '-color_range', 'tv'
        '-chroma_sample_location', 'left', '-svtav1-params', "film-grain=$($FilmGrain):film-grain-denoise=0"
        '-f', 'ivf'
    )
    $report.display = $displayArgs
    $report.encode = $encodeArgs
    Remove-TemporarySequenceFiles
    $state = Get-SequenceState
    $preflightClock.Stop()

    $renderClock.Start()
    $frameLog = Join-Path $OutDir "$($Shot)_frames.txt"
    $logStart = Get-FileLength $frameLog
    foreach ($range in Get-RenderRanges $state) {
        $span = "$($range.First)-$($range.Last)"
        Write-Host "$Shot のフレーム $span を再生し、そのうち $($range.Missing) 枚を撮影して保存します。"
        $tag = "game-$span"
        [void](Invoke-Tool $tag $gamePath ($gameArgs + "--cutscene-export-frames=$span"))
        for ($i = $range.First; $i -le $range.Last; ++$i) {
            if ((Get-FileLength (Get-FramePath $i)) -eq 0) {
                throw "フレーム $i の EXR が見つからないか空です。"
            }
        }
        # 中断した範囲ではどこまで再生したか分からないため、全画像を確認できた範囲だけを数える。
        $report.replayed_frames += ($range.Last - $range.First + 1) - $range.Missing
    }
    $state = Get-SequenceState
    $missingFrame = [Array]::IndexOf($state.Present, $false)
    if ($missingFrame -ge 0) {
        throw "フレーム $missingFrame の EXR が見つからないか空です。"
    }
    $renderClock.Stop()

    $encodeClock.Start()
    Save-Video
    $encodeClock.Stop()

    if (-not $SkipCook) {
        $cookClock.Start()
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($package))
        Write-Host "$Logical のパッケージを作ります。"
        [void](Invoke-Tool cook $cookPath $cookArgs)
        if ((Get-FileLength $package) -eq 0 -or (Get-FileLength $Manifest) -eq 0) {
            throw 'AssetCook の実行後にパッケージか manifest が見つからないか空です。'
        }
        $cookClock.Stop()
    }
    $report.exit = 0
}
catch {
    $report.exit = 1
    if ($renderClock.IsRunning -and $tag -and $report.exits[$tag] -eq 0) {
        Get-Content -LiteralPath "$logPrefix-$tag.log" -Tail 20 -Encoding UTF8 -ErrorAction SilentlyContinue | Write-Host
    }
    $report.error = $_.Exception.Message
    Write-Warning $report.error
}
finally {
    if ($null -ne $job) { $job.Dispose() }
    # Ctrl+C で catch を通らずに中断した場合も、ここで 1 回分の結果を追記する。
    if ($report.exit -eq 130) { $report.error = '処理を中断しました。' }
    $report.preflight_seconds = $preflightClock.Elapsed.TotalSeconds
    $report.render_seconds = $renderClock.Elapsed.TotalSeconds
    $report.encode_seconds = $encodeClock.Elapsed.TotalSeconds
    $report.cook_seconds = $cookClock.Elapsed.TotalSeconds
    for ($i = 0; $i -lt $frames; ++$i) {
        $bytes = Get-FileLength (Get-FramePath $i)
        if ($bytes -gt 0) {
            ++$report.exr_files
            $report.exr_bytes += $bytes
        }
    }
    # 今回の実行で Game が撮影して保存し、_frames.txt に追記した行を数える。再生だけのフレームは含まない。
    if ($frameLog -and (Get-FileLength $frameLog) -gt $logStart) {
        $reader = [IO.StreamReader]::new($frameLog, $utf8)
        try {
            $reader.BaseStream.Position = $logStart
            while ($null -ne ($line = $reader.ReadLine())) {
                if ($line -match '^frame=[0-9]+ ') { ++$report.rendered_frames }
            }
        }
        finally {
            $reader.Dispose()
        }
    }
    $report.ivf_bytes = Get-FileLength $ivfPath
    if ($package) { $report.package_bytes = Get-FileLength $package }
    $summary = (ConvertTo-Json -InputObject $report -Depth 6 -Compress) + [Environment]::NewLine
    foreach ($directory in $runDir, $OutDir) {
        [IO.File]::AppendAllText([IO.Path]::Combine($directory, "$Shot-summary.jsonl"), $summary, $utf8)
    }
    Write-Host "今回の保存は $($report.rendered_frames) 枚、再生のみは $($report.replayed_frames) 枚、EXR は計 $($report.exr_bytes) バイト、IVF は $($report.ivf_bytes) バイト、パッケージは $($report.package_bytes) バイトです。"
}
exit $report.exit
