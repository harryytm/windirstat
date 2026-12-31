Add-Type -AssemblyName System.IO.Compression

$script:IT_DIRECTORY  = 0x00000004L
$script:IT_FILE       = 0x00000008L
$script:IT_UNKNOWN    = 0x00000020L
$script:ITF_ARCHIVE   = 0x00080000L
$script:ITF_SCANERROR = 0x00400000L

function Get-WdsType {
    param($Row)
    return [Convert]::ToUInt32($Row.'WinDirStat Attributes', 16)
}

function New-PaxRecordBytes {
    param([string] $Key, [byte[]] $ValueBytes)
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    $prefix = $utf8.GetBytes(" $Key=")
    $bodyLen = $prefix.Length + $ValueBytes.Length + 1 # +1 for trailing \n
    $digits = 1
    while ($true) {
        $total = $digits + $bodyLen
        $lenStr = [string] $total
        if ($lenStr.Length -eq $digits) {
            $lenBytes = $utf8.GetBytes($lenStr)
            $rec = [byte[]]::new($total)
            [Array]::Copy($lenBytes, 0, $rec, 0, $lenBytes.Length)
            [Array]::Copy($prefix, 0, $rec, $lenBytes.Length, $prefix.Length)
            [Array]::Copy($ValueBytes, 0, $rec, $lenBytes.Length + $prefix.Length, $ValueBytes.Length)
            $rec[$total - 1] = 0x0A
            return $rec
        }
        $digits = $lenStr.Length
    }
}

function New-TarBytes {
    param(
        [Parameter(Mandatory)] [hashtable[]] $Entries,
        [Nullable[long]] $GlobalPaxSize = $null
    )

    $stream = [System.IO.MemoryStream]::new()
    $utf8 = [System.Text.UTF8Encoding]::new($false)

    $writeHeader = {
        param([string] $Name, [long] $Size, [byte] $TypeFlag, [byte[]] $RawSizeField = $null)
        $hdr = [byte[]]::new(512)
        $nameBytes = $utf8.GetBytes($Name)
        [Array]::Copy($nameBytes, 0, $hdr, 0, [Math]::Min(100, $nameBytes.Length))
        $modeBytes = $utf8.GetBytes("0000644`0")
        [Array]::Copy($modeBytes, 0, $hdr, 100, $modeBytes.Length)
        $uidBytes = $utf8.GetBytes("0000000`0")
        [Array]::Copy($uidBytes, 0, $hdr, 108, $uidBytes.Length)
        [Array]::Copy($uidBytes, 0, $hdr, 116, $uidBytes.Length)
        if ($null -ne $RawSizeField) {
            [Array]::Copy($RawSizeField, 0, $hdr, 124, [Math]::Min(12, $RawSizeField.Length))
        } else {
            $sizeStr = [Convert]::ToString($Size, 8).PadLeft(11, '0') + "`0"
            $sizeBytes = $utf8.GetBytes($sizeStr)
            [Array]::Copy($sizeBytes, 0, $hdr, 124, $sizeBytes.Length)
        }
        $mtimeBytes = $utf8.GetBytes("14500000000`0")
        [Array]::Copy($mtimeBytes, 0, $hdr, 136, $mtimeBytes.Length)
        for ($i = 148; $i -lt 156; ++$i) { $hdr[$i] = 32 }
        $hdr[156] = $TypeFlag
        $magicBytes = $utf8.GetBytes("ustar`0" + "00")
        [Array]::Copy($magicBytes, 0, $hdr, 257, $magicBytes.Length)
        $sum = 0
        for ($i = 0; $i -lt 512; ++$i) { $sum += $hdr[$i] }
        $chkStr = [Convert]::ToString($sum, 8).PadLeft(6, '0') + "`0 "
        $chkBytes = $utf8.GetBytes($chkStr)
        [Array]::Copy($chkBytes, 0, $hdr, 148, $chkBytes.Length)
        $stream.Write($hdr, 0, 512)
    }

    $writeMetaBlock = {
        param([string] $MetaName, [byte] $TypeFlag, [byte[]] $Payload)
        & $writeHeader $MetaName $Payload.Length $TypeFlag
        if ($Payload.Length -gt 0) {
            $stream.Write($Payload, 0, $Payload.Length)
            $pad = (512 - ($Payload.Length % 512)) % 512
            if ($pad -gt 0) { $stream.Write([byte[]]::new($pad), 0, $pad) }
        }
    }

    if ($null -ne $GlobalPaxSize) {
        $gRec = New-PaxRecordBytes 'size' ($utf8.GetBytes([string] $GlobalPaxSize))
        & $writeMetaBlock 'pax_global_header' ([byte][char]'g') $gRec
    }

    foreach ($e in $Entries) {
        $name = [string] $e.Name
        [byte[]] $data = $null
        if ($e.ContainsKey('Data') -and $null -ne $e.Data) { $data = [byte[]] $e.Data }
        $dataLen = if ($null -eq $data) { 0L } else { [long] $data.Length }

        if ($e.ContainsKey('UsePax') -and $e.UsePax) {
            $paxStream = [System.IO.MemoryStream]::new()
            if ($e.ContainsKey('PaxPathBytes') -and $null -ne $e.PaxPathBytes) {
                $r = New-PaxRecordBytes 'path' $e.PaxPathBytes
                $paxStream.Write($r, 0, $r.Length)
            }
            if ($e.ContainsKey('PaxSize') -and $null -ne $e.PaxSize) {
                $r = New-PaxRecordBytes 'size' ($utf8.GetBytes([string] $e.PaxSize))
                $paxStream.Write($r, 0, $r.Length)
            }
            & $writeMetaBlock 'PaxHeader/entry' ([byte][char]'x') $paxStream.ToArray()
        } elseif ($e.ContainsKey('GnuLongNameBytes') -and $null -ne $e.GnuLongNameBytes) {
            [byte[]] $rawLong = $e.GnuLongNameBytes
            $longPayload = [byte[]]::new($rawLong.Length + 1)
            [Array]::Copy($rawLong, 0, $longPayload, 0, $rawLong.Length)
            & $writeMetaBlock '././@LongLink' ([byte][char]'L') $longPayload
        } else {
            $nameBytes = $utf8.GetBytes($name)
            if ($nameBytes.Length -gt 100) {
                $longPayload = [byte[]]::new($nameBytes.Length + 1)
                [Array]::Copy($nameBytes, 0, $longPayload, 0, $nameBytes.Length)
                & $writeMetaBlock '././@LongLink' ([byte][char]'L') $longPayload
            }
        }

        $headerSize = if (($e.ContainsKey('PaxSize') -and $null -ne $e.PaxSize) -or $null -ne $GlobalPaxSize) { 0L } else { $dataLen }
        $rawSize = if ($e.ContainsKey('RawSizeField')) { $e.RawSizeField } else { $null }
        & $writeHeader $name $headerSize ([byte][char]'0') $rawSize
        if ($dataLen -gt 0) {
            $stream.Write($data, 0, [int] $dataLen)
            $pad = (512 - ($dataLen % 512)) % 512
            if ($pad -gt 0) { $stream.Write([byte[]]::new($pad), 0, $pad) }
        }
    }

    $stream.Write([byte[]]::new(1024), 0, 1024)
    return $stream.ToArray()
}

function New-RawZipBytes {
    param(
        [hashtable[]] $Entries = @(),
        [byte[]] $CommentBytes = @(),
        [switch] $Zip64
    )

    $ms = [System.IO.MemoryStream]::new()
    $bw = [System.IO.BinaryWriter]::new($ms)
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    $cdRecords = [System.Collections.Generic.List[hashtable]]::new()

    foreach ($e in $Entries) {
        [byte[]] $nameBytes = if ($e.ContainsKey('NameBytes') -and $null -ne $e.NameBytes) { $e.NameBytes } else { $utf8.GetBytes([string] $e.Name) }
        [byte[]] $data = $null
        if ($e.ContainsKey('Data') -and $null -ne $e.Data) { $data = [byte[]] $e.Data }
        $dataLen = if ($null -eq $data) { 0 } else { $data.Length }
        $localOffset = [uint64] $ms.Position

        # Local File Header (30 bytes + name)
        $bw.Write([uint32] 0x04034B50)
        $bw.Write([uint16] 20)
        $bw.Write([uint16] 0x0800) # UTF-8 flag
        $bw.Write([uint16] 0)      # STORE
        $bw.Write([uint16] 0)
        $bw.Write([uint16] 0)
        $bw.Write([uint32] 0)
        $bw.Write([uint32] $dataLen)
        $bw.Write([uint32] $dataLen)
        $bw.Write([uint16] $nameBytes.Length)
        $bw.Write([uint16] 0)
        $bw.Write($nameBytes)
        if ($dataLen -gt 0) { $bw.Write($data) }

        $cdRecords.Add(@{
            NameBytes = $nameBytes
            DataLen = [uint64] $dataLen
            LocalOffset = $localOffset
        })
    }

    $cdOffset = [uint64] $ms.Position
    foreach ($rec in $cdRecords) {
        $extra = [byte[]]@()
        $cdComp = [uint32] $rec.DataLen
        $cdUncomp = [uint32] $rec.DataLen
        $cdLocal = [uint32] $rec.LocalOffset
        if ($Zip64) {
            $cdComp = [uint32]::MaxValue
            $cdUncomp = [uint32]::MaxValue
            $cdLocal = [uint32]::MaxValue
            $exMs = [System.IO.MemoryStream]::new()
            $exBw = [System.IO.BinaryWriter]::new($exMs)
            $exBw.Write([uint16] 0x0001)
            $exBw.Write([uint16] 24)
            $exBw.Write([uint64] $rec.DataLen)
            $exBw.Write([uint64] $rec.DataLen)
            $exBw.Write([uint64] $rec.LocalOffset)
            $exBw.Flush()
            $extra = $exMs.ToArray()
        }

        $bw.Write([uint32] 0x02014B50)
        $bw.Write([uint16] 45)
        $bw.Write([uint16] $(if ($Zip64) { 45 } else { 20 }))
        $bw.Write([uint16] 0x0800)
        $bw.Write([uint16] 0)
        $bw.Write([uint16] 0)
        $bw.Write([uint16] 0)
        $bw.Write([uint32] 0)
        $bw.Write($cdComp)
        $bw.Write($cdUncomp)
        $bw.Write([uint16] $rec.NameBytes.Length)
        $bw.Write([uint16] $extra.Length)
        $bw.Write([uint16] 0)
        $bw.Write([uint16] 0)
        $bw.Write([uint16] 0)
        $bw.Write([uint32] 0)
        $bw.Write($cdLocal)
        $bw.Write($rec.NameBytes)
        if ($extra.Length -gt 0) { $bw.Write($extra) }
    }
    $cdSize = [uint64] $ms.Position - $cdOffset

    if ($Zip64) {
        $z64EocdOffset = [uint64] $ms.Position
        # 56-byte ZIP64 EOCD
        $bw.Write([uint32] 0x06064B50)
        $bw.Write([uint64] 44)
        $bw.Write([uint16] 45)
        $bw.Write([uint16] 45)
        $bw.Write([uint32] 0)
        $bw.Write([uint32] 0)
        $bw.Write([uint64] $cdRecords.Count)
        $bw.Write([uint64] $cdRecords.Count)
        $bw.Write([uint64] $cdSize)
        $bw.Write([uint64] $cdOffset)

        # 20-byte ZIP64 EOCD Locator
        $bw.Write([uint32] 0x07064B50)
        $bw.Write([uint32] 0)
        $bw.Write([uint64] $z64EocdOffset)
        $bw.Write([uint32] 1)
    }

    # 22-byte EOCD
    $bw.Write([uint32] 0x06054B50)
    $bw.Write([uint16] 0)
    $bw.Write([uint16] 0)
    $bw.Write([uint16] $(if ($Zip64) { [uint16]::MaxValue } else { $cdRecords.Count }))
    $bw.Write([uint16] $(if ($Zip64) { [uint16]::MaxValue } else { $cdRecords.Count }))
    $bw.Write([uint32] $(if ($Zip64) { [uint32]::MaxValue } else { $cdSize }))
    $bw.Write([uint32] $(if ($Zip64) { [uint32]::MaxValue } else { $cdOffset }))
    $bw.Write([uint16] $CommentBytes.Length)
    if ($CommentBytes.Length -gt 0) { $bw.Write($CommentBytes) }
    $bw.Flush()
    return $ms.ToArray()
}

function New-ZipBytes {
    param([Parameter(Mandatory)] [hashtable[]] $Entries)

    $ms = [System.IO.MemoryStream]::new()
    $zip = [System.IO.Compression.ZipArchive]::new($ms, [System.IO.Compression.ZipArchiveMode]::Create, $true)
    try {
        foreach ($e in $Entries) {
            $level = if ($e.Store) { [System.IO.Compression.CompressionLevel]::NoCompression } else { [System.IO.Compression.CompressionLevel]::Optimal }
            $entry = $zip.CreateEntry([string] $e.Name, $level)
            $entryStream = $entry.Open()
            try {
                [byte[]] $data = $e.Data
                $entryStream.Write($data, 0, $data.Length)
            } finally {
                $entryStream.Dispose()
            }
        }
    } finally {
        $zip.Dispose()
    }
    return $ms.ToArray()
}

function New-GzipBytes {
    param([Parameter(Mandatory)] [byte[]] $Data)

    $ms = [System.IO.MemoryStream]::new()
    $gz = [System.IO.Compression.GZipStream]::new($ms, [System.IO.Compression.CompressionLevel]::Optimal, $true)
    try {
        $gz.Write($Data, 0, $Data.Length)
    } finally {
        $gz.Dispose()
    }
    return $ms.ToArray()
}

function New-CabBytes {
    param(
        [Parameter(Mandatory)] [hashtable[]] $Entries,
        [uint16] $Flags = 0,
        [byte[]] $TrailingBytes = @()
    )

    $folderCount = 1
    foreach ($e in $Entries) {
        $f = if ($e.ContainsKey('Folder')) { [int]$e.Folder } else { 0 }
        if ($f + 1 -gt $folderCount) { $folderCount = $f + 1 }
    }

    $folderChunks = [System.Collections.Generic.List[byte[]]]::new()
    $folderBlocks = [uint16[]]::new($folderCount)
    $folderOffsets = [uint32[]]::new($folderCount)
    $folderCursor = [uint32[]]::new($folderCount)
    $fileRecords = [System.IO.MemoryStream]::new()
    $bwFiles = [System.IO.BinaryWriter]::new($fileRecords)

    for ($f = 0; $f -lt $folderCount; ++$f) {
        $fStream = [System.IO.MemoryStream]::new()
        foreach ($e in $Entries) {
            $ef = if ($e.ContainsKey('Folder')) { [int]$e.Folder } else { 0 }
            if ($ef -ne $f) { continue }
            [byte[]] $data = $e.Data
            $fStream.Write($data, 0, $data.Length)
        }
        $raw = $fStream.ToArray()
        $fStream.Dispose()

        $chunkStream = [System.IO.MemoryStream]::new()
        $bwChunk = [System.IO.BinaryWriter]::new($chunkStream)
        $blocks = [uint16]0
        $pos = 0
        do {
            $len = [int][Math]::Min(32768, $raw.Length - $pos)
            $bwChunk.Write([uint32]0) # csum
            $bwChunk.Write([uint16]$len) # cbData
            $bwChunk.Write([uint16]$len) # cbUncomp
            if ($len -gt 0) { $bwChunk.Write($raw, $pos, $len) }
            $pos += $len
            ++$blocks
        } while ($pos -lt $raw.Length)
        $bwChunk.Flush()
        $folderChunks.Add($chunkStream.ToArray())
        $folderBlocks[$f] = $blocks
        $bwChunk.Dispose()
        $chunkStream.Dispose()
    }

    foreach ($e in $Entries) {
        $ef = if ($e.ContainsKey('Folder')) { [int]$e.Folder } else { 0 }
        [byte[]] $data = $e.Data
        $isUtf8 = $e.ContainsKey('Utf8') -and [bool]$e.Utf8
        [byte[]] $nameBytes = if ($isUtf8) { [System.Text.Encoding]::UTF8.GetBytes([string]$e.Name) } else { [System.Text.Encoding]::ASCII.GetBytes([string]$e.Name) }
        $bwFiles.Write([uint32]$data.Length) # cbFile
        $bwFiles.Write([uint32]$folderCursor[$ef]) # uoffFolderStart
        $bwFiles.Write([uint16]$ef) # iFolder
        $bwFiles.Write([uint16]0x5821) # date
        $bwFiles.Write([uint16]0x0000) # time
        $bwFiles.Write([uint16]($(if ($isUtf8) { 0x0080 } else { 0x0000 }))) # attribs
        $bwFiles.Write($nameBytes, 0, $nameBytes.Length)
        $bwFiles.Write([byte]0)
        $folderCursor[$ef] += [uint32]$data.Length
    }
    $bwFiles.Flush()
    $filesBytes = $fileRecords.ToArray()
    $bwFiles.Dispose()
    $fileRecords.Dispose()

    $coffFiles = [uint32](36 + ($folderCount * 8))
    $curOffset = [uint32]($coffFiles + $filesBytes.Length)
    for ($f = 0; $f -lt $folderCount; ++$f) {
        $folderOffsets[$f] = $curOffset
        $curOffset += [uint32]$folderChunks[$f].Length
    }
    $cbCabinet = $curOffset

    $ms = [System.IO.MemoryStream]::new()
    $bw = [System.IO.BinaryWriter]::new($ms)
    $bw.Write([uint32]0x4643534D) # "MSCF"
    $bw.Write([uint32]0) # reserved1
    $bw.Write([uint32]$cbCabinet)
    $bw.Write([uint32]0) # reserved2
    $bw.Write([uint32]$coffFiles)
    $bw.Write([uint32]0) # reserved3
    $bw.Write([byte]3) # versionMinor
    $bw.Write([byte]1) # versionMajor
    $bw.Write([uint16]$folderCount)
    $bw.Write([uint16]$Entries.Count)
    $bw.Write([uint16]$Flags)
    $bw.Write([uint16]0) # setID
    $bw.Write([uint16]0) # iCabinet
    for ($f = 0; $f -lt $folderCount; ++$f) {
        $bw.Write([uint32]$folderOffsets[$f])
        $bw.Write([uint16]$folderBlocks[$f])
        $bw.Write([uint16]0) # typeCompress = NONE
    }
    $bw.Write($filesBytes, 0, $filesBytes.Length)
    foreach ($chunk in $folderChunks) { $bw.Write($chunk, 0, $chunk.Length) }
    if ($TrailingBytes.Length -gt 0) { $bw.Write($TrailingBytes, 0, $TrailingBytes.Length) }
    $bw.Flush()
    $result = $ms.ToArray()
    $bw.Dispose()
    $ms.Dispose()
    return $result
}

function Get-PhysicalSize {
    param([Parameter(Mandatory)] [string] $Path)
    $fi = Get-Item -LiteralPath $Path
    return [long] $fi.Length
}

function Test-ArchiveFolderToggleAndFormats {
    param($Context)
    $root = New-TestTree
    $payloadA = [byte[]]::new(4096)
    for ($i = 0; $i -lt $payloadA.Length; ++$i) { $payloadA[$i] = [byte](65 + ($i % 26)) }
    $payloadB = [byte[]]::new(2048)
    for ($i = 0; $i -lt $payloadB.Length; ++$i) { $payloadB[$i] = [byte]($i % 251) }

    # 1. Nested ZIP (depth 1 -> depth 5 to test max depth 4 boundary)
    $innerLeafZip = New-ZipBytes @(@{ Name = 'deep/leaf.txt'; Data = $payloadB; Store = $false })
    $d5 = New-ZipBytes @(@{ Name = 'd6.zip'; Data = $innerLeafZip; Store = $true })
    $d4 = New-ZipBytes @(@{ Name = 'd5.zip'; Data = $d5; Store = $false })
    $d3 = New-ZipBytes @(@{ Name = 'd4.zip'; Data = $d4; Store = $true })
    $d2 = New-ZipBytes @(@{ Name = 'd3.zip'; Data = $d3; Store = $false })
    $d1 = New-ZipBytes @(@{ Name = 'd2.zip'; Data = $d2; Store = $true }, @{ Name = 'sub/stored.bin'; Data = $payloadA; Store = $true })
    $zipPath = Join-Path $root 'sample.zip'
    [System.IO.File]::WriteAllBytes($zipPath, $d1)

    # 2. TAR with GNU long name (>100 chars)
    $longName = ('very_long_directory_segment_' * 4) + 'long_file.txt'
    $tarBytes = New-TarBytes @(@{ Name = $longName; Data = $payloadA })
    $tarPath = Join-Path $root 'long.tar'
    [System.IO.File]::WriteAllBytes($tarPath, $tarBytes)

    # 3. TAR.GZ / TGZ
    $tarGzBytes = New-GzipBytes (New-TarBytes @(
        @{ Name = 'pkg/one.txt'; Data = $payloadA },
        @{ Name = 'pkg/two.bin'; Data = $payloadB }
    ))
    $tgzPath = Join-Path $root 'bundle.tgz'
    [System.IO.File]::WriteAllBytes($tgzPath, $tarGzBytes)

    # 4. Standalone GZ
    $gzPath = Join-Path $root 'single.dat.gz'
    [System.IO.File]::WriteAllBytes($gzPath, (New-GzipBytes $payloadA))

    # Scan with ScanArchives = 0: archives remain regular files
    $runnerOff = New-TestRunner @{ Options = @{ ScanArchives = 0 } }
    $rowsOff = Invoke-ScanReport $runnerOff @($root) 'archives-off'
    $filesOff = Get-ReportFiles $rowsOff
    Assert-True ($filesOff.Name -contains $zipPath) 'With ScanArchives=0, sample.zip stays a regular file'
    Assert-True (-not ($rowsOff.Name -contains (Join-Path $zipPath 'sub\stored.bin'))) 'With ScanArchives=0, inner entries are not expanded'

    # Scan with ScanArchives = 1: all archives expand inline
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $rowsOn = Invoke-ScanReport $runnerOn @($root) 'archives-on'

    Assert-True ($rowsOn.Name -contains (Join-Path $zipPath 'sub\stored.bin')) 'ZIP inner file uses backslash path'
    Assert-True ($rowsOn.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip\d4.zip\d5.zip\d6.zip')) 'Depth 4 boundary stops recursion and keeps d6.zip as a leaf'
    Assert-True (-not ($rowsOn.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip\d4.zip\d5.zip\d6.zip\deep\leaf.txt'))) 'Depth 5 entry is not expanded'

    # ArchiveMaxNestDepth = 0 disables nested archive expansion
    $runnerDepth0 = New-TestRunner @{ Options = @{ ScanArchives = 1; ArchiveMaxNestDepth = 0 } }
    $rowsDepth0 = Invoke-ScanReport $runnerDepth0 @($zipPath) 'archives-depth-0'
    Assert-True ($rowsDepth0.Name -contains (Join-Path $zipPath 'd2.zip')) 'With ArchiveMaxNestDepth=0, d2.zip stays a leaf'
    Assert-True (-not ($rowsDepth0.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip'))) 'With ArchiveMaxNestDepth=0, depth 1 entry is not expanded'

    # ArchiveMaxNestDepth = 5 expands through the 5th nested layer
    $runnerDepth5 = New-TestRunner @{ Options = @{ ScanArchives = 1; ArchiveMaxNestDepth = 5 } }
    $rowsDepth5 = Invoke-ScanReport $runnerDepth5 @($zipPath) 'archives-depth-5'
    Assert-True ($rowsDepth5.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip\d4.zip\d5.zip\d6.zip\deep\leaf.txt')) 'With ArchiveMaxNestDepth=5, depth 5 entry is expanded'
    Assert-True ($rowsOn.Name -contains (Join-Path $tarPath ($longName -replace '/', '\'))) 'TAR GNU longname >100 chars is parsed'
    Assert-True ($rowsOn.Name -contains (Join-Path $tgzPath 'pkg\one.txt')) 'TGZ streaming inflate extracts TAR entries'
    Assert-True ($rowsOn.Name -contains (Join-Path $gzPath 'single.dat')) 'Standalone GZ derives inner filename'

    $gzRow = $rowsOn | Where-Object Name -EQ (Join-Path $gzPath 'single.dat')
    Assert-Equal ([long]$gzRow.'Logical Size') $payloadA.Length 'Standalone GZ reports exact uncompressed Logical Size'
    Assert-Equal ([long]$gzRow.'Physical Size') (Get-PhysicalSize $gzPath) 'Standalone GZ reports container Physical Size'

    # 4b. Multi-folder CAB with UTF-8 entry name, nested ZIP leaf, and trailing Authenticode-style bytes
    $cabDir = New-TestTree (Join-Path $Context.Root 'cab-fixture')
    $cabPath = Join-Path $cabDir 'multi.cab'
    $utf8Name = "utf8/caf$([char]0x00E9).txt"
    $innerZipBytes = New-ZipBytes @(@{ Name = 'secret/nested.txt'; Data = $payloadB; Store = $true })
    $sigBytes = [byte[]]::new(512)
    [System.IO.File]::WriteAllBytes($cabPath, (New-CabBytes @(
        @{ Name = 'dir/one.bin'; Data = $payloadA; Folder = 0 },
        @{ Name = $utf8Name; Data = $payloadB; Folder = 0; Utf8 = $true },
        @{ Name = 'dir/two.bin'; Data = $payloadA; Folder = 1 },
        @{ Name = 'inner.zip'; Data = $innerZipBytes; Folder = 1 }
    ) -TrailingBytes $sigBytes))
    $cabRows = Invoke-ScanReport $runnerOn @($cabDir) 'archives-cab'
    Assert-True ($cabRows.Name -contains (Join-Path $cabPath 'dir\one.bin')) 'CAB folder 0 entry uses backslash path'
    Assert-True ($cabRows.Name -contains (Join-Path $cabPath ($utf8Name -replace '/', '\'))) 'CAB UTF-8 entry name is decoded'
    Assert-True ($cabRows.Name -contains (Join-Path $cabPath 'dir\two.bin')) 'CAB folder 1 entry is parsed'
    Assert-True ($cabRows.Name -contains (Join-Path $cabPath 'inner.zip')) 'CAB nested ZIP stays present as a leaf'
    Assert-True (-not ($cabRows.Name -contains (Join-Path $cabPath 'inner.zip\secret\nested.txt'))) 'Header-only CAB does not expand inner ZIP'
    Assert-Equal ([long]($cabRows | Where-Object Name -EQ (Join-Path $cabPath 'dir\one.bin')).'Logical Size') $payloadA.Length 'CAB reports exact Logical Size'
    $cabLeafSum = 0L
    foreach ($leaf in ($cabRows | Where-Object { $_.Name.StartsWith($cabPath + '\') -and [long]$_.Files -eq 0 -and [long]$_.Folders -eq 0 })) {
        $cabLeafSum += [long]$leaf.'Physical Size'
    }
    Assert-Equal $cabLeafSum ([WdsNativeFs]::GetAllocationSize($cabPath)) 'CAB leaf Physical Sizes + overhead sum to container allocation size'

    # 5. Corrupt ZIP in its own folder: treated as a normal IT_FILE leaf during inline folder scan
    $corruptDir = New-TestTree (Join-Path $Context.Root 'corrupt-fixture')
    $corruptPath = Join-Path $corruptDir 'broken.zip'
    [System.IO.File]::WriteAllBytes($corruptPath, [byte[]](0x50, 0x4B, 0x03, 0x04, 0x00, 0x01, 0x02))
    $corruptRows = Invoke-ScanReport $runnerOn @($corruptDir) 'archives-corrupt'
    $corruptFiles = Get-ReportFiles $corruptRows
    Assert-True ($corruptFiles.Name -contains $corruptPath) 'Corrupt ZIP falls back to a normal IT_FILE leaf'
    Assert-True ($null -eq ($corruptRows | Where-Object Name -EQ (Join-Path $corruptPath '<Archive Overhead>'))) 'Corrupt ZIP leaf has no <Archive Overhead> child'
    $corruptRow = $corruptFiles | Where-Object Name -EQ $corruptPath
    Assert-Equal ([long]$corruptRow.'Physical Size') ([WdsNativeFs]::GetAllocationSize($corruptPath)) 'Corrupt ZIP retains on-disk Physical Size'
}

function Test-ArchiveRootAndCompressedScaling {
    param($Context)
    $root = New-TestTree
    $payload = [byte[]]::new(65536)
    for ($i = 0; $i -lt $payload.Length; ++$i) { $payload[$i] = 0x41 }

    # Direct archive root scan with ScanArchives = 0
    $nestedZip = New-ZipBytes @(@{ Name = 'inside/doc.txt'; Data = ([System.Text.Encoding]::UTF8.GetBytes('hello xray')); Store = $false })
    $outerZip = New-ZipBytes @(@{ Name = 'nested.zip'; Data = $nestedZip; Store = $false })
    $rootZipPath = Join-Path $root 'root-target.zip'
    [System.IO.File]::WriteAllBytes($rootZipPath, $outerZip)

    $runnerOff = New-TestRunner @{ Options = @{ ScanArchives = 0 } }
    $rowsRoot = Invoke-ScanReport $runnerOff @($rootZipPath) 'archive-root'
    Assert-True ($rowsRoot.Name -contains (Join-Path $rootZipPath 'nested.zip\inside\doc.txt')) `
        'Direct archive root opens unconditionally even when ScanArchives=0'

    # NTFS-compressed TAR where diskPhysical < sum(childrenPhysical)
    $tarPath = Join-Path $root 'compressed.tar'
    [System.IO.File]::WriteAllBytes($tarPath, (New-TarBytes @(
        @{ Name = 'big1.bin'; Data = $payload },
        @{ Name = 'big2.bin'; Data = $payload }
    )))
    & compact.exe /c $tarPath | Out-Null

    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $rowsComp = Invoke-ScanReport $runnerOn @($tarPath) 'compressed-tar'
    $tarRow = $rowsComp | Where-Object Name -EQ $tarPath
    $overheadRow = $rowsComp | Where-Object Name -EQ (Join-Path $tarPath '<Archive Overhead>')
    Assert-True ($null -eq $overheadRow) 'When diskPhysical < sum(childrenPhysical), <Archive Overhead> is omitted'
    $b1 = $rowsComp | Where-Object Name -EQ (Join-Path $tarPath 'big1.bin')
    $b2 = $rowsComp | Where-Object Name -EQ (Join-Path $tarPath 'big2.bin')
    Assert-Equal ([long]$b1.'Physical Size' + [long]$b2.'Physical Size') ([long]$tarRow.'Physical Size') `
        'Scaled inner Physical Sizes sum exactly to container Physical Size'
}

function Test-ArchiveAdversarialAndNestedZip {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }

    # 1. Truncated / garbage .zip, .tar, and .gz fall back cleanly to normal IT_FILE leaves
    $badDir = New-TestTree (Join-Path $Context.Root 'adversarial-bad')
    $badZip = Join-Path $badDir 'truncated.zip'
    [System.IO.File]::WriteAllBytes($badZip, [byte[]](0x50, 0x4B, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00))

    $badTar = Join-Path $badDir 'garbage.tar'
    $tarGarbage = [byte[]]::new(512)
    for ($i = 0; $i -lt $tarGarbage.Length; ++$i) { $tarGarbage[$i] = [byte](65 + ($i % 26)) }
    [System.IO.File]::WriteAllBytes($badTar, $tarGarbage)

    $truncTar = Join-Path $badDir 'truncated-payload.tar'
    $tarBytes = New-TarBytes @(@{ Name = 'a.txt'; Data = [byte[]](65) })
    [System.IO.File]::WriteAllBytes($truncTar, [byte[]]$tarBytes[0..515])

    $badGz = Join-Path $badDir 'truncated.gz'
    [System.IO.File]::WriteAllBytes($badGz, [byte[]](0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06))

    $badRows = Invoke-ScanReport $runnerOn @($badDir) 'archives-bad'
    $badFiles = Get-ReportFiles $badRows
    foreach ($p in @($badZip, $badTar, $truncTar, $badGz)) {
        Assert-True ($badFiles.Name -contains $p) "Corrupt archive '$p' falls back to a normal IT_FILE leaf"
        Assert-True ($null -eq ($badRows | Where-Object Name -EQ (Join-Path $p '<Archive Overhead>'))) "Corrupt archive '$p' has no <Archive Overhead> child"
        $row = $badFiles | Where-Object Name -EQ $p
        Assert-Equal ([long]$row.'Physical Size') ([WdsNativeFs]::GetAllocationSize($p)) "Corrupt archive '$p' retains on-disk Physical Size"
    }

    # 2. Zip-slip entries rejected; drive-prefixed and safe entries sanitized cleanly
    $payload = [byte[]]::new(1024)
    for ($i = 0; $i -lt $payload.Length; ++$i) { $payload[$i] = [byte](48 + ($i % 10)) }
    $slipZip = Join-Path $root 'zipslip.zip'
    [System.IO.File]::WriteAllBytes($slipZip, (New-ZipBytes @(
        @{ Name = '../escape.txt'; Data = $payload; Store = $false },
        @{ Name = 'a/../../outside.txt'; Data = $payload; Store = $false },
        @{ Name = 'C:\abs\ok.txt'; Data = $payload; Store = $true },
        @{ Name = 'safe/kept.txt'; Data = $payload; Store = $false }
    )))

    $slipRows = Invoke-ScanReport $runnerOn @($slipZip) 'archives-zipslip'
    Assert-True ($null -eq ($slipRows | Where-Object Name -Like '*escape.txt')) 'Zip-slip ../escape.txt is rejected'
    Assert-True ($null -eq ($slipRows | Where-Object Name -Like '*outside.txt')) 'Zip-slip a/../../outside.txt is rejected'
    Assert-True ($slipRows.Name -contains (Join-Path $slipZip 'abs\ok.txt')) 'Drive-prefixed C:\abs\ok.txt strips drive prefix cleanly'
    Assert-True ($slipRows.Name -contains (Join-Path $slipZip 'safe\kept.txt')) 'Safe entry safe/kept.txt is preserved'

    # 3. Nested ZIP inside ZIP (STORE and DEFLATE) conserves total Physical Size
    $innerStored = New-ZipBytes @(@{ Name = 'in/a.bin'; Data = $payload; Store = $true })
    $innerDeflated = New-ZipBytes @(@{ Name = 'in/b.bin'; Data = $payload; Store = $false })
    $outerZip = Join-Path $root 'outer-nested.zip'
    [System.IO.File]::WriteAllBytes($outerZip, (New-ZipBytes @(
        @{ Name = 'stored-inner.zip'; Data = $innerStored; Store = $true },
        @{ Name = 'deflated-inner.zip'; Data = $innerDeflated; Store = $false },
        @{ Name = 'top.bin'; Data = $payload; Store = $false }
    )))

    $nestedRows = Invoke-ScanReport $runnerOn @($outerZip) 'archives-nested-zip'
    Assert-True ($nestedRows.Name -contains (Join-Path $outerZip 'stored-inner.zip\in\a.bin')) 'Nested STORE ZIP expands inner file'
    Assert-True ($nestedRows.Name -contains (Join-Path $outerZip 'deflated-inner.zip\in\b.bin')) 'Nested DEFLATE ZIP expands inner file'
    Assert-True ($nestedRows.Name -contains (Join-Path $outerZip 'top.bin')) 'Outer ZIP top-level file is present'

    $nestedLeafSum = 0L
    foreach ($leaf in ($nestedRows | Where-Object { $_.Name.StartsWith($outerZip + '\') -and [long]$_.Files -eq 0 -and [long]$_.Folders -eq 0 })) {
        $nestedLeafSum += [long]$leaf.'Physical Size'
    }
    Assert-Equal $nestedLeafSum (Get-PhysicalSize $outerZip) 'Nested ZIP leaf Physical Sizes + overhead sum to container Physical Size'

    # 4. CAB nested inside ZIP expands via ByteReader
    $nestedCab = New-CabBytes @(@{ Name = 'cab/inside.txt'; Data = $payload })
    $outerWithCab = Join-Path $root 'outer-with-cab.zip'
    [System.IO.File]::WriteAllBytes($outerWithCab, (New-ZipBytes @(@{ Name = 'nested.cab'; Data = $nestedCab; Store = $false })))
    $nestedCabRows = Invoke-ScanReport $runnerOn @($outerWithCab) 'archives-nested-cab'
    Assert-True ($nestedCabRows.Name -contains (Join-Path $outerWithCab 'nested.cab\cab\inside.txt')) 'CAB nested inside ZIP expands cleanly'

    # 5. Adversarial CAB cases: spanned, truncated, and zip-slip
    $cabAdvDir = New-TestTree (Join-Path $Context.Root 'cab-adversarial')
    $spannedCab = Join-Path $cabAdvDir 'spanned.cab'
    [System.IO.File]::WriteAllBytes($spannedCab, (New-CabBytes @(@{ Name = 'part.bin'; Data = $payload }) -Flags 1))
    $truncCab = Join-Path $cabAdvDir 'truncated.cab'
    $fullCab = New-CabBytes @(@{ Name = 'cut.bin'; Data = $payload })
    [System.IO.File]::WriteAllBytes($truncCab, $fullCab[0..19])
    $slipCab = Join-Path $cabAdvDir 'slip.cab'
    [System.IO.File]::WriteAllBytes($slipCab, (New-CabBytes @(
        @{ Name = '..\escape.txt'; Data = $payload },
        @{ Name = 'safe\ok.txt'; Data = $payload }
    )))
    $cabAdvRows = Invoke-ScanReport $runnerOn @($cabAdvDir) 'archives-cab-adv'
    $cabAdvFiles = Get-ReportFiles $cabAdvRows
    Assert-True ($cabAdvFiles.Name -contains $spannedCab) 'Spanned CAB stays a normal IT_FILE leaf'
    Assert-True ($cabAdvFiles.Name -contains $truncCab) 'Truncated CAB stays a normal IT_FILE leaf'
    Assert-True ($null -eq ($cabAdvRows | Where-Object Name -Like '*escape.txt')) 'CAB zip-slip ..\escape.txt is rejected'
    Assert-True ($cabAdvRows.Name -contains (Join-Path $slipCab 'safe\ok.txt')) 'CAB safe entry safe\ok.txt is preserved'
}

function Test-ArchivePhase2Corruption {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }

    # Valid GZIP header + initial DEFLATE block header, truncated mid-stream so Phase 1 passes and Phase 2 fails
    $randomBytes = [byte[]]::new(8192)
    [Random]::new(42).NextBytes($randomBytes)
    $fullGz = New-GzipBytes $randomBytes
    $truncGz = [byte[]]$fullGz[0..29]
    $gzPath = Join-Path $root 'midcorrupt.dat.gz'
    [System.IO.File]::WriteAllBytes($gzPath, $truncGz)

    $reportPath = Join-Path $Context.Root 'archives-phase2-corrupt.csv'
    $probe = Invoke-TestProcess $runnerOn @('/saveto', $reportPath, $root)
    Assert-Equal $probe.ExitCode 1 'Exporting a tree with ITF_SCANERROR exits with code 1 while still writing the report'
    $rows = Read-ScanReport $reportPath
    $container = $rows | Where-Object Name -EQ $gzPath
    Assert-True ($null -ne $container) 'Phase-2 corrupt archive container remains in the tree'
    $cType = Get-WdsType $container
    Assert-Equal ($cType -band ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE)) ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE) `
        'Phase-2 corrupt archive remains an IT_DIRECTORY | ITF_ARCHIVE container'
    Assert-True (($cType -band $script:ITF_SCANERROR) -ne 0) 'Phase-2 corrupt archive is marked ITF_SCANERROR'

    $children = @($rows | Where-Object { $_.Name.StartsWith($gzPath + '\') })
    Assert-Equal $children.Count 1 'Phase-2 corrupt archive emits only <Archive Overhead> and no partial file children'
    $overhead = $children[0]
    Assert-Equal $overhead.Name (Join-Path $gzPath '<Archive Overhead>') 'Single child is <Archive Overhead>'
    Assert-Equal ((Get-WdsType $overhead) -band ($script:IT_UNKNOWN -bor $script:ITF_ARCHIVE)) ($script:IT_UNKNOWN -bor $script:ITF_ARCHIVE) `
        '<Archive Overhead> has IT_UNKNOWN | ITF_ARCHIVE flags'
    Assert-Equal ([long]$overhead.'Physical Size') (Get-PhysicalSize $gzPath) '<Archive Overhead> equals diskPhysical'
}

function Test-ArchiveZip64AndComment {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $payload1 = [byte[]]::new(1500)
    $payload2 = [byte[]]::new(2300)
    for ($i = 0; $i -lt $payload1.Length; ++$i) { $payload1[$i] = [byte](65 + ($i % 26)) }
    for ($i = 0; $i -lt $payload2.Length; ++$i) { $payload2[$i] = [byte]($i % 251) }

    $comment = [byte[]]::new(48)
    for ($i = 0; $i -lt $comment.Length; ++$i) { $comment[$i] = 0x43 }
    $commentZip = Join-Path $root 'commented.zip'
    [System.IO.File]::WriteAllBytes($commentZip, (New-RawZipBytes -CommentBytes $comment -Entries @(
        @{ Name = 'a.txt'; Data = $payload1 },
        @{ Name = 'sub/b.bin'; Data = $payload2 }
    )))

    $zip64Path = Join-Path $root 'zip64.zip'
    [System.IO.File]::WriteAllBytes($zip64Path, (New-RawZipBytes -Zip64 -Entries @(
        @{ Name = 'z64/first.txt'; Data = $payload1 },
        @{ Name = 'second.bin'; Data = $payload2 }
    )))

    $rows = Invoke-ScanReport $runnerOn @($root) 'archives-zip64-comment'
    foreach ($case in @(
        @{ Path = $commentZip; Entries = @(@{ Rel = 'a.txt'; Size = $payload1.Length }, @{ Rel = 'sub\b.bin'; Size = $payload2.Length }) },
        @{ Path = $zip64Path; Entries = @(@{ Rel = 'z64\first.txt'; Size = $payload1.Length }, @{ Rel = 'second.bin'; Size = $payload2.Length }) }
    )) {
        foreach ($entry in $case.Entries) {
            $row = $rows | Where-Object Name -EQ (Join-Path $case.Path $entry.Rel)
            Assert-True ($null -ne $row) "Parsed entry '$($entry.Rel)' in '$($case.Path)'"
            Assert-Equal ([long]$row.'Logical Size') $entry.Size "Exact Logical Size for '$($entry.Rel)'"
            Assert-Equal ([long]$row.'Physical Size') $entry.Size "Exact Physical Size for '$($entry.Rel)'"
        }
        $leafSum = 0L
        foreach ($leaf in ($rows | Where-Object { $_.Name.StartsWith($case.Path + '\') -and [long]$_.Files -eq 0 -and [long]$_.Folders -eq 0 })) {
            $leafSum += [long]$leaf.'Physical Size'
        }
        Assert-Equal $leafSum (Get-PhysicalSize $case.Path) "Physical sizes + overhead conserve diskPhysical for '$($case.Path)'"
    }
}

function Test-ArchiveTarPaxBase256AndMultiGz {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $utf8 = [System.Text.UTF8Encoding]::new($false)

    # 1. TAR PAX 'g' global size + 'x' per-file path (>100 bytes) and size override
    $payloadA = [byte[]]::new(600)
    $payloadB = [byte[]]::new(900)
    for ($i = 0; $i -lt $payloadA.Length; ++$i) { $payloadA[$i] = 0x41 }
    for ($i = 0; $i -lt $payloadB.Length; ++$i) { $payloadB[$i] = 0x42 }
    $longPaxPath = ('pax_long_segment_' * 6) + 'entry.txt'
    $paxTarPath = Join-Path $root 'pax.tar'
    [System.IO.File]::WriteAllBytes($paxTarPath, (New-TarBytes -GlobalPaxSize $payloadA.Length -Entries @(
        @{ Name = 'global_sized.bin'; Data = $payloadA },
        @{ Name = 'short_fallback'; Data = $payloadB; UsePax = $true; PaxPathBytes = $utf8.GetBytes($longPaxPath); PaxSize = $payloadB.Length }
    )))

    # 2. Multi-member concatenated .gz
    $part1 = $utf8.GetBytes('first-member-payload-')
    $part2 = $utf8.GetBytes('second-member-payload-with-extra-bytes')
    $gz1 = New-GzipBytes $part1
    $gz2 = New-GzipBytes $part2
    $multiGz = [byte[]]::new($gz1.Length + $gz2.Length)
    [Array]::Copy($gz1, 0, $multiGz, 0, $gz1.Length)
    [Array]::Copy($gz2, 0, $multiGz, $gz1.Length, $gz2.Length)
    $multiGzPath = Join-Path $root 'multi.dat.gz'
    [System.IO.File]::WriteAllBytes($multiGzPath, $multiGz)

    # 2b. Multi-member .gz whose first member exceeds ByteReader's 64 KiB chunk size
    $rng = [System.Random]::new(12345)
    $largePart1 = [byte[]]::new(80 * 1024)
    $largePart2 = [byte[]]::new(12 * 1024)
    $rng.NextBytes($largePart1)
    $rng.NextBytes($largePart2)
    $lgz1 = New-GzipBytes $largePart1
    $lgz2 = New-GzipBytes $largePart2
    $largeMultiGz = [byte[]]::new($lgz1.Length + $lgz2.Length)
    [Array]::Copy($lgz1, 0, $largeMultiGz, 0, $lgz1.Length)
    [Array]::Copy($lgz2, 0, $largeMultiGz, $lgz1.Length, $lgz2.Length)
    $largeMultiGzPath = Join-Path $root 'large-multi.bin.gz'
    [System.IO.File]::WriteAllBytes($largeMultiGzPath, $largeMultiGz)

    $rows = Invoke-ScanReport $runnerOn @($root) 'archives-pax-multigz'
    $globalRow = $rows | Where-Object Name -EQ (Join-Path $paxTarPath 'global_sized.bin')
    Assert-True ($null -ne $globalRow) 'PAX global header entry is parsed'
    Assert-Equal ([long]$globalRow.'Logical Size') $payloadA.Length 'PAX global size override applies to entry'
    $paxRow = $rows | Where-Object Name -EQ (Join-Path $paxTarPath $longPaxPath)
    Assert-True ($null -ne $paxRow) 'PAX per-file long path (>100 bytes) is decoded'
    Assert-Equal ([long]$paxRow.'Logical Size') $payloadB.Length 'PAX per-file size override applies to entry'

    $multiRow = $rows | Where-Object Name -EQ (Join-Path $multiGzPath 'multi.dat')
    Assert-True ($null -ne $multiRow) 'Multi-member .gz inner entry is emitted'
    Assert-Equal ([long]$multiRow.'Logical Size') ($part1.Length + $part2.Length) 'Multi-member .gz sums uncompressed sizes'
    Assert-Equal ([long]$multiRow.'Physical Size') (Get-PhysicalSize $multiGzPath) 'Multi-member .gz conserves diskPhysical'

    $largeMultiRow = $rows | Where-Object Name -EQ (Join-Path $largeMultiGzPath 'large-multi.bin')
    Assert-True ($null -ne $largeMultiRow) 'Large (>64 KiB chunk) multi-member .gz inner entry is emitted'
    Assert-Equal ([long]$largeMultiRow.'Logical Size') ($largePart1.Length + $largePart2.Length) 'Large multi-member .gz sums uncompressed sizes'
    Assert-Equal ([long]$largeMultiRow.'Physical Size') (Get-PhysicalSize $largeMultiGzPath) 'Large multi-member .gz conserves diskPhysical'

    # 3. GNU base-256 64-bit overflow rejection (Phase 1 and Phase 2)
    $overflowDir = New-TestTree (Join-Path $Context.Root 'base256-overflow')
    $rawHighBit0 = [byte[]]::new(12)
    $rawHighBit0[0] = 0x81
    $rawHighBit0[11] = 0x05
    $rawHighByte1 = [byte[]]::new(12)
    $rawHighByte1[0] = 0x80
    $rawHighByte1[1] = 0x01
    $rawHighByte1[11] = 0x05

    $ovf1 = Join-Path $overflowDir 'overflow-p0.tar'
    $ovf1Bytes = New-TarBytes @(@{ Name = 'bad.bin'; Data = [byte[]]@(); RawSizeField = $rawHighBit0 })
    [System.IO.File]::WriteAllBytes($ovf1, $ovf1Bytes)

    $ovf2 = Join-Path $overflowDir 'overflow-p1.tar'
    $ovf2Bytes = New-TarBytes @(@{ Name = 'bad.bin'; Data = [byte[]]@(); RawSizeField = $rawHighByte1 })
    [System.IO.File]::WriteAllBytes($ovf2, $ovf2Bytes)

    $ovfPhase2Dir = New-TestTree (Join-Path $Context.Root 'base256-overflow-phase2')
    $ovfPhase2 = Join-Path $ovfPhase2Dir 'overflow-phase2.tar'
    [System.IO.File]::WriteAllBytes($ovfPhase2, (New-TarBytes @(
        @{ Name = 'ok.txt'; Data = $utf8.GetBytes('ok') },
        @{ Name = 'bad2.bin'; Data = [byte[]]@(); RawSizeField = $rawHighBit0 }
    )))

    $ovfRows = Invoke-ScanReport $runnerOn @($overflowDir) 'archives-base256-overflow'
    $ovfFiles = Get-ReportFiles $ovfRows
    foreach ($p in @($ovf1, $ovf2)) {
        Assert-True ($ovfFiles.Name -contains $p) "Overflowing base-256 TAR '$p' is rejected in Phase 1 and stays IT_FILE"
    }

    $ovfP2Report = Join-Path $Context.Root 'archives-base256-overflow-p2.csv'
    $ovfP2Probe = Invoke-TestProcess $runnerOn @('/saveto', $ovfP2Report, $ovfPhase2Dir)
    Assert-Equal $ovfP2Probe.ExitCode 1 'Phase-2 base-256 overflow export exits with code 1 while writing partial report'
    $ovfP2Rows = Read-ScanReport $ovfP2Report
    $p2Container = $ovfP2Rows | Where-Object Name -EQ $ovfPhase2
    Assert-True (((Get-WdsType $p2Container) -band $script:ITF_SCANERROR) -ne 0) 'Phase-2 base-256 overflow marks container ITF_SCANERROR'
    $p2Children = @($ovfP2Rows | Where-Object { $_.Name.StartsWith($ovfPhase2 + '\') })
    Assert-Equal $p2Children.Count 1 'Phase-2 base-256 overflow emits only <Archive Overhead>'
    Assert-Equal $p2Children[0].Name (Join-Path $ovfPhase2 '<Archive Overhead>') 'Phase-2 base-256 overflow child is <Archive Overhead>'
    Assert-Equal ([long]$p2Children[0].'Physical Size') (Get-PhysicalSize $ovfPhase2) 'Phase-2 base-256 overflow conserves diskPhysical'
}

function Test-ArchiveEmbeddedNulRejection {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    $nulNameBytes = $utf8.GetBytes("sub/good`0bad.txt")
    $validPayload = $utf8.GetBytes('valid-content')
    $badPayload = $utf8.GetBytes('should-be-rejected')

    $nulZip = Join-Path $root 'embnul.zip'
    [System.IO.File]::WriteAllBytes($nulZip, (New-RawZipBytes @(
        @{ NameBytes = $nulNameBytes; Data = $badPayload },
        @{ Name = 'sub/valid.txt'; Data = $validPayload }
    )))

    $nulGnuTar = Join-Path $root 'embnul-gnu.tar'
    [System.IO.File]::WriteAllBytes($nulGnuTar, (New-TarBytes @(
        @{ Name = 'ignored'; GnuLongNameBytes = $nulNameBytes; Data = $badPayload },
        @{ Name = 'sub/valid.txt'; Data = $validPayload }
    )))

    $nulPaxTar = Join-Path $root 'embnul-pax.tar'
    [System.IO.File]::WriteAllBytes($nulPaxTar, (New-TarBytes @(
        @{ Name = 'ignored'; UsePax = $true; PaxPathBytes = $nulNameBytes; Data = $badPayload },
        @{ Name = 'sub/valid.txt'; Data = $validPayload }
    )))

    $rows = Invoke-ScanReport $runnerOn @($root) 'archives-embedded-nul'
    Assert-True ($null -eq ($rows | Where-Object { $_.Name -like '*good*' -or $_.Name -like '*bad.txt*' })) `
        'Entries with embedded NUL bytes are rejected across ZIP, GNU TAR, and PAX TAR'

    foreach ($p in @($nulZip, $nulGnuTar, $nulPaxTar)) {
        $validRow = $rows | Where-Object Name -EQ (Join-Path $p 'sub\valid.txt')
        Assert-True ($null -ne $validRow) "Valid sibling entry survives in '$p'"
        Assert-Equal ([long]$validRow.'Logical Size') $validPayload.Length "Valid sibling Logical Size matches in '$p'"
        $leafSum = 0L
        foreach ($leaf in ($rows | Where-Object { $_.Name.StartsWith($p + '\') -and [long]$_.Files -eq 0 -and [long]$_.Folders -eq 0 })) {
            $leafSum += [long]$leaf.'Physical Size'
        }
        Assert-Equal $leafSum (Get-PhysicalSize $p) "Physical bytes are conserved in '$p'"
    }
}

function Test-ArchiveEmptyAndZeroByte {
    param($Context)
    $root = New-TestTree
    $runnerOn = New-TestRunner @{ Options = @{ ScanArchives = 1 } }

    $emptyZip = Join-Path $root 'empty.zip'
    [System.IO.File]::WriteAllBytes($emptyZip, (New-RawZipBytes @()))

    $zeroZip = Join-Path $root 'zerobyte.zip'
    [System.IO.File]::WriteAllBytes($zeroZip, (New-RawZipBytes @(
        @{ Name = 'a.txt'; Data = [byte[]]@() },
        @{ Name = 'sub/b.txt'; Data = [byte[]]@() }
    )))

    $zeroTar = Join-Path $root 'zerobyte.tar'
    [System.IO.File]::WriteAllBytes($zeroTar, (New-TarBytes @(
        @{ Name = 'a.txt'; Data = [byte[]]@() },
        @{ Name = 'sub/b.txt'; Data = [byte[]]@() }
    )))

    $rows = Invoke-ScanReport $runnerOn @($root) 'archives-empty-zerobyte'

    $emptyRow = $rows | Where-Object Name -EQ $emptyZip
    Assert-Equal ((Get-WdsType $emptyRow) -band ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE)) ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE) `
        'Empty ZIP is IT_DIRECTORY | ITF_ARCHIVE'
    Assert-Equal ((Get-WdsType $emptyRow) -band $script:ITF_SCANERROR) 0 'Empty ZIP has no ITF_SCANERROR'
    $emptyChildren = @($rows | Where-Object { $_.Name.StartsWith($emptyZip + '\') })
    Assert-Equal $emptyChildren.Count 1 'Empty ZIP emits only <Archive Overhead>'
    Assert-Equal $emptyChildren[0].Name (Join-Path $emptyZip '<Archive Overhead>') 'Empty ZIP child is <Archive Overhead>'
    Assert-Equal ([long]$emptyChildren[0].'Physical Size') (Get-PhysicalSize $emptyZip) 'Empty ZIP <Archive Overhead> equals diskPhysical'

    foreach ($p in @($zeroZip, $zeroTar)) {
        foreach ($rel in @('a.txt', 'sub\b.txt')) {
            $r = $rows | Where-Object Name -EQ (Join-Path $p $rel)
            Assert-True ($null -ne $r) "Zero-byte entry '$rel' exists in '$p'"
            Assert-Equal ([long]$r.'Logical Size') 0 "Zero-byte entry '$rel' has Logical Size 0"
            Assert-Equal ([long]$r.'Physical Size') 0 "Zero-byte entry '$rel' has Physical Size 0"
        }
        $ov = $rows | Where-Object Name -EQ (Join-Path $p '<Archive Overhead>')
        Assert-True ($null -ne $ov) "Zero-byte archive '$p' has <Archive Overhead>"
        Assert-Equal ([long]$ov.'Physical Size') (Get-PhysicalSize $p) "Zero-byte archive '$p' <Archive Overhead> equals diskPhysical"
    }
}

function Test-ArchiveReportRoundTrip {
    param($Context, $Case)
    $root = New-TestTree
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    $zipPath = Join-Path $root 'bundle.zip'
    [System.IO.File]::WriteAllBytes($zipPath, (New-ZipBytes @(
        @{ Name = 'dir/inner.txt'; Data = $utf8.GetBytes('inner-payload'); Store = $false },
        @{ Name = 'top.txt'; Data = $utf8.GetBytes('top-payload'); Store = $true }
    )))

    $runner = New-TestRunner @{ Options = @{ ScanArchives = 1 } }
    $source = Invoke-ScanReport $runner @($root) "archive-live-$($Case.Format)" -Format $Case.Format
    $app = Start-TestApp -Runner $runner -Report "archive-live-$($Case.Format).$($Case.Format)" -Roots @($root)
    $otherFormat = if ($Case.Format -eq 'csv') { 'json' } else { 'csv' }
    $reloaded = Save-AppReport $app "archive-reloaded-$($Case.Format)" -Format $otherFormat

    $fields = @('Name', 'Files', 'Folders', 'Logical Size', 'Physical Size', 'WinDirStat Attributes')
    Assert-Sequence (Get-ReportSignature $reloaded $fields) (Get-ReportSignature $source $fields) `
        "Archive tree paths, sizes, counts, and ITF_ARCHIVE flags survive $($Case.Format) -> $otherFormat round-trip"

    $containerRow = $reloaded | Where-Object Name -EQ $zipPath
    $innerRow = $reloaded | Where-Object Name -EQ (Join-Path $zipPath 'dir\inner.txt')
    $overheadRow = $reloaded | Where-Object Name -EQ (Join-Path $zipPath '<Archive Overhead>')
    Assert-Equal ((Get-WdsType $containerRow) -band ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE)) ($script:IT_DIRECTORY -bor $script:ITF_ARCHIVE) `
        'Reloaded container preserves IT_DIRECTORY | ITF_ARCHIVE'
    Assert-Equal ((Get-WdsType $innerRow) -band ($script:IT_FILE -bor $script:ITF_ARCHIVE)) ($script:IT_FILE -bor $script:ITF_ARCHIVE) `
        'Reloaded inner file preserves IT_FILE | ITF_ARCHIVE'
    Assert-Equal ((Get-WdsType $overheadRow) -band ($script:IT_UNKNOWN -bor $script:ITF_ARCHIVE)) ($script:IT_UNKNOWN -bor $script:ITF_ARCHIVE) `
        'Reloaded <Archive Overhead> preserves IT_UNKNOWN | ITF_ARCHIVE'
}

Register-Scenario archives.formats Archives `
    'ScanArchives toggle, ZIP/TAR/TGZ/GZ formats, depth-4 bound, and corrupt fallback' `
    Test-ArchiveFolderToggleAndFormats -Tags Filesystem
Register-Scenario archives.root-and-scaling Archives `
    'Direct archive root scan and NTFS-compressed physical size down-scaling' `
    Test-ArchiveRootAndCompressedScaling -Tags Filesystem
Register-Scenario archives.adversarial Archives `
    'Truncated/garbage archives, zip-slip rejection, and nested ZIP physical size conservation' `
    Test-ArchiveAdversarialAndNestedZip -Tags Filesystem
Register-Scenario archives.phase2-corruption Archives `
    'Phase-2 mid-stream GZIP corruption marks container ITF_SCANERROR with <Archive Overhead>' `
    Test-ArchivePhase2Corruption -Tags Filesystem
Register-Scenario archives.zip64-and-comment Archives `
    'ZIP64 EOCD/Locator/extra fields and non-zero EOCD comments conserve physical bytes' `
    Test-ArchiveZip64AndComment -Tags Filesystem
Register-Scenario archives.tar-pax-and-multigz Archives `
    'TAR PAX x/g headers, GNU base-256 64-bit overflow rejection, and multi-member GZIP' `
    Test-ArchiveTarPaxBase256AndMultiGz -Tags Filesystem
Register-Scenario archives.embedded-nul Archives `
    'Embedded NUL bytes in ZIP, GNU TAR, and PAX TAR entry names are rejected cleanly' `
    Test-ArchiveEmbeddedNulRejection -Tags Filesystem
Register-Scenario archives.empty-and-zerobyte Archives `
    'Empty ZIP and zero-byte-only ZIP/TAR archives conserve physical size in <Archive Overhead>' `
    Test-ArchiveEmptyAndZeroByte -Tags Filesystem
foreach ($format in 'csv', 'json') {
    Register-Scenario "archives.report-roundtrip.$format" Archives `
        'Archive trees and ITF_ARCHIVE flags survive CSV and JSON export/reload round-trip' `
        Test-ArchiveReportRoundTrip -Tags Filesystem,Persistence -Requires Windows,Desktop -Data @{ Format = $format }
}
