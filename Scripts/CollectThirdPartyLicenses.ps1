# 台帳と原文を照合し、配布するコードとフォントの表記をまとめる。
param(
    [string]$OutDir,
    [switch]$CheckOnly,
    [string]$LedgerPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'Docs/ThirdParty/licenses.json')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$utf8 = [System.Text.UTF8Encoding]::new($false, $true)
if ([Console]::IsOutputRedirected -or [Console]::IsErrorRedirected) {
    [Console]::OutputEncoding = $utf8
}

$repoRoot = Split-Path -Parent $PSScriptRoot
# SDK から静的に取り込むライブラリとヘッダーは Library/ThirdParty の一覧からは見つけられない。
$sdkIds = @('shaderc', 'glslang', 'spirv-tools', 'spirv-headers', 'vulkan-headers')
$roles = @('runtime-linked', 'tool-only', 'test-only', 'asset')
$problems = [System.Collections.Generic.List[string]]::new()
$ids = @{}
$sources = @{}
$entries = [System.Collections.Generic.List[object]]::new()

function ConvertTo-Crlf([string]$Text) {
    return $Text -replace "\r\n?|\n", "`r`n"
}

function Resolve-LedgerItem($Path, [string]$Field) {
    if ($Path -isnot [string] -or [string]::IsNullOrWhiteSpace($Path)) {
        $problems.Add("$Field にパスを指定してください。")
        return
    }

    # Windows のドライブ名、共有パス、親フォルダへの移動は他の環境でも拒否する。
    $relative = $Path.Replace('\', '/')
    if ($relative -match '^/|:|(^|/)\.\. *(/|$)') {
        $problems.Add("$Field はリポジトリ内の相対パスで指定してください（$Path）。")
        return
    }
    try {
        $full = [IO.Path]::GetFullPath([IO.Path]::Combine($repoRoot, $relative))
        if ($full.StartsWith(($repoRoot + [IO.Path]::DirectorySeparatorChar), [StringComparison]::Ordinal)) {
            return $full
        }
    }
    catch {
        # パスの形式が不正でも残りの項目を調べる。
    }
    $problems.Add("$Field のパスが不正です（$Path）。")
}

function Read-LicenseFiles($Paths, [string]$Label) {
    if ($Paths -isnot [array] -or $Paths.Count -eq 0) {
        $problems.Add("$Label の license_files には原文を1件以上、配列で指定してください。")
        return
    }
    $names = @{}
    foreach ($path in $Paths) {
        $file = Resolve-LedgerItem $path "$Label の license_files"
        if (-not $file) { continue }
        $name = [IO.Path]::GetFileName($file)
        if ($names.ContainsKey($name)) {
            $problems.Add("$Label の原文のファイル名が重複しています（$name）。")
        }
        $names[$name] = $true
        if (-not [IO.File]::Exists($file)) {
            $problems.Add("$Label の原文が見つかりません（$path）。")
            continue
        }
        try {
            $text = [IO.File]::ReadAllText($file, $utf8)
        }
        catch {
            $problems.Add("$Label の原文を読み取れません（$path）。")
            continue
        }
        if ([string]::IsNullOrWhiteSpace($text)) {
            $problems.Add("$Label の原文が空です（$path）。")
            continue
        }
        [pscustomobject]@{ Name = $name; Text = ConvertTo-Crlf $text }
    }
}

function Read-Component($Item, [int]$Index) {
    $label = "components[$($Index - 1)]"
    if ($Item -isnot [pscustomobject]) {
        $problems.Add("$label は項目の形式が不正です。")
        return
    }

    $before = $problems.Count
    $fields = @{}
    foreach ($property in $Item.PSObject.Properties) {
        $fields[$property.Name] = $property.Value
    }
    if ($fields['id'] -is [string] -and $fields['id'] -cmatch '\A[a-z0-9-]+\z') {
        $label = $fields['id']
        if ($ids.ContainsKey($label)) {
            $problems.Add("id が重複しています（$label）。")
        }
        $ids[$label] = $true
        if ($label -match '^(con|prn|aux|nul|com[1-9]|lpt[1-9])$') {
            $problems.Add("$label は Windows のフォルダ名に使えません。")
        }
    }
    else {
        $problems.Add("$label の id には英小文字、数字、ハイフンを使ってください。")
    }
    foreach ($key in @('name', 'version', 'spdx', 'upstream')) {
        if ($fields[$key] -isnot [string] -or [string]::IsNullOrWhiteSpace($fields[$key])) {
            $problems.Add("$label の $key に空でない文字列を指定してください。")
        }
    }
    if ($fields['role'] -isnot [string] -or $roles -cnotcontains $fields['role']) {
        $problems.Add("$label の role は $($roles -join '、') のいずれかを指定してください。")
    }
    if ($fields.ContainsKey('notes') -and $fields['notes'] -isnot [string]) {
        $problems.Add("$label の notes は文字列で指定してください。")
    }

    $sdk = $sdkIds -ccontains $label
    if ($sdk -and $fields['role'] -cne 'runtime-linked') {
        $problems.Add("SDK の $label の role には runtime-linked を指定してください。")
    }
    if (-not $sdk -or $fields.ContainsKey('source')) {
        $source = Resolve-LedgerItem $fields['source'] "$label の source"
        if ($source) {
            if (-not ([IO.File]::Exists($source) -or [IO.Directory]::Exists($source))) {
                $problems.Add("$label の source が見つかりません（$($fields['source'])）。")
            }
            $sources[$source.TrimEnd([IO.Path]::DirectorySeparatorChar)] = $fields['role']
        }
    }
    $files = @(Read-LicenseFiles $fields['license_files'] $label)
    if ($before -eq $problems.Count -and $fields['role'] -cin @('runtime-linked', 'asset')) {
        $entries.Add([pscustomobject]@{ Fields = $fields; Files = $files })
    }
}

function Test-LedgerCoverage {
    foreach ($id in $sdkIds) {
        if (-not $ids.ContainsKey($id)) {
            $problems.Add("SDK の $id が台帳にありません。")
        }
    }
    $thirdParty = Join-Path $repoRoot 'Library/ThirdParty'
    $fonts = Join-Path $repoRoot 'Assets/Fonts'
    if (-not [IO.Directory]::Exists($thirdParty)) {
        $problems.Add('Library/ThirdParty が見つかりません。')
    }
    else {
        foreach ($dir in @(Get-ChildItem -LiteralPath $thirdParty -Directory -Force)) {
            if (-not $sources.ContainsKey($dir.FullName)) {
                $problems.Add("Library/ThirdParty/$($dir.Name) を source に指定した項目が台帳にありません。")
            }
        }
    }
    if (-not [IO.Directory]::Exists($fonts)) {
        $problems.Add('Assets/Fonts が見つかりません。')
        return
    }
    foreach ($font in @(Get-ChildItem -LiteralPath $fonts -File -Force -Recurse)) {
        if ($font.Extension -in @('.ttf', '.otf') -and $sources[$font.FullName] -cne 'asset') {
            $path = $font.FullName.Substring($repoRoot.Length + 1).Replace('\', '/')
            $problems.Add("フォント $path を source に指定した asset の項目が台帳にありません。")
        }
    }
}

function New-Notice($Entry) {
    $fields = $Entry.Fields
    $lines = @(
        "========== [$($fields.id)] =========="
        $fields.name
        "版　$($fields.version)"
        "SPDX　$($fields.spdx)"
        "入手元　$($fields.upstream)"
        if ($fields['notes']) { $fields['notes'] }
        foreach ($file in $Entry.Files) {
            ''
            "--- $($file.Name) ---"
            $file.Text
        }
    )
    return ConvertTo-Crlf ($lines -join "`r`n")
}

try {
    if (-not $CheckOnly -and [string]::IsNullOrWhiteSpace($OutDir)) {
        $problems.Add('出力先を -OutDir で指定してください。検査だけを行う場合は -CheckOnly を指定してください。')
    }
    $ledgerFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($LedgerPath)
    try {
        $ledger = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($ledgerFile, $utf8))
    }
    catch {
        throw "台帳を JSON として読み取れません（$LedgerPath）。"
    }
    if ($ledger -isnot [pscustomobject]) { throw '台帳の形式が不正です。' }
    if (-not $ledger.PSObject.Properties['version'] -or ($ledger.version -isnot [int] -and $ledger.version -isnot [long]) -or $ledger.version -ne 1) {
        $problems.Add('台帳の version には数値の 1 を指定してください。')
    }
    if (-not $ledger.PSObject.Properties['components'] -or $ledger.components -isnot [array] -or $ledger.components.Count -eq 0) {
        $problems.Add('台帳の components には項目を1件以上、配列で指定してください。')
    }
    else {
        $index = 0
        foreach ($item in $ledger.components) {
            $index++
            Read-Component $item $index
        }
    }
    Test-LedgerCoverage

    # 同じ原文を使う項目があっても、各項目の中に全文があることを確かめる。
    $sections = [System.Collections.Generic.List[string]]::new()
    foreach ($entry in $entries) {
        $section = New-Notice $entry
        $id = $entry.Fields.id
        if (-not $section.Contains($entry.Fields.name)) {
            $problems.Add("$id の名前が表記にありません。")
        }
        foreach ($file in $entry.Files) {
            if (-not $section.Contains($file.Text)) {
                $problems.Add("$id の表記に $($file.Name) の全文がありません。")
            }
        }
        $sections.Add($section)
    }
    $notice = ($sections -join "`r`n`r`n") + "`r`n"
    if ($notice.Replace('\', '/').IndexOf($repoRoot.Replace('\', '/'), [StringComparison]::OrdinalIgnoreCase) -ge 0) {
        $problems.Add('表記にリポジトリの絶対パスが含まれています。')
    }
    if ($problems.Count -gt 0) {
        foreach ($problem in $problems) {
            [Console]::Error.WriteLine("エラー: $problem")
        }
        exit 1
    }
    if ($CheckOnly) {
        Write-Output "台帳の $index 件を確認しました。配布対象は $($entries.Count) 件です。"
        exit 0
    }

    $output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
    [void][IO.Directory]::CreateDirectory($output)
    foreach ($entry in $entries) {
        $folder = Join-Path $output $entry.Fields.id
        [void][IO.Directory]::CreateDirectory($folder)
        foreach ($file in $entry.Files) {
            [IO.File]::WriteAllText((Join-Path $folder $file.Name), $file.Text, $utf8)
        }
    }
    $destination = Join-Path $output 'THIRD_PARTY_NOTICES.txt'
    [IO.File]::WriteAllText($destination, $notice, $utf8)
    Write-Output "$($entries.Count) 件の表記と原文を $OutDir に出力しました。"
}
catch {
    [Console]::Error.WriteLine("エラー: ライセンスの処理に失敗しました。$($_.Exception.Message)")
    exit 1
}
exit 0
