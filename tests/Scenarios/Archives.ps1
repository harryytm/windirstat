Add-Type -AssemblyName System.IO.Compression

function New-TarBytes {
    param([Parameter(Mandatory)] [hashtable[]] $Entries)

    $stream = [System.IO.MemoryStream]::new()
    $utf8 = [System.Text.UTF8Encoding]::new($false)

    $writeHeader = {
        param([string] $Name, [long] $Size, [byte] $TypeFlag)
        $hdr = [byte[]]::new(512)
        $nameBytes = $utf8.GetBytes($Name)
        [Array]::Copy($nameBytes, 0, $hdr, 0, [Math]::Min(100, $nameBytes.Length))
        $modeBytes = $utf8.GetBytes("0000644`0")
        [Array]::Copy($modeBytes, 0, $hdr, 100, $modeBytes.Length)
        $uidBytes = $utf8.GetBytes("0000000`0")
        [Array]::Copy($uidBytes, 0, $hdr, 108, $uidBytes.Length)
        [Array]::Copy($uidBytes, 0, $hdr, 116, $uidBytes.Length)
        $sizeStr = [Convert]::ToString($Size, 8).PadLeft(11, '0') + "`0"
        $sizeBytes = $utf8.GetBytes($sizeStr)
        [Array]::Copy($sizeBytes, 0, $hdr, 124, $sizeBytes.Length)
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

    foreach ($e in $Entries) {
        $name = [string] $e.Name
        [byte[]] $data = $e.Data
        $nameBytes = $utf8.GetBytes($name)
        if ($nameBytes.Length -gt 100) {
            $longPayload = [byte[]]::new($nameBytes.Length + 1)
            [Array]::Copy($nameBytes, 0, $longPayload, 0, $nameBytes.Length)
            & $writeHeader '././@LongLink' $longPayload.Length ([byte][char]'L')
            $stream.Write($longPayload, 0, $longPayload.Length)
            $pad = (512 - ($longPayload.Length % 512)) % 512
            if ($pad -gt 0) { $stream.Write([byte[]]::new($pad), 0, $pad) }
        }
        & $writeHeader $name $data.Length ([byte][char]'0')
        if ($data.Length -gt 0) {
            $stream.Write($data, 0, $data.Length)
            $pad = (512 - ($data.Length % 512)) % 512
            if ($pad -gt 0) { $stream.Write([byte[]]::new($pad), 0, $pad) }
        }
    }

    $stream.Write([byte[]]::new(1024), 0, 1024)
    return $stream.ToArray()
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
    $d4 = New-ZipBytes @(@{ Name = 'd5.zip'; Data = $innerLeafZip; Store = $true })
    $d3 = New-ZipBytes @(@{ Name = 'd4.zip'; Data = $d4; Store = $false })
    $d2 = New-ZipBytes @(@{ Name = 'd3.zip'; Data = $d3; Store = $true })
    $d1 = New-ZipBytes @(@{ Name = 'd2.zip'; Data = $d2; Store = $false }, @{ Name = 'sub/stored.bin'; Data = $payloadA; Store = $true })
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
    Assert-True ($rowsOn.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip\d4.zip\d5.zip')) 'Depth 4 boundary stops recursion and keeps d5.zip as a leaf'
    Assert-True (-not ($rowsOn.Name -contains (Join-Path $zipPath 'd2.zip\d3.zip\d4.zip\d5.zip\deep\leaf.txt'))) 'Depth 5 entry is not expanded'
    Assert-True ($rowsOn.Name -contains (Join-Path $tarPath ($longName -replace '/', '\'))) 'TAR GNU longname >100 chars is parsed'
    Assert-True ($rowsOn.Name -contains (Join-Path $tgzPath 'pkg\one.txt')) 'TGZ streaming inflate extracts TAR entries'
    Assert-True ($rowsOn.Name -contains (Join-Path $gzPath 'single.dat')) 'Standalone GZ derives inner filename'

    $gzRow = $rowsOn | Where-Object Name -EQ (Join-Path $gzPath 'single.dat')
    Assert-Equal ([long]$gzRow.'Logical Size') $payloadA.Length 'Standalone GZ reports exact uncompressed Logical Size'
    Assert-Equal ([long]$gzRow.'Physical Size') (Get-PhysicalSize $gzPath) 'Standalone GZ reports container Physical Size'

    # 5. Corrupt ZIP in its own folder: treated as a normal IT_FILE leaf during inline folder scan
    $corruptDir = New-TestTree (Join-Path $Context.Root 'corrupt-fixture')
    $corruptPath = Join-Path $corruptDir 'broken.zip'
    [System.IO.File]::WriteAllBytes($corruptPath, [byte[]](0x50, 0x4B, 0x03, 0x04, 0x00, 0x01, 0x02))
    $corruptRows = Invoke-ScanReport $runnerOn @($corruptDir) 'archives-corrupt'
    $corruptFiles = Get-ReportFiles $corruptRows
    Assert-True ($corruptFiles.Name -contains $corruptPath) 'Corrupt ZIP falls back to a normal IT_FILE leaf'
    Assert-True ($null -eq ($corruptRows | Where-Object Name -EQ (Join-Path $corruptPath '<Archive Overhead>'))) 'Corrupt ZIP leaf has no <Archive Overhead> child'
    $corruptRow = $corruptFiles | Where-Object Name -EQ $corruptPath
    Assert-Equal ([long]$corruptRow.'Physical Size') (Get-PhysicalSize $corruptPath) 'Corrupt ZIP retains on-disk Physical Size'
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

    $badGz = Join-Path $badDir 'truncated.gz'
    [System.IO.File]::WriteAllBytes($badGz, [byte[]](0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06))

    $badRows = Invoke-ScanReport $runnerOn @($badDir) 'archives-bad'
    $badFiles = Get-ReportFiles $badRows
    foreach ($p in @($badZip, $badTar, $badGz)) {
        Assert-True ($badFiles.Name -contains $p) "Corrupt archive '$p' falls back to a normal IT_FILE leaf"
        Assert-True ($null -eq ($badRows | Where-Object Name -EQ (Join-Path $p '<Archive Overhead>'))) "Corrupt archive '$p' has no <Archive Overhead> child"
        $row = $badFiles | Where-Object Name -EQ $p
        Assert-Equal ([long]$row.'Physical Size') (Get-PhysicalSize $p) "Corrupt archive '$p' retains on-disk Physical Size"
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
