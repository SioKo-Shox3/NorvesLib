<#
配布フォルダ内のパックとマニフェストを AssetCook で検査する。
-AssetCook を省略すると、リポジトリの build\Tools\AssetCook\<構成>\AssetCook.exe を使う。
構成の既定は Release。検査結果をそのまま出力し、合格なら 0、失敗なら 1 で終了する。

powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/VerifyDistribution.ps1 -DistributionRoot "配布 フォルダ"
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$DistributionRoot,
    [string]$AssetCook = '',
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'

# 別のプログラムが出力を受け取るときは UTF-8 で書く。
if ([Console]::IsOutputRedirected -or [Console]::IsErrorRedirected) {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}

function Stop-WithError([string]$Message) {
    [Console]::Error.WriteLine("エラー: $Message")
    exit 1
}

try {
    if ($AssetCook -eq '') {
        $repoRoot = Split-Path -Parent $PSScriptRoot
        $AssetCook = Join-Path $repoRoot "build\Tools\AssetCook\$Configuration\AssetCook.exe"
    }
    if (-not (Test-Path -LiteralPath $AssetCook -PathType Leaf)) {
        Stop-WithError "AssetCook が見つかりません。指定したファイルは $AssetCook です。"
    }
    if (-not (Test-Path -LiteralPath $DistributionRoot -PathType Container)) {
        Stop-WithError "配布フォルダが見つかりません。指定したパスは $DistributionRoot です。"
    }

    $exePath = (Get-Item -LiteralPath $AssetCook).FullName
    $rootPath = (Get-Item -LiteralPath $DistributionRoot).FullName
    & $exePath --verify-pack $rootPath
    if ($LASTEXITCODE -ne 0) {
        exit 1
    }
}
catch {
    Stop-WithError "配布フォルダを検査できませんでした。$($_.Exception.Message)"
}
exit 0
