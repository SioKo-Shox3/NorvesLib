<#
配布フォルダのパックとマニフェストを AssetCook で検査し、生成 AI の使用申告に必要な記録とライセンスを調べる。
-AssetCook を省略すると、リポジトリの build\Tools\AssetCook\<構成>\AssetCook.exe を使う。構成の既定は Release。
-Python には Python 3.10 以上の実行ファイル名かパスを指定する。既定は python。
手元で動かすだけなら -SkipAiDisclosure で申告の検査を省ける。その場合は頒布できない。
パックの検査が失敗しても申告の検査を続ける。両方の結果を表示し、失敗があれば 1、なければ 0 で終了する。

powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/VerifyDistribution.ps1 -DistributionRoot "配布 フォルダ"
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$DistributionRoot,
    [string]$AssetCook = '',
    [string]$Configuration = 'Release',
    [switch]$SkipAiDisclosure,
    [string]$Python = 'python'
)

$ErrorActionPreference = 'Stop'

# 別のプログラムが出力を受け取るときは UTF-8 で書く。
if ([Console]::IsOutputRedirected -or [Console]::IsErrorRedirected) {
    [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
}

function Invoke-External([string]$Name, [string]$Executable, [string[]]$Arguments) {
    $command = $ExecutionContext.InvokeCommand.GetCommand($Executable, [System.Management.Automation.CommandTypes]::Application)
    if ($null -eq $command) {
        throw "$Name の実行ファイルが見つかりません。$Executable"
    }

    # 起動できなかったときに、直前のコマンドの終了コードを使わない。
    $global:LASTEXITCODE = $null
    try {
        & $command @Arguments
    }
    catch [System.Management.Automation.ApplicationFailedException] {
        throw "$Name を起動できませんでした。$Executable　$($_.Exception.GetBaseException().Message)"
    }
    if ($null -eq $global:LASTEXITCODE) {
        throw "$Name の終了コードを取得できませんでした。$Executable"
    }
    if ($global:LASTEXITCODE -ne 0) {
        throw "$Name が終了コード $global:LASTEXITCODE を返しました。"
    }
}

try {
    if (-not (Test-Path -LiteralPath $DistributionRoot -PathType Container)) {
        throw "配布フォルダが見つかりません。$DistributionRoot"
    }
    $rootPath = (Get-Item -LiteralPath $DistributionRoot).FullName
}
catch {
    [Console]::Error.WriteLine("配布フォルダを確認できませんでした。$($_.Exception.Message)")
    exit 1
}

$exitCode = 0
try {
    if ($AssetCook -eq '') {
        $repoRoot = Split-Path -Parent $PSScriptRoot
        $AssetCook = Join-Path $repoRoot "build\Tools\AssetCook\$Configuration\AssetCook.exe"
    }
    if (-not (Test-Path -LiteralPath $AssetCook -PathType Leaf)) {
        throw "AssetCook が見つかりません。$AssetCook"
    }
    $exePath = (Get-Item -LiteralPath $AssetCook).FullName
    Invoke-External 'AssetCook' $exePath @('--verify-pack', $rootPath)
    $packResult = '合格'
}
catch {
    [Console]::Error.WriteLine("パックの検査に失敗しました。$($_.Exception.Message)")
    $packResult = '失敗'
    $exitCode = 1
}

if ($SkipAiDisclosure) {
    Write-Warning '生成 AI の使用申告の検査を省いたため、この配布物は頒布には使えません。'
    $disclosureResult = '省略'
}
else {
    try {
        $manifest = Join-Path $rootPath 'Assets/manifest.json'
        $scriptPath = Join-Path $PSScriptRoot 'ExportAiDisclosure.py'
        if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
            throw "マニフェストが見つかりません。$manifest"
        }
        if (-not (Test-Path -LiteralPath $scriptPath -PathType Leaf)) {
            throw "申告を検査するスクリプトが見つかりません。$scriptPath"
        }

        $previousPythonEncoding = [Environment]::GetEnvironmentVariable('PYTHONIOENCODING', 'Process')
        try {
            # Python の出力を PowerShell が読み取る文字コードに合わせる。
            $env:PYTHONIOENCODING = "$([Console]::OutputEncoding.WebName):backslashreplace"
            Invoke-External 'Python' $Python @('-B', $scriptPath, $manifest, '--check')
        }
        finally {
            [Environment]::SetEnvironmentVariable('PYTHONIOENCODING', $previousPythonEncoding, 'Process')
        }
        $disclosureResult = '合格'
    }
    catch {
        [Console]::Error.WriteLine("生成 AI の使用申告の検査に失敗しました。$($_.Exception.Message)")
        $disclosureResult = '失敗'
        $exitCode = 1
    }
}

Write-Host "パックの検査　$packResult"
Write-Host "生成 AI の使用申告の検査　$disclosureResult"
exit $exitCode
