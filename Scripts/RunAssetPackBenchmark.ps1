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
    param([string]$Item, [string]$Method, [double]$Milliseconds, $Bytes = $null)
    [pscustomobject]@{
        '項目' = $Item
        '方式' = $Method
        '時間 (ms)' = '{0:F4}' -f $Milliseconds
        '読み込み (バイト)' = $Bytes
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
    $load = $result.load
    $rows = @(
        New-BenchmarkRow '登録' '旧（重複の確認と追加のみ）' $result.registration.linear_registration_ms
        New-BenchmarkRow '登録' '新（JSON の解析を含む）' $result.registration.assets.load_from_json_text_ms
        New-BenchmarkRow '解決' '旧（線形走査）' $result.resolve.linear_ms
        New-BenchmarkRow '解決' '新（索引）' $result.resolve.indexed_ms
        New-BenchmarkRow '読み込み' '旧（パック全体）' $load.whole_file.total_ms $load.whole_file.read_bytes
        New-BenchmarkRow '読み込み' '新（索引、None）' $load.indexed_none.total_ms $load.indexed_none.read_bytes
        New-BenchmarkRow '読み込み' '新（索引、IndexOnly）' $load.indexed_index_only.total_ms $load.indexed_index_only.read_bytes
        New-BenchmarkRow '起動' '旧（登録時間を加算）' $result.startup.old_ms
        New-BenchmarkRow '起動' '新（マニフェストを共有）' $result.startup.shared_ms
    )
    $rows | Format-Table -AutoSize
}
finally {
    Pop-Location
}
