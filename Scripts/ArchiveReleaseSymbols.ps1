<#
Release の Game.exe と Game.pdb が対であることを確かめ、ビルド ID ごとのフォルダ symbols/<ビルドID>/ へ複製して symbols.json を残す。
後でクラッシュダンプを開くとき、ビルド ID から正しい exe と PDB を引くために使う。

確かめること:
  - exe の CodeView(RSDS)の記録の PDB のパスが、ディレクトリを含まない素の Game.pdb であること(ビルド機のパスが残らない)
  - exe の GUID が PDB の情報ストリームの GUID と一致し、exe の Age が DBI ストリームの Age と一致すること
  - ビルド ID の控え(build/generated/Diagnostics/BuildInfo.<構成>.json)が dirty でないこと(-AllowDirty で許す)

-CheckOnly は確かめだけで複製しない。終了コードは合格・保管済みが 0、それ以外が 1。
powershell -NoProfile -ExecutionPolicy Bypass -File Scripts/ArchiveReleaseSymbols.ps1 -BuildDirectory build -CheckOnly
#>
param(
    [string]$BuildDirectory = 'build',
    [string]$Configuration = 'Release',
    [string]$OutputDirectory = '',
    [switch]$AllowDirty,
    [switch]$CheckOnly
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$CodeViewType = 2
$PdbFileName = 'Game.pdb'

function Stop-WithError([string]$Message) {
    [Console]::Error.WriteLine("エラー: $Message")
    exit 1
}

function Resolve-RepoPath([string]$Path) {
    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }
    return [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $Path))
}

function Read-Exact([System.IO.BinaryReader]$Reader, [long]$Offset, [int]$Count, [string]$What) {
    if ($Offset -lt 0 -or ($Offset + $Count) -gt $Reader.BaseStream.Length) {
        throw "$What の位置がファイルの外にある(位置 $Offset、$Count バイト)"
    }
    [void]$Reader.BaseStream.Seek($Offset, [System.IO.SeekOrigin]::Begin)
    $bytes = $Reader.ReadBytes($Count)
    if ($bytes.Length -ne $Count) {
        throw "$What を読み切れない(位置 $Offset、$Count バイト)"
    }
    return ,$bytes
}

function Read-UInt16At([System.IO.BinaryReader]$Reader, [long]$Offset, [string]$What) {
    $bytes = Read-Exact $Reader $Offset 2 $What
    return [BitConverter]::ToUInt16($bytes, 0)
}

function Read-UInt32At([System.IO.BinaryReader]$Reader, [long]$Offset, [string]$What) {
    $bytes = Read-Exact $Reader $Offset 4 $What
    return [BitConverter]::ToUInt32($bytes, 0)
}

# exe の CodeView(RSDS)の記録(GUID・Age・PDB のパス)を読む。ファイルは必要な所だけ読む
function Read-ExeCodeView([string]$ExePath) {
    $stream = [System.IO.File]::Open($ExePath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::Read)
    $reader = New-Object System.IO.BinaryReader($stream)
    try {
        $dosMagic = Read-UInt16At $reader 0 'DOS ヘッダ'
        if ($dosMagic -ne 0x5A4D) {
            throw 'DOS ヘッダの MZ が無い'
        }
        $peOffset = [long](Read-UInt32At $reader 0x3C 'e_lfanew')
        $peSignature = Read-UInt32At $reader $peOffset 'PE の署名'
        if ($peSignature -ne 0x00004550) {
            throw 'PE の署名(PE\0\0)が無い'
        }

        $coffOffset = $peOffset + 4
        $numberOfSections = Read-UInt16At $reader ($coffOffset + 2) 'COFF ヘッダの NumberOfSections'
        $sizeOfOptionalHeader = Read-UInt16At $reader ($coffOffset + 16) 'COFF ヘッダの SizeOfOptionalHeader'
        $optionalOffset = $coffOffset + 20

        $optionalMagic = Read-UInt16At $reader $optionalOffset 'オプションヘッダの Magic'
        if ($optionalMagic -ne 0x20B) {
            throw ('PE32+ でない(オプションヘッダの Magic 0x{0:X})' -f $optionalMagic)
        }
        $numberOfRvaAndSizes = Read-UInt32At $reader ($optionalOffset + 108) 'NumberOfRvaAndSizes'
        if ($numberOfRvaAndSizes -le 6) {
            throw 'データディレクトリにデバッグの欄が無い'
        }
        $debugDirectoryRva = Read-UInt32At $reader ($optionalOffset + 112 + 6 * 8) 'デバッグディレクトリの RVA'
        $debugDirectorySize = Read-UInt32At $reader ($optionalOffset + 112 + 6 * 8 + 4) 'デバッグディレクトリの大きさ'
        if ($debugDirectoryRva -eq 0 -or $debugDirectorySize -eq 0) {
            throw 'デバッグディレクトリが無い(PDB を出さずにリンクした exe)'
        }

        # RVA をファイルの位置へ変える
        $sectionTableOffset = $optionalOffset + $sizeOfOptionalHeader
        $debugDirectoryOffset = -1
        for ($i = 0; $i -lt $numberOfSections; $i++) {
            $sectionOffset = $sectionTableOffset + 40 * $i
            $virtualSize = Read-UInt32At $reader ($sectionOffset + 8) 'セクションの VirtualSize'
            $virtualAddress = Read-UInt32At $reader ($sectionOffset + 12) 'セクションの VirtualAddress'
            $sizeOfRawData = Read-UInt32At $reader ($sectionOffset + 16) 'セクションの SizeOfRawData'
            $pointerToRawData = Read-UInt32At $reader ($sectionOffset + 20) 'セクションの PointerToRawData'
            $extent = [Math]::Max([long]$virtualSize, [long]$sizeOfRawData)
            if ($debugDirectoryRva -ge $virtualAddress -and $debugDirectoryRva -lt ([long]$virtualAddress + $extent)) {
                $debugDirectoryOffset = [long]$debugDirectoryRva - $virtualAddress + $pointerToRawData
                break
            }
        }
        if ($debugDirectoryOffset -lt 0) {
            throw 'デバッグディレクトリの RVA を含むセクションが無い'
        }

        # IMAGE_DEBUG_DIRECTORY は 28 バイトずつ並ぶ。Type 2 が CodeView
        $entryCount = [int][Math]::Floor($debugDirectorySize / 28)
        for ($i = 0; $i -lt $entryCount; $i++) {
            $entryOffset = $debugDirectoryOffset + 28 * $i
            $type = Read-UInt32At $reader ($entryOffset + 12) 'デバッグディレクトリの Type'
            if ($type -ne $CodeViewType) {
                continue
            }
            $sizeOfData = Read-UInt32At $reader ($entryOffset + 16) 'CodeView の大きさ'
            $rawPointer = [long](Read-UInt32At $reader ($entryOffset + 24) 'CodeView の位置')
            if ($sizeOfData -lt 25) {
                throw "CodeView の記録が短すぎる($sizeOfData バイト)"
            }
            $record = Read-Exact $reader $rawPointer ([int]$sizeOfData) 'CodeView の記録'
            $signature = [System.Text.Encoding]::ASCII.GetString($record, 0, 4)
            if ($signature -ne 'RSDS') {
                throw "CodeView の形式が RSDS でない($signature)"
            }
            $guidBytes = New-Object byte[] 16
            [Array]::Copy($record, 4, $guidBytes, 0, 16)
            $age = [BitConverter]::ToUInt32($record, 20)
            $pathLength = 0
            while ((24 + $pathLength) -lt $record.Length -and $record[24 + $pathLength] -ne 0) {
                $pathLength++
            }
            $pdbPath = [System.Text.Encoding]::UTF8.GetString($record, 24, $pathLength)
            return [pscustomobject]@{
                Guid = [System.Guid]::new([byte[]]$guidBytes)
                Age = $age
                PdbPath = $pdbPath
            }
        }
        throw 'デバッグディレクトリに CodeView の記録が無い'
    }
    finally {
        $reader.Dispose()
        $stream.Dispose()
    }
}

# MSF のストリームの先頭 Count バイトを読む
function Read-MsfStreamHead([System.IO.BinaryReader]$Reader, [long]$BlockSize, [uint32[]]$Blocks, [long]$StreamSize, [int]$Count, [string]$What) {
    if ($StreamSize -lt $Count) {
        throw "$What が短すぎる($StreamSize バイト)"
    }
    $result = New-Object byte[] $Count
    $copied = 0
    $blockIndex = 0
    while ($copied -lt $Count) {
        $chunk = [int][Math]::Min([long]($Count - $copied), $BlockSize)
        $bytes = Read-Exact $Reader ([long]$Blocks[$blockIndex] * $BlockSize) $chunk $What
        [Array]::Copy($bytes, 0, $result, $copied, $chunk)
        $copied += $chunk
        $blockIndex++
    }
    return ,$result
}

# PDB(MSF 7.0)の情報ストリームの GUID・Age と DBI ストリームの Age を読む
function Read-PdbIdentity([string]$PdbPath) {
    $stream = [System.IO.File]::Open($PdbPath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::Read)
    $reader = New-Object System.IO.BinaryReader($stream)
    try {
        $expectedMagic = [System.Text.Encoding]::ASCII.GetBytes("Microsoft C/C++ MSF 7.00`r`n") + [byte[]](0x1A, 0x44, 0x53, 0, 0, 0)
        $magic = Read-Exact $reader 0 32 'MSF の先頭'
        for ($i = 0; $i -lt 32; $i++) {
            if ($magic[$i] -ne $expectedMagic[$i]) {
                throw 'MSF 7.00 の PDB でない(先頭の 32 バイトが違う)'
            }
        }
        $blockSize = [long](Read-UInt32At $reader 32 'BlockSize')
        $numDirectoryBytes = [long](Read-UInt32At $reader 44 'NumDirectoryBytes')
        $blockMapAddr = [long](Read-UInt32At $reader 52 'BlockMapAddr')
        if ($blockSize -le 0 -or $numDirectoryBytes -le 0) {
            throw "MSF のヘッダが壊れている(BlockSize $blockSize、NumDirectoryBytes $numDirectoryBytes)"
        }

        # ストリームの目次をブロックから組み立てる
        $directoryBlockCount = [int][Math]::Ceiling($numDirectoryBytes / $blockSize)
        $blockMap = Read-Exact $reader ($blockMapAddr * $blockSize) (4 * $directoryBlockCount) 'ストリームの目次のブロック番号'
        $directory = New-Object byte[] $numDirectoryBytes
        $copied = 0
        for ($i = 0; $i -lt $directoryBlockCount; $i++) {
            $block = [long][BitConverter]::ToUInt32($blockMap, 4 * $i)
            $chunk = [int][Math]::Min($numDirectoryBytes - $copied, $blockSize)
            $bytes = Read-Exact $reader ($block * $blockSize) $chunk 'ストリームの目次'
            [Array]::Copy($bytes, 0, $directory, $copied, $chunk)
            $copied += $chunk
        }

        $numStreams = [BitConverter]::ToUInt32($directory, 0)
        if ($numStreams -le 3) {
            throw "PDB のストリームが足りない($numStreams 本)"
        }
        $streamSizes = New-Object long[] 4
        $streamBlocks = @{}
        $cursor = 4 + 4 * [long]$numStreams
        for ($i = 0; $i -le 3; $i++) {
            $size = [BitConverter]::ToUInt32($directory, 4 + 4 * $i)
            if ($size -eq [uint32]::MaxValue) {
                $size = 0
            }
            $streamSizes[$i] = [long]$size
            $blockCount = [int][Math]::Ceiling($size / $blockSize)
            $blocks = New-Object uint32[] $blockCount
            for ($j = 0; $j -lt $blockCount; $j++) {
                $blocks[$j] = [BitConverter]::ToUInt32($directory, [int]($cursor + 4 * $j))
            }
            $streamBlocks[$i] = $blocks
            $cursor += 4 * [long]$blockCount
        }

        # ストリーム 1(PDB 情報): Version・Signature・Age・GUID
        $info = Read-MsfStreamHead $reader $blockSize $streamBlocks[1] $streamSizes[1] 28 'PDB の情報ストリーム'
        $infoAge = [BitConverter]::ToUInt32($info, 8)
        $guidBytes = New-Object byte[] 16
        [Array]::Copy($info, 12, $guidBytes, 0, 16)

        # ストリーム 3(DBI): VersionSignature・VersionHeader・Age
        $dbi = Read-MsfStreamHead $reader $blockSize $streamBlocks[3] $streamSizes[3] 12 'PDB の DBI ストリーム'
        $dbiAge = [BitConverter]::ToUInt32($dbi, 8)

        return [pscustomobject]@{
            Guid = [System.Guid]::new([byte[]]$guidBytes)
            InfoAge = $infoAge
            DbiAge = $dbiAge
        }
    }
    finally {
        $reader.Dispose()
        $stream.Dispose()
    }
}

function Write-Utf8NoBom([string]$Path, [string]$Content) {
    [System.IO.File]::WriteAllText($Path, $Content, (New-Object System.Text.UTF8Encoding($false)))
}

# --- 入力を集める ---
$buildPath = Resolve-RepoPath $BuildDirectory
if ($OutputDirectory -eq '') {
    $outputRoot = Join-Path $RepoRoot 'symbols'
}
else {
    $outputRoot = Resolve-RepoPath $OutputDirectory
}
$exePath = Join-Path $buildPath "Game\$Configuration\Game.exe"
$pdbPath = Join-Path $buildPath "Game\$Configuration\$PdbFileName"
$buildInfoPath = Join-Path $buildPath "generated\Diagnostics\BuildInfo.$Configuration.json"

foreach ($required in @($exePath, $pdbPath, $buildInfoPath)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        Stop-WithError "ファイルが無い: $required($Configuration の Game をビルドしてから回す)"
    }
}

try {
    $buildInfo = [System.IO.File]::ReadAllText($buildInfoPath, [System.Text.Encoding]::UTF8) | ConvertFrom-Json
}
catch {
    Stop-WithError "ビルド ID の控えを読めない: $buildInfoPath($($_.Exception.Message))"
}
$buildId = [string]$buildInfo.buildId
if ($buildId -notmatch '^[0-9A-Za-z][0-9A-Za-z.+-]*$') {
    Stop-WithError "ビルド ID がフォルダ名に使えない形: '$buildId'"
}
if ([string]$buildInfo.config -ne $Configuration) {
    Stop-WithError "ビルド ID の控えの構成($($buildInfo.config))が $Configuration と違う: $buildInfoPath"
}
$isDirty = [bool]$buildInfo.dirty
if ($isDirty) {
    Write-Warning "ビルド ID $buildId は未コミットの変更がある作業ツリーからのビルド(dirty)。同じ ID でも中身の違う exe がありうる。"
}

# --- 確かめ ---
try {
    $codeView = Read-ExeCodeView $exePath
}
catch {
    Stop-WithError "exe の CodeView の記録を読めない: $exePath($($_.Exception.Message))"
}
if ($codeView.PdbPath -match '[\\/:]' -or $codeView.PdbPath -ine $PdbFileName) {
    Stop-WithError "exe に記録された PDB のパスが素の $PdbFileName でない: '$($codeView.PdbPath)'(ビルド機のパスが残っている。リンクの /PDBALTPATH を確かめる)"
}

try {
    $pdb = Read-PdbIdentity $pdbPath
}
catch {
    Stop-WithError "PDB を読めない: $pdbPath($($_.Exception.Message))"
}
$exeGuidText = $codeView.Guid.ToString('B').ToUpperInvariant()
$pdbGuidText = $pdb.Guid.ToString('B').ToUpperInvariant()
if ($codeView.Guid -ne $pdb.Guid) {
    Stop-WithError "exe と PDB の GUID が一致しない(exe $exeGuidText、PDB $pdbGuidText)"
}
if ($codeView.Age -ne $pdb.DbiAge) {
    Stop-WithError "exe と PDB の Age が一致しない(exe $($codeView.Age)、PDB の DBI $($pdb.DbiAge))"
}

$exeSha256 = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash.ToLowerInvariant()

Write-Output "ビルド ID: $buildId(構成 $Configuration、git $($buildInfo.gitHash)、dirty $($isDirty.ToString().ToLowerInvariant())、コミットの日時 $($buildInfo.gitTime))"
Write-Output "exe: $exePath"
Write-Output "exe の SHA-256: $exeSha256"
Write-Output "PDB の GUID: $exeGuidText(exe と PDB で一致)"
Write-Output "PDB の Age: exe $($codeView.Age)、PDB の DBI $($pdb.DbiAge)、PDB の情報ストリーム $($pdb.InfoAge)"
Write-Output "exe に記録された PDB のパス: $($codeView.PdbPath)(ディレクトリを含まない)"

if ($isDirty -and -not $AllowDirty) {
    Stop-WithError "dirty のビルドは保管しない(変更をコミットしてビルドし直すか、-AllowDirty で許す)"
}

if ($CheckOnly) {
    Write-Output '確かめ: 合格(-CheckOnly のため複製はしない)'
    exit 0
}

# --- 保管 ---
$archivePath = Join-Path $outputRoot $buildId
$manifestPath = Join-Path $archivePath 'symbols.json'
if (Test-Path -LiteralPath $archivePath) {
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        Stop-WithError "保管先が既にあるが symbols.json が無い: $archivePath(途中で止まった保管の残りなら消してから回す)"
    }
    try {
        $existing = [System.IO.File]::ReadAllText($manifestPath, [System.Text.Encoding]::UTF8) | ConvertFrom-Json
    }
    catch {
        Stop-WithError "保管先の symbols.json を読めない: $manifestPath($($_.Exception.Message))"
    }
    if ([string]$existing.exeSha256 -eq $exeSha256) {
        Write-Output "保管済み: $archivePath"
        exit 0
    }
    Stop-WithError "同じビルド ID の保管先に別の exe がある(保管済み $($existing.exeSha256)、今回 $exeSha256)。上書きしない: $archivePath"
}

try {
    [void](New-Item -ItemType Directory -Path $archivePath -Force)
    Copy-Item -LiteralPath $exePath -Destination (Join-Path $archivePath 'Game.exe')
    Copy-Item -LiteralPath $pdbPath -Destination (Join-Path $archivePath $PdbFileName)

    # symbols.json は最後に書く(在れば保管が済んだ印)
    $manifest = [ordered]@{
        buildId = $buildId
        version = [string]$buildInfo.version
        gitHash = [string]$buildInfo.gitHash
        dirty = $isDirty
        gitTime = [string]$buildInfo.gitTime
        config = $Configuration
        exeSha256 = $exeSha256
        pdbGuid = $exeGuidText
        pdbAge = [int64]$codeView.Age
        pdbPath = $codeView.PdbPath
        archivedAt = (Get-Date).ToString('o')
    }
    Write-Utf8NoBom $manifestPath (($manifest | ConvertTo-Json) + "`r`n")
}
catch {
    Stop-WithError "保管に失敗した: $archivePath($($_.Exception.Message))"
}

Write-Output "保管した: $archivePath"
exit 0
