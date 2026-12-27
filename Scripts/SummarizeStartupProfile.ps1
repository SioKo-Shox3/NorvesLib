param(
    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string[]]$Path
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$stageNames = @(
    'window_created', 'rhi_device_create', 'swapchain_create', 'shader_compile',
    'dfg_lut', 'ibl_source_decode', 'ibl_derive', 'ibl_upload', 'sky_lut',
    'asset_flush', 'first_frame_submitted', 'first_frame_presented'
)
$requiredStages = @(
    'window_created', 'rhi_device_create', 'swapchain_create', 'shader_compile',
    'first_frame_submitted', 'first_frame_presented'
)

function Assert-Fields {
    param($Object, [string[]]$Names)
    foreach ($name in $Names) {
        if ($null -eq $Object -or $null -eq $Object.PSObject.Properties[$name]) {
            throw "記録に $name がありません。"
        }
    }
}

function Test-JsonNumber {
    param($Value)
    return ($Value -is [int] -or $Value -is [long] -or $Value -is [double] -or $Value -is [decimal])
}

# 各段に全起動分の欄を用意し、走らなかった回は初期値の 0 を残す。
$times = [hashtable]::new([StringComparer]::Ordinal)
foreach ($name in $stageNames) {
    $times[$name] = [double[]]::new($Path.Count)
}

for ($i = 0; $i -lt $Path.Count; $i++) {
    $file = $Path[$i]
    try {
        $record = Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json
        Assert-Fields $record @('version', 'dropped_count', 'time_origin', 'configuration', 'commit', 'stages')
        if (-not (Test-JsonNumber $record.version) -or $record.version -ne 1) {
            throw 'version が 1 ではありません。'
        }
        if (-not (Test-JsonNumber $record.dropped_count) -or $record.dropped_count -ne 0) {
            throw 'dropped_count が 0 ではありません。'
        }
        if ($record.time_origin -isnot [string] -or $record.time_origin -cne 'process_start') {
            throw 'time_origin が process_start ではありません。'
        }
        foreach ($key in @('configuration', 'commit')) {
            if ($record.$key -isnot [string] -or [string]::IsNullOrWhiteSpace($record.$key)) {
                throw "$key に文字列が必要です。"
            }
            if ($i -gt 0 -and $record.$key -cne $first.$key) {
                throw "$key が最初の記録 $($Path[0]) と異なります。"
            }
        }
        if ($i -eq 0) { $first = $record }

        if ($record.stages -isnot [array]) { throw 'stages が配列ではありません。' }
        $seen = [hashtable]::new([StringComparer]::Ordinal)
        foreach ($stage in @($record.stages)) {
            Assert-Fields $stage @('name', 'success', 'duration_ms')
            $name = $stage.name
            if ($name -isnot [string] -or [string]::IsNullOrWhiteSpace($name)) {
                throw '段の名前がありません。'
            }
            if ($stage.success -isnot [bool] -or -not $stage.success) {
                throw "$name の success が true ではありません。"
            }
            $ms = $stage.duration_ms
            if (-not (Test-JsonNumber $ms) -or [double]::IsNaN($ms) -or [double]::IsInfinity($ms) -or $ms -lt 0) {
                throw "$name の duration_ms に 0 以上の有限の数が必要です。"
            }
            if (-not $times.ContainsKey($name)) {
                $stageNames += $name
                $times[$name] = [double[]]::new($Path.Count)
            }
            $seen[$name] = $true
            $times[$name][$i] += [Convert]::ToDouble($ms, [Globalization.CultureInfo]::InvariantCulture)
            if ([double]::IsInfinity($times[$name][$i])) { throw "$name の合計が大きすぎます。" }
        }
        foreach ($name in $requiredStages) {
            if (-not $seen.ContainsKey($name)) { throw "必須の段 $name がありません。" }
        }
    }
    catch {
        throw "起動記録 $file を集計できません。$($_.Exception.Message)"
    }
}

foreach ($name in $stageNames) {
    $values = $times[$name]
    [array]::Sort($values)
    $middle = [int][math]::Floor($values.Count / 2)
    $median = $values[$middle]
    if ($values.Count % 2 -eq 0) {
        $lower = $values[$middle - 1]
        $median = $lower + ($median - $lower) / 2.0
    }
    [pscustomobject]@{
        Stage = $name
        MedianMs = $median
        MinMs = $values[0]
        MaxMs = $values[-1]
        Runs = $values.Count
    }
}
