# 嗅覚スモークの合否を読み、撮影先を指定したときは晴れと濃霧で匂いの帯の明暗差を比べる。
# 使い方（リポジトリのルートから）:
#   .\Scripts\Test-AIScent.ps1
#   .\Scripts\Test-AIScent.ps1 -Configuration RelWithDebInfo -CaptureDir .\captures\scent
param(
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'Debug',
    [ValidateRange(1, 2147483)]
    [int]$TimeoutSeconds = 120,
    [string]$CaptureDir,
    # VolumetricFog.h の基準高度の既定密度 0.01 /m の 10 倍。地面沿いの 10 m で光学的厚さが約 1 になる。
    [ValidateScript({ $_ -gt 0 -and -not [float]::IsInfinity($_) })]
    [float]$FogDensity = 0.10
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$gamePath = Join-Path $repoRoot "build\Game\$Configuration\Game.exe"
$gameLog = Join-Path $repoRoot 'Game.log'

function ConvertTo-LinearChannel([byte]$Channel)
{
    $value = $Channel / 255.0
    if ($value -le 0.04045) { return $value / 12.92 }
    return [Math]::Pow(($value + 0.055) / 1.055, 2.4)
}

function Get-PatchLuminance([System.Drawing.Bitmap]$Bitmap, [int]$X, [int]$Y)
{
    if ($X -lt 2 -or $Y -lt 2 -or $X -ge $Bitmap.Width - 2 -or $Y -ge $Bitmap.Height - 2)
    {
        throw "画素 ($X, $Y) の周囲 5×5 が画像に収まりません。"
    }
    $sum = 0.0
    for ($row = $Y - 2; $row -le $Y + 2; ++$row)
    {
        for ($col = $X - 2; $col -le $X + 2; ++$col)
        {
            $pixel = $Bitmap.GetPixel($col, $row)
            $sum += 0.2126 * (ConvertTo-LinearChannel $pixel.R) +
                    0.7152 * (ConvertTo-LinearChannel $pixel.G) +
                    0.0722 * (ConvertTo-LinearChannel $pixel.B)
        }
    }
    return $sum / 25.0
}

function Invoke-ScentRun($View, [string]$OutputDir)
{
    $arguments = @('--ai-scent-smoke', '--window-background')
    $logPath = $gameLog
    if ($OutputDir)
    {
        $pngPath = Join-Path $OutputDir "$($View.view).png"
        $logPath = Join-Path $OutputDir "$($View.view).Game.log"
        # 同じディレクトリを再利用しても、以前の撮影やログで成功扱いにしない。
        [IO.File]::Delete($pngPath)
        [IO.File]::Delete($logPath)
        $arguments += "--ai-scent-capture=`"$pngPath`""
        if ($View.view -eq 'fog')
        {
            $arguments += '--ai-scent-fog=' + $FogDensity.ToString('R', [Globalization.CultureInfo]::InvariantCulture)
        }
    }

    if (-not [IO.File]::Exists($gamePath)) { throw "実行ファイルが見つかりません。$gamePath" }
    [IO.File]::Delete($gameLog)
    $process = Start-Process -FilePath $gamePath -ArgumentList $arguments -WorkingDirectory $repoRoot -WindowStyle Hidden -PassThru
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

    # CaptureScene.ps1 と同様に、作業ディレクトリの Game.log を次の起動より先に退避する。
    if ($OutputDir -and [IO.File]::Exists($gameLog))
    {
        [IO.File]::Copy($gameLog, $logPath)
    }
    $lines = @(if ([IO.File]::Exists($logPath)) { Get-Content -LiteralPath $logPath -Encoding UTF8 })
    $captures = @($lines -cmatch '\bAI_SMOKE mode=scent stage=capture\b')
    $View.scene_ready = $captures.Count -gt 0
    if (-not $finished) { throw "${TimeoutSeconds} 秒で終了しませんでした。" }
    if (-not $lines) { throw '今回の Game.log が無いか空です。' }
    $failed = @($lines -cmatch '\bAI_SMOKE mode=scent result=fail\b')
    if ($failed.Count) { throw "スモークが失敗しました。$($failed[0])" }
    if (-not ($lines -cmatch '\bAI_SMOKE mode=scent result=pass\b')) { throw 'スモークの合格行がありません。' }
    if ($exitCode -ne 0) { throw "Game が終了コード $exitCode を返しました。" }
    if (-not $OutputDir) { return }

    if ($captures.Count -ne 1) { throw "撮影行は 1 行必要です。検出数 $($captures.Count)" }
    $capturePattern = '\bAI_SMOKE mode=scent stage=capture path=.+ band=(\d+),(\d+) reference=(\d+),(\d+) size=(\d+)x(\d+)(?=\s|$)'
    if ($captures[0] -cnotmatch $capturePattern) { throw '撮影行の画素座標または画像寸法を読めません。' }
    $bitmap = [System.Drawing.Bitmap]::new($pngPath)
    try
    {
        if ($bitmap.Width -ne [int]$Matches[5] -or $bitmap.Height -ne [int]$Matches[6])
        {
            throw 'PNG の寸法が撮影行の寸法と一致しません。'
        }
        $View.band_luminance = Get-PatchLuminance $bitmap $Matches[1] $Matches[2]
        $View.reference_luminance = Get-PatchLuminance $bitmap $Matches[3] $Matches[4]
        $View.delta_luminance = [Math]::Abs($View.band_luminance - $View.reference_luminance)
    }
    finally
    {
        $bitmap.Dispose()
    }
}

try
{
    if (-not $CaptureDir)
    {
        Invoke-ScentRun @{ scene_ready = $false } ''
        Write-Output '嗅覚スモークに合格しました。'
        exit 0
    }

    $outputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CaptureDir)
    [void][IO.Directory]::CreateDirectory($outputDir)
    Add-Type -AssemblyName System.Drawing
    $failures = @()
    $views = foreach ($name in 'clear', 'fog')
    {
        $view = [ordered]@{
            view = $name
            scene_ready = $false
            band_luminance = $null
            reference_luminance = $null
            delta_luminance = $null
        }
        try { Invoke-ScentRun $view $outputDir }
        catch { $failures += "$name の撮影に失敗しました。$($_.Exception.Message)" }
        $view
    }
    $clear = $views[0].delta_luminance
    $fog = $views[1].delta_luminance
    $ratio = $null
    if ($null -ne $clear -and $clear -eq 0) { $failures += '晴れの輝度差が 0 のため、濃霧との比を計算できません。' }
    elseif ($null -ne $clear -and $null -ne $fog) { $ratio = $fog / $clear }

    $metrics = [ordered]@{
        configuration = $Configuration
        failures = $failures
        views = $views
        scent = [ordered]@{ delta_clear = $clear; delta_fog = $fog; fog_to_clear_ratio = $ratio }
    }
    $metrics | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $outputDir 'metrics.json') -Encoding UTF8
    if ($failures.Count) { $failures | Write-Output; exit 1 }
    Write-Output "帯の輝度差は晴れ $clear、濃霧 $fog、濃霧と晴れの比は $ratio です。"
    exit 0
}
catch
{
    Write-Output "嗅覚スモークを完了できませんでした。$($_.Exception.Message)"
    exit 1
}
