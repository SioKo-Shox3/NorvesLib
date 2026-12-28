<#
配布用に Game と AssetCook をビルドし、資産を変換して配布フォルダを組み立てる。
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/BuildDistribution.ps1 -OutDir build/Distribution/dist-release -Zip
#>
param(
    [string]$Configuration = 'Release',
    [switch]$Zip,
    [Parameter(Mandatory = $true)]
    [string]$OutDir,
    [string]$ListPath = '',
    [string]$AssetCook = '',
    [switch]$SkipAiDisclosure,
    [string]$Python = 'python'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding($false)
if ([Console]::IsOutputRedirected -or [Console]::IsErrorRedirected) {
    [Console]::OutputEncoding = $utf8
}

$repo = Split-Path -Parent $PSScriptRoot
$root = Join-Path $repo 'build/Distribution'
$cmake = Join-Path $root 'cmake'
$cooked = Join-Path $root 'cooked'
$work = Join-Path $root 'work'
$stage = Join-Path $cmake 'stage'
$package = Join-Path $root 'package'

function Read-Json([string]$Path) {
    try {
        $text = [IO.File]::ReadAllText($Path, $utf8)
        if ($text.TrimStart() -notmatch '^\{') { throw '先頭にオブジェクトが必要です。' }
        return ConvertFrom-Json -InputObject $text
    }
    catch {
        throw "JSON を読み取れません。$Path　$($_.Exception.Message)"
    }
}

function Write-Json([string]$Path, $Data) {
    [IO.File]::WriteAllText($Path, (ConvertTo-Json -InputObject $Data -Depth 64), $utf8)
}

function Assert-Text($Value, [string]$Field) {
    if ($Value -isnot [string] -or [string]::IsNullOrWhiteSpace($Value)) {
        throw "$Field には空でない文字列を指定してください。"
    }
}

function Assert-FileName($Name) {
    Assert-Text $Name 'name'
    # Windows の予約名と、CMake の変数展開やリストの区切りになる文字も除く。
    if ($Name -match '[<>:"/\\|?*\x00-\x1f;$]' -or $Name -match '[. ]$' -or
        $Name -match '^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])(\.|$)') {
        throw "ファイル名に使えない名前です。$Name"
    }
}

function Get-RelativePath($Path) {
    Assert-Text $Path 'パス'
    if ($Path.Length -ne $Path.Trim().Length) {
        throw "パスの先頭または末尾に空白文字があります。「$Path」"
    }
    $relative = $Path.Replace('\', '/')
    foreach ($part in $relative.Split('/')) {
        if ([string]::IsNullOrWhiteSpace($part) -or $part -match '[. ]$|[<>:"|?*\x00-\x1f]') {
            throw "空の区切りや . や .. を含まない相対パスを指定してください。$Path"
        }
    }
    return $relative
}

function Get-AssetPath($Path, [switch]$Directory) {
    $relative = Get-RelativePath $Path
    if (-not $relative.StartsWith('Assets/', [StringComparison]::Ordinal)) {
        throw "Assets/ の下のパスを指定してください。$Path"
    }
    $full = $repo
    foreach ($part in $relative.Split('/')) {
        $full = Join-Path $full $part
        Assert-NoLink $full
    }
    if (-not $Directory -and -not [IO.File]::Exists($full)) {
        throw "一覧にあるファイルが見つかりません。$relative"
    }
    return $full
}

function Get-Flag($Object, [string]$Field) {
    if (-not $Object.PSObject.Properties[$Field]) { return $false }
    if ($Object.$Field -isnot [bool]) { throw "$Field は true か false で指定してください。" }
    return $Object.$Field
}

function Assert-NoLink([string]$Path) {
    if ((Test-Path -LiteralPath $Path) -and
        ([IO.File]::GetAttributes($Path) -band [IO.FileAttributes]::ReparsePoint)) {
        throw "リンク先への書き込みや削除はできません。$Path"
    }
}

# Windows PowerShell でジャンクションの先を再帰的に削除しないよう、先に中身を調べる。
function Assert-SafeTree([string]$Path) {
    Assert-NoLink $Path
    if ([IO.Directory]::Exists($Path)) {
        foreach ($item in (Get-ChildItem -LiteralPath $Path -Force)) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "リンクが含まれています。$($item.FullName)"
            }
            if ($item.PSIsContainer) { Assert-SafeTree $item.FullName }
        }
    }
}

function Reset-WorkDirectory([string]$Path) {
    if ($Path -notin @($work, $stage)) { throw "作り直せない場所です。$Path" }
    if (Test-Path -LiteralPath $Path) {
        Assert-SafeTree $Path
        [IO.Directory]::Delete($Path, $true)
    }
    [void][IO.Directory]::CreateDirectory($Path)
}

function Add-TestOnlyProblem([string]$Path, [string]$Field, [switch]$Logical) {
    $relative = $Path.Replace('\', '/')
    if ($Logical) { $relative = 'Assets/' + ($relative -replace '^(Assets/)+', '') }
    foreach ($pattern in $list.test_only) {
        if ($relative -like $pattern) {
            $inputProblems.Add("試験用の資産は配布できません。$Field（$relative）は test_only の $pattern に一致します。")
            break
        }
    }
}

function Get-RawFiles($Rule) {
    $dir = Get-AssetPath $Rule.path -Directory
    $optional = Get-Flag $Rule 'optional'
    $recurse = Get-Flag $Rule 'recurse'
    if (-not $Rule.PSObject.Properties['include'] -or $Rule.include -isnot [array]) {
        throw "$dir の include にはファイル名の配列が必要です。"
    }
    if ($Rule.include.Count -eq 0) { return }
    $required = [ordered]@{}
    foreach ($pattern in $Rule.include) {
        Assert-Text $pattern 'include'
        if ($pattern -match '[/\\:]|^\.\.?$') { throw "include にパスは使えません。$pattern" }
        if (-not $optional -and $pattern.IndexOfAny([char[]]'*?[') -lt 0) {
            $required[$pattern] = $true
        }
    }
    $found = $false
    if ([IO.Directory]::Exists($dir)) {
        if ($recurse) { Assert-SafeTree $dir }
        foreach ($file in (Get-ChildItem -LiteralPath $dir -File -Recurse:$recurse)) {
            foreach ($pattern in $Rule.include) {
                if ($file.Name -like $pattern) {
                    Assert-NoLink $file.FullName
                    $relative = $file.FullName.Substring($repo.Length + 1).Replace('\', '/')
                    Add-TestOnlyProblem $relative 'raw'
                    if ($relative -match '^Assets/(Cooked/|Shaders/|manifest\.json$)|\.nvpkg$' -or
                        $relative -match '\.(pdb|vert|frag|comp|geom|tesc|tese|glsl|slang|rgen|rmiss|rchit|rahit|rint|rcall)$') {
                        $inputProblems.Add("raw に指定できないファイルです。$relative")
                    }
                    $relative
                    # ワイルドカードに先に一致した場合も、同じファイル名の指定を満たす。
                    $required.Remove($file.Name)
                    $found = $true
                    break
                }
            }
        }
    }
    if (-not $found -and -not $optional) {
        $inputProblems.Add("raw に一致するファイルがありません。$dir（$($Rule.include -join '、')）")
    }
    elseif ($required.psbase.Count -gt 0) {
        $inputProblems.Add("raw に一致するファイルがありません。$dir（$($required.psbase.Keys -join '、')）")
    }
}

function Get-AssetKey($Logical, $Kind, $Variant) {
    Assert-Text $Logical 'logical_path'
    Assert-Text $Kind 'kind'
    Assert-Text $Variant 'variant'
    return "$Logical|$Kind|$Variant"
}

function Get-SetKeys($Spec) {
    Assert-FileName $Spec.name
    $null = Get-RelativePath $Spec.package_root
    $kinds = [ordered]@{ textures = 'texture'; models = 'model'; worlds = 'world'; raws = 'raw'; assets = '' }
    foreach ($field in $kinds.Keys) {
        if (-not $Spec.PSObject.Properties[$field]) { continue }
        if ($Spec.$field -isnot [array]) { throw "$($Spec.name) の $field には配列が必要です。" }
        foreach ($item in $Spec.$field) {
            $kind = $kinds[$field]
            if ($field -eq 'assets') { $kind = $item.kind }
            # AssetCook は骨格付きモデルも model としてマニフェストに登録する。
            if ($kind -eq 'skeletal') { $kind = 'model' }
            $variant = $Spec.default_variant
            if ($item.PSObject.Properties['variant']) { $variant = $item.variant }
            $null = Get-RelativePath $item.package_name
            $logical = Get-RelativePath $item.logical_path
            Add-TestOnlyProblem $logical "$($Spec.name) の logical_path" -Logical
            if ($item.PSObject.Properties['audio_path']) {
                Add-TestOnlyProblem (Get-RelativePath $item.audio_path) "$($Spec.name) の audio_path" -Logical
            }
            foreach ($source in @('source_path', 'orm_ao', 'orm_roughness', 'orm_metallic', 'orm_occlusion',
                                  'extra_sources', 'skeleton_path', 'role_profile')) {
                if (-not $item.PSObject.Properties[$source]) { continue }
                foreach ($value in @($item.$source)) {
                    # 元ファイルは絶対パスや . を含む指定でもリポジトリからの相対パスで比べる。
                    $path = $value.Replace('\', '/')
                    $full = [IO.Path]::GetFullPath([IO.Path]::Combine($repo, $path))
                    if ($full.StartsWith($repo + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
                        $path = $full.Substring($repo.Length + 1)
                    }
                    Add-TestOnlyProblem $path "$($Spec.name) の $source"
                }
            }
            Get-AssetKey ($logical -creplace '^(Assets/)+', '') $kind $variant
        }
    }
}

function Get-AudioEntries($Banks) {
    $clips = @{}
    foreach ($path in $Banks) {
        Add-TestOnlyProblem $path 'sound_banks'
        try { $bank = Read-Json (Get-AssetPath $path) }
        catch { $inputProblems.Add($_.Exception.Message); continue }
        if ($bank.sounds -isnot [array] -or $bank.sounds.Count -eq 0) {
            throw "音声の一覧がありません。$path"
        }
        foreach ($sound in $bank.sounds) {
            if ($sound.clips -isnot [array] -or $sound.clips.Count -eq 0) {
                throw "音声ファイルの指定がありません。$path"
            }
            foreach ($clip in $sound.clips) {
                $logical = (Get-RelativePath $clip) -creplace '^(Assets/)+', ''
                Add-TestOnlyProblem $clip "$path の clips" -Logical
                try { $null = Get-AssetPath "Assets/$logical" }
                catch { $inputProblems.Add($_.Exception.Message); continue }
                # 同じ音声を複数の音やバンクから参照できる。
                if ($clips.ContainsKey($logical)) { continue }
                $clips[$logical] = $true
                [ordered]@{
                    pack = 'audio'
                    kind = 'audio'
                    logical_path = $logical
                    source_path = "Assets/$logical"
                    entry_name = "$logical.nvaud"
                    variant = 'default'
                    entry_type = 'Aud1'
                    format = 'nvaud.v1.pcm16'
                }
            }
        }
    }
}

function Invoke-Cooks($Sets, $Audio) {
    Reset-WorkDirectory $work
    $specDir = Join-Path $work 'specs'
    [void][IO.Directory]::CreateDirectory($specDir)
    $groups = @()
    $batch = @($Sets | Where-Object { $_.Batch })
    if ($batch.Count -gt 0) {
        $expected = @()
        foreach ($set in $batch) {
            # CookAssets はファイル名順で処理する。別の場所に同名の一覧があっても上書きしない。
            $copy = '{0}-{1:D6}.json' -f [IO.Path]::GetFileName($set.Path), $set.Index
            [IO.File]::Copy($set.Path, (Join-Path $specDir $copy))
            $expected += $set.Keys
        }
        $runtime = Join-Path $cooked 'assets'
        & (Join-Path $PSScriptRoot 'CookAssets.ps1') -AssetCookExe $AssetCook -SpecDir $specDir -RuntimeRoot $runtime | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "資産の変換に失敗しました。終了コード $LASTEXITCODE" }
        $groups += @{ Root = $runtime; Keys = $expected }
    }
    foreach ($set in $Sets) {
        if ($set.Batch) { continue }
        $runtime = Join-Path $cooked "sets/$($set.Relative)"
        & (Join-Path $PSScriptRoot 'CookTextureAssetSet.ps1') -AssetCookExe $AssetCook -SpecPath $set.Path -RuntimeRoot $runtime | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "画像セットの変換に失敗しました。$($set.Path)" }
        $groups += @{ Root = $runtime; Keys = $set.Keys }
    }
    if ($Audio.Count -gt 0) {
        $spec = Join-Path $work 'audio.json'
        Write-Json $spec ([ordered]@{
            version = 1
            packs = @(@{ unit = 'shared'; name = 'audio' })
            assets = $Audio
        })
        $output = 'build/Distribution/cooked/audio'
        $runtime = Join-Path $repo $output
        Push-Location -LiteralPath $repo
        try {
            & $AssetCook --pack-spec (Resolve-Path -LiteralPath $spec -Relative) --source-root . --runtime-root $output --manifest "$output/manifest.json" | Out-Host
            if ($LASTEXITCODE -ne 0) { throw "音声パックを作れませんでした。終了コード $LASTEXITCODE" }
        }
        finally { Pop-Location }
        $expected = @(foreach ($entry in $Audio) { Get-AssetKey $entry.logical_path $entry.kind $entry.variant })
        $groups += @{ Root = $runtime; Keys = $expected }
    }
    return $groups
}

function Merge-Manifests($Groups) {
    $rows = New-Object 'System.Collections.Generic.List[object]'
    $packages = @{}
    $seen = @{}
    $missing = @()
    foreach ($group in $Groups) {
        $path = Join-Path $group.Root 'manifest.json'
        $manifest = Read-Json $path
        if ($manifest.version -ne 1 -or $manifest.assets -isnot [array]) {
            throw "マニフェストの形式が正しくありません。$path"
        }
        # セット内の並びと、モデルに続く埋め込み画像や衝突形状の行もそのまま残す。
        $present = @{}
        foreach ($row in $manifest.assets) {
            $key = Get-AssetKey $row.logical_path $row.kind $row.variant
            if ($seen.ContainsKey($key)) { throw "マニフェストのキーが重複しています。$key" }
            $seen[$key] = $true
            $present[$key] = $true

            $relative = Get-RelativePath $row.cooked_package
            $source = Join-Path $group.Root $relative
            if ($relative -notmatch '\.nvpkg$' -or -not [IO.File]::Exists($source)) {
                throw "参照先のパックが見つかりません。$source"
            }
            $target = 'Cooked/' + ($relative -replace '^Cooked/', '')
            if ($packages.ContainsKey($target) -and $packages[$target] -cne $source) {
                throw "別々のパックの配布先が重なります。$target"
            }
            $packages[$target] = $source
            $row.cooked_package = $target
            $rows.Add($row)
        }
        # 入力がない項目を飛ばして正常終了する場合がある。
        foreach ($key in $group.Keys) {
            if (-not $present.ContainsKey($key)) { $missing += $key }
        }
    }
    if ($missing.Count -gt 0) {
        throw ("変換後のマニフェストに次の項目がありません。" + [Environment]::NewLine + ($missing -join [Environment]::NewLine))
    }
    if ($rows.Count -eq 0) { throw '配布する資産がありません。' }
    return @{ Manifest = [ordered]@{ version = 1; assets = $rows.ToArray() }; Packages = $packages }
}

function Copy-ToStage([string]$Source, [string]$Relative) {
    $target = Join-Path $stage $Relative
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    [IO.File]::Copy($Source, $target)
}

function Write-BuildInfo($List, [string]$ShaderMetadata) {
    $build = Read-Json (Join-Path $cmake "generated/Diagnostics/BuildInfo.$Configuration.json")
    $shader = Read-Json $ShaderMetadata
    $info = [ordered]@{ name = $List.name }
    foreach ($key in @('version', 'buildId', 'gitHash', 'gitTime', 'config')) {
        if (-not $build.PSObject.Properties[$key]) { throw "ビルド情報に $key がありません。" }
        $value = $build.$key
        # PowerShell の版によっては JSON の日時が DateTime に変換される。
        if ($key -eq 'gitTime' -and $value -is [datetime]) { $value = $value.ToString('yyyy-MM-ddTHH:mm:ssK') }
        Assert-Text $value $key
        if ($value -match '[/\\]') { throw "ビルド情報の $key にパスが含まれています。" }
        $info[$key] = $value
    }
    if ($build.version -notmatch '^\d+(\.\d+){1,3}$' -or $build.gitHash -notmatch '^[0-9a-f]+$' -or
        -not $build.PSObject.Properties['dirty'] -or $build.dirty -isnot [bool] -or $build.config -cne $Configuration) {
        throw '版、Git のハッシュ、変更の有無、構成のいずれかが正しくありません。'
    }
    $info.dirty = $build.dirty
    if ($build.dirty) { Write-Warning '未コミットの変更を含むビルドです。' }
    $info.scenes = $List.scenes
    foreach ($key in @('toolchain', 'toolchain_fnv', 'depth_convention')) {
        if (-not $shader.PSObject.Properties[$key]) { throw "シェーダーの変換情報に $key がありません。" }
        Assert-Text $shader.$key $key
        if ($shader.$key -match '[/\\]') { throw "シェーダーの $key にパスが含まれています。" }
        $info[$key] = $shader.$key
    }
    Write-Json (Join-Path $stage 'build_info.json') $info
    return "$($List.name)-$($build.version)"
}

function Assert-RuntimeLibraries([string]$Directory) {
    # インポートする DLL の名前は実行ファイル内に終端が 0 の ASCII 文字列で入っている。
    $exe = [IO.File]::ReadAllBytes((Join-Path $Directory 'Game.exe'))
    $pattern = '(?i)\b(?:msvcp|vcruntime|concrt|vcomp|vcamp|vccorlib)14\d[\w]*\.dll(?=\x00)'
    $names = @([regex]::Matches([Text.Encoding]::ASCII.GetString($exe), $pattern) |
        ForEach-Object { $_.Value } | Sort-Object -Unique)
    $missing = @($names | Where-Object { -not [IO.File]::Exists((Join-Path $Directory $_)) })
    if ($missing.Count -gt 0) {
        throw ("Game.exe に必要な MSVC の再頒布用 DLL が見つかりません。$($missing -join '、')。" +
            'Visual Studio Installer で「C++ によるデスクトップ開発」と対象の MSVC x64/x86 ビルドツールを追加し、もう一度実行してください。')
    }
}

function Assert-ArchiveTarget([string]$Target, [string]$FolderName, [string]$Product) {
    if (-not (Test-Path -LiteralPath $Target)) { return }
    Assert-NoLink $Target
    # 同名のファイルを上書きする前に、ZIP 内の製品名も確かめる。
    try {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [IO.Compression.ZipFile]::OpenRead($Target)
        try {
            $entry = $archive.GetEntry("$FolderName/build_info.json")
            $reader = [IO.StreamReader]::new($entry.Open(), $utf8)
            try { $info = ConvertFrom-Json -InputObject $reader.ReadToEnd() }
            finally { $reader.Dispose() }
            if ($info.name -is [string] -and $info.name -ceq $Product) { return }
        }
        finally { $archive.Dispose() }
    }
    catch {
        throw "既存の ZIP の製品名を確認できません。$Target　$($_.Exception.Message)"
    }
    throw "別の製品の ZIP は上書きできません。$Target"
}

function Publish-Zip([string]$FolderName, [string]$Product) {
    $cache = [IO.File]::ReadAllText((Join-Path $cmake 'CMakeCache.txt'), $utf8)
    if ($cache -notmatch '(?m)^CMAKE_CPACK_COMMAND:[^=]+=(.+)$') { throw 'CMakeCache.txt に cpack の場所がありません。' }
    $cpack = $Matches[1].Trim()
    $archive = Join-Path $package "$FolderName.zip"
    $target = Join-Path $OutDir "$FolderName.zip"
    Assert-ArchiveTarget $target $FolderName $Product
    Assert-SafeTree $package
    & $cpack -G ZIP -C $Configuration -B $package --config (Join-Path $cmake 'CPackConfig.cmake')
    if ($LASTEXITCODE -ne 0) { throw "ZIP を作れませんでした。終了コード $LASTEXITCODE" }
    Move-Item -LiteralPath $archive -Destination $target -Force
}

try {
    Write-Host '[1/10] 配布一覧と入力ファイルを確認します。'
    if ($Configuration -cnotin @('Release', 'RelWithDebInfo')) {
        throw '構成には Release か RelWithDebInfo を指定してください。'
    }
    Assert-Text $OutDir 'OutDir'
    $OutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
    if ($ListPath -eq '') { $ListPath = Join-Path $repo 'Assets/Config/distribution.json' }
    $list = Read-Json (Get-Item -LiteralPath $ListPath).FullName
    foreach ($field in @('version', 'name', 'scenes', 'asset_sets', 'sound_banks', 'raw', 'test_only')) {
        if (-not $list.PSObject.Properties[$field]) { throw "配布一覧に $field がありません。" }
    }
    if (($list.version -isnot [int] -and $list.version -isnot [long]) -or $list.version -ne 1) {
        throw '配布一覧の version には数値の 1 を指定してください。'
    }
    Assert-FileName $list.name
    foreach ($field in @('scenes', 'asset_sets', 'sound_banks', 'raw', 'test_only')) {
        if ($list.$field -isnot [array]) { throw "配布一覧の $field には配列が必要です。" }
    }
    if ($list.scenes.Count -eq 0) { throw '配布するシーンを指定してください。' }
    foreach ($scene in $list.scenes) {
        Assert-Text $scene 'scenes'
        if ($scene -match '[/\\:]') { throw "シーンにはパスを指定できません。$scene" }
    }
    foreach ($pattern in $list.test_only) { Assert-Text $pattern 'test_only' }
    $inputProblems = [System.Collections.Generic.List[string]]::new()
    $sets = @()
    $requested = @{}
    foreach ($relative in $list.asset_sets) {
        Add-TestOnlyProblem $relative 'asset_sets'
        try {
            $path = Get-AssetPath $relative
            $spec = Read-Json $path
        }
        catch { $inputProblems.Add($_.Exception.Message); continue }
        $keys = @(Get-SetKeys $spec)
        foreach ($key in $keys) {
            if ($requested.ContainsKey($key)) { $inputProblems.Add("資産のキーが重複しています。$key") }
            $requested[$key] = $true
        }
        $sets += [pscustomobject]@{
            Path = $path
            Relative = $relative
            Index = $sets.Count
            Batch = Get-Flag $spec 'cook_assets'
            Keys = $keys
        }
    }
    $audio = @(Get-AudioEntries $list.sound_banks)
    $raw = @(foreach ($rule in $list.raw) { Get-RawFiles $rule })
    if ($inputProblems.Count -gt 0) { throw ($inputProblems -join [Environment]::NewLine) }
    foreach ($dir in @((Join-Path $repo 'build'), $root, $work, $cmake, $package, $cooked)) {
        Assert-NoLink $dir
    }
    foreach ($dir in @($work, $cmake, $package, $cooked)) {
        if (($OutDir + [IO.Path]::DirectorySeparatorChar).StartsWith(
                ($dir + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
            throw "作業用フォルダの外に出力先を指定してください。$dir"
        }
    }

    Write-Host '[2/10] 配布用の Game と AssetCook をビルドします。'
    & cmake -S $repo -B $cmake -DNORVES_DISTRIBUTION_BUILD=ON "-DNORVES_DISTRIBUTION_NAME=$($list.name)"
    if ($LASTEXITCODE -ne 0) { throw "CMake の構成に失敗しました。終了コード $LASTEXITCODE" }
    & cmake --build $cmake --config $Configuration --target Game AssetCook -- /m:1
    if ($LASTEXITCODE -ne 0) { throw "ビルドに失敗しました。終了コード $LASTEXITCODE" }
    if ($AssetCook -eq '') { $AssetCook = Join-Path $cmake "Tools/AssetCook/$Configuration/AssetCook.exe" }
    if (-not (Test-Path -LiteralPath $AssetCook -PathType Leaf)) { throw "AssetCook がありません。$AssetCook" }
    $AssetCook = (Get-Item -LiteralPath $AssetCook).FullName

    Write-Host '[3/10] 資産を変換し、音声をパックにまとめます。'
    Assert-SafeTree $cooked
    $groups = @(Invoke-Cooks $sets $audio)

    Write-Host '[4/10] マニフェストを照合してまとめます。'
    $merged = Merge-Manifests $groups

    Write-Host '[5/10] パック、変換しないファイル、シェーダー、ライセンスをそろえます。'
    Reset-WorkDirectory $stage
    foreach ($target in $merged.Packages.Keys) {
        Copy-ToStage $merged.Packages[$target] "Assets/$target"
    }
    Write-Json (Join-Path $stage 'Assets/manifest.json') $merged.Manifest
    foreach ($rule in $list.raw) {
        if ($rule.include.Count -eq 0) {
            [void][IO.Directory]::CreateDirectory((Join-Path $stage $rule.path))
        }
    }
    foreach ($relative in ($raw | Sort-Object -Unique)) {
        Copy-ToStage (Join-Path $repo $relative) $relative
    }
    $shaders = Join-Path $repo 'Assets/Shaders'
    $bundle = Join-Path $work 'shaders.nvspv'
    & $AssetCook --bake-shaders --manifest (Join-Path $shaders 'shaders.manifest.json') --shader-dir $shaders --out $bundle --depth-convention reversed
    if ($LASTEXITCODE -ne 0) { throw "シェーダーの変換に失敗しました。終了コード $LASTEXITCODE" }
    Copy-ToStage $bundle 'Shaders/shaders.nvspv'
    & (Join-Path $PSScriptRoot 'CollectThirdPartyLicenses.ps1') -OutDir (Join-Path $stage 'Licenses')
    if ($LASTEXITCODE -ne 0) { throw 'ライセンスの収集に失敗しました。' }

    Write-Host '[6/10] ビルド情報を記録します。'
    $folderName = Write-BuildInfo $list "$bundle.json"
    $destination = Join-Path $OutDir $folderName

    Write-Host "[7/10] $destination に配布物を配置します。"
    if (Test-Path -LiteralPath $destination) {
        Assert-SafeTree $destination
        $marker = Join-Path $destination 'build_info.json'
        $previous = $null
        if ([IO.File]::Exists($marker)) { $previous = Read-Json $marker }
        if (-not $previous -or -not $previous.PSObject.Properties['name'] -or
            $previous.name -isnot [string] -or $previous.name -cne $list.name) {
            throw "同じ製品の配布フォルダと確認できないため削除しません。$destination"
        }
        [IO.Directory]::Delete($destination, $true)
    }
    & cmake --install $cmake --config $Configuration --prefix $destination --component NorvesDistribution
    if ($LASTEXITCODE -ne 0) { throw "配布物を配置できませんでした。終了コード $LASTEXITCODE" }

    Write-Host '[8/10] MSVC のランタイムを確認します。'
    Assert-RuntimeLibraries $destination

    $checks = 'パックと生成 AI の使用申告'
    if ($SkipAiDisclosure) { $checks = 'パック' }
    Write-Host "[9/10] 配布フォルダの${checks}を検査します。"
    & (Join-Path $PSScriptRoot 'VerifyDistribution.ps1') -DistributionRoot $destination -AssetCook $AssetCook `
        -Python $Python -SkipAiDisclosure:$SkipAiDisclosure
    if ($LASTEXITCODE -ne 0) { throw "配布フォルダの検査（$checks）に失敗しました。" }

    if ($Zip) {
        Write-Host '[10/10] 配布用の ZIP を作ります。'
        Publish-Zip $folderName $list.name
    }
    Write-Host "配布物を作成しました。$destination"
}
catch {
    [Console]::Error.WriteLine("エラー: 配布物を作成できませんでした。$($_.Exception.Message)")
    exit 1
}
exit 0
