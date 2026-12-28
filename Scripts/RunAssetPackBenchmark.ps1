# 合成したマニフェストとパックの計測結果を JSON に保存し、旧方式と新方式を表で示す。
param(
    [ValidateSet('Debug', 'RelWithDebInfo')]
    [string]$Configuration = 'RelWithDebInfo',
    [switch]$Quick,
    [string]$OutDir = ".harness/runs/asset-pack-bench/$(Get-Date -Format 'yyyyMMdd-HHmmss-fff')",
    [switch]$SkipBuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function New-BenchmarkRow {
    param([string]$Item, [double]$Old, [double]$New)
    [pscustomobject]@{
        '項目' = $Item
        '旧 (ms)' = '{0:G7}' -f $Old
        '新 (ms)' = '{0:G7}' -f $New
    }
}

function New-LoadRow {
    param([string]$Method, $Timing)
    [pscustomobject]@{
        '方式' = $Method
        '合計' = '{0:G5}' -f $Timing.total_ms
        '検索' = '{0:G5}' -f $Timing.lookup_ms
        '読み込み' = '{0:G5}' -f $Timing.read_ms
        '複製' = '{0:G5}' -f $Timing.copy_ms
        'ハッシュ' = '{0:G5}' -f $Timing.hash_ms
        '解析' = '{0:G5}' -f $Timing.parse_ms
    }
}

function New-ReferenceRow {
    param([string]$Method, $Load)
    [pscustomobject]@{
        '方式' = $Method
        '資産数' = $Load.asset_count
        '読み込み' = $Load.read_bytes
        '検証' = $Load.hashed_bytes
        'ResolveAsset (ms/件)' = '{0:G7}' -f $Load.asset_system_per_asset_ms
    }
}

Push-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
try {
    $buildCommand = "cmake --build build --config $Configuration --target PackageBenchmark"
    if (-not $SkipBuild) {
        & cmake --build build --config $Configuration --target PackageBenchmark
        if ($LASTEXITCODE -ne 0) {
            throw "PackageBenchmark のビルドに失敗しました（終了コード $LASTEXITCODE）。`n$buildCommand"
        }
    }
    $exe = Join-Path (Get-Location).Path "build/Tools/PackageBenchmark/$Configuration/PackageBenchmark.exe"
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
        throw "実行ファイル「$exe」が見つかりません。次のコマンドで作成してください。`n$buildCommand"
    }

    $output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
    [void][System.IO.Directory]::CreateDirectory($output)
    $jsonPath = Join-Path $output 'asset-pack-benchmark.json'
    $workDir = Join-Path $output 'data'
    $created = $false
    try {
        if (-not (Test-Path -LiteralPath $workDir)) {
            [void](New-Item -ItemType Directory -Path $workDir)
            $created = $true
        }
        $arguments = @('--out', $jsonPath, '--work-dir', $workDir)
        if ($Quick) {
            $arguments += @('--assets', '50', '--packs', '5', '--manifest-refs', '500', '--repeat', '1')
        }
        & $exe @arguments
        if ($LASTEXITCODE -ne 0) {
            throw "資産の計測に失敗しました（終了コード $LASTEXITCODE）。"
        }
    }
    finally {
        if ($created -and [System.IO.Directory]::Exists($workDir) -and
            [System.IO.Directory]::GetFileSystemEntries($workDir).Length -eq 0) {
            [System.IO.Directory]::Delete($workDir)
        }
    }

    $result = Get-Content -LiteralPath $jsonPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $rows = @(
        New-BenchmarkRow '登録' $result.registration.linear_load_ms $result.registration.assets.load_from_json_text_ms
        New-BenchmarkRow '起動' $result.startup.old_ms $result.startup.shared_ms
        New-BenchmarkRow '解決' $result.resolve.linear_ms $result.resolve.indexed_ms
    )
    $rows | Format-Table -AutoSize

    $load = $result.load
    $times = @(
        New-LoadRow '旧（全体）' $load.whole_file.per_asset
        New-LoadRow '新（None）' $load.indexed_none.per_asset
        New-LoadRow '新（IndexOnly）' $load.indexed_index_only.per_asset
    )
    '読み込みの内訳（資産1件あたりの平均、単位はミリ秒）'
    $times | Format-Table -AutoSize -Wrap

    $details = @(
        New-ReferenceRow '旧（全体）' $load.whole_file
        New-ReferenceRow '新（None）' $load.indexed_none
        New-ReferenceRow '新（IndexOnly）' $load.indexed_index_only
    )
    '全件の読み込み・検証バイト数と ResolveAsset の平均時間（別計測）'
    $details | Format-Table -AutoSize -Wrap
}
finally {
    Pop-Location
}
