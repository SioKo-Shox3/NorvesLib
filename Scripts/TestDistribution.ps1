<#
配布フォルダのファイルを一覧と照合し、開発機の絶対パスが残っていないか調べる。
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/TestDistribution.ps1 -DistDir build/Distribution/dist-release -ContentOnly
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$DistDir,
    [switch]$ContentOnly,
    [string]$ListPath = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$utf8 = [System.Text.UTF8Encoding]::new($false)
if ([Console]::IsOutputRedirected -or [Console]::IsErrorRedirected) {
    [Console]::OutputEncoding = $utf8
}
if (-not $ContentOnly) {
    [Console]::Error.WriteLine('この台本には起動を確かめる機能がありません。中身を調べるには -ContentOnly を指定してください。')
    exit 1
}

$repoRoot = Split-Path -Parent $PSScriptRoot
if ($ListPath -eq '') {
    $ListPath = Join-Path $repoRoot 'Assets/Config/distribution.json'
}
$problems = [System.Collections.Generic.List[string]]::new()
$files = @{}
$directories = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$noticePath = 'Licenses/THIRD_PARTY_NOTICES.txt'
$manifestPath = 'Assets/manifest.json'
$required = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$required.UnionWith([string[]]@('Game.exe', 'build_info.json', $manifestPath, 'Shaders/shaders.nvspv', $noticePath))
# InstallRequiredSystemLibraries が配布する MSVC の Release 用ランタイム。
$runtimes = @(
    'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll',
    'msvcp140_atomic_wait.dll', 'msvcp140_codecvt_ids.dll',
    'vcruntime140.dll', 'vcruntime140_1.dll', 'vcruntime140_threads.dll', 'concrt140.dll'
)

function Read-DistributionList {
    try {
        $path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ListPath)
        $list = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($path, $utf8))
        if (-not $list.PSObject.Properties['test_only']) { throw '配布一覧に test_only がありません。' }
        if ($list.test_only -isnot [array]) { throw '配布一覧の test_only には配列が必要です。' }
        foreach ($pattern in $list.test_only) {
            if ($pattern -isnot [string] -or [string]::IsNullOrWhiteSpace($pattern)) {
                throw 'test_only には空でない文字列を指定してください。'
            }
        }
        return $list
    }
    catch {
        throw "配布一覧を読み取れません（$ListPath）。$($_.Exception.Message)"
    }
}

function Add-TestOnlyProblem([string]$Path, [string]$Field) {
    $relative = $Path.Replace('\', '/')
    foreach ($pattern in $list.test_only) {
        if ($relative -like $pattern) {
            $problems.Add("試験用の資産は配布できません。$Field（$relative）は test_only の $pattern に一致します。")
            break
        }
    }
}

function Test-Link([IO.FileSystemInfo]$Item) {
    if ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        $problems.Add("シンボリックリンクやジャンクションは使えません（$($Item.FullName)）。")
        return $true
    }
    return $false
}

function Get-DistributionRoot {
    $dir = [IO.DirectoryInfo]::new($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DistDir))
    if (-not $dir.Exists) { throw "配布フォルダが見つかりません（$DistDir）。" }
    if (Test-Link $dir) { return }
    if ($dir.GetFiles('Game.exe').Length -gt 0) { return $dir }

    $candidates = @(
        foreach ($child in $dir.GetFileSystemInfos()) {
            if (Test-Link $child) { continue }
            if ($child -is [IO.DirectoryInfo] -and $child.GetFiles('Game.exe').Length -gt 0) { $child }
        }
    )
    if ($candidates.Count -ne 1) {
        $names = @($candidates | ForEach-Object { $_.FullName }) -join '、'
        if (-not $names) { $names = 'なし' }
        throw "$DistDir の直下で Game.exe を含むフォルダを1つに絞れません（候補 $($candidates.Count) 件、$names）。"
    }
    return $candidates[0]
}

# リンク先の列挙や読み込みを防ぐため、階層ごとに属性を確認してから下へ進む。
function Read-Directory([IO.DirectoryInfo]$Directory, [string]$Prefix) {
    try {
        foreach ($item in $Directory.GetFileSystemInfos()) {
            if (Test-Link $item) { continue }
            $path = $Prefix + $item.Name
            if ($item -is [IO.DirectoryInfo]) {
                [void]$directories.Add("$path/")
                Read-Directory $item "$path/"
            }
            else {
                Add-TestOnlyProblem $path '配布ファイル'
                if ($path -match '\.(pdb|vert|frag|comp|geom|tesc|tese|glsl|slang|rgen|rmiss|rchit|rahit|rint|rcall)$') {
                    $problems.Add("PDB とシェーダーのソースは配布できません（$path）。")
                }
                if ($files.ContainsKey($path)) {
                    $problems.Add("大文字と小文字だけが異なるファイルがあります（$path）。")
                }
                $files[$path] = $item
                try {
                    Find-EmbeddedPaths $path $item
                }
                catch {
                    $problems.Add("$path を読み取れません。$($_.Exception.Message)")
                }
            }
        }
    }
    catch {
        $problems.Add("フォルダを調べられません（$($Directory.FullName)）。$($_.Exception.Message)")
    }
}

function Get-ManifestProperty($Object, [string]$Name) {
    if ($null -eq $Object) { return }
    $property = $Object.PSObject.Properties[$Name]
    if ($null -ne $property -and $property.Name -ceq $Name) { return $property }
}

function Read-Packages {
    if (-not $files.ContainsKey($manifestPath)) { return }
    try {
        $json = [IO.File]::ReadAllText($files[$manifestPath].FullName, $utf8)
        $manifest = ConvertFrom-Json -InputObject $json
        # ConvertFrom-Json は要素が 1 つの配列をその要素だけに展開することがある。
        if ($json -notmatch '^\s*\{') {
            $problems.Add("$manifestPath のルートには version と assets を含むオブジェクトが必要です。")
            return
        }
        if ($null -eq (Get-ManifestProperty $manifest 'version')) {
            $problems.Add("$manifestPath の version がありません。")
        }
        $assets = Get-ManifestProperty $manifest 'assets'
        if ($null -eq $assets) {
            $problems.Add("$manifestPath の assets がありません。")
            return
        }
        if ($assets.Value -isnot [array]) { throw 'assets が配列ではありません。' }

        $requiredNames = @('kind', 'source_hash', 'variant', 'format', 'entry_name', 'entry_type', 'cooked_hash', 'cooked_version')
        $index = 0
        foreach ($asset in $assets.Value) {
            foreach ($name in $requiredNames) {
                if ($null -eq (Get-ManifestProperty $asset $name)) {
                    $problems.Add("$manifestPath の assets[$index].$name がありません。")
                }
            }
            $field = "$manifestPath の assets[$index].logical_path"
            $property = Get-ManifestProperty $asset 'logical_path'
            if ($null -eq $property) {
                $problems.Add("$field がありません。")
            }
            else {
                $logical = $property.Value
                # AssetCook は Assets/ を省き、区切りに / を使って論理パスを書き出す。
                if ($logical -isnot [string] -or [string]::IsNullOrWhiteSpace($logical) -or
                    $logical -cmatch '[^\x20-\x7E]' -or
                    $logical.Contains('\') -or $logical -match '^Assets(/|\z)|^[a-z]:' -or
                    $logical -match '(^|/)\.{0,2}(/|\z)') {
                    $value = if ($null -eq $logical) { 'null' }
                             elseif ($logical -is [string]) { "「$logical」" }
                             else { ConvertTo-Json -InputObject $logical -Compress -Depth 64 }
                    $problems.Add("$field の値 $value は論理パスの形式に合いません。")
                }
                else {
                    Add-TestOnlyProblem "Assets/$logical" $field
                }
            }
            $field = "assets[$index].cooked_package"
            $index++
            $property = Get-ManifestProperty $asset 'cooked_package'
            if ($null -eq $property -or $property.Value -isnot [string]) {
                $problems.Add("$manifestPath の $field にパックのパスがありません。")
                continue
            }
            # マニフェストの親は Assets。外に出るパスやパック以外のファイルを許可しない。
            $package = $property.Value.Replace('\', '/')
            if ($package -notmatch '\ACooked/(?:[^/:]+/)*[^/:]+\.nvpkg\z' -or $package -match '/\.{1,2} */') {
                $problems.Add("$manifestPath の $field は Cooked/ 以下のパックを指定してください（$package）。")
                continue
            }
            [void]$required.Add("Assets/$package")
        }
    }
    catch {
        $problems.Add("$manifestPath を読み取れません。$($_.Exception.Message)")
    }
}

function Read-Licenses {
    $ledgerPath = Join-Path $repoRoot 'Docs/ThirdParty/licenses.json'
    $names = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    if ($files.ContainsKey($noticePath)) {
        try {
            # 短い名前が別の製品名や説明文の一部に現れる場合があるため、名前の行全体で照合する。
            $names.UnionWith([IO.File]::ReadLines($files[$noticePath].FullName, $utf8))
        }
        catch {
            $problems.Add("$noticePath を読み取れません。$($_.Exception.Message)")
        }
    }
    try {
        $ledger = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($ledgerPath, $utf8))
        foreach ($entry in $ledger.components) {
            if ($entry.role -notin @('runtime-linked', 'asset')) { continue }
            foreach ($source in $entry.license_files) {
                [void]$required.Add("Licenses/$($entry.id)/$([IO.Path]::GetFileName($source))")
            }
            if ($files.ContainsKey($noticePath) -and -not $names.Contains($entry.name)) {
                $problems.Add("$noticePath に「$($entry.name)」の名前がありません。")
            }
        }
    }
    catch {
        $problems.Add("ライセンス台帳を読み取れません（$ledgerPath）。$($_.Exception.Message)")
    }
}

function Read-RawFiles {
    try {
        if ($list.raw -isnot [array]) { throw 'raw が配列ではありません。' }
        foreach ($rule in $list.raw) {
            $prefix = $rule.path.Replace('\', '/').TrimEnd('/') + '/'
            if (-not $rule.PSObject.Properties['include'] -or $rule.include -isnot [array]) {
                throw "$prefix の include にはファイル名の配列が必要です。"
            }
            if ($rule.include.Count -eq 0) {
                if (-not $directories.Contains($prefix)) {
                    $problems.Add("必要なフォルダがありません（$prefix）。")
                }
                continue
            }
            $recursive = $rule.PSObject.Properties['recurse'] -and $rule.recurse
            $foundNames = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            foreach ($relative in $files.Keys) {
                if (-not $relative.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
                if ($relative.StartsWith('Assets/Cooked/', [StringComparison]::OrdinalIgnoreCase)) { continue }
                $suffix = $relative.Substring($prefix.Length)
                if (-not $recursive -and $suffix.Contains('/')) { continue }
                $name = [IO.Path]::GetFileName($suffix)
                foreach ($pattern in $rule.include) {
                    if ($name -like $pattern) {
                        [void]$foundNames.Add($name)
                        [void]$allowed.Add($relative)
                        break
                    }
                }
            }
            if ($rule.PSObject.Properties['optional'] -and $rule.optional) { continue }
            if ($foundNames.Count -eq 0) {
                $problems.Add("$prefix に配布一覧の条件に合うファイルがありません（$($rule.include -join '、')）。")
                continue
            }
            # ワイルドカードにも一致するファイルを含め、名前で指定されたものは個別に確かめる。
            foreach ($pattern in $rule.include) {
                if ($pattern.IndexOfAny([char[]]'*?[') -lt 0 -and -not $foundNames.Contains($pattern)) {
                    $problems.Add("必要なファイルがありません（$prefix$pattern）。")
                }
            }
        }
    }
    catch {
        $problems.Add("配布一覧を読み取れません（$ListPath）。$($_.Exception.Message)")
    }
}

# バイナリの1バイトを1文字に対応させ、文字列検索の位置をそのままバイト位置として使う。
$byteView = [Text.Encoding]::GetEncoding(28591)
function ConvertTo-BytePattern([string]$Path, [Text.Encoding]$Encoding) {
    # 符号化してから大小を変えると、日本語などのマルチバイト文字まで変わってしまう。
    $letters = [Globalization.StringInfo]::GetTextElementEnumerator($Path)
    $parts = while ($letters.MoveNext()) {
        $text = $letters.GetTextElement()
        $lower = [regex]::Escape($byteView.GetString($Encoding.GetBytes($text.ToLowerInvariant())))
        $upper = [regex]::Escape($byteView.GetString($Encoding.GetBytes($text.ToUpperInvariant())))
        if ($lower.Equals($upper)) { $lower }
        else { "(?:$lower|$upper)" }
    }
    return $parts -join ''
}

function Find-EmbeddedPaths([string]$Relative, [IO.FileInfo]$File) {
    $block = 1MB
    $context = 32
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($File.FullName))
    try {
        $length = $reader.BaseStream.Length
        for ($offset = 0L; $offset -lt $length; $offset += $block) {
            # 前後の抜粋と最長のパスを余分に読み、開始位置が今回の範囲にあるものだけを報告する。
            $start = [Math]::Max(0L, $offset - $context)
            $reader.BaseStream.Position = $start
            $bytes = $reader.ReadBytes([int][Math]::Min($length - $start, [long]($block + $overlap + 2 * $context)))
            $view = $byteView.GetString($bytes)
            foreach ($search in $searches) {
                $hit = $search.Pattern.Match($view, [int]($offset - $start))
                while ($hit.Success -and $start + $hit.Index -lt $offset + $block) {
                    $before = [Math]::Min($context, $hit.Index)
                    $before -= $before % $search.Width
                    $from = $hit.Index - $before
                    $count = [Math]::Min($bytes.Length - $from, $before + $hit.Length + $context)
                    $sample = $search.Encoding.GetString($bytes, $from, $count) -replace '\p{Cc}', '·'
                    $problems.Add("$Relative の先頭から $($start + $hit.Index) バイトの位置に開発機の絶対パスがあります（$sample）。")
                    $hit = $hit.NextMatch()
                }
            }
            if ($Relative -eq 'Game.exe') {
                foreach ($dll in $runtimes) {
                    $wide = $byteView.GetString([Text.Encoding]::Unicode.GetBytes($dll))
                    if ($view.IndexOf($dll, [StringComparison]::OrdinalIgnoreCase) -ge 0 -or
                        $view.IndexOf($wide, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
                        [void]$required.Add($dll)
                    }
                }
            }
        }
    }
    finally {
        $reader.Dispose()
    }
}

try {
    $root = Get-DistributionRoot
    if ($root) {
        $list = Read-DistributionList
        # Vulkan SDK のライブラリには提供元のビルド機のパスもあるため、このリポジトリの根だけを探す。
        $slash = $repoRoot.Replace('\', '/')
        $paths = @($slash, $slash.Replace('/', '\'), $slash.Replace('/', '\\'))
        $searches = foreach ($encoding in @($utf8, [Text.Encoding]::Unicode)) {
            $patterns = foreach ($path in $paths) { ConvertTo-BytePattern $path $encoding }
            [pscustomobject]@{
                Pattern = [regex]::new(($patterns -join '|'), [Text.RegularExpressions.RegexOptions]::Compiled)
                Encoding = $encoding
                Width = $encoding.GetByteCount('A')
            }
        }
        # UTF-16LE の DLL 名も区切りをまたいで探せるよう、最低でも64バイトは重ねる。
        $overlap = [Math]::Max(64, $utf8.GetMaxByteCount($paths[2].Length))
        Read-Directory $root ''
        Read-Packages
        Read-Licenses
        $allowed = [System.Collections.Generic.HashSet[string]]::new($required, [StringComparer]::OrdinalIgnoreCase)
        $allowed.UnionWith([string[]]$runtimes)
        Read-RawFiles
        $total = 0L
        foreach ($relative in $files.Keys) {
            $total += $files[$relative].Length
            if (-not $allowed.Contains($relative)) {
                $problems.Add("配布が許可されていないファイルです（$relative）。")
            }
        }
        foreach ($relative in $required) {
            if (-not $files.ContainsKey($relative)) {
                $problems.Add("必要なファイルがありません（$relative）。")
            }
        }
    }
}
catch {
    $problems.Add("配布フォルダを検査できませんでした。$($_.Exception.Message)")
}

if ($problems.Count -gt 0) {
    foreach ($problem in $problems) { [Console]::Error.WriteLine("エラー: $problem") }
    exit 1
}
Write-Output "$($files.Count) ファイル、合計 $total バイトを確認しました。"
exit 0
