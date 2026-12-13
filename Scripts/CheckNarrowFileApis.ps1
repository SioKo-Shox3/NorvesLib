<#
内部のパスは UTF-8 とし、Win32 の境界で wide に変換する。既存の narrow ファイル API をファイル単位で数え、増加を検出する。
fstream 型、narrow CRT、filesystem のパス構築と narrow 引数、Win32 の A 版と接尾辞なしの呼び出しを数える。
コメント、#include、判別できる wide 引数と Win32 の W 版を除く。ThirdParty、build、out の中は走査しない。
許可表の書式は「相対パス 件数 理由」。空行と # で始まる行は読み飛ばす。-ListCounts で件数と内訳を出す。
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/CheckNarrowFileApis.ps1
#>
param(
    [string]$Root = (Split-Path -Parent $PSScriptRoot),
    [string]$Allowlist = (Join-Path $PSScriptRoot 'NarrowFileApiAllowlist.txt'),
    [switch]$ListCounts
)

$ErrorActionPreference = 'Stop'

function Get-SourceFiles([string]$Directory) {
    foreach ($item in Get-ChildItem -LiteralPath $Directory -Force) {
        if ($item.PSIsContainer) {
            if ($item.Name -notin 'ThirdParty', 'build', 'out') {
                Get-SourceFiles $item.FullName
            }
        }
        elseif ($item.Extension -in '.cpp', '.h', '.hpp', '.inl', '.c') {
            $item
        }
    }
}

$limits = @{}
try {
    $rootPath = (Resolve-Path -LiteralPath $Root).ProviderPath.TrimEnd('\', '/')
    $allowlistPath = (Resolve-Path -LiteralPath $Allowlist).ProviderPath
    $allowlistLine = 0
    foreach ($line in [IO.File]::ReadLines($allowlistPath)) {
        $allowlistLine++
        if ($line -match '^\s*(?:#|$)') {
            continue
        }
        $limit = 0
        if ($line.Trim() -notmatch '^(.+?)\s+([0-9]+)\s+(\S.*)$' -or
            -not [int]::TryParse($Matches[2], [ref]$limit)) {
            throw ('{0}:{1}: 許可の表は「相対パス 件数 理由」の形式で書いてください。' -f $Allowlist, $allowlistLine)
        }
        $path = $Matches[1]
        if ($limits.ContainsKey($path)) {
            throw ('{0}:{1}: 許可の表でパスが重複しています: {2}' -f $Allowlist, $allowlistLine, $path)
        }
        $limits[$path] = $limit
    }
}
catch {
    Write-Output $_.Exception.Message
    exit 2
}

$win32Names = @(
    'CreateFile', 'CopyFile', 'CopyFileEx', 'MoveFile', 'MoveFileEx', 'ReplaceFile', 'DeleteFile',
    'GetFileAttributes', 'GetFileAttributesEx', 'SetFileAttributes', 'FindFirstFile', 'FindFirstFileEx',
    'FindNextFile', 'CreateDirectory', 'RemoveDirectory', 'GetModuleFileName', 'SetCurrentDirectory',
    'GetCurrentDirectory', 'GetFullPathName', 'GetTempPath', 'GetTempFileName', 'GetLongPathName',
    'GetShortPathName', 'LoadLibrary', 'LoadLibraryEx', 'CreateProcess', 'ShellExecute', 'SHGetFolderPath'
) -join '|'

$patterns = [ordered]@{
    'fstream' = [regex]'\b(?:std::)?w?[io]?fstream\b'
    'fopen' = [regex]'\b(?:fopen|fopen_s|freopen|freopen_s|_fsopen|_sopen|_sopen_s|_open)\s*\('
    'filesystem-path' = [regex]'\b(?:std::filesystem|fs)::path(?:\s+\w+)?\s*[({]\s*(?=[^\s)}])(?!(?:L["'']|const\s|std::filesystem::path\b|&|\w*[Ww]ide))'
    'filesystem-path-copy' = [regex]@'
(?x)
\b(?:std::filesystem|fs)::path\s+[A-Za-z_]\w*\s*=\s*
(?:
    (?:(?:u8)?"(?:\\[^\n]|[^"\\\n])*"\s*)+
  | [A-Z_][A-Z0-9_]*
  | (?:(?!\w*[Ww]ide)[A-Za-z_]\w*\s*(?:\(\s*\)\s*)?(?:\.|->|::)\s*)*
    (?!\w*[Ww]ide)[A-Za-z_]\w*\s*(?:\(\s*\)\s*)?\.\s*(?:c_str|data|string)\s*\(\s*\)
)
(?=\s*[;,])
'@
    'filesystem-narrow-arg' = [regex]'\b(?:std::filesystem|fs)::(?!path\b)\w+\s*\(\s*(?:"|(?!\w*[Ww]ide)[A-Za-z_]\w*\.c_str\s*\(\s*\)(?=\s*[,)]))'
    'win32-narrow' = [regex]('\b(?:{0})A?\s*\(' -f $win32Names)
}

# コメントと include を空白で置き換え、診断に使う行の位置を保つ。
$ignored = [regex]'(?m)^[^\S\n]*#[^\S\n]*include\b[^\n]*|//[^\n]*|/\*[\s\S]*?(?:\*/|\z)'
$blank = [System.Text.RegularExpressions.MatchEvaluator]{
    param($match)
    $match.Value -replace '[^\n]', ' '
}

$seen = @{}
$diagnostics = [System.Collections.Generic.List[string]]::new()
$notices = [System.Collections.Generic.List[string]]::new()
$overLimit = 0
$sourceFiles = foreach ($directory in 'Library/Core', 'Library/Modules', 'Game', 'Tools') {
    $scanPath = "$rootPath/$directory"
    if (Test-Path -LiteralPath $scanPath -PathType Container) {
        Get-SourceFiles $scanPath
    }
}

foreach ($file in ($sourceFiles | Sort-Object FullName)) {
    $path = $file.FullName.Substring($rootPath.Length + 1).Replace('\', '/')
    $seen[$path] = $true
    $lines = [IO.File]::ReadAllLines($file.FullName)
    $code = $ignored.Replace(($lines -join "`n"), $blank)
    $count = 0
    $breakdown = foreach ($kind in $patterns.Keys) {
        $kindCount = $patterns[$kind].Matches($code).Count
        if ($kindCount -gt 0) {
            $count += $kindCount
            '{0}={1}' -f $kind, $kindCount
        }
    }

    if ($ListCounts -and $count -gt 0) {
        '{0} {1} {2}' -f $path, $count, ($breakdown -join ' ')
    }

    $limit = [int]$limits[$path]
    if ($count -lt $limit) {
        $notices.Add(('注意: {0}: 許す件数を {1} へ下げられます' -f $path, $count))
    }
    if ($count -le $limit) {
        continue
    }

    $overLimit++
    $hits = foreach ($kind in $patterns.Keys) {
        foreach ($match in $patterns[$kind].Matches($code)) {
            [pscustomobject]@{ Index = $match.Index; Kind = $kind }
        }
    }
    $lineIndex = 0
    $nextLineStart = $lines[0].Length + 1
    foreach ($hit in ($hits | Sort-Object Index, Kind)) {
        while ($hit.Index -ge $nextLineStart) {
            $lineIndex++
            $nextLineStart += $lines[$lineIndex].Length + 1
        }
        $diagnostics.Add(('{0}:{1}: {2}: {3}' -f $path, ($lineIndex + 1), $hit.Kind, $lines[$lineIndex].Trim()))
    }
}

foreach ($path in ($limits.Keys | Sort-Object)) {
    if (-not $seen.ContainsKey($path)) {
        $notices.Add(('注意: {0}: 許可の表に対応する走査対象のファイルがありません' -f $path))
    }
}
$notices
if ($overLimit -gt 0) {
    $diagnostics
    'narrow のファイル API が許可の表を超えています: {0} ファイル' -f $overLimit
    exit 1
}

$totalAllowed = ($limits.Values | Measure-Object -Sum).Sum
'narrow のファイル API の検査: 問題なし（{0} ファイル・{1} 件を許可の表で許す）' -f $limits.Count, [long]$totalAllowed
exit 0
