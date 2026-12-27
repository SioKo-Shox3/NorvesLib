Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$InvariantCulture = [Globalization.CultureInfo]::InvariantCulture
$RepoRoot = Split-Path -Parent $PSScriptRoot
$DefaultBudget = Join-Path $RepoRoot 'Docs/Baselines/Startup/StartupBudget.json'
$Summarizer = Join-Path $PSScriptRoot 'SummarizeStartupProfile.ps1'
$StageNames = @(
    'window_created', 'rhi_device_create', 'swapchain_create', 'shader_compile',
    'dfg_lut', 'ibl_source_decode', 'ibl_derive', 'ibl_upload', 'sky_lut',
    'asset_flush', 'first_frame_submitted', 'first_frame_presented'
)

function Get-JsonField {
    param($Object, [string]$Name)
    if ($null -eq $Object -or $null -eq $Object.PSObject.Properties[$Name]) {
        throw "$Name がありません。"
    }
    return ,$Object.PSObject.Properties[$Name].Value
}

function Test-JsonNumber {
    param($Value)
    return ($Value -is [int] -or $Value -is [long] -or $Value -is [double] -or $Value -is [decimal])
}

function Read-StartupBudget {
    param([string]$Path, [string]$Configuration, [string]$Cache)
    $section = 'cache_' + $Cache.ToLowerInvariant()
    try {
        $json = Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
        $version = Get-JsonField $json 'version'
        $unit = Get-JsonField $json 'unit'
        if (-not (Test-JsonNumber $version) -or $version -ne 1) { throw 'version は 1 にしてください。' }
        if ($unit -isnot [string] -or $unit -cne 'ms') { throw 'unit は ms にしてください。' }

        $budgets = Get-JsonField $json 'budgets'
        $group = Get-JsonField $budgets $Configuration
        $limits = Get-JsonField $group $section
        if ($limits -isnot [pscustomobject]) { throw '段ごとの予算がありません。' }
        foreach ($property in $limits.PSObject.Properties) {
            if ($StageNames -cnotcontains $property.Name) { throw "未知の段 $($property.Name) があります。" }
        }
        $result = [hashtable]::new([StringComparer]::Ordinal)
        foreach ($name in $StageNames) {
            $value = Get-JsonField $limits $name
            if ($null -eq $value) { continue }
            if (-not (Test-JsonNumber $value) -or [double]::IsNaN($value) -or
                [double]::IsInfinity($value) -or $value -le 0) {
                throw "$name の予算には null か正の有限の数を指定してください。"
            }
            $result[$name] = [double]$value
        }
        return $result
    }
    catch {
        throw "予算 $Path の $Configuration/$section を読めません。$($_.Exception.Message)"
    }
}

function Compare-StartupBudget {
    param([object[]]$Summary, [hashtable]$Budget)
    $overruns = @()
    $rows = foreach ($row in $Summary) {
        $name = $row.Stage
        $limit = $Budget[$name]
        $limitText = '-'
        $status = '予算なし'
        if ($null -ne $limit) {
            $limitText = $limit.ToString('0.###', $InvariantCulture)
            $status = '予算内'
            if ($row.MedianMs -gt $limit) {
                $status = '超過'
                $deltaText = ($row.MedianMs - $limit).ToString('0.###', $InvariantCulture)
                if ($deltaText -eq '0') {
                    $overruns += "$name <0.001 ms"
                }
                else {
                    $overruns += "$name +$deltaText ms"
                }
            }
        }
        $medianText = $row.MedianMs.ToString('0.###', $InvariantCulture)
        $name.PadRight(26) + ' ' + $medianText.PadLeft(14) + ' ' + $limitText.PadLeft(14) + '  ' + $status
    }
    [pscustomobject]@{
        Rows = @($rows)
        Overruns = $overruns
        ExitCode = [int]($overruns.Count -gt 0)
    }
}

function Invoke-StartupSelfTest {
    $fixtures = Join-Path $RepoRoot 'Test/Core/Debug/Fixtures/Startup'
    $paths = @(1..3 | ForEach-Object { Join-Path $fixtures "run$($_).json" })
    $summary = @(& $Summarizer -Path $paths)
    $expected = [ordered]@{
        window_created = 10.5
        rhi_device_create = 60
        swapchain_create = 20
        shader_compile = 40
        dfg_lut = 25
        ibl_source_decode = 12
        ibl_derive = 30
        ibl_upload = 8
        sky_lut = 55
        asset_flush = 6
        first_frame_submitted = 390
        first_frame_presented = 400
    }
    if ($summary.Count -ne $expected.Count) { throw "12 段のはずが $($summary.Count) 段です。" }
    $i = 0
    foreach ($name in $expected.Keys) {
        $row = $summary[$i]
        $i++
        if ($row.Stage -cne $name -or $row.MedianMs -ne $expected[$name] -or $row.Runs -ne 3) {
            throw "$name の期待値は 3 回で $($expected[$name]) ms です。集計結果は $($row.Stage) が $($row.Runs) 回で $($row.MedianMs) ms です。"
        }
    }

    $over = Read-StartupBudget (Join-Path $fixtures 'budget_over.json') Debug On
    $result = Compare-StartupBudget $summary $over
    $actual = $result.Overruns -join ', '
    $expectedOver = 'shader_compile +5 ms, first_frame_presented +1 ms'
    if ($result.ExitCode -ne 1 -or $actual -cne $expectedOver) {
        throw "budget_over.json の期待値は終了コード 1、$expectedOver です。結果は $($result.ExitCode)、$actual です。"
    }
    $pass = Read-StartupBudget (Join-Path $fixtures 'budget_pass.json') Debug On
    $result = Compare-StartupBudget $summary $pass
    if ($result.ExitCode -ne 0 -or $result.Overruns.Count -ne 0) {
        throw "budget_pass.json の期待値は終了コード 0、超過なしです。結果は $($result.ExitCode)、$($result.Overruns -join ', ') です。"
    }
    foreach ($config in @('Debug', 'RelWithDebInfo')) {
        foreach ($mode in @('On', 'Off')) {
            $null = Read-StartupBudget $DefaultBudget $config $mode
        }
    }
    Write-Host '合成記録の中央値、超過、予算内の判定と、予算の全 4 区分を確認しました。'
}

function Quote-ProcessArgument {
    param([string]$Value)
    if ($Value -notmatch '[\s"]') { return $Value }
    return '"' + ($Value -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

function Show-StartupCache {
    param([string]$Path, [string]$RunName)
    try {
        $record = Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
        $actualConfig = Get-JsonField $record 'configuration'
        $info = Get-JsonField $record 'cache'
        $pipeline = Get-JsonField $info 'pipeline_cache'
        if ($actualConfig -isnot [string] -or $actualConfig -cne $Configuration) {
            throw "configuration が $Configuration と一致しません。"
        }
        if ($pipeline -isnot [bool] -or $pipeline -ne ($Cache -eq 'On')) {
            throw "cache.pipeline_cache が -Cache $Cache と一致しません。"
        }
        $disk = Get-JsonField $info 'shader_disk_hits'
        $bundle = Get-JsonField $info 'shader_bundle_hits'
        foreach ($hits in @($disk, $bundle)) {
            if (($hits -isnot [int] -and $hits -isnot [long]) -or $hits -lt 0) {
                throw 'シェーダーのキャッシュの利用回数が不正です。'
            }
        }
        Write-Host "$RunName  shader_disk_hits=$disk  shader_bundle_hits=$bundle"
        if ($disk -gt 0 -or $bundle -gt 0) {
            Write-Host '再利用したシェーダーのコンパイルは省かれているため、所要時間に含まれません。'
        }
    }
    catch {
        throw "起動記録 $Path を確認できません。$($_.Exception.Message)"
    }
}

function Invoke-GameProfileRun {
    param([string]$RunName)
    $runDir = Join-Path $OutputDir $RunName
    $null = New-Item -ItemType Directory -Path $runDir
    $profilePath = Join-Path $runDir 'startup.json'
    $ddc = $sharedDdc
    if ($Cache -eq 'Off') {
        $ddc = Join-Path $runDir 'ddc'
        $null = New-Item -ItemType Directory -Path $ddc
    }

    $arguments = @(
        '--exit-after-rendered-frames=3',
        "--startup-profile=$profilePath",
        "--pipeline-cache=$($Cache.ToLowerInvariant())"
    )
    $startParams = @{
        FilePath = $GameExe
        ArgumentList = ($arguments | ForEach-Object { Quote-ProcessArgument $_ }) -join ' '
        WorkingDirectory = $runDir
        WindowStyle = 'Hidden'
        RedirectStandardOutput = Join-Path $runDir 'stdout.txt'
        RedirectStandardError = Join-Path $runDir 'stderr.txt'
    }
    $previousDdc = [Environment]::GetEnvironmentVariable('NORVES_DDC_DIR')
    $process = $null
    try {
        $env:NORVES_DDC_DIR = $ddc
        $process = Start-Process @startParams -PassThru
        $null = $process.Handle
        if (-not $process.WaitForExit($timeout * 1000)) {
            throw "Game の $RunName が $timeout 秒以内に終了しませんでした。"
        }
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) {
            throw "Game の $RunName が終了コード $($process.ExitCode) で失敗しました。"
        }
    }
    finally {
        $env:NORVES_DDC_DIR = $previousDdc
        if ($null -ne $process -and -not $process.HasExited) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            $process.WaitForExit()
        }
    }
    if (-not (Test-Path -LiteralPath $profilePath -PathType Leaf)) {
        throw "Game の起動記録 $profilePath がありません。"
    }
    Show-StartupCache $profilePath $RunName
    return $profilePath
}

function Invoke-StartupBudget {
    [CmdletBinding(PositionalBinding = $false)]
    param(
        [string]$Configuration = 'RelWithDebInfo',
        [string]$Runs = '3',
        [string]$Cache = 'On',
        [string]$GameExe = (Join-Path $RepoRoot "build/Game/$Configuration/Game.exe"),
        [string]$BudgetPath = $DefaultBudget,
        [string]$OutputDir = (Join-Path $RepoRoot "build/StartupBudget/$Configuration-$Cache-$([datetime]::Now.ToString('yyyyMMdd-HHmmss', $InvariantCulture))"),
        [string]$TimeoutSeconds = '600',
        [switch]$SelfTest
    )

    if ($Configuration -cnotin @('Debug', 'RelWithDebInfo')) {
        throw '-Configuration には Debug または RelWithDebInfo を指定してください。'
    }
    if ($Cache -cnotin @('On', 'Off')) { throw '-Cache には On または Off を指定してください。' }
    $count = 0
    $timeout = 0
    $style = [Globalization.NumberStyles]::None
    if (-not [int]::TryParse($Runs, $style, $InvariantCulture, [ref]$count) -or $count -lt 1) {
        throw '-Runs には 1 以上の整数を指定してください。'
    }
    if (-not [int]::TryParse($TimeoutSeconds, $style, $InvariantCulture, [ref]$timeout) -or
        $timeout -lt 1 -or $timeout -gt 2147483) {
        throw '-TimeoutSeconds には 1 から 2147483 までの整数を指定してください。'
    }
    if ($SelfTest) {
        Invoke-StartupSelfTest
        return 0
    }

    $budget = Read-StartupBudget $BudgetPath $Configuration $Cache
    if (-not (Test-Path -LiteralPath $GameExe -PathType Leaf)) {
        throw "Game の実行ファイル $GameExe がありません。"
    }
    $GameExe = (Get-Item -LiteralPath $GameExe).FullName
    $OutputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
    if (Test-Path -LiteralPath $OutputDir) { throw "出力先 $OutputDir は既にあります。" }
    $null = New-Item -ItemType Directory -Path $OutputDir
    Write-Host "起動記録の保存先は $OutputDir です。"

    $sharedDdc = $null
    if ($Cache -eq 'On') {
        $sharedDdc = Join-Path $OutputDir 'ddc'
        $null = New-Item -ItemType Directory -Path $sharedDdc
        $warmup = Invoke-GameProfileRun 'warmup'
        # 準備の記録も検査するが、中央値には含めない。
        $null = & $Summarizer -Path $warmup
    }
    $paths = @(for ($i = 1; $i -le $count; $i++) {
        Invoke-GameProfileRun ('run' + $i.ToString($InvariantCulture))
    })
    $summary = @(& $Summarizer -Path $paths)
    $result = Compare-StartupBudget $summary $budget
    Write-Host '段                            中央値 (ms)      予算 (ms)  判定'
    foreach ($line in $result.Rows) { Write-Host $line }
    foreach ($line in $result.Overruns) { Write-Host "予算超過  $line" }
    if ($budget.Count -eq 0) { Write-Host '予算がまだ無いので判定していない。' }
    return $result.ExitCode
}

# 引数の割り当ても try の中で行い、指定の誤りを予算超過と区別する。
try {
    $code = Invoke-StartupBudget @args
    exit $code
}
catch {
    [Console]::Error.WriteLine("起動時間の判定に失敗しました。$($_.Exception.Message)")
    exit 2
}
