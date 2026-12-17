# Use only a newly created and mounted scratch VHD/VHDX labelled KOSVFAT.
# Never creates, mounts, formats, or converts a disk.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][string]$VhdPath,
    [switch]$VerifyOnly,
    [string]$FaroTree,
    [string]$ResultsJson
)
$ErrorActionPreference = 'Stop'
$file = Get-Item -LiteralPath $VhdPath
if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
    $file.Name -notmatch '(?i)^kos-vfat-fixture-[a-z0-9_-]+\.vhdx?$') {
    throw 'Expected a separate kos-vfat-fixture-*.vhd or .vhdx file.'
}
$image = Get-DiskImage -ImagePath $file.FullName
if (-not $image.Attached) { throw 'Mount the scratch VHD first.' }
$disks = @($image | Get-Disk)
if ($disks.Count -ne 1 -or $disks[0].IsBoot -or $disks[0].IsSystem -or
    $disks[0].BusType -ne 'File Backed Virtual' -or
    (-not $VerifyOnly -and $disks[0].IsReadOnly)) {
    throw 'Expected a single, non-system, file-backed virtual disk.'
}
$volumes = @($disks[0] | Get-Partition | Get-Volume)
if ($volumes.Count -ne 1 -or $volumes[0].FileSystem -ne 'FAT32' -or
    $volumes[0].FileSystemLabel -ne 'KOSVFAT' -or -not $volumes[0].DriveLetter) {
    throw 'Expected one mounted FAT32 volume labelled KOSVFAT with a drive letter.'
}
$root = '{0}:\' -f $volumes[0].DriveLetter
$target = Join-Path $root 'HOME\EXAMPLES'
$fixture = Join-Path $PSScriptRoot 'fixtures\vfat'
if ($FaroTree) {
    $source = Get-Item -LiteralPath $FaroTree
    if (-not $source.PSIsContainer -or ($source.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Pass the directory created by vfat_kcc_test.py --stage.'
    }
    $fixture = $source.FullName
    $flag = Join-Path $fixture 'KCCTEST.FLG'
    if ((Get-Content -LiteralPath $flag -Raw) -cne 'K') {
        throw 'The source does not contain a fresh Faro test tree.'
    }
    $target = $root
}
$results = $null
if ($ResultsJson) {
    if (-not $FaroTree -or -not $VerifyOnly) { throw 'Use -ResultsJson with -FaroTree and -VerifyOnly.' }
    $results = Get-Content -LiteralPath $ResultsJson -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($results.remount -ne 'PASS' -or -not $results.proof.StartsWith('/') -or
        ($results.proof.Split('/') -contains '..') -or $results.proof.Contains('\') -or
        $results.proof.Contains(':') -or $results.final_header_sha256 -notmatch '^[a-f0-9]{64}$' -or
        -not $results.header.StartsWith('/') -or ($results.header.Split('/') -contains '..')) {
        throw 'Invalid verification data from the QEMU round-trip.'
    }
}
$items = @(Get-ChildItem -LiteralPath $fixture -Force -Recurse)
if ($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }) {
    throw 'Fixture links are not allowed.'
}
$files = @($items | Where-Object { -not $_.PSIsContainer })
if (-not $VerifyOnly) {
    $protected = if ($FaroTree) { Get-ChildItem -LiteralPath $fixture -Force }
                 else { Get-Item -LiteralPath (Join-Path $root 'HOME') -ErrorAction SilentlyContinue }
    foreach ($item in $protected) {
        if (Test-Path -LiteralPath (Join-Path $root $item.Name)) {
            throw 'The scratch volume is not fresh. Use -VerifyOnly to validate it.'
        }
    }
    if (-not $PSCmdlet.ShouldProcess($file.FullName, 'Copy VFAT fixture files without overwriting')) { return }
    foreach ($item in $files) {
        $relative = $item.FullName.Substring($fixture.Length + 1)
        $dest = Join-Path $target $relative
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
        [IO.File]::Copy($item.FullName, $dest, $false)
    }
}
foreach ($item in $files) {
    $relative = $item.FullName.Substring($fixture.Length + 1)
    $dest = Join-Path $target $relative
    if ($results -and $relative -ceq 'KCCTEST.FLG') {
        if ((Get-Content -LiteralPath $dest -Raw) -cne 'R') { throw 'Missing reboot marker.' }
        continue
    }
    $expected = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash
    if ($results -and ('/' + $relative.Replace('\', '/')) -ceq $results.header) {
        $entries = @(Get-ChildItem -LiteralPath ([IO.Path]::GetDirectoryName($dest)) -File |
                     Where-Object { $_.Name -ceq $item.Name })
        if ($entries.Count -ne 1) { throw 'Windows did not enumerate the exact edited long name.' }
        $expected = $results.final_header_sha256
    }
    $actual = (Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash
    if ($expected -ne $actual) { throw "Fixture contents differ: $relative" }
    "$actual  $relative"
}
if ($results) {
    $proof = Join-Path $root ($results.proof.TrimStart('/').Replace('/', '\'))
    $legacy = Join-Path $root 'LEGACY\ATLAS.OK'
    if ((Get-Content -LiteralPath $proof -Raw) -cne 'FARO- OK' -or
        (Get-Content -LiteralPath $legacy -Raw) -cne 'FARO- OK') {
        throw 'Faro atlas proof files are missing or invalid.'
    }
}
